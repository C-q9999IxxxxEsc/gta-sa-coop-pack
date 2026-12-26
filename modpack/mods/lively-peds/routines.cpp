#include "routines.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace lively {
namespace {

using probe::RoutineEnd;
using probe::RoutineFault;
using probe::RoutinePhase;

constexpr uint32_t kPrepareLimitMs = 8000;
constexpr uint32_t kMaxLeaseMs = 15000;
constexpr uint32_t kAppearLimitMs = 1500;
constexpr uint32_t kFreezeLimitMs = 1500;
constexpr uint32_t kStandGraceMs = 400;
constexpr uint32_t kStandExtraMs = 3000;
constexpr int kStandType = 203;
constexpr int kAnimType = 401;
constexpr float kEndSlackS = 0.01f;
constexpr float kClipSlackS = 0.05f;
constexpr float kClipMovedS = 0.005f;

// Ped-upright (boneFlags=0x00) + 90-deg yaw (1.5708 rad) so bag/briefcase hangs straight down along walking direction.
constexpr PropSpec kShopperBagSpec{kShopperPropModel, 6 /* right hand */, 0.06f, 0.0f, -0.24f, 0x00, 1.5708f};
constexpr PropSpec kBriefcaseSpec{kBriefcasePropModel, 6 /* right hand */, 0.07f, 0.0f, -0.20f, 0x00, 1.5708f};
constexpr PropSpec kUmbrellaSpec{kUmbrellaPropModel, 6 /* right hand */, 0.02f, 0.06f, 0.0f, 0x00, 0.0f};
constexpr PropSpec kCleanerMopSpec{kCleanerPropModel, 6 /* right hand */, 0.05f, 0.05f, -0.20f};
constexpr PropSpec kPhoneSpec{kPhonePropModel, 6 /* right hand */, 0.04f, 0.03f, 0.02f};
constexpr PropSpec kShovelSpec{kShovelPropModel, 6 /* right hand */, 0.05f, 0.05f, -0.22f};
constexpr PropSpec kBurgerSpec{kBurgerPropModel, 6 /* right hand */, 0.08f, 0.04f, 0.0f};
constexpr PropSpec kBottleSpec{kBottlePropModel, 6 /* right hand */, 0.08f, 0.04f, 0.0f};

// Curated commercial/shopping zones across Los Santos, San Fierro, and Las Venturas.
constexpr ZoneBox kCommercialZones[] = {
    {"Idlewood",  1915.0f,  2120.0f, -1820.0f, -1740.0f, 10.0f, 18.0f, false},
    {"Rodeo",      410.0f,   560.0f, -1560.0f, -1340.0f, 12.0f, 38.0f, false},
    {"DowntownLS", 1380.0f, 1560.0f, -1750.0f, -1580.0f, 10.0f, 18.0f, true},
    {"QueensSF",  -2520.0f, -2280.0f,  100.0f,   420.0f, 28.0f, 42.0f, false},
    {"StripLV",   1980.0f,  2260.0f,  1050.0f,  1950.0f,  8.0f, 16.0f, false},
};

// Curated morning street-cleaner spots (05:00..10:00).
constexpr CleaningSpot kCleanerSpots[] = {
    {1, {1946.0f, -1769.5f, 13.5f}, 6.0f, 2.0f, 2.5f, 4.0f, 5, 10},   // Idlewood storefront
    {2, {2496.0f, -1660.0f, 13.3f}, 6.0f, 2.0f, 2.5f, 4.0f, 5, 10},   // Grove St sidewalk
    {3, {1481.0f, -1710.0f, 13.5f}, 6.0f, 2.0f, 2.5f, 4.0f, 5, 10},   // Pershing Square
    {4, {-2420.0f,  332.0f, 35.0f}, 6.0f, 2.0f, 2.5f, 4.0f, 5, 10},   // SF Queens
    {5, {2030.0f,  1345.0f, 10.8f}, 6.0f, 2.0f, 2.5f, 4.0f, 5, 10},   // LV Strip
};

struct GallerySpot {
    uint16_t spotId;
    GalleryActKind kind;
    ambient::Position pos;
    float radiusM;
    uint8_t startHour;
    uint8_t endHour;
};

constexpr GallerySpot kGallerySpots[] = {
    // Outdoor vending machine spots (all hours)
    {11, GalleryActKind::VendingUse, {1937.0f, -1773.0f, 13.5f}, 5.0f, 0, 24},
    {12, GalleryActKind::VendingUse, { 465.0f, -1495.0f, 30.8f}, 5.0f, 0, 24},
    {13, GalleryActKind::VendingUse, {2025.0f,  1335.0f, 10.8f}, 5.0f, 0, 24},
    // Single-worker daytime roadwork / curb maintenance (07:00..17:00)
    {21, GalleryActKind::Roadwork,   {1968.0f, -1769.5f, 13.5f}, 5.5f, 7, 17},
    {22, GalleryActKind::Roadwork,   {2255.0f, -1662.0f, 15.2f}, 5.5f, 7, 17},
    {23, GalleryActKind::Roadwork,   {-2032.0f,  160.0f, 28.8f}, 5.5f, 7, 17},
    // Silent street performers / buskers (14:00..23:00)
    {31, GalleryActKind::Busker,     {1956.0f, -1769.5f, 13.5f}, 5.5f, 14, 23},
    {32, GalleryActKind::Busker,     {1478.0f, -1670.0f, 14.0f}, 6.0f, 14, 23},
    {33, GalleryActKind::Busker,     { 370.0f, -2045.0f,  7.8f}, 6.0f, 14, 23},
    {34, GalleryActKind::Busker,     {2035.0f,  1545.0f, 10.8f}, 6.0f, 14, 23},
};

bool HourInWindow(uint8_t hour, uint8_t startHour, uint8_t endHour) {
    if (startHour == 0 && endHour >= 24) return true;
    return startHour < endHour ? (hour >= startHour && hour < endHour) : (hour >= startHour || hour < endHour);
}

bool Expired(uint32_t since, uint32_t now, uint32_t limit) { return now - since >= limit; }

void CopyBlocker(char (&dst)[24], const char* text) {
    if (!text) {
        dst[0] = 0;
        return;
    }
    std::strncpy(dst, text, sizeof(dst) - 1);
    dst[sizeof(dst) - 1] = 0;
}

float Dist2D(const ambient::Position& a, const ambient::Position& b) {
    float dx = a.x - b.x, dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}

bool WorldOk(const ambient::Frame& f) {
    return f.ready && !f.restarting && !f.saving && !f.mission && !f.scene && !f.prologue;
}

bool IdentityOk(const ambient::Frame& f, const ambient::Ped& p, const Look& l, int expectedModel) {
    return p.id.owner == f.local && p.alive && p.onFoot && !p.area && p.eligible &&
           (expectedModel < 0 || l.model == expectedModel);
}

bool WalkingWander(const Look& l) {
    return l.primary[3] == kWander || l.primary[4] == kWander;
}

}  // namespace

