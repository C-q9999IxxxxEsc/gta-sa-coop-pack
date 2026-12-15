#include "fuel_sim.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

#include "stations.h"

namespace gasoline {
namespace {

constexpr int32_t kSubCar = 0;
constexpr int32_t kSubBigCar = 1;
constexpr int32_t kSubQuad = 2;
constexpr int32_t kSubHeli = 3;
constexpr int32_t kSubPlane = 4;
constexpr int32_t kSubBoat = 5;
constexpr int32_t kSubBike = 9;

constexpr float kHeliStallRotor = 0.03f;
constexpr uint32_t kSyncIntervalMs = 1000;
constexpr int32_t kSyncDeltaUnits = 10;
constexpr uint32_t kNetCacheTtlMs = 60000;
constexpr uint32_t kDedupWindowMs = 5000;
constexpr size_t kMaxInbox = 64;

void EmitLog(LogFn log, const char* fmt, ...) {
    if (!log) return;
    char buf[256];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    log(buf);
}

bool SeqNewer(uint32_t a, uint32_t b) {
    return static_cast<int32_t>(a - b) > 0;
}

}  // namespace

bool IsRcToyModel(uint16_t model) {
    switch (model) {
        case 441:  // RC Bandit
        case 464:  // RC Baron
        case 465:  // RC Raider
        case 501:  // RC Goblin
        case 564:  // RC Tiger
        case 594:  // RC Cam
            return true;
        default:
            return false;
    }
}

bool IsBoatLike(uint16_t model, int32_t subclass) {
    return subclass == kSubBoat || model == kModelVortex;
}

bool IsAirLike(uint16_t model, int32_t subclass) {
    return (subclass == kSubHeli || subclass == kSubPlane) && model != kModelVortex;
}

bool IsGroundSubclass(int32_t subclass) {
    return subclass == kSubCar || subclass == kSubBigCar || subclass == kSubQuad || subclass == kSubBike;
}

bool IsVehicleEligible(const Config& cfg, uint16_t model, int32_t subclass) {
    if (IsRcToyModel(model)) return false;
    if (model == kModelVortex) return cfg.trackPlane || cfg.trackBoat;
    switch (subclass) {
        case kSubCar: return cfg.trackCar;
        case kSubBigCar: return cfg.trackBigCar;
        case kSubQuad: return cfg.trackQuad;
        case kSubHeli: return cfg.trackHeli;
        case kSubPlane: return cfg.trackPlane;
        case kSubBoat: return cfg.trackBoat;
        case kSubBike: return cfg.trackBike;
        default: return false;
    }
}

bool CanUseCanisterOn(uint16_t model, int32_t subclass) {
    if (IsRcToyModel(model)) return false;
    return IsGroundSubclass(subclass) || IsBoatLike(model, subclass);
}

void FuelSim::SetConfig(const Config& cfg) {
    m_cfg = cfg;
}

void FuelSim::Stop() {
    m_world = 0;
    m_lastTickMs = 0;
    m_blinkMs = 0;
    m_sentQuery = false;
    m_canisterHoldMs = 0.0f;
    m_nearbyStationIdx = -1;
    m_nearbyMaxDist = 0.0f;
    m_lastVehicleHandle = -1;
    m_lastFuel = -1;
    m_toastRemainMs = 0;
    m_byHandle.clear();
    m_byNetId.clear();
    m_inbox.clear();
    m_dedup.clear();
    m_hud = {};
    m_sound = {};
    m_blips.clear();
}

void FuelSim::ResetWorld(uint32_t newWorld) {
    bool switchingWorlds = (m_world != 0);
    m_world = newWorld;
    m_lastTickMs = 0;
    m_blinkMs = 0;
    m_sentQuery = false;
    m_canisterHoldMs = 0.0f;
    m_nearbyStationIdx = -1;
    m_nearbyMaxDist = 0.0f;
    m_lastVehicleHandle = -1;
    m_lastFuel = -1;
    m_byHandle.clear();
    m_byNetId.clear();
    if (switchingWorlds) m_inbox.clear();
    m_dedup.clear();
}

uint32_t FuelSim::NextRandomInt(uint32_t lo, uint32_t hi) {
    if (hi <= lo) return lo;
    uint32_t x = m_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    m_rng = x ? x : 0x6A5011E1u;
    return lo + (m_rng % (hi - lo + 1));
}

void FuelSim::ShowToast(const std::string& msg, uint32_t rgb, uint32_t durationMs) {
    m_toastMsg = msg;
    m_toastRgb = rgb;
    m_toastTotalMs = durationMs;
    m_toastRemainMs = durationMs;
}

bool FuelSim::IsDuplicate(uint8_t sender, uint32_t seq, uint32_t now) {
    std::erase_if(m_dedup, [now](const DedupEntry& e) { return now - e.timeMs > kDedupWindowMs; });
    for (const auto& e : m_dedup) {
        if (e.sender == sender && e.seq == seq) return true;
    }
    if (m_dedup.size() >= 128) m_dedup.erase(m_dedup.begin());
    m_dedup.push_back({sender, seq, now});
    return false;
}

void FuelSim::PruneCaches(uint32_t now) {
    std::erase_if(m_byNetId, [now](const auto& kv) {
        return now - kv.second.lastSeenMs > kNetCacheTtlMs;
    });
    std::erase_if(m_byHandle, [now](const auto& kv) {
        return now - kv.second.lastSeenMs > kNetCacheTtlMs;
    });
}

void FuelSim::Receive(uint8_t sender, const void* data, uint32_t len) {
    DecodedPacket pkt;
    if (!DecodePacket(sender, data, len, pkt)) return;
    if (m_inbox.size() >= kMaxInbox) m_inbox.pop_front();
    m_inbox.push_back(pkt);
}

const FuelRecord* FuelSim::FindByHandle(int32_t handle) const {
    auto it = m_byHandle.find(handle);
    return it == m_byHandle.end() ? nullptr : &it->second;
}

const FuelRecord* FuelSim::FindByNetId(uint16_t netId) const {
    auto it = m_byNetId.find(netId);
    return it == m_byNetId.end() ? nullptr : &it->second;
}

void FuelSim::ForceSetFuel(int32_t handle, uint16_t netId, int32_t fuelValue, bool stalled) {
    int32_t clamped = std::clamp(fuelValue, 0, kGasFull);
    FuelRecord& rec = netId != 0 ? m_byNetId[netId] : m_byHandle[handle];
    rec.fuel = clamped;
    rec.stalledByFuel = stalled;
    rec.accumMs = 0.0f;
    rec.refuelFrac = 0.0f;
    if (netId != 0) m_byHandle.erase(handle);
}

FuelRecord& FuelSim::GetOrInitRecord(const fuel::Vehicle& v, const fuel::Frame& f, SendFn send, LogFn log,
                                     bool& newlyCreated) {
    newlyCreated = false;
    if (v.netId != 0) {
        auto it = m_byNetId.find(v.netId);
        if (it != m_byNetId.end()) {
            // Migrate any old local handle record if it existed.
            m_byHandle.erase(v.handle);
            it->second.lastSeenMs = f.now;
            return it->second;
        }
        auto hit = m_byHandle.find(v.handle);
        if (hit != m_byHandle.end()) {
            FuelRecord moved = hit->second;
            moved.lastSeenMs = f.now;
            m_byHandle.erase(hit);
            auto [ins, ok] = m_byNetId.emplace(v.netId, moved);
            (void)ok;
            BroadcastFuelState(v, ins->second, f, send, true);
            return ins->second;
        }
    } else {
        auto hit = m_byHandle.find(v.handle);
        if (hit != m_byHandle.end()) {
            hit->second.lastSeenMs = f.now;
            return hit->second;
        }
    }

    FuelRecord rec;
    if (v.isGarageSpawn) {
        rec.fuel = kGasFull;
    } else if (f.mission) {
        rec.fuel = static_cast<int32_t>(NextRandomInt(750, kGasFull));
    } else {
        rec.fuel = static_cast<int32_t>(NextRandomInt(400, kGasFull));
    }
    rec.lastSeenMs = f.now;
    rec.lastOwner = v.owner;
    newlyCreated = true;

    FuelRecord& stored = (v.netId != 0) ? (m_byNetId[v.netId] = rec) : (m_byHandle[v.handle] = rec);
    EmitLog(log, "init handle=%d netId=%u model=%u sub=%d fuel=%d garage=%u",
            v.handle, v.netId, v.model, v.subclass, stored.fuel, v.isGarageSpawn);
    if (!v.isMirror) {
        BroadcastFuelState(v, stored, f, send, true);
    }
    return stored;
}

void FuelSim::BroadcastFuelState(const fuel::Vehicle& v, FuelRecord& rec, const fuel::Frame& f, SendFn send,
                                 bool force) {
    if (!f.online || !send || v.netId == 0 || v.isMirror) return;
    bool deltaBig = rec.lastSyncedFuel < 0 || std::abs(rec.fuel - rec.lastSyncedFuel) >= kSyncDeltaUnits;
    bool timedOut = (f.now - rec.lastSyncMs) >= kSyncIntervalMs;
    if (!force && (!deltaBig || !timedOut)) return;

    FuelStatePacket pkt;
    pkt.netId = v.netId;
    pkt.fuel = static_cast<uint16_t>(std::clamp(rec.fuel, 0, kGasFull));
    pkt.flags = (rec.stalledByFuel ? SYNC_STALLED : 0) | (rec.refueling ? SYNC_REFUELING : 0);
    pkt.ownerId = f.local;
    pkt.seq = m_seq++;

    uint8_t buf[kFuelStateSize];
    EncodeFuelState(pkt, buf);
    if (send(0, kModTag, buf, kFuelStateSize)) {
        rec.lastSyncMs = f.now;
        rec.lastSyncedFuel = rec.fuel;
        rec.lastOwner = f.local;
        rec.lastSeq = pkt.seq;
    }
}

void FuelSim::DrainIncoming(const fuel::Api& api, const fuel::Frame& f, SendFn send, LogFn log) {
    while (!m_inbox.empty()) {
        DecodedPacket pkt = m_inbox.front();
        m_inbox.pop_front();
        if (!f.online) continue;

        if (pkt.kind == PKT_FUEL_STATE) {
            const auto& st = pkt.state;
            // Reject spoofed owner claims: sender must match claimed ownerId.
            if (st.ownerId != pkt.sender) continue;
            fuel::Vehicle resolved{};
            bool knownLocal = api.resolveNetId && api.resolveNetId(st.netId, &resolved) != 0;
            // Never let a remote peer overwrite a vehicle we currently own locally.
            if (knownLocal && !resolved.isMirror) continue;
            if (knownLocal && resolved.owner != pkt.sender) continue;

            auto& rec = m_byNetId[st.netId];
            if (rec.lastOwner == pkt.sender && !SeqNewer(st.seq, rec.lastSeq)) continue;
            rec.fuel = static_cast<int32_t>(st.fuel);
            rec.stalledByFuel = (st.flags & SYNC_STALLED) != 0;
            rec.refueling = (st.flags & SYNC_REFUELING) != 0;
            rec.lastOwner = pkt.sender;
            rec.lastSeq = st.seq;
            rec.lastSeenMs = f.now;
            rec.accumMs = 0.0f;
            EmitLog(log, "recv state netId=%u from=%u fuel=%d flags=%u seq=%u",
                    st.netId, pkt.sender, rec.fuel, st.flags, st.seq);
        } else if (pkt.kind == PKT_REQUEST_REFUEL) {
            const auto& req = pkt.refuel;
            if (IsDuplicate(pkt.sender, req.seq, f.now)) continue;
            fuel::Vehicle v{};
            if (!api.resolveNetId || !api.resolveNetId(req.netId, &v)) continue;
            // Only the authoritative owner executes a partner canister refuel.
            if (v.isMirror || v.wrecked || !CanUseCanisterOn(v.model, v.subclass)) continue;
            bool stopped = IsBoatLike(v.model, v.subclass) ? (v.speed < 2.0f) : (v.stopped != 0);
            if (!stopped) continue;

            auto& rec = m_byNetId[v.netId];
            int32_t before = rec.fuel;
            rec.fuel = std::min(kGasFull, rec.fuel + static_cast<int32_t>(req.addFuel));
            rec.accumMs = 0.0f;
            rec.lastSeenMs = f.now;
            if (rec.stalledByFuel && rec.fuel >= kGasEmpty) {
                if (api.setEngine && api.setEngine(f.world, v.handle, 1, 0.0f)) {
                    rec.stalledByFuel = false;
                }
            }
            EmitLog(log, "partner refuel netId=%u by=%u fuel=%d->%d", v.netId, pkt.sender, before, rec.fuel);
            ShowToast("Partner refueled your vehicle!", 0x8CE68C);
            BroadcastFuelState(v, rec, f, send, true);
        } else if (pkt.kind == PKT_FUEL_QUERY) {
            if (IsDuplicate(pkt.sender, pkt.query.seq, f.now)) continue;
            // Re-broadcast fuel for any active locally-owned networked vehicle we track.
            for (auto& [netId, rec] : m_byNetId) {
                fuel::Vehicle v{};
                if (api.resolveNetId && api.resolveNetId(netId, &v) && !v.isMirror) {
                    BroadcastFuelState(v, rec, f, send, true);
                }
            }
        }
    }
}

void FuelSim::UpdateNearbyBlip(const fuel::Vehicle& v, int32_t fuelVal) {
    if (!m_cfg.nearbyStationIcon || !IsGroundSubclass(v.subclass) || fuelVal >= kGasLowThreshold) {
        m_nearbyStationIdx = -1;
        m_nearbyMaxDist = 0.0f;
        return;
    }

    size_t count = 0;
    const Station2D* stations = GroundStations(count);
    if (m_nearbyStationIdx >= 0 && static_cast<size_t>(m_nearbyStationIdx) < count) {
        float d = Distance2D(v.pos.x, v.pos.y, stations[m_nearbyStationIdx].x, stations[m_nearbyStationIdx].y);
        if (d < kNearbyClearDist || d > m_nearbyMaxDist) {
            m_nearbyStationIdx = -1;
            m_nearbyMaxDist = 0.0f;
        }
    }
    if (m_nearbyStationIdx < 0) {
        float dist = 0.0f;
        int idx = FindNearbyLowFuelStation(v.pos, &dist);
        if (idx >= 0) {
            m_nearbyStationIdx = idx;
            m_nearbyMaxDist = dist + 50.0f;
        }
    }
}

void FuelSim::BuildRadarBlips(const fuel::Frame& f, const fuel::Vehicle* activeVeh) {
    m_blips.clear();
    if (!m_cfg.enabled || !f.ready || f.playerArea != 0) return;

    if (m_cfg.mapIcon) {
        size_t count = 0;
        const Station2D* gs = GroundStations(count);
        for (size_t i = 0; i < count; ++i) {
            m_blips.push_back({gs[i].x, gs[i].y, m_cfg.mapIconR, m_cfg.mapIconG, m_cfg.mapIconB, 255, 1,
                               fuel::BLIP_GROUND});
        }
    }

    if (m_nearbyStationIdx >= 0) {
        size_t count = 0;
        const Station2D* gs = GroundStations(count);
        if (static_cast<size_t>(m_nearbyStationIdx) < count) {
            const auto& st = gs[m_nearbyStationIdx];
            m_blips.push_back({st.x, st.y, m_cfg.mapIconR, m_cfg.mapIconG, m_cfg.mapIconB, 255, 0,
                               fuel::BLIP_NEARBY});
        }
    }

    if (activeVeh && activeVeh->valid) {
        if (IsBoatLike(activeVeh->model, activeVeh->subclass)) {
            size_t count = 0;
            const Station3D* bs = BoatStations(count);
            for (size_t i = 0; i < count; ++i) {
                m_blips.push_back({bs[i].x, bs[i].y, 60, 185, 255, 255, 1, fuel::BLIP_BOAT});
            }
        } else if (IsAirLike(activeVeh->model, activeVeh->subclass)) {
            size_t count = 0;
            const Station3D* as = AirStations(count);
            for (size_t i = 0; i < count; ++i) {
                m_blips.push_back({as[i].x, as[i].y, 255, 210, 60, 255, 1, fuel::BLIP_AIR});
            }
        }
    }
}

void FuelSim::Tick(const fuel::Api& api, const InputState& rawInput, SendFn send, LogFn log) {
    m_hud = {};
    m_sound = {};

    if (!m_cfg.enabled || !api.frame) {
        m_blips.clear();
        return;
    }

    fuel::Frame f{};
    api.frame(&f);
    if (f.world != m_world) {
        ResetWorld(f.world);
    }

    if (!f.ready || f.restarting) {
        m_blips.clear();
        return;
    }

    // Apply optional test-probe overrides (no-op in normal gameplay).
    InputState input = rawInput;
    int32_t overrideHandle = -1;
    int32_t overrideFuel = -1;
    if (api.testOverride) {
        uint8_t buy = 0, held = 0;
        if (api.testOverride(&buy, &held, &overrideHandle, &overrideFuel)) {
            if (buy) input.buyCanisterPressed = true;
            if (held) input.useCanisterHeld = true;
            if (overrideHandle >= 0 && overrideFuel >= 0) {
                fuel::Vehicle ov{};
                uint16_t ovNet = (api.resolveHandle && api.resolveHandle(overrideHandle, &ov)) ? ov.netId : 0;
                ForceSetFuel(overrideHandle, ovNet, overrideFuel, overrideFuel < kGasEmpty);
            }
        }
    }

    // Compute clamped frame dt (protect against Alt+Tab / save-load jumps).
    uint32_t dtMs = 0;
    if (m_lastTickMs != 0 && f.now >= m_lastTickMs) {
        dtMs = std::min<uint32_t>(f.now - m_lastTickMs, 250u);
    }
    m_lastTickMs = f.now;

    // Request fuel sync once when coming online.
    if (f.online && !m_sentQuery && send) {
        FuelQueryPacket q{m_seq++};
        uint8_t buf[kFuelQuerySize];
        EncodeFuelQuery(q, buf);
        send(0, kModTag, buf, kFuelQuerySize);
        m_sentQuery = true;
    } else if (!f.online) {
        m_sentQuery = false;
    }

    DrainIncoming(api, f, send, log);
    PruneCaches(f.now);

    // Update toast fade even when on foot.
    if (m_toastRemainMs > 0) {
        m_toastRemainMs = (dtMs >= m_toastRemainMs) ? 0 : (m_toastRemainMs - dtMs);
        if (m_toastRemainMs > 0) {
            m_hud.toastText = m_toastMsg;
            m_hud.toastColorRgb = m_toastRgb;
            float remain = static_cast<float>(m_toastRemainMs);
            m_hud.toastAlpha = remain < 500.0f ? (remain / 500.0f) : 1.0f;
        }
    }

    // Suspend simulation during pause/menu/saving/cutscene/prologue or interior.
    const bool suspended = f.paused || f.menuActive || f.saving || f.scene || f.prologue || f.playerArea != 0;
    const bool missionBlocked = f.mission && !m_cfg.onMission;

    if (suspended) {
        m_canisterHoldMs = 0.0f;
        BuildRadarBlips(f, nullptr);
        return;
    }

    // Blink clock (0..1000 ms cycle, fires low-fuel warning beep on wrap).
    uint32_t prevBlink = m_blinkMs;
    m_blinkMs = (m_blinkMs + dtMs) % 1000u;
    bool blinkHalf = m_blinkMs >= 500u;
    bool blinkWrapped = (prevBlink + dtMs) >= 1000u;

    fuel::Vehicle v{};
    bool inVehicle = api.playerVehicle && api.playerVehicle(&v) != 0 && v.valid;

    if (inVehicle && !missionBlocked && !v.wrecked && IsVehicleEligible(m_cfg, v.model, v.subclass)) {
        bool newlyCreated = false;
        FuelRecord& rec = GetOrInitRecord(v, f, send, log, newlyCreated);
        (void)newlyCreated;
        rec.refueling = false;

        m_lastVehicleHandle = v.handle;
        m_lastFuel = rec.fuel;

        const float dtSec = static_cast<float>(dtMs) / 1000.0f;
        const float frames30 = dtSec * 30.0f;
        const bool boatLike = IsBoatLike(v.model, v.subclass);
        const bool airLike = IsAirLike(v.model, v.subclass);
        const bool stopped = boatLike ? (v.speed < 2.0f) : (v.stopped != 0);

        // Cheat: GASOLINEQA full tank (owner only, respects AllowCheats & host PartnerCheats).
        if (input.cheatFullTank && m_cfg.allowCheats && f.partnerCheats && v.isDriver && !v.isMirror) {
            rec.fuel = kGasFull;
            rec.accumMs = 0.0f;
            if (rec.stalledByFuel && api.setEngine && api.setEngine(f.world, v.handle, 1, 0.0f)) {
                rec.stalledByFuel = false;
            }
            ShowToast("Cheat activated: Full Tank", 0x90EE90);
            BroadcastFuelState(v, rec, f, send, true);
        }

        // Only the owning driver simulates consumption, stalling, and station refueling.
        if (v.isDriver && !v.isMirror) {
            // 1. Check refueling stations while stopped.
            bool atStation = false;
            if (stopped) {
                if (IsGroundSubclass(v.subclass)) {
                    atStation = api.nearPump && api.nearPump(v.pos, kPumpVehicleRadius, nullptr) != 0;
                } else if (boatLike) {
                    atStation = InBoatRefuelZone(v.pos);
                } else if (airLike) {
                    atStation = InAirRefuelZone(v.pos);
                }
            }

            if (atStation && rec.fuel < kGasFull) {
                if (f.playerMoney > 0) {
                    rec.refueling = true;
                    rec.refuelFrac += 2.0f * frames30;
                    int32_t add = static_cast<int32_t>(std::floor(rec.refuelFrac));
                    if (add > 0) {
                        rec.refuelFrac -= static_cast<float>(add);
                        rec.fuel = std::min(kGasFull, rec.fuel + add);
                    }
                    rec.costAccumMs += static_cast<float>(dtMs);
                    if (rec.costAccumMs >= 1000.0f) {
                        int32_t charge = std::min<int32_t>(20, f.playerMoney);
                        if (charge > 0 && api.chargeMoney) {
                            api.chargeMoney(f.world, -charge);
                        }
                        rec.costAccumMs -= 1000.0f;
                    }
                    if (rec.stalledByFuel && rec.fuel >= kGasEmpty) {
                        if (api.setEngine && api.setEngine(f.world, v.handle, 1, 0.0f)) {
                            rec.stalledByFuel = false;
                            EmitLog(log, "restart handle=%d fuel=%d (station)", v.handle, rec.fuel);
                        }
                    }
                    m_sound.refuelLoopActive = (rec.fuel < kGasFull);
                    if (rec.fuel >= kGasFull) {
                        // Charge final partial second proportionally if >= 250 ms elapsed.
                        if (rec.costAccumMs >= 250.0f && f.playerMoney > 0 && api.chargeMoney) {
                            int32_t partial = std::min<int32_t>(
                                static_cast<int32_t>(std::lround(20.0f * (rec.costAccumMs / 1000.0f))), f.playerMoney);
                            if (partial > 0) api.chargeMoney(f.world, -partial);
                        }
                        rec.costAccumMs = 0.0f;
                        rec.refuelFrac = 0.0f;
                        rec.refueling = false;
                        EmitLog(log, "refuel complete handle=%d fuel=%d", v.handle, rec.fuel);
                        BroadcastFuelState(v, rec, f, send, true);
                    }
                } else {
                    m_hud.noMoneyWarning = true;
                    rec.costAccumMs = 0.0f;
                }
            } else {
                rec.costAccumMs = 0.0f;
                rec.refuelFrac = 0.0f;
            }

            // 2. Fuel canister usage while driving and stopped.
            if (m_cfg.canisterEnabled && m_hasCanister && CanUseCanisterOn(v.model, v.subclass) &&
                rec.fuel < kGasFull && !rec.refueling) {
                m_hud.showCanisterIcon = true;
                if (stopped && input.useCanisterHeld) {
                    m_canisterHoldMs += static_cast<float>(dtMs);
                    m_hud.canisterHoldProgress =
                        std::clamp(m_canisterHoldMs / static_cast<float>(m_cfg.canisterHoldMs), 0.0f, 1.0f);
                    if (m_canisterHoldMs >= static_cast<float>(m_cfg.canisterHoldMs)) {
                        m_hasCanister = false;
                        m_canisterHoldMs = 0.0f;
                        rec.fuel = kGasFull;
                        rec.accumMs = 0.0f;
                        if (rec.stalledByFuel && api.setEngine && api.setEngine(f.world, v.handle, 1, 0.0f)) {
                            rec.stalledByFuel = false;
                        }
                        m_sound.playCanisterUse = true;
                        ShowToast("Refueled with canister!", 0x8CE68C);
                        EmitLog(log, "canister refuel handle=%d fuel=%d", v.handle, rec.fuel);
                        BroadcastFuelState(v, rec, f, send, true);
                    }
                } else {
                    m_canisterHoldMs = 0.0f;
                }
            } else {
                m_canisterHoldMs = 0.0f;
                if (m_cfg.canisterEnabled && m_hasCanister && CanUseCanisterOn(v.model, v.subclass)) {
                    m_hud.showCanisterIcon = true;
                }
            }

            // 3. Fuel consumption & empty-tank stall (when not refueling).
            if (!rec.refueling) {
                if (rec.fuel < kGasEmpty) {
                    // Empty tank: kill engine immediately if still on (prevents re-entry bypass).
                    if (v.engineOn || (v.subclass == kSubHeli && v.rotorSpeed > kHeliStallRotor)) {
                        if (api.setEngine) {
                            api.setEngine(f.world, v.handle, 0, v.subclass == kSubHeli ? kHeliStallRotor : 0.0f);
                        }
                        if (!rec.stalledByFuel) {
                            rec.stalledByFuel = true;
                            EmitLog(log, "stall handle=%d netId=%u sub=%d fuel=%d", v.handle, v.netId, v.subclass,
                                    rec.fuel);
                            BroadcastFuelState(v, rec, f, send, true);
                        }
                    }
                    rec.accumMs = 0.0f;
                } else if (v.engineOn && dtMs > 0) {
                    float add = static_cast<float>(dtMs);
                    if (v.speed > 1.0f) {
                        add += std::floor(v.speed) * 2.0f * frames30;
                    }
                    if (v.gasPedal >= 0.98f) {
                        add += 12.0f * frames30;
                    }
                    if (m_cfg.oilLeaking && IsGroundSubclass(v.subclass) && v.health < 500.0f) {
                        add += (static_cast<float>(m_cfg.timeMs) / 10.0f) * frames30;
                    }
                    rec.accumMs += add;

                    const float threshold = static_cast<float>(m_cfg.timeMs);
                    while (rec.accumMs >= threshold) {
                        rec.accumMs -= threshold;
                        if (rec.fuel <= kGasEmpty - 1) {
                            break;
                        }
                        rec.fuel -= 1;
                        if (rec.fuel < kGasEmpty) {
                            if (api.setEngine) {
                                api.setEngine(f.world, v.handle, 0, v.subclass == kSubHeli ? kHeliStallRotor : 0.0f);
                            }
                            rec.stalledByFuel = true;
                            rec.accumMs = 0.0f;
                            EmitLog(log, "stall handle=%d netId=%u sub=%d fuel=%d", v.handle, v.netId, v.subclass,
                                    rec.fuel);
                            BroadcastFuelState(v, rec, f, send, true);
                            break;
                        }
                    }
                }
            }

            BroadcastFuelState(v, rec, f, send, false);
        } else {
            m_canisterHoldMs = 0.0f;
        }

        // 4. Populate HUD, warning audio, nearby blip, and 3D marine/air markers.
        m_lastFuel = rec.fuel;
        m_hud.showGauge = m_cfg.enableIndicator && f.hudVisible != 0;
        m_hud.fuel = rec.fuel;
        m_hud.fraction = std::clamp(static_cast<float>(rec.fuel) / static_cast<float>(kGasFull), 0.0f, 1.0f);
        m_hud.isElectric = v.isElectric != 0;
        m_hud.isPassenger = v.isPassenger != 0;
        m_hud.lowFuel = rec.fuel < kGasLowThreshold;
        m_hud.lowFuelBlinkOn = m_hud.lowFuel && blinkHalf;
        m_hud.fullBlinkOn = (rec.fuel >= kGasFullBlinkMin) && blinkHalf;
        m_hud.refueling = rec.refueling;
        m_hud.refuelBlinkOn = rec.refueling && blinkHalf;
        m_hud.stalledByFuel = rec.stalledByFuel;

        if (m_hud.lowFuel && !rec.refueling && blinkWrapped && v.isDriver) {
            m_sound.playWarningBeep = true;
        }

        // 3D markers for marine/airport refueling zones.
        if (boatLike) {
            size_t cnt = 0;
            const Station3D* bs = BoatStations(cnt);
            for (size_t i = 0; i < cnt; ++i) {
                float d = Distance3D(f.playerPos, {bs[i].x, bs[i].y, bs[i].z});
                if (d <= kBoatMarkerRadius) {
                    m_hud.markers3D.push_back({{bs[i].x, bs[i].y, bs[i].iconZ}, d, fuel::BLIP_BOAT});
                }
            }
        } else if (airLike) {
            size_t cnt = 0;
            const Station3D* as = AirStations(cnt);
            for (size_t i = 0; i < cnt; ++i) {
                float d = Distance3D(f.playerPos, {as[i].x, as[i].y, as[i].z});
                if (d <= kAirMarkerRadius) {
                    m_hud.markers3D.push_back({{as[i].x, as[i].y, as[i].iconZ}, d, fuel::BLIP_AIR});
                }
            }
        }

        UpdateNearbyBlip(v, rec.fuel);
        BuildRadarBlips(f, &v);
        if (api.reportState) {
            api.reportState(v.handle, v.netId, rec.fuel, rec.stalledByFuel ? 1 : 0, rec.refueling ? 1 : 0,
                            m_hasCanister ? 1 : 0);
        }
        return;
    }

    // Not driving/riding an eligible vehicle: reset nearby blip & check on-foot canister actions.
    m_nearbyStationIdx = -1;
    m_nearbyMaxDist = 0.0f;
    m_lastVehicleHandle = -1;
    m_lastFuel = -1;

    if (m_cfg.canisterEnabled && f.playerOnFoot && f.playerAlive && f.playerControllable && !missionBlocked) {
        if (!m_hasCanister) {
            m_canisterHoldMs = 0.0f;
            if (api.nearPump && api.nearPump(f.playerPos, kPumpFootRadius, nullptr) != 0) {
                char buf[96];
                std::snprintf(buf, sizeof(buf), "[%s] Buy fuel canister ($%d)",
                              KeyName(m_cfg.canisterBuyKey).c_str(), m_cfg.canisterPrice);
                m_hud.promptText = buf;

                if (f.playerStopped && input.buyCanisterPressed) {
                    if (f.playerMoney >= m_cfg.canisterPrice &&
                        (!api.chargeMoney || api.chargeMoney(f.world, -m_cfg.canisterPrice) != 0)) {
                        m_hasCanister = true;
                        m_sound.playCanisterBuy = true;
                        ShowToast("You bought a fuel canister!", 0x8CE68C);
                        EmitLog(log, "canister bought price=%d money=%d", m_cfg.canisterPrice, f.playerMoney);
                    } else {
                        ShowToast("Not enough money!", 0xE6645A);
                        EmitLog(log, "canister buy denied price=%d money=%d", m_cfg.canisterPrice, f.playerMoney);
                    }
                }
            }
        } else {
            // On-foot canister assist: refuel any nearby stopped vehicle (own or partner's!).
            fuel::Vehicle nearVeh{};
            bool hasTarget = api.nearestVehicle && api.nearestVehicle(f.playerPos, 3.5f, &nearVeh) != 0 &&
                             nearVeh.valid && !nearVeh.wrecked && CanUseCanisterOn(nearVeh.model, nearVeh.subclass);
            bool targetStopped =
                hasTarget && (IsBoatLike(nearVeh.model, nearVeh.subclass) ? (nearVeh.speed < 2.0f) : (nearVeh.stopped != 0));
            if (hasTarget && targetStopped) {
                char buf[96];
                std::snprintf(buf, sizeof(buf), "Hold [%s] to refuel vehicle",
                              KeyName(m_cfg.canisterUseKey).c_str());
                m_hud.promptText = buf;
                if (input.useCanisterHeld) {
                    m_canisterHoldMs += static_cast<float>(dtMs);
                    m_hud.canisterHoldProgress =
                        std::clamp(m_canisterHoldMs / static_cast<float>(m_cfg.canisterHoldMs), 0.0f, 1.0f);
                    if (m_canisterHoldMs >= static_cast<float>(m_cfg.canisterHoldMs)) {
                        m_hasCanister = false;
                        m_canisterHoldMs = 0.0f;
                        m_sound.playCanisterUse = true;
                        if (!nearVeh.isMirror) {
                            bool dummy = false;
                            FuelRecord& rec = GetOrInitRecord(nearVeh, f, send, log, dummy);
                            rec.fuel = kGasFull;
                            rec.accumMs = 0.0f;
                            if (rec.stalledByFuel && api.setEngine &&
                                api.setEngine(f.world, nearVeh.handle, 1, 0.0f)) {
                                rec.stalledByFuel = false;
                            }
                            BroadcastFuelState(nearVeh, rec, f, send, true);
                            EmitLog(log, "on-foot canister refuel local handle=%d", nearVeh.handle);
                        } else if (f.online && send && nearVeh.netId != 0) {
                            RequestRefuelPacket req{nearVeh.netId, static_cast<uint16_t>(kGasFull), m_seq++};
                            uint8_t bufPkt[kRequestRefuelSize];
                            EncodeRequestRefuel(req, bufPkt);
                            send(0, kModTag, bufPkt, kRequestRefuelSize);
                            EmitLog(log, "on-foot canister refuel request netId=%u", nearVeh.netId);
                        }
                        ShowToast("Vehicle refueled!", 0x8CE68C);
                    }
                } else {
                    m_canisterHoldMs = 0.0f;
                }
            } else {
                m_canisterHoldMs = 0.0f;
            }
        }
    } else {
        m_canisterHoldMs = 0.0f;
    }

    BuildRadarBlips(f, nullptr);
    if (api.reportState) {
        api.reportState(-1, 0, -1, 0, 0, m_hasCanister ? 1 : 0);
    }
}

}  // namespace gasoline
