#include "routines.h"

#include <algorithm>
#include <cmath>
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

constexpr PropSpec kShopperBagSpec{kShopperPropModel, 6 /* right hand */, 0.03f, 0.04f, -0.18f};
constexpr PropSpec kCleanerMopSpec{kCleanerPropModel, 6 /* right hand */, 0.05f, 0.05f, -0.20f};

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
        // If two remote peers claim, keep the lower peer ID (deterministic tie-break).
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

bool Shopper::Start(int32_t handle, uint32_t durationMs, bool allowUnannounced, RoutineFault f) {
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
    if (!config.InZone(ped.pos)) {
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
    game.PropLoaded(kShopperPropModel);
    return true;
}

bool Shopper::Clear(const ambient::Frame& frame) {
    if (!prop.object) return true;
    if (frame.restarting) return false;
    if (fault == RoutineFault::KeepProp) return true;  // negative control: intentionally leak prop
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

    if (state.phase == RoutinePhase::Prepare) {
        state.prepareMs = frame.gameTime - requestedAt;
        if (!config.InZone(ped.pos)) {
            CopyBlocker(state.blocker, "outside zone");
            Finish(RoutineEnd::OutsideZone);
            return;
        }
        if (const char* why = Blocker(frame, ped, look, unannounced)) {
            CopyBlocker(state.blocker, why);
            if (Expired(requestedAt, frame.gameTime, kPrepareLimitMs))
                Finish(look.move > 4 ? RoutineEnd::Running : RoutineEnd::NotReady);
            return;
        }
        if (!game.PropLoaded(kShopperPropModel)) {
            CopyBlocker(state.blocker, "bag loading");
            if (Expired(requestedAt, frame.gameTime, kPrepareLimitMs)) Finish(RoutineEnd::NotReady);
            return;
        }
        if (!game.GiveProp(state.handle, kShopperBagSpec, &prop)) {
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

    // Phase::Active (moving bag carry; primary slots 0..4 and m_nAnimGroup untouched)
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
        if (step < 3.0f) state.walkDistM += step;  // ignore teleports/warps
    }
    prevPos = ped.pos;
    hasPrevPos = true;

    if (Expired(activeAt, frame.gameTime, carryMs)) {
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
    if (fault == RoutineFault::KeepClaim) return;  // negative control: intentionally leak spot claim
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

    if (frame.world != world) {
        Finish(RoutineEnd::WorldChanged);
        return;
    }
    if (!WorldOk(frame)) {
        Finish(RoutineEnd::Unavailable, true);
        return;
    }

    uint8_t hour = 12, minute = 0;
    game.Clock(&hour, &minute);
    if (!config.spot.InHours(hour)) {
        CopyBlocker(state.blocker, "outside hours");
        Finish(RoutineEnd::OutsideHours, true);
        return;
    }

    // Deterministic cross-owner contention resolution: lower peer ID wins.
    if (spots.LowerPeerClaims(state.spotId, frame.local, frame.now)) {
        CopyBlocker(state.blocker, "spot yielded");
        Finish(RoutineEnd::SpotYielded, true);
        return;
    }
    if (claimBroadcasted && (spots.HigherPeerClaims(state.spotId, frame.local, frame.now) ||
                             Expired(renewAt, frame.now, config.renewMs))) {
        BroadcastClaim(frame);
    }

    ambient::Ped ped{};
    Look look{};
    if (!game.Resolve(state.handle, &ped) || !game.Read(state.handle, &look)) {
        Finish(RoutineEnd::Lost);
        return;
    }
    state.netId = ped.id.netId;
    state.owner = ped.id.owner;

    if (state.phase == RoutinePhase::Prepare) {
        state.prepareMs = frame.gameTime - requestedAt;
        if (SpotOccupied(frame, state.handle)) {
            CopyBlocker(state.blocker, "spot occupied");
            Finish(RoutineEnd::SpotOccupied);
            return;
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
            return;  // 2 advancing ticks with empty primary slots 0..2
        }
        if (frame.gameTime == readyAt) return;
        if (frame.now - claimAt < config.contentionMs) return;

        if (!game.Stand(state.handle, standDurationMs + kStandExtraMs)) {
            Finish(RoutineEnd::NotAssigned);
            return;
        }
        Look after{};
        if (!game.Read(state.handle, &after) || after.primary[1] != kStandType || !after.response.address) {
            Finish(RoutineEnd::NotAssigned);
            return;
        }
        task = after.response;
        standAt = frame.gameTime;
        damageTime = ped.damageTime;
        state.phase = RoutinePhase::Stand;
        return;
    }

    if (!IdentityOk(frame, ped, look, model)) {
        Finish(RoutineEnd::Lost, !ped.eligible && ped.id.owner == frame.local && ped.alive);
        return;
    }
    if (look.primary[0] != kNoTask || look.primary[2] != kNoTask || ped.damageTime != damageTime) {
        Finish(RoutineEnd::Danger);
        return;
    }

    if (state.phase == RoutinePhase::Stand) {
        state.standMs = frame.gameTime - standAt;
        if (look.response != task) {
            Finish(look.primary[1] != kNoTask ? RoutineEnd::Replaced : RoutineEnd::StandEnded);
            return;
        }
        if (look.move > 1) {
            if (Expired(standAt, frame.gameTime, kStandGraceMs + standDurationMs)) Finish(RoutineEnd::StandEnded, true);
            return;
        }
        if (state.standMs < standDurationMs) return;

        if (SpotOccupied(frame, state.handle)) {
            CopyBlocker(state.blocker, "spot occupied");
            Finish(RoutineEnd::SpotOccupied, true);
            return;
        }
        if (const char* why = PrePerformBlocker(frame, ped, look, unannounced)) {
            CopyBlocker(state.blocker, why);
            Finish(RoutineEnd::NotReady, true);
            return;
        }
        if (!game.GiveProp(state.handle, kCleanerMopSpec, &prop)) {
            Finish(RoutineEnd::NoProp, true);
            return;
        }
        ++state.propsMade;
        state.prop = prop.handle;
        state.propOut = 1;
        if (!game.PlayClip(state.handle, kCleanerClipBlock, kCleanerClipName)) {
            Finish(RoutineEnd::NotAssigned, true);
            return;
        }
        Look after{};
        if (!game.Read(state.handle, &after) || after.primary[1] != kAnimType || !after.response.address) {
            Finish(RoutineEnd::NotAssigned, true);
            return;
        }
        task = after.response;
        clipAt = frame.gameTime;
        seenAt = movedAt = 0;
        state.phase = RoutinePhase::Active;
        return;
    }

    // Phase::Active (cleaning animation + held CJ_MOP)
    state.activeMs = frame.gameTime - clipAt;
    if (!game.Holds(state.handle, prop)) {
        Finish(RoutineEnd::PropLost, true);
        return;
    }

    Playing p = game.FindClip(state.handle, kCleanerClipBlock, kCleanerClipName);
    if (p.found && p.total > 0) {
        if (!seenAt) {
            seenAt = frame.gameTime;
            movedAt = frame.gameTime;
        }
        if (p.time > state.clipTime + kClipMovedS) movedAt = frame.gameTime;
        state.clipTime = std::max(state.clipTime, p.time);
        state.clipTotal = p.total;
    }
    if (state.clipTotal > 0 && state.clipTime + kClipSlackS >= state.clipTotal - kEndSlackS) {
        Finish(RoutineEnd::Completed, true);
        return;
    }
    if (look.response != task) {
        Finish(look.primary[1] != kNoTask ? RoutineEnd::Replaced : RoutineEnd::Cut);
        return;
    }
    if (!seenAt && Expired(clipAt, frame.gameTime, kAppearLimitMs)) {
        Finish(RoutineEnd::NoClip, true);
        return;
    }
    if (seenAt && Expired(movedAt, frame.gameTime, kFreezeLimitMs)) {
        Finish(RoutineEnd::Frozen, true);
    }
}

}  // namespace lively