bool ShopperConfig::InZone(const ambient::Position& p, bool* businessOut) const {
    if (p.x >= minX && p.x <= maxX && p.y >= minY && p.y <= maxY && p.z >= minZ && p.z <= maxZ) {
        if (businessOut) *businessOut = false;
        return true;
    }
    for (const auto& z : kCommercialZones) {
        if (z.Contains(p)) {
            if (businessOut) *businessOut = z.business;
            return true;
        }
    }
    return false;
}

// ---- SpotCoordinator ----

void SpotCoordinator::Reset() {
    leases.clear();
    remoteClaimsSeen = 0;
}

void SpotCoordinator::Prune(uint32_t now) {
    for (auto it = leases.begin(); it != leases.end();) {
        if (static_cast<int32_t>(now - it->second.expiresAt) >= 0)
            it = leases.erase(it);
        else
            ++it;
    }
}

bool SpotCoordinator::OnPacket(uint8_t fromPeer, uint8_t localPeer, const void* data, uint32_t len, uint32_t now) {
    if (!data || len != sizeof(SpotPacket)) return false;
    SpotPacket pkt{};
    std::memcpy(&pkt, data, sizeof(pkt));
    if (pkt.version != kSpotProtoVersion || pkt.spotId == 0) return false;
    if (pkt.ownerPeer != fromPeer || pkt.ownerPeer == localPeer) return false;

    Prune(now);
    if (pkt.kind == kSpotMsgClaim) {
        uint32_t ttl = std::clamp(pkt.leaseMs, 500u, kMaxLeaseMs);
        auto it = leases.find(pkt.spotId);
        if (it == leases.end() || pkt.ownerPeer <= it->second.ownerPeer) {
            leases[pkt.spotId] = {pkt.ownerPeer, pkt.seq, now + ttl};
        }
        ++remoteClaimsSeen;
        return true;
    }
    if (pkt.kind == kSpotMsgRelease) {
        auto it = leases.find(pkt.spotId);
        if (it != leases.end() && it->second.ownerPeer == pkt.ownerPeer && pkt.seq >= it->second.seq) {
            leases.erase(it);
        }
        return true;
    }
    return false;
}

bool SpotCoordinator::IsClaimedByOther(uint16_t spotId, uint32_t now) const {
    auto it = leases.find(spotId);
    return it != leases.end() && static_cast<int32_t>(now - it->second.expiresAt) < 0;
}

bool SpotCoordinator::LowerPeerClaims(uint16_t spotId, uint8_t localPeer, uint32_t now) const {
    auto it = leases.find(spotId);
    return it != leases.end() && static_cast<int32_t>(now - it->second.expiresAt) < 0 &&
           it->second.ownerPeer < localPeer;
}

bool SpotCoordinator::HigherPeerClaims(uint16_t spotId, uint8_t localPeer, uint32_t now) const {
    auto it = leases.find(spotId);
    return it != leases.end() && static_cast<int32_t>(now - it->second.expiresAt) < 0 &&
           it->second.ownerPeer > localPeer;
}

// ---- Shopper ----

bool Shopper::Start(int32_t handle, uint32_t durationMs, bool allowUnannounced, RoutineFault f, bool useBriefcase,
                    bool anyUrbanStreet) {
    if (Active() || handle < 0) return false;
    ambient::Frame frame{};
    game.Frame(&frame);
    if (!WorldOk(frame)) return false;

    uint32_t seq = state.sequence + 1;
    uint32_t made = state.propsMade, rem = state.propsRemoved, gone = state.propsGone;
    state = {};
    state.size = sizeof(state);
    state.sequence = seq;
    state.handle = handle;
    state.owner = frame.local;
    state.gaitPreserved = 1;
    state.startWalkGroup = -1;
    state.lastWalkGroup = -1;
    state.prop = -1;
    state.propsMade = made;
    state.propsRemoved = rem;
    state.propsGone = gone;

    world = frame.world;
    requestedAt = frame.gameTime;
    activeAt = 0;
    carryMs = durationMs ? durationMs : config.defaultCarryMs;
    model = -1;
    unannounced = allowUnannounced;
    hasPrevPos = false;
    partialBlended = false;
    briefcase = useBriefcase;
    prop = {};
    fault = f;

    uint8_t hour = 12, minute = 0;
    game.Clock(&hour, &minute);
    if (!config.InHours(hour)) {
        CopyBlocker(state.blocker, "outside hours");
        Finish(RoutineEnd::OutsideHours);
        return true;
    }

    ambient::Ped ped{};
    Look look{};
    if (!game.Resolve(handle, &ped) || !game.Read(handle, &look)) {
        CopyBlocker(state.blocker, "gone");
        Finish(RoutineEnd::NotReady);
        return true;
    }
    state.netId = ped.id.netId;
    state.owner = ped.id.owner;
    if (!anyUrbanStreet && !config.InZone(ped.pos)) {
        CopyBlocker(state.blocker, "outside zone");
        Finish(RoutineEnd::OutsideZone);
        return true;
    }
    if (const char* why = Blocker(frame, ped, look, unannounced)) {
        CopyBlocker(state.blocker, why);
        Finish(look.move > 4 ? RoutineEnd::Running : RoutineEnd::NotReady);
        return true;
    }

    state.phase = RoutinePhase::Prepare;
    state.startWalkGroup = look.walkGroup;
    state.lastWalkGroup = look.walkGroup;
    model = look.model;
    damageTime = ped.damageTime;
    game.PropLoaded(briefcase ? kBriefcasePropModel : kShopperPropModel);
    return true;
}

bool Shopper::Clear(const ambient::Frame& frame) {
    if (!prop.object) return true;
    if (frame.restarting) return false;
    if (fault == RoutineFault::KeepProp) return true;
    if (game.TakeBack(state.handle, prop))
        ++state.propsRemoved;
    else
        ++state.propsGone;
    prop = {};
    state.propOut = 0;
    return true;
}

void Shopper::Finish(RoutineEnd why) {
    ambient::Frame frame{};
    game.Frame(&frame);
    if (partialBlended) {
        game.StopPartial(state.handle, kShopperClipBlock, kShopperClipName);
        partialBlended = false;
    }
    Clear(frame);
    state.phase = RoutinePhase::Idle;
    state.end = why;
    state.propOut = prop.object ? 1 : 0;
}

bool Shopper::Cancel() {
    ambient::Frame frame{};
    game.Frame(&frame);
    if (partialBlended) {
        game.StopPartial(state.handle, kShopperClipBlock, kShopperClipName);
        partialBlended = false;
    }
    if (Active()) {
        if (!Clear(frame)) return false;
        state.phase = RoutinePhase::Idle;
        state.end = RoutineEnd::Unavailable;
        return true;
    }
    return Clear(frame);
}

