#include "scheduler.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lively {
namespace {

constexpr uint32_t kMaxEnumPeds = 256;
constexpr size_t kMaxCooldowns = 128;
constexpr size_t kMaxCalmEntries = 64;
constexpr int kWalk = 4;  // PEDMOVE_WALK
constexpr int kCivMale = 4, kCivFemale = 5;
constexpr uint32_t kDamageCalmMs = 5000;
constexpr uint32_t kDangerDamageMs = 6000;
constexpr uint32_t kPrepareRetryPedMs = 15000;
constexpr uint32_t kPrepareRetryGlobalMs = 3000;
constexpr uint32_t kRecoveryWindowMs = 12000;
constexpr uint32_t kRecoveryWalkMs = 800;
constexpr float kRecoveryWalkM = 1.5f;
constexpr float kPreferredRangeM = 14.0f;

bool Usable(const ambient::Frame& f) { return !f.saving && !f.mission && !f.scene && !f.prologue; }

bool Expired(uint32_t now, uint32_t until) { return static_cast<int32_t>(now - until) >= 0; }

float Dist2D(const ambient::Position& a, const ambient::Position& b) {
    float dx = a.x - b.x, dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}

bool SameLevel(const ambient::Position& a, const ambient::Position& b, float maxDz) {
    return std::fabs(a.z - b.z) <= maxDz;
}

}  // namespace

bool PatchRelativeCall(uint8_t* site, uintptr_t siteAddr, uintptr_t targetAddr, uintptr_t* previousOut) {
    if (!site || site[0] != 0xE8) return false;
    int32_t oldRel = 0;
    std::memcpy(&oldRel, site + 1, sizeof(oldRel));
    if (previousOut) *previousOut = static_cast<uintptr_t>(siteAddr + 5 + static_cast<intptr_t>(oldRel));
    int32_t newRel = static_cast<int32_t>(static_cast<intptr_t>(targetAddr) - static_cast<intptr_t>(siteAddr + 5));
    std::memcpy(site + 1, &newRel, sizeof(newRel));
    return true;
}

void Config::Clamp() {
    scanIntervalMs = std::clamp<uint32_t>(scanIntervalMs, 250, 30000);
    minIntervalMs = std::clamp<uint32_t>(minIntervalMs, 2000, 300000);
    calmMs = std::clamp<uint32_t>(calmMs, 500, 10000);
    standMs = std::clamp<uint32_t>(standMs, 0, 3000);
    pedCooldownMs = std::clamp<uint32_t>(pedCooldownMs, 10000, 3600000);
    areaCooldownMs = std::clamp<uint32_t>(areaCooldownMs, 5000, 600000);
    areaCellM = std::clamp(areaCellM, 10.0f, 200.0f);
    minRangeM = std::clamp(minRangeM, 2.5f, 25.0f);
    maxRangeM = std::clamp(maxRangeM, minRangeM + 4.0f, 80.0f);
    peerClearM = std::clamp(peerClearM, 1.5f, 15.0f);
    crowdClearM = std::clamp(crowdClearM, 1.0f, 8.0f);
    dangerRadiusM = std::clamp(dangerRadiusM, 6.0f, 50.0f);
    if (clipMode > 2) clipMode = 0;
}

Scheduler::Scheduler(Game& game, Config cfg) : game(game), sip(game), config(cfg) {
    config.Clamp();
    enumBuf.resize(kMaxEnumPeds);
    stats.size = sizeof(stats);
    stats.autoEnabled = config.autoSelect ? 1 : 0;
}

void Scheduler::Configure(Config cfg) {
    cfg.Clamp();
    config = cfg;
    stats.autoEnabled = config.autoSelect ? 1 : 0;
    if (!config.autoSelect) calm.clear();
}

void Scheduler::SetAuto(bool enabled) {
    config.autoSelect = enabled;
    stats.autoEnabled = enabled ? 1 : 0;
    if (!enabled) calm.clear();
}

bool Scheduler::Start(int32_t handle, Clip clip, uint32_t standMs, bool allowUnannounced, probe::Fault fault) {
    ambient::Ped p{};
    ambient::Position pos{};
    if (game.Resolve(handle, &p)) pos = p.pos;
    if (!sip.Start(handle, clip, standMs, allowUnannounced, fault)) return false;
    trackingActive = true;
    activeHandle = handle;
    activeModel = sip.Model();
    activePos = pos;
    recovery = {};
    return true;
}

void Scheduler::ResetTransient() {
    pedCooldowns.clear();
    areaCooldowns.clear();
    calm.clear();
    recovery = {};
    hasScan = false;
    hasLastEnded = false;
    minWaitMs = 0;
}