void Shopper::Tick() {
    if (!Active()) return;
    ambient::Frame frame{};
    game.Frame(&frame);
    if (frame.world != world) {
        Finish(RoutineEnd::WorldChanged);
        return;
    }
    if (!WorldOk(frame)) {
        Finish(RoutineEnd::Unavailable);
        return;
    }

    uint8_t hour = 12, minute = 0;
    game.Clock(&hour, &minute);
    if (!config.InHours(hour)) {
        CopyBlocker(state.blocker, "outside hours");
        Finish(RoutineEnd::OutsideHours);
        return;
    }

    ambient::Ped ped{};
    Look look{};
    if (!game.Resolve(state.handle, &ped) || !game.Read(state.handle, &look)) {
        Finish(RoutineEnd::Lost);
        return;
    }
    state.netId = ped.id.netId;
    state.owner = ped.id.owner;

    const char* propName = briefcase ? kBriefcasePropModel : kShopperPropModel;
    const PropSpec& spec = briefcase ? kBriefcaseSpec : kShopperBagSpec;

    if (state.phase == RoutinePhase::Prepare) {
        state.prepareMs = frame.gameTime - requestedAt;
        if (const char* why = Blocker(frame, ped, look, unannounced)) {
            CopyBlocker(state.blocker, why);
            if (Expired(requestedAt, frame.gameTime, kPrepareLimitMs))
                Finish(look.move > 4 ? RoutineEnd::Running : RoutineEnd::NotReady);
            return;
        }
        if (!game.PropLoaded(propName)) {
            CopyBlocker(state.blocker, "bag loading");
            if (Expired(requestedAt, frame.gameTime, kPrepareLimitMs)) Finish(RoutineEnd::NotReady);
            return;
        }
        if (!game.GiveProp(state.handle, spec, &prop)) {
            Finish(RoutineEnd::NoProp);
            return;
        }
        if (game.ClipLoaded(kShopperClipBlock, kShopperClipName)) {
            partialBlended = game.BlendPartial(state.handle, kShopperClipBlock, kShopperClipName, true);
        }
        ++state.propsMade;
        state.prop = prop.handle;
        state.propOut = 1;
        state.phase = RoutinePhase::Active;
        state.startWalkGroup = look.walkGroup;
        state.lastWalkGroup = look.walkGroup;
        state.gaitPreserved = 1;
        activeAt = frame.gameTime;
        damageTime = ped.damageTime;
        prevPos = ped.pos;
        hasPrevPos = true;
        return;
    }

    state.activeMs = frame.gameTime - activeAt;
    state.lastWalkGroup = look.walkGroup;
    if (look.walkGroup != state.startWalkGroup || !WalkingWander(look)) state.gaitPreserved = 0;

    if (!IdentityOk(frame, ped, look, model)) {
        Finish(RoutineEnd::Lost);
        return;
    }
    if (look.primary[0] != kNoTask || look.primary[2] != kNoTask || ped.damageTime != damageTime) {
        Finish(RoutineEnd::Danger);
        return;
    }
    if (look.move > 4) {
        Finish(RoutineEnd::Running);
        return;
    }
    if (look.armed || look.hazard || look.scripted || !WalkingWander(look)) {
        Finish(RoutineEnd::Replaced);
        return;
    }
    if (!game.Holds(state.handle, prop)) {
        Finish(RoutineEnd::PropLost);
        return;
    }

    if (hasPrevPos) {
        float step = Dist2D(prevPos, ped.pos);
        if (step < 3.0f) state.walkDistM += step;
    }
    prevPos = ped.pos;
    hasPrevPos = true;

    if (Expired(activeAt, frame.gameTime, carryMs)) {
        Finish(RoutineEnd::Completed);
        return;
    }
    // Release off-screen once the shopper walks far away (> 55 m) so slots recycle cleanly without popping in view.
    if (carryMs >= 60000 && frame.local < ambient::MaxPlayers && frame.players[frame.local].present &&
        Dist2D(ped.pos, frame.players[frame.local].pos) > 55.0f) {
        Finish(RoutineEnd::Completed);
    }
}

// ---- RainWalker ----

bool RainWalker::Start(int32_t h, uint32_t maxDurationMs, bool allowUnannounced) {
    if (active || h < 0) return false;
    ambient::Frame frame{};
    game.Frame(&frame);
    if (!WorldOk(frame) || !game.IsRaining() || !game.ClearOverhead(h)) {
        lastEnd = RoutineEnd::Unavailable;
        return false;
    }
    ambient::Ped ped{};
    Look look{};
    if (!game.Resolve(h, &ped) || !game.Read(h, &look) || Blocker(frame, ped, look, allowUnannounced) != nullptr) {
        lastEnd = RoutineEnd::NotReady;
        return false;
    }
    if (!game.ClipLoaded(kShopperClipBlock, kRainClipName) ||
        !game.BlendPartial(h, kShopperClipBlock, kRainClipName, true)) {
        lastEnd = RoutineEnd::NoClip;
        return false;
    }
    prop = {};
    if (game.PropLoaded(kUmbrellaPropModel)) {
        game.GiveProp(h, kUmbrellaSpec, &prop);  // optional: gracefully falls back to arm-shield if ModLoader absent
    }
    active = true;
    unannounced = allowUnannounced;
    handle = h;
    model = look.model;
    world = frame.world;
    damageTime = ped.damageTime;
    startedAt = frame.gameTime;
    maxMs = maxDurationMs ? maxDurationMs : 15000;
    lastEnd = RoutineEnd::None;
    return true;
}

void RainWalker::Finish(RoutineEnd why) {
    if (active) game.StopPartial(handle, kShopperClipBlock, kRainClipName);
    if (prop.object) {
        ambient::Frame frame{};
        game.Frame(&frame);
        if (!frame.restarting) game.TakeBack(handle, prop);
        prop = {};
    }
    active = false;
    handle = -1;
    lastEnd = why;
}

bool RainWalker::Cancel() {
    if (!active) return true;
    Finish(RoutineEnd::Unavailable);
    return true;
}

void RainWalker::Tick() {
    if (!active) return;
    ambient::Frame frame{};
    game.Frame(&frame);
    if (frame.world != world) return Finish(RoutineEnd::WorldChanged);
    if (!WorldOk(frame) || !game.IsRaining() || !game.ClearOverhead(handle)) return Finish(RoutineEnd::Unavailable);
    ambient::Ped ped{};
    Look look{};
    if (!game.Resolve(handle, &ped) || !game.Read(handle, &look) || !IdentityOk(frame, ped, look, model))
        return Finish(RoutineEnd::Lost);
    if (look.primary[0] != kNoTask || look.primary[2] != kNoTask || ped.damageTime != damageTime)
        return Finish(RoutineEnd::Danger);
    if (look.move > 4) return Finish(RoutineEnd::Running);
    if (look.armed || look.hazard || look.scripted || !WalkingWander(look)) return Finish(RoutineEnd::Replaced);
    if (prop.object && !game.Holds(handle, prop)) return Finish(RoutineEnd::PropLost);
    if (Expired(startedAt, frame.gameTime, maxMs)) return Finish(RoutineEnd::Completed);
    if (maxMs >= 60000 && frame.local < ambient::MaxPlayers && frame.players[frame.local].present &&
        Dist2D(ped.pos, frame.players[frame.local].pos) > 55.0f) {
        Finish(RoutineEnd::Completed);
    }
}