bool Scheduler::Cancel() {
    calm.clear();
    recovery = {};
    bool ok = sip.Cancel();
    if (trackingActive && !sip.Active()) {
        ambient::Frame f{};
        game.Frame(&f);
        OnSipFinished(f);
    }
    return ok;
}

bool Scheduler::Disable() {
    SetAuto(false);
    bool ok = Cancel();
    ResetTransient();
    return ok;
}

bool Scheduler::Reset() {
    bool ok = sip.Cancel();
    trackingActive = false;
    activeHandle = -1;
    activeModel = -1;
    ResetTransient();
    uint8_t autoOn = config.autoSelect ? 1 : 0;
    stats = {};
    stats.size = sizeof(stats);
    stats.autoEnabled = autoOn;
    return ok;
}

probe::Stats Scheduler::Stats() const {
    probe::Stats out = stats;
    out.size = sizeof(out);
    out.activePedCooldowns = static_cast<uint32_t>(pedCooldowns.size());
    out.activeAreaCooldowns = static_cast<uint32_t>(areaCooldowns.size());
    out.autoEnabled = config.autoSelect ? 1 : 0;
    return out;
}

void Scheduler::Skip(Reason r) {
    size_t i = static_cast<size_t>(r);
    if (i < probe::kReasonCount) ++stats.skipped[i];
}

Scheduler::Cell Scheduler::CellOf(const ambient::Position& pos) const {
    return {static_cast<int32_t>(std::floor(pos.x / config.areaCellM)),
            static_cast<int32_t>(std::floor(pos.y / config.areaCellM))};
}

void Scheduler::Prune(uint32_t now) {
    for (auto it = pedCooldowns.begin(); it != pedCooldowns.end();) {
        if (Expired(now, it->second.until)) it = pedCooldowns.erase(it);
        else ++it;
    }
    for (auto it = areaCooldowns.begin(); it != areaCooldowns.end();) {
        if (Expired(now, it->second)) it = areaCooldowns.erase(it);
        else ++it;
    }
}

void Scheduler::OnSipFinished(const ambient::Frame& f) {
    trackingActive = false;
    const auto& st = sip.State();
    ambient::Ped p{};
    bool resolved = f.ready && !f.restarting && game.Resolve(activeHandle, &p);
    if (resolved) activePos = p.pos;
    if (sip.Model() >= 0) activeModel = sip.Model();

    switch (st.end) {
        case End::Completed:
            ++stats.completed;
            break;
        case End::NotReady:
        case End::NotAssigned:
        case End::NoDrink:
            ++stats.prePerformRefused;
            if (st.end == End::NotReady && sip.LastBlockerReason() < Reason::Count) Skip(sip.LastBlockerReason());
            break;
        case End::None:
        case End::WorldChanged:
            break;
        default:
            ++stats.interrupted;
            break;
    }

    if (st.end == End::WorldChanged || !f.ready || f.restarting || !hasWorld || f.world != world) return;

    if (sip.ReachedAct()) {
        if (pedCooldowns.size() >= kMaxCooldowns) pedCooldowns.erase(pedCooldowns.begin());
        pedCooldowns[activeHandle] = {activeModel, f.gameTime + config.pedCooldownMs};
        if (areaCooldowns.size() >= kMaxCooldowns) areaCooldowns.erase(areaCooldowns.begin());
        areaCooldowns[CellOf(activePos)] = f.gameTime + config.areaCooldownMs;
        hasLastEnded = true;
        lastEndedAt = f.gameTime;
        minWaitMs = config.minIntervalMs;
    } else if (st.end == End::NotReady || st.end == End::NotAssigned) {
        if (pedCooldowns.size() >= kMaxCooldowns) pedCooldowns.erase(pedCooldowns.begin());
        pedCooldowns[activeHandle] = {activeModel, f.gameTime + std::min(config.pedCooldownMs, kPrepareRetryPedMs)};
        hasLastEnded = true;
        lastEndedAt = f.gameTime;
        minWaitMs = std::min(config.minIntervalMs, kPrepareRetryGlobalMs);
    }

    // Track read-only walking recovery when the walker is still ours and alive after the break ends.
    bool trackable = (st.end == End::Completed || st.end == End::Cut || st.end == End::StandEnded ||
                      st.end == End::Unavailable);
    if (trackable && resolved && p.id.owner == f.local && !p.id.player && p.alive) {
        recovery = {true, activeHandle, activeModel, f.gameTime, 0, false, p.pos};
    }
}

void Scheduler::UpdateRecovery(const ambient::Frame& f) {
    if (!recovery.active) return;
    if (!f.ready || f.restarting || f.gameTime - recovery.startedAt > kRecoveryWindowMs) {
        recovery.active = false;
        return;
    }
    ambient::Ped p{};
    Look look{};
    if (!game.Resolve(recovery.handle, &p) || p.id.owner != f.local || p.id.player || !p.alive ||
        !game.Read(recovery.handle, &look) ||
        (recovery.model >= 0 && look.model >= 0 && look.model != recovery.model)) {
        recovery.active = false;
        return;
    }
    bool wandering = look.move == kWalk && look.primary[0] == kNoTask && look.primary[1] == kNoTask &&
                     look.primary[2] == kNoTask &&
                     (look.primary[3] != kNoTask ? look.primary[3] : look.primary[4]) == kWander;
    if (!wandering) {
        recovery.walking = false;
        return;
    }
    if (!recovery.walking) {
        recovery.walking = true;
        recovery.walkAt = f.gameTime;
        recovery.walkOrigin = p.pos;
        return;
    }
    if (f.gameTime - recovery.walkAt >= kRecoveryWalkMs && Dist2D(recovery.walkOrigin, p.pos) >= kRecoveryWalkM) {
        ++stats.recovered;
        recovery.active = false;
    }
}

void Scheduler::Tick() {
    sip.Tick();

    ambient::Frame f{};
    game.Frame(&f);

    if (!hasWorld) {
        world = f.world;
        hasWorld = true;
    } else if (f.world != world) {
        world = f.world;
        ResetTransient();
        ++stats.worldResets;
    }

    if (trackingActive && !sip.Active()) OnSipFinished(f);
    if (!sip.Active()) UpdateRecovery(f);
    if (!config.autoSelect || sip.Active() || sip.DrinkOut()) return;
    if (!f.ready || f.restarting) return;
    if (hasScan && (f.gameTime == lastScanAt || f.gameTime - lastScanAt < config.scanIntervalMs)) return;

    Scan(f);
}