// ---- Cleaner ----

bool Cleaner::SpotOccupied(const ambient::Frame& frame, int32_t candidateHandle) {
    const auto& spot = config.spot;
    for (int i = 0; i < ambient::MaxPlayers; ++i) {
        const auto& pl = frame.players[i];
        if (!pl.present || !pl.known || !pl.alive || pl.area != 0) continue;
        if (std::fabs(pl.pos.z - spot.pos.z) <= 2.5f && Dist2D(pl.pos, spot.pos) < spot.playerClearM) return true;
    }
    if (game.SpotVehicleBlocked(spot.pos, spot.vehicleRadiusM)) return true;

    uint32_t cap = std::max<uint32_t>(frame.slots, 140u);
    if (enumBuf.size() < cap) enumBuf.resize(cap);
    uint32_t n = game.Enumerate(enumBuf.data(), static_cast<uint32_t>(enumBuf.size()));
    for (uint32_t i = 0; i < n; ++i) {
        const auto& p = enumBuf[i];
        if (p.id.handle == candidateHandle || !p.alive || p.area != 0) continue;
        if (std::fabs(p.pos.z - spot.pos.z) <= 2.5f && Dist2D(p.pos, spot.pos) < spot.occupyRadiusM) return true;
    }
    return false;
}

void Cleaner::BroadcastClaim(const ambient::Frame& frame) {
    SpotPacket pkt{};
    pkt.version = kSpotProtoVersion;
    pkt.kind = kSpotMsgClaim;
    pkt.spotId = state.spotId;
    pkt.ownerPeer = frame.local;
    pkt.pedNetId = state.netId;
    pkt.seq = state.sequence;
    pkt.leaseMs = config.leaseMs;
    if (game.SendModData(kSpotModTag, &pkt, sizeof(pkt))) ++state.claimsSent;
    claimBroadcasted = true;
    state.claimHeld = 1;
    renewAt = frame.now;
}

void Cleaner::BroadcastRelease(const ambient::Frame& frame) {
    if (!claimBroadcasted) return;
    if (fault == RoutineFault::KeepClaim) return;
    SpotPacket pkt{};
    pkt.version = kSpotProtoVersion;
    pkt.kind = kSpotMsgRelease;
    pkt.spotId = state.spotId;
    pkt.ownerPeer = frame.local;
    pkt.pedNetId = state.netId;
    pkt.seq = state.sequence;
    pkt.leaseMs = 0;
    if (game.SendModData(kSpotModTag, &pkt, sizeof(pkt))) ++state.releasesSent;
    claimBroadcasted = false;
    state.claimHeld = 0;
}

bool Cleaner::Start(int32_t handle, uint16_t spotId, uint32_t sMs, bool allowUnannounced, RoutineFault f) {
    if (Active() || handle < 0) return false;
    ambient::Frame frame{};
    game.Frame(&frame);
    if (!WorldOk(frame)) return false;

    for (const auto& s : kCleanerSpots) {
        if (s.spotId == spotId) {
            config.spot = s;
            break;
        }
    }

    uint32_t seq = state.sequence + 1;
    uint32_t made = state.propsMade, rem = state.propsRemoved, gone = state.propsGone;
    uint32_t cs = state.claimsSent, rs = state.releasesSent;
    state = {};
    state.size = sizeof(state);
    state.sequence = seq;
    state.spotId = spotId ? spotId : config.spot.spotId;
    state.handle = handle;
    state.owner = frame.local;
    state.prop = -1;
    state.propsMade = made;
    state.propsRemoved = rem;
    state.propsGone = gone;
    state.claimsSent = cs;
    state.releasesSent = rs;
    state.remoteClaimsSeen = spots.RemoteClaimsSeen();

    world = frame.world;
    requestedAt = frame.gameTime;
    claimAt = frame.now;
    standDurationMs = sMs ? sMs : config.standMs;
    model = -1;
    ready = false;
    unannounced = allowUnannounced;
    claimBroadcasted = false;
    task = {};
    prop = {};
    fault = f;

    uint8_t hour = 12, minute = 0;
    game.Clock(&hour, &minute);
    if (!config.spot.InHours(hour)) {
        CopyBlocker(state.blocker, "outside hours");
        Finish(RoutineEnd::OutsideHours);
        return true;
    }

    ambient::Ped ped{};
    Look look{};
    if (!game.Resolve(handle, &ped) || !game.Read(handle, &look)) {
        CopyBlocker(state.blocker, "gone");
        Finish(RoutineEnd::NotReady);
        return true;
    }
    state.netId = ped.id.netId;
    state.owner = ped.id.owner;

    if (std::fabs(ped.pos.z - config.spot.pos.z) > 3.0f || Dist2D(ped.pos, config.spot.pos) > config.spot.approachRadiusM) {
        CopyBlocker(state.blocker, "outside zone");
        Finish(RoutineEnd::OutsideZone);
        return true;
    }

    spots.Prune(frame.now);
    state.remoteClaimsSeen = spots.RemoteClaimsSeen();
    if (spots.IsClaimedByOther(state.spotId, frame.now)) {
        CopyBlocker(state.blocker, "spot claimed");
        Finish(RoutineEnd::SpotClaimed);
        return true;
    }
    if (SpotOccupied(frame, handle)) {
        CopyBlocker(state.blocker, "spot occupied");
        Finish(RoutineEnd::SpotOccupied);
        return true;
    }
    if (const char* why = Blocker(frame, ped, look, unannounced)) {
        CopyBlocker(state.blocker, why);
        Finish(RoutineEnd::NotReady);
        return true;
    }

    state.phase = RoutinePhase::Prepare;
    model = look.model;
    damageTime = ped.damageTime;
    BroadcastClaim(frame);
    game.ClipLoaded(kCleanerClipBlock, kCleanerClipName);
    game.PropLoaded(kCleanerPropModel);
    return true;
}

bool Cleaner::Ours(const ambient::Frame& frame) {
    ambient::Ped ped{};
    Look look{};
    return task.address && game.Resolve(state.handle, &ped) && game.Read(state.handle, &look) &&
           IdentityOk(frame, ped, look, model) && look.response == task;
}

bool Cleaner::Clear(const ambient::Frame& frame) {
    if (!prop.object) return true;
    if (frame.restarting) return false;
    if (fault == RoutineFault::KeepProp) return true;
    if (game.TakeBack(state.handle, prop))
        ++state.propsRemoved;
    else
        ++state.propsGone;
    prop = {};
    state.propOut = 0;
    return true;
}

void Cleaner::Finish(RoutineEnd why, bool abort) {
    ambient::Frame frame{};
    game.Frame(&frame);
    if (abort && Ours(frame)) game.Abort(state.handle);
    Clear(frame);
    BroadcastRelease(frame);
    state.phase = RoutinePhase::Idle;
    state.end = why;
    state.propOut = prop.object ? 1 : 0;
    state.remoteClaimsSeen = spots.RemoteClaimsSeen();
    task = {};
}

bool Cleaner::Cancel() {
    ambient::Frame frame{};
    game.Frame(&frame);
    if (Active()) {
        if (Ours(frame)) game.Abort(state.handle);
        if (!Clear(frame)) return false;
        BroadcastRelease(frame);
        state.phase = RoutinePhase::Idle;
        state.end = RoutineEnd::Unavailable;
        task = {};
        return true;
    }
    BroadcastRelease(frame);
    return Clear(frame);
}

void Cleaner::Tick() {
    if (!Active()) return;
    ambient::Frame frame{};
    game.Frame(&frame);
    spots.Prune(frame.now);
    state.remoteClaimsSeen = spots.RemoteClaimsSeen();

    if (frame.world != world) return Finish(RoutineEnd::WorldChanged);
    if (!WorldOk(frame)) return Finish(RoutineEnd::Unavailable, true);

    uint8_t hour = 12, minute = 0;
    game.Clock(&hour, &minute);
    if (!config.spot.InHours(hour)) {
        CopyBlocker(state.blocker, "outside hours");
        return Finish(RoutineEnd::OutsideHours, true);
    }

    if (spots.LowerPeerClaims(state.spotId, frame.local, frame.now)) {
        CopyBlocker(state.blocker, "spot yielded");
        return Finish(RoutineEnd::SpotYielded, true);
    }
    if (claimBroadcasted && (spots.HigherPeerClaims(state.spotId, frame.local, frame.now) ||
                             Expired(renewAt, frame.now, config.renewMs))) {
        BroadcastClaim(frame);
    }

    ambient::Ped ped{};
    Look look{};
    if (!game.Resolve(state.handle, &ped) || !game.Read(state.handle, &look)) return Finish(RoutineEnd::Lost);
    state.netId = ped.id.netId;
    state.owner = ped.id.owner;

    if (state.phase == RoutinePhase::Prepare) {
        state.prepareMs = frame.gameTime - requestedAt;
        if (SpotOccupied(frame, state.handle)) {
            CopyBlocker(state.blocker, "spot occupied");
            return Finish(RoutineEnd::SpotOccupied);
        }
        const char* why = Blocker(frame, ped, look, unannounced);
        if (!why && !game.ClipLoaded(kCleanerClipBlock, kCleanerClipName)) why = "clip loading";
        if (!why && !game.PropLoaded(kCleanerPropModel)) why = "mop loading";
        if (why) {
            ready = false;
            CopyBlocker(state.blocker, why);
            if (Expired(requestedAt, frame.gameTime, kPrepareLimitMs)) Finish(RoutineEnd::NotReady);
            return;
        }
        if (!ready) {
            ready = true;
            readyAt = frame.gameTime;
            return;
        }
        if (frame.gameTime == readyAt || frame.now - claimAt < config.contentionMs) return;

        if (!game.Stand(state.handle, standDurationMs + kStandExtraMs)) return Finish(RoutineEnd::NotAssigned);
        Look after{};
        if (!game.Read(state.handle, &after) || after.primary[1] != kStandType || !after.response.address)
            return Finish(RoutineEnd::NotAssigned);
        task = after.response;
        standAt = frame.gameTime;
        damageTime = ped.damageTime;
        state.phase = RoutinePhase::Stand;
        return;
    }

    if (!IdentityOk(frame, ped, look, model))
        return Finish(RoutineEnd::Lost, !ped.eligible && ped.id.owner == frame.local && ped.alive);
    if (look.primary[0] != kNoTask || look.primary[2] != kNoTask || ped.damageTime != damageTime)
        return Finish(RoutineEnd::Danger);

    if (state.phase == RoutinePhase::Stand) {
        state.standMs = frame.gameTime - standAt;
        if (look.response != task)
            return Finish(look.primary[1] != kNoTask ? RoutineEnd::Replaced : RoutineEnd::StandEnded);
        if (look.move > 1) {
            if (Expired(standAt, frame.gameTime, kStandGraceMs + standDurationMs)) Finish(RoutineEnd::StandEnded, true);
            return;
        }
        if (state.standMs < standDurationMs) return;
        if (SpotOccupied(frame, state.handle)) {
            CopyBlocker(state.blocker, "spot occupied");
            return Finish(RoutineEnd::SpotOccupied, true);
        }
        if (const char* why = PrePerformBlocker(frame, ped, look, unannounced)) {
            CopyBlocker(state.blocker, why);
            return Finish(RoutineEnd::NotReady, true);
        }
        if (!game.GiveProp(state.handle, kCleanerMopSpec, &prop)) return Finish(RoutineEnd::NoProp, true);
        ++state.propsMade;
        state.prop = prop.handle;
        state.propOut = 1;
        if (!game.PlayClip(state.handle, kCleanerClipBlock, kCleanerClipName))
            return Finish(RoutineEnd::NotAssigned, true);
        Look after{};
        if (!game.Read(state.handle, &after) || after.primary[1] != kAnimType || !after.response.address)
            return Finish(RoutineEnd::NotAssigned, true);
        task = after.response;
        clipAt = frame.gameTime;
        seenAt = movedAt = 0;
        state.phase = RoutinePhase::Active;
        return;
    }

    state.activeMs = frame.gameTime - clipAt;
    if (!game.Holds(state.handle, prop)) return Finish(RoutineEnd::PropLost, true);

    Playing p = game.FindClip(state.handle, kCleanerClipBlock, kCleanerClipName);
    if (p.found && p.total > 0) {
        if (!seenAt) seenAt = movedAt = frame.gameTime;
        if (p.time > state.clipTime + kClipMovedS) movedAt = frame.gameTime;
        state.clipTime = std::max(state.clipTime, p.time);
        state.clipTotal = p.total;
    }
    if (state.clipTotal > 0 && state.clipTime + kClipSlackS >= state.clipTotal - kEndSlackS)
        return Finish(RoutineEnd::Completed, true);
    if (look.response != task) return Finish(look.primary[1] != kNoTask ? RoutineEnd::Replaced : RoutineEnd::Cut);
    if (!seenAt && Expired(clipAt, frame.gameTime, kAppearLimitMs)) return Finish(RoutineEnd::NoClip, true);
    if (seenAt && Expired(movedAt, frame.gameTime, kFreezeLimitMs)) Finish(RoutineEnd::Frozen, true);
}

// ---- StationaryAct (Snack, Bottle, Phone/Watch, Vending, Roadwork, Busker) ----