void Scheduler::Scan(const ambient::Frame& f) {
    hasScan = true;
    lastScanAt = f.gameTime;
    ++stats.scans;
    Prune(f.gameTime);

    if (!Usable(f)) {
        Skip(Reason::World);
        calm.clear();
        return;
    }
    bool hasLocal = f.local < ambient::MaxPlayers && f.players[f.local].present;
    if (hasLocal) {
        const auto& me = f.players[f.local];
        if (!me.alive || me.area != 0) {
            Skip(Reason::World);
            calm.clear();
            return;
        }
        if (me.wanted > 0) {
            Skip(Reason::DangerNearby);
            calm.clear();
            return;
        }
    }
    if (hasLastEnded && f.gameTime - lastEndedAt < minWaitMs) return;

    uint32_t count = game.Enumerate(enumBuf.data(), static_cast<uint32_t>(enumBuf.size()));
    if (count > enumBuf.size()) count = static_cast<uint32_t>(enumBuf.size());

    // Collect nearby danger points (dead/hurt peds, non-player firearms, wanted players).
    std::vector<ambient::Position> dangers;
    dangers.reserve(16);
    for (int i = 0; i < ambient::MaxPlayers; ++i) {
        const auto& pl = f.players[i];
        if (pl.present && pl.known && pl.wanted > 0) dangers.push_back(pl.pos);
    }
    for (uint32_t i = 0; i < count; ++i) {
        const auto& p = enumBuf[i];
        bool hurt = p.damageTime && f.gameTime - p.damageTime < kDangerDamageMs;
        bool gun = !p.id.player && p.fireType >= 1 && p.fireType <= 3;
        if (!p.alive || hurt || gun) dangers.push_back(p.pos);
    }

    int bestIdx = -1;
    int bestModel = -1;
    float bestScore = 1e9f;

    for (uint32_t i = 0; i < count; ++i) {
        const auto& p = enumBuf[i];
        if (p.id.player) continue;
        if (p.id.owner != f.local) {
            Skip(Reason::NotOurs);
            continue;
        }
        ++stats.candidates;

        if (!p.alive) {
            Skip(Reason::Dead);
            continue;
        }
        if (p.type != kCivMale && p.type != kCivFemale) {
            Skip(Reason::NotCivilian);
            continue;
        }
        if (!p.eligible) {
            Skip(Reason::Ineligible);
            continue;
        }
        if (!p.onFoot) {
            Skip(Reason::Vehicle);
            continue;
        }
        if (p.area != 0) {
            Skip(Reason::Interior);
            continue;
        }
        if (p.damageTime && f.gameTime - p.damageTime < kDamageCalmMs) {
            Skip(Reason::Hurt);
            continue;
        }

        float localDist = kPreferredRangeM;
        if (hasLocal) {
            localDist = Dist2D(p.pos, f.players[f.local].pos);
            if (localDist < config.minRangeM) {
                Skip(Reason::TooClose);
                continue;
            }
            if (localDist > config.maxRangeM) {
                Skip(Reason::OutOfRange);
                continue;
            }
        }
        bool peerTooClose = false;
        for (int pl = 0; pl < ambient::MaxPlayers; ++pl) {
            if (pl == f.local || !f.players[pl].present || !f.players[pl].known || !f.players[pl].alive) continue;
            if (SameLevel(p.pos, f.players[pl].pos, 3.0f) && Dist2D(p.pos, f.players[pl].pos) < config.peerClearM) {
                peerTooClose = true;
                break;
            }
        }
        if (peerTooClose) {
            Skip(Reason::TooClose);
            continue;
        }

        bool dangerNear = false;
        for (const auto& d : dangers) {
            if (SameLevel(p.pos, d, 6.0f) && Dist2D(p.pos, d) < config.dangerRadiusM) {
                dangerNear = true;
                break;
            }
        }
        if (dangerNear) {
            Skip(Reason::DangerNearby);
            continue;
        }

        bool crowded = false;
        for (uint32_t j = 0; j < count; ++j) {
            if (j == i) continue;
            const auto& other = enumBuf[j];
            if (SameLevel(p.pos, other.pos, 2.0f) && Dist2D(p.pos, other.pos) < config.crowdClearM) {
                crowded = true;
                break;
            }
        }
        if (crowded) {
            Skip(Reason::Crowded);
            continue;
        }

        if (areaCooldowns.count(CellOf(p.pos))) {
            Skip(Reason::AreaCooldown);
            continue;
        }

        Look look{};
        if (!game.Read(p.id.handle, &look)) continue;

        if (auto it = pedCooldowns.find(p.id.handle); it != pedCooldowns.end()) {
            // Identity changed (recycled handle with a different model): expire stale cooldown immediately.
            if (it->second.model >= 0 && look.model >= 0 && it->second.model != look.model) {
                pedCooldowns.erase(it);
            } else {
                Skip(Reason::PedCooldown);
                continue;
            }
        }

        // T11 verified boundary: do NOT exclude netId == 0 online. Local ownership + Peds::Ambient + stability gate it.
        Reason reason = Reason::Count;
        if (Blocker(f, p, look, /*allowUnannounced=*/true, &reason)) {
            Skip(reason);
            continue;
        }
        if (look.move != kWalk) {
            Skip(Reason::NotWandering);
            continue;
        }

        // Candidate must remain continuously calm across at least two scans spanning config.calmMs.
        auto it = calm.find(p.id.handle);
        uint32_t maxGap = config.scanIntervalMs * 2 + 500;
        if (it != calm.end() && (it->second.model < 0 || look.model < 0 || it->second.model == look.model) &&
            f.gameTime - it->second.lastAt <= maxGap) {
            it->second.lastAt = f.gameTime;
            ++it->second.scans;
            if (it->second.model < 0) it->second.model = look.model;
        } else {
            if (calm.size() >= kMaxCalmEntries) calm.erase(calm.begin());
            calm[p.id.handle] = {look.model, f.gameTime, f.gameTime, 1};
            it = calm.find(p.id.handle);
        }

        if (it->second.scans < 2 || f.gameTime - it->second.firstAt < config.calmMs) {
            Skip(Reason::Unsettled);
            continue;
        }

        ++stats.eligible;
        float score = std::fabs(localDist - kPreferredRangeM);
        float fx = 0.0f, fy = 0.0f;
        if (localDist > 0.5f && game.PlayerForward(&fx, &fy)) {
            const auto& lp = f.players[f.local].pos;
            float dot = ((p.pos.x - lp.x) * fx + (p.pos.y - lp.y) * fy) / localDist;
            score += (1.0f - dot) * 25.0f;  // strongly prefer pedestrians in front of the player
        }
        if (score < bestScore) {
            bestScore = score;
            bestIdx = static_cast<int>(i);
            bestModel = look.model;
        }
    }

    // Any ped not seen calm on this scan loses its calm streak.
    for (auto it = calm.begin(); it != calm.end();) {
        if (it->second.lastAt != f.gameTime) it = calm.erase(it);
        else ++it;
    }

    if (bestIdx < 0) return;

    Clip clip = Clip::VendDrink2;
    if (config.clipMode == 1) clip = Clip::VendDrink;
    else if (config.clipMode == 2) clip = (clipPick++ & 1) ? Clip::VendDrink : Clip::VendDrink2;

    const auto& chosen = enumBuf[static_cast<size_t>(bestIdx)];
    if (Start(chosen.id.handle, clip, config.standMs, /*allowUnannounced=*/true, probe::Fault::None)) {
        ++stats.autoStarted;
        if (activeModel < 0) activeModel = bestModel;
        calm.erase(chosen.id.handle);
    }
}

}  // namespace lively