const char* StationaryAct::ClipBlock() const {
    switch (kind) {
        case GalleryActKind::SnackBurger:   return "FOOD";
        case GalleryActKind::EveningBottle: return "GANGS";
        case GalleryActKind::PhonePause:    return kShopperClipBlock;
        case GalleryActKind::WatchPause:    return "PLAYIDLES";
        case GalleryActKind::VendingUse:    return "VENDING";
        case GalleryActKind::Roadwork:      return kCleanerClipBlock;
        case GalleryActKind::Busker:        return "RAPPING";
        case GalleryActKind::AmbientSweep:  return kCleanerClipBlock;
        default:                            return "";
    }
}

const char* StationaryAct::ClipName() const {
    switch (kind) {
        case GalleryActKind::SnackBurger:   return "EAT_Burger";
        case GalleryActKind::EveningBottle: return "drnkbr_prtl";
        case GalleryActKind::PhonePause:    return kPhoneClipName;
        case GalleryActKind::WatchPause:    return "time";
        case GalleryActKind::VendingUse:    return "VEND_Use";
        case GalleryActKind::Roadwork:      return kWorkClipName;
        case GalleryActKind::Busker:        return "RAP_B_Loop";
        case GalleryActKind::AmbientSweep:  return kCleanerClipName;
        default:                            return "";
    }
}

bool StationaryAct::UsesProp(PropSpec* out) const {
    switch (kind) {
        case GalleryActKind::SnackBurger:   if (out) *out = kBurgerSpec; return true;
        case GalleryActKind::EveningBottle: if (out) *out = kBottleSpec; return true;
        case GalleryActKind::PhonePause:    if (out) *out = kPhoneSpec;       return true;
        case GalleryActKind::Roadwork:      if (out) *out = kShovelSpec;      return true;
        case GalleryActKind::AmbientSweep:  if (out) *out = kCleanerMopSpec;  return true;
        default:                            return false;
    }
}

void StationaryAct::BroadcastClaim(const ambient::Frame& frame) {
    if (!spotId) return;
    SpotPacket pkt{kSpotProtoVersion, kSpotMsgClaim, spotId, frame.local, 0, netId, seq, 8000};
    game.SendModData(kSpotModTag, &pkt, sizeof(pkt));
    claimHeld = true;
    renewAt = frame.now;
}

void StationaryAct::BroadcastRelease(const ambient::Frame& frame) {
    if (!claimHeld || !spotId) return;
    SpotPacket pkt{kSpotProtoVersion, kSpotMsgRelease, spotId, frame.local, 0, netId, seq, 0};
    game.SendModData(kSpotModTag, &pkt, sizeof(pkt));
    claimHeld = false;
}

bool StationaryAct::Start(int32_t h, GalleryActKind k, uint16_t sid, uint32_t sMs, bool allowUnannounced) {
    if (Active() || h < 0 || k == GalleryActKind::None) return false;
    ambient::Frame frame{};
    game.Frame(&frame);
    if (!WorldOk(frame)) return false;
    if (sid) {
        spots.Prune(frame.now);
        if (spots.IsClaimedByOther(sid, frame.now)) {
            lastEnd = RoutineEnd::SpotClaimed;
            return false;
        }
    }
    ambient::Ped ped{};
    Look look{};
    if (!game.Resolve(h, &ped) || !game.Read(h, &look) || Blocker(frame, ped, look, allowUnannounced) != nullptr) {
        lastEnd = RoutineEnd::NotReady;
        return false;
    }
    ++seq;
    kind = k;
    handle = h;
    model = look.model;
    spotId = sid;
    netId = ped.id.netId;
    world = frame.world;
    damageTime = ped.damageTime;
    requestedAt = frame.gameTime;
    claimAt = frame.now;
    standMs = sMs;
    clipTime = clipTotal = 0.0f;
    ready = false;
    unannounced = allowUnannounced;
    claimHeld = false;
    task = {};
    prop = {};
    lastEnd = RoutineEnd::None;
    phase = RoutinePhase::Prepare;
    if (spotId) BroadcastClaim(frame);
    game.ClipLoaded(ClipBlock(), ClipName());
    PropSpec ps{};
    if (UsesProp(&ps)) game.PropLoaded(ps.modelName);
    return true;
}

bool StationaryAct::Ours(const ambient::Frame& frame) {
    ambient::Ped ped{};
    Look look{};
    return task.address && game.Resolve(handle, &ped) && game.Read(handle, &look) &&
           IdentityOk(frame, ped, look, model) && look.response == task;
}

bool StationaryAct::Clear(const ambient::Frame& frame) {
    if (!prop.object) return true;
    if (frame.restarting) return false;
    game.TakeBack(handle, prop);
    prop = {};
    return true;
}

void StationaryAct::Finish(RoutineEnd why, bool abort) {
    ambient::Frame frame{};
    game.Frame(&frame);
    if (abort && Ours(frame)) game.Abort(handle);
    Clear(frame);
    BroadcastRelease(frame);
    if (why == RoutineEnd::Completed) ++completedCount;
    phase = RoutinePhase::Idle;
    lastEnd = why;
    task = {};
}

bool StationaryAct::Cancel() {
    ambient::Frame frame{};
    game.Frame(&frame);
    if (Active()) {
        if (Ours(frame)) game.Abort(handle);
        if (!Clear(frame)) return false;
        BroadcastRelease(frame);
        phase = RoutinePhase::Idle;
        lastEnd = RoutineEnd::Unavailable;
        task = {};
        return true;
    }
    BroadcastRelease(frame);
    return Clear(frame);
}

void StationaryAct::Tick() {
    if (!Active()) return;
    ambient::Frame frame{};
    game.Frame(&frame);
    if (frame.world != world) return Finish(RoutineEnd::WorldChanged);
    if (!WorldOk(frame)) return Finish(RoutineEnd::Unavailable, true);
    if (spotId) {
        spots.Prune(frame.now);
        if (spots.LowerPeerClaims(spotId, frame.local, frame.now)) return Finish(RoutineEnd::SpotYielded, true);
        if (claimHeld && (spots.HigherPeerClaims(spotId, frame.local, frame.now) || Expired(renewAt, frame.now, 3000)))
            BroadcastClaim(frame);
    }

    ambient::Ped ped{};
    Look look{};
    if (!game.Resolve(handle, &ped) || !game.Read(handle, &look)) return Finish(RoutineEnd::Lost);
    netId = ped.id.netId;

    PropSpec ps{};
    bool needsProp = UsesProp(&ps);

    if (phase == RoutinePhase::Prepare) {
        const char* why = Blocker(frame, ped, look, unannounced);
        if (!why && !game.ClipLoaded(ClipBlock(), ClipName())) why = "clip loading";
        if (!why && needsProp && !game.PropLoaded(ps.modelName)) why = "prop loading";
        if (why) {
            ready = false;
            if (Expired(requestedAt, frame.gameTime, kPrepareLimitMs)) Finish(RoutineEnd::NotReady);
            return;
        }
        if (!ready) {
            ready = true;
            readyAt = frame.gameTime;
            return;
        }
        if (frame.gameTime == readyAt || (spotId && frame.now - claimAt < 150)) return;
        if (!game.Stand(handle, standMs + kStandExtraMs)) return Finish(RoutineEnd::NotAssigned);
        Look after{};
        if (!game.Read(handle, &after) || after.primary[1] != kStandType || !after.response.address)
            return Finish(RoutineEnd::NotAssigned);
        task = after.response;
        standAt = frame.gameTime;
        damageTime = ped.damageTime;
        phase = RoutinePhase::Stand;
        return;
    }

    if (!IdentityOk(frame, ped, look, model))
        return Finish(RoutineEnd::Lost, !ped.eligible && ped.id.owner == frame.local && ped.alive);
    if (look.primary[0] != kNoTask || look.primary[2] != kNoTask || ped.damageTime != damageTime)
        return Finish(RoutineEnd::Danger);

    if (phase == RoutinePhase::Stand) {
        if (look.response != task)
            return Finish(look.primary[1] != kNoTask ? RoutineEnd::Replaced : RoutineEnd::StandEnded);
        if (look.move > 1) {
            if (Expired(standAt, frame.gameTime, kStandGraceMs + standMs)) Finish(RoutineEnd::StandEnded, true);
            return;
        }
        if (frame.gameTime - standAt < standMs) return;
        if (PrePerformBlocker(frame, ped, look, unannounced) != nullptr) return Finish(RoutineEnd::NotReady, true);
        if (needsProp && !game.GiveProp(handle, ps, &prop)) return Finish(RoutineEnd::NoProp, true);
        if (!game.PlayClip(handle, ClipBlock(), ClipName())) return Finish(RoutineEnd::NotAssigned, true);
        Look after{};
        if (!game.Read(handle, &after) || after.primary[1] != kAnimType || !after.response.address)
            return Finish(RoutineEnd::NotAssigned, true);
        task = after.response;
        clipAt = frame.gameTime;
        seenAt = movedAt = 0;
        phase = RoutinePhase::Active;
        return;
    }

    if (needsProp && !game.Holds(handle, prop)) return Finish(RoutineEnd::PropLost, true);
    Playing p = game.FindClip(handle, ClipBlock(), ClipName());
    if (p.found && p.total > 0) {
        if (!seenAt) seenAt = movedAt = frame.gameTime;
        if (p.time > clipTime + kClipMovedS) movedAt = frame.gameTime;
        clipTime = std::max(clipTime, p.time);
        clipTotal = p.total;
    }
    if (clipTotal > 0 && clipTime + kClipSlackS >= clipTotal - kEndSlackS) return Finish(RoutineEnd::Completed, true);
    if (look.response != task) return Finish(look.primary[1] != kNoTask ? RoutineEnd::Replaced : RoutineEnd::Cut);
    if (!seenAt && Expired(clipAt, frame.gameTime, kAppearLimitMs)) return Finish(RoutineEnd::NoClip, true);
    if (seenAt && Expired(movedAt, frame.gameTime, kFreezeLimitMs)) Finish(RoutineEnd::Frozen, true);
}

// ---- GalleryManager ----

GalleryManager::GalleryManager(Game& g, SpotCoordinator& s, GalleryConfig cfg)
    : game(g), spots(s), config(cfg), shoppers{Shopper(g), Shopper(g)}, cleaner(g, s), rain(g),
      stationary{StationaryAct(g, s), StationaryAct(g, s)} {
    Configure(cfg);
}

void GalleryManager::Configure(GalleryConfig cfg) {
    config = cfg;
    for (auto& sh : shoppers) {
        auto sc = sh.Config();
        sc.enabled = cfg.shopperEnabled;
        sh.Configure(sc);
    }
    auto cc = cleaner.Config();
    cc.enabled = cfg.cleanerEnabled;
    cleaner.Configure(cc);
}

void GalleryManager::Disable() {
    for (auto& sh : shoppers) sh.Cancel();
    cleaner.Cancel();
    rain.Cancel();
    for (auto& st : stationary) st.Cancel();
    pedCooldowns.clear();
}

void GalleryManager::Reset() {
    Disable();
    spots.Reset();
    lastScanAt = lastWalkerAt = lastStatAt = 0;
    autoStarted = 0;
}

bool GalleryManager::IsPedOnCooldown(int32_t handle, uint32_t now) const {
    auto it = pedCooldowns.find(handle);
    return it != pedCooldowns.end() && static_cast<int32_t>(now - it->second) < 0;
}

void GalleryManager::Tick(int32_t drinkActiveHandle) {
    for (auto& sh : shoppers) sh.Tick();
    cleaner.Tick();
    rain.Tick();
    for (auto& st : stationary) st.Tick();

    ambient::Frame frame{};
    game.Frame(&frame);
    if (hasWorld && frame.world != world) {
        Disable();
        spots.Reset();
    }
    world = frame.world;
    hasWorld = true;

    if (!config.autoSelect || !WorldOk(frame)) return;
    if (lastScanAt && frame.now - lastScanAt < config.scanIntervalMs) return;
    lastScanAt = frame.now;
    Scan(frame, drinkActiveHandle);
}

void GalleryManager::Scan(const ambient::Frame& frame, int32_t drinkActiveHandle) {
    if (frame.local >= ambient::MaxPlayers) return;
    const auto& me = frame.players[frame.local];
    if (!me.present || !me.alive || me.area != 0 || me.wanted > 0) return;

    uint32_t now = frame.now;
    for (auto it = pedCooldowns.begin(); it != pedCooldowns.end();) {
        if (static_cast<int32_t>(now - it->second) >= 0)
            it = pedCooldowns.erase(it);
        else
            ++it;
    }

    uint32_t cap = std::max<uint32_t>(frame.slots, 140u);
    if (enumBuf.size() < cap) enumBuf.resize(cap);
    uint32_t n = game.Enumerate(enumBuf.data(), static_cast<uint32_t>(enumBuf.size()));

    uint8_t hour = 12, minute = 0;
    game.Clock(&hour, &minute);
    bool raining = game.IsRaining();
    float fx = 0.0f, fy = 0.0f;
    bool hasFwd = game.PlayerForward(&fx, &fy);

    Shopper* freeShopper = !shoppers[0].Active() ? &shoppers[0] : (!shoppers[1].Active() ? &shoppers[1] : nullptr);
    StationaryAct* freeStat =
        !stationary[0].Active() ? &stationary[0] : (!stationary[1].Active() ? &stationary[1] : nullptr);

    bool canWalker = (freeShopper != nullptr || !rain.Active()) &&
                     (!lastWalkerAt || now - lastWalkerAt >= config.minWalkerIntervalMs);
    bool canStat = (freeStat != nullptr || !cleaner.Active()) &&
                   (!lastStatAt || now - lastStatAt >= config.minStationaryIntervalMs);

    // Collect and sort eligible candidates so pedestrians right in front of the player are always chosen first.
    struct Cand {
        uint32_t idx;
        float dist;
        float score;
    };
    std::vector<Cand> cands;
    for (uint32_t i = 0; i < n; ++i) {
        const auto& p = enumBuf[i];
        int32_t h = p.id.handle;
        if (p.id.owner != frame.local || !p.alive || !p.eligible || !p.onFoot || p.area != 0) continue;
        if (h == drinkActiveHandle || h == shoppers[0].ActiveHandle() || h == shoppers[1].ActiveHandle() ||
            h == cleaner.ActiveHandle() || h == rain.ActiveHandle() || h == stationary[0].ActiveHandle() ||
            h == stationary[1].ActiveHandle() || IsPedOnCooldown(h, now))
            continue;
        float dist = Dist2D(p.pos, me.pos);
        if (dist < config.minRangeM || dist > config.maxRangeM) continue;
        float dot = 0.5f;
        if (hasFwd && dist > 0.5f) {
            dot = ((p.pos.x - me.pos.x) * fx + (p.pos.y - me.pos.y) * fy) / dist;
            if (dot < -0.15f && dist > 7.5f) continue;  // never waste activities on peds behind the player
        }
        Look look{};
        if (!game.Read(h, &look) || Blocker(frame, p, look, true) != nullptr) continue;
        float score = std::fabs(dist - 10.0f) + (1.0f - dot) * 20.0f;
        cands.push_back({i, dist, score});
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.score < b.score; });

    auto logStart = [&](const char* kind, int32_t h, float d) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "gallery: start %s ped=%d dist=%.1fm hour=%02u", kind, h, d, hour);
        game.LogLine(buf);
    };

    for (const auto& c : cands) {
        if (!canWalker && !canStat) break;
        const auto& p = enumBuf[c.idx];
        int32_t h = p.id.handle;

        // 1. Moving walker overlay (RainWalker during rain, else Shopper on commercial or urban streets)
        if (canWalker) {
            if (config.rainEnabled && raining && !rain.Active() && game.ClearOverhead(h)) {
                if (rain.Start(h, 300000, true)) {
                    pedCooldowns[h] = now + config.pedCooldownMs;
                    lastWalkerAt = now;
                    ++autoStarted;
                    canWalker = false;
                    logStart("rain", h, c.dist);
                    continue;
                }
            } else if (config.shopperEnabled && freeShopper && freeShopper->Config().InHours(hour)) {
                bool business = false;
                bool inZone = freeShopper->Config().InZone(p.pos, &business);
                bool useBrief = business || ((rrPick++ & 1u) != 0);
                if (freeShopper->Start(h, 300000, true, RoutineFault::None, useBrief, /*anyUrbanStreet=*/!inZone) &&
                    freeShopper->Active()) {
                    pedCooldowns[h] = now + config.pedCooldownMs;
                    lastWalkerAt = now;
                    ++autoStarted;
                    canWalker = false;
                    logStart(useBrief ? "briefcase" : "shopper", h, c.dist);
                    continue;
                }
            }
        }

        // 2. Stationary routine (curated spots first, then general street life right in front of the player)
        if (canStat) {
            if (config.cleanerEnabled && !cleaner.Active()) {
                for (const auto& cs : kCleanerSpots) {
                    if (!cs.InHours(hour)) continue;
                    if (std::fabs(p.pos.z - cs.pos.z) <= 3.0f && Dist2D(p.pos, cs.pos) <= cs.approachRadiusM) {
                        if (cleaner.Start(h, cs.spotId, 350, true) && cleaner.Active()) {
                            pedCooldowns[h] = now + config.pedCooldownMs;
                            lastStatAt = now;
                            ++autoStarted;
                            canStat = false;
                            logStart("cleaner", h, c.dist);
                            break;
                        }
                    }
                }
                if (!canStat) continue;
            }
            if (freeStat) {
                for (const auto& gs : kGallerySpots) {
                    bool enabled = (gs.kind == GalleryActKind::VendingUse && config.vendingEnabled) ||
                                   (gs.kind == GalleryActKind::Roadwork && config.roadworkEnabled) ||
                                   (gs.kind == GalleryActKind::Busker && config.buskerEnabled);
                    if (!enabled || !HourInWindow(hour, gs.startHour, gs.endHour)) continue;
                    if (std::fabs(p.pos.z - gs.pos.z) <= 3.0f && Dist2D(p.pos, gs.pos) <= gs.radiusM) {
                        if (freeStat->Start(h, gs.kind, gs.spotId, 350, true)) {
                            pedCooldowns[h] = now + config.pedCooldownMs;
                            lastStatAt = now;
                            ++autoStarted;
                            canStat = false;
                            logStart(gs.kind == GalleryActKind::VendingUse ? "vending"
                                     : gs.kind == GalleryActKind::Roadwork ? "roadwork"
                                                                           : "busker",
                                     h, c.dist);
                            break;
                        }
                    }
                }
                if (!canStat) continue;

                GalleryActKind pick = GalleryActKind::None;
                const char* label = "pause";
                uint16_t dynSpot = 0;
                uint32_t slot = rrPick++ % 5;
                if (config.cleanerEnabled && HourInWindow(hour, 5, 16) && slot == 0) {
                    pick = GalleryActKind::AmbientSweep;
                    label = "sweeper";
                    // Cell-hashed dynamic spotId (1000..60000) so two co-op owners don't sweep the exact same block.
                    int32_t cx = static_cast<int32_t>(std::floor(p.pos.x / 20.0f));
                    int32_t cy = static_cast<int32_t>(std::floor(p.pos.y / 20.0f));
                    dynSpot = static_cast<uint16_t>(1000u + (static_cast<uint32_t>(cx * 73856093 ^ cy * 19349663) % 59000u));
                } else if (config.snackEnabled && HourInWindow(hour, 17, 4) && slot == 1) {
                    pick = GalleryActKind::EveningBottle;
                    label = "bottle";
                } else if (config.snackEnabled && HourInWindow(hour, 7, 22) && slot == 2) {
                    pick = GalleryActKind::SnackBurger;
                    label = "burger";
                } else if (config.pauseEnabled && HourInWindow(hour, 7, 22) && slot == 3) {
                    pick = GalleryActKind::PhonePause;
                    label = "phone";
                } else if (config.pauseEnabled) {
                    pick = GalleryActKind::WatchPause;
                    label = "watch";
                }
                if (pick != GalleryActKind::None && freeStat->Start(h, pick, dynSpot, 350, true)) {
                    pedCooldowns[h] = now + config.pedCooldownMs;
                    lastStatAt = now;
                    ++autoStarted;
                    canStat = false;
                    logStart(label, h, c.dist);
                }
            }
        }
    }
}

}  // namespace lively
