#pragma once
// Lively Peds multi-activity gallery: moving shopper, rain walker, scheduled street cleaner,
// snack/bottle breaks, phone/watch pause, vending use, roadwork, and silent street busker.
// Pure decision logic (no Win32 calls), tested directly in modpack/tests/test_lively_peds.cpp.
#include <cstdint>
#include <map>
#include <vector>

#include "sip.h"

namespace lively {

constexpr uint32_t kSpotModTag = 0x4C565044u;  // "LVPD"
constexpr uint8_t kSpotProtoVersion = 1;
constexpr uint8_t kSpotMsgClaim = 1;
constexpr uint8_t kSpotMsgRelease = 2;

constexpr const char* kShopperPropModel = "CJ_BS_BAG";
constexpr const char* kBriefcasePropModel = "briefcase";
constexpr const char* kUmbrellaPropModel = "lp_umbrella";
constexpr const char* kShopperClipBlock = "C_LIVELY_PEDS";
constexpr const char* kShopperClipName = "lp_carry_bag";
constexpr const char* kRainClipName = "lp_rain_shield";
constexpr const char* kCleanerPropModel = "CJ_MOP";
constexpr const char* kCleanerClipBlock = "C_LIVELY_PEDS";
constexpr const char* kCleanerClipName = "lp_sweep_loop";
constexpr const char* kPhonePropModel = "cellphone";
constexpr const char* kPhoneClipName = "lp_phone_check";
constexpr const char* kShovelPropModel = "CJ_SHOVEL";
constexpr const char* kWorkClipName = "lp_work_dig";
constexpr const char* kBurgerPropModel = "CJ_BURG_2";
constexpr const char* kBottlePropModel = "CJ_BEAR_BOTTLE";

struct SpotPacket {
    uint8_t version = kSpotProtoVersion;
    uint8_t kind = 0;
    uint16_t spotId = 0;
    uint8_t ownerPeer = 0;
    uint8_t pad = 0;
    uint16_t pedNetId = 0;
    uint32_t seq = 0;
    uint32_t leaseMs = 0;
};
static_assert(sizeof(SpotPacket) == 16);

struct ZoneBox {
    const char* name = "";
    float minX = 0, maxX = 0, minY = 0, maxY = 0, minZ = 0, maxZ = 0;
    bool business = false;

    bool Contains(const ambient::Position& p) const {
        return p.x >= minX && p.x <= maxX && p.y >= minY && p.y <= maxY && p.z >= minZ && p.z <= maxZ;
    }
};

struct ShopperConfig {
    bool enabled = true;  // T14: enabled by default on curated commercial zones
    float minX = 1915.0f, maxX = 2120.0f;
    float minY = -1820.0f, maxY = -1740.0f;
    float minZ = 10.0f, maxZ = 18.0f;
    uint8_t startHour = 8;
    uint8_t endHour = 21;
    uint32_t defaultCarryMs = 300000;  // keep bag/briefcase until ped streams out or is interrupted (5 min safety cap)

    bool InZone(const ambient::Position& p, bool* businessOut = nullptr) const;
    bool InHours(uint8_t hour) const { return hour >= startHour && hour < endHour; }
};

struct CleaningSpot {
    uint16_t spotId = 1;
    ambient::Position pos{1946.0f, -1769.5f, 13.5f};
    float approachRadiusM = 6.0f;
    float occupyRadiusM = 2.0f;
    float playerClearM = 2.5f;
    float vehicleRadiusM = 4.0f;
    uint8_t startHour = 5;
    uint8_t endHour = 10;

    bool InHours(uint8_t hour) const {
        return startHour < endHour ? (hour >= startHour && hour < endHour) : (hour >= startHour || hour < endHour);
    }
};

struct CleanerConfig {
    bool enabled = true;  // T14: enabled by default at curated morning storefront spots
    CleaningSpot spot{};
    uint32_t standMs = 400;
    uint32_t contentionMs = 150;
    uint32_t leaseMs = 8000;
    uint32_t renewMs = 3000;
};

enum class GalleryActKind : uint8_t {
    None = 0,
    SnackBurger,
    EveningBottle,
    PhonePause,
    WatchPause,
    VendingUse,
    Roadwork,
    Busker,
    AmbientSweep,
};

struct GalleryConfig {
    bool autoSelect = true;
    bool shopperEnabled = true;
    bool cleanerEnabled = true;
    bool snackEnabled = true;
    bool rainEnabled = true;
    bool pauseEnabled = true;
    bool vendingEnabled = true;
    bool roadworkEnabled = true;
    bool buskerEnabled = true;
    uint32_t scanIntervalMs = 800;
    uint32_t minStationaryIntervalMs = 4000;
    uint32_t minWalkerIntervalMs = 3000;
    uint32_t pedCooldownMs = 60000;
    float minRangeM = 3.5f;
    float maxRangeM = 28.0f;
};

class SpotCoordinator {
public:
    struct RemoteLease {
        uint8_t ownerPeer = 0;
        uint32_t seq = 0;
        uint32_t expiresAt = 0;
    };

    void Reset();
    void Prune(uint32_t now);
    bool OnPacket(uint8_t fromPeer, uint8_t localPeer, const void* data, uint32_t len, uint32_t now);
    bool IsClaimedByOther(uint16_t spotId, uint32_t now) const;
    bool LowerPeerClaims(uint16_t spotId, uint8_t localPeer, uint32_t now) const;
    bool HigherPeerClaims(uint16_t spotId, uint8_t localPeer, uint32_t now) const;
    uint32_t RemoteClaimsSeen() const { return remoteClaimsSeen; }

private:
    std::map<uint16_t, RemoteLease> leases;
    uint32_t remoteClaimsSeen = 0;
};

class Shopper {
public:
    explicit Shopper(Game& game, ShopperConfig cfg = {}) : game(game), config(cfg) {}

    void Configure(ShopperConfig cfg) { config = cfg; }
    const ShopperConfig& Config() const { return config; }

    bool Start(int32_t handle, uint32_t carryMs, bool allowUnannounced = false,
               probe::RoutineFault fault = probe::RoutineFault::None, bool useBriefcase = false,
               bool anyUrbanStreet = false);
    void Tick();
    bool Cancel();
    const probe::ShopperState& State() const { return state; }
    bool Active() const { return state.phase != probe::RoutinePhase::Idle; }
    int32_t ActiveHandle() const { return Active() ? state.handle : -1; }

private:
    Game& game;
    ShopperConfig config{};
    probe::ShopperState state{};
    uint32_t world = 0, damageTime = 0, requestedAt = 0, activeAt = 0, carryMs = 15000;
    int model = -1;
    bool unannounced = false, hasPrevPos = false, partialBlended = false, briefcase = false;
    ambient::Position prevPos{};
    Drink prop{};
    probe::RoutineFault fault = probe::RoutineFault::None;

    void Finish(probe::RoutineEnd why);
    bool Clear(const ambient::Frame& frame);
};

class RainWalker {
public:
    explicit RainWalker(Game& game) : game(game) {}

    bool Start(int32_t handle, uint32_t maxDurationMs = 15000, bool allowUnannounced = true);
    void Tick();
    bool Cancel();
    bool Active() const { return active; }
    int32_t ActiveHandle() const { return active ? handle : -1; }
    probe::RoutineEnd LastEnd() const { return lastEnd; }

private:
    Game& game;
    bool active = false, unannounced = true;
    int32_t handle = -1;
    int model = -1;
    uint32_t world = 0, damageTime = 0, startedAt = 0, maxMs = 15000;
    Drink prop{};
    probe::RoutineEnd lastEnd = probe::RoutineEnd::None;

    void Finish(probe::RoutineEnd why);
};

class Cleaner {
public:
    Cleaner(Game& game, SpotCoordinator& spots, CleanerConfig cfg = {}) : game(game), spots(spots), config(cfg) {}

    void Configure(CleanerConfig cfg) { config = cfg; }
    const CleanerConfig& Config() const { return config; }

    bool Start(int32_t handle, uint16_t spotId, uint32_t standMs, bool allowUnannounced = false,
               probe::RoutineFault fault = probe::RoutineFault::None);
    void Tick();
    bool Cancel();
    const probe::CleanerState& State() const { return state; }
    bool Active() const { return state.phase != probe::RoutinePhase::Idle; }
    int32_t ActiveHandle() const { return Active() ? state.handle : -1; }

private:
    Game& game;
    SpotCoordinator& spots;
    CleanerConfig config{};
    probe::CleanerState state{};
    uint32_t world = 0, damageTime = 0, requestedAt = 0, claimAt = 0, renewAt = 0;
    uint32_t standAt = 0, clipAt = 0, seenAt = 0, movedAt = 0, readyAt = 0, standDurationMs = 400;
    int model = -1;
    bool ready = false, unannounced = false, claimBroadcasted = false;
    TaskRef task{};
    Drink prop{};
    probe::RoutineFault fault = probe::RoutineFault::None;
    std::vector<ambient::Ped> enumBuf;

    bool SpotOccupied(const ambient::Frame& frame, int32_t candidateHandle);
    void BroadcastClaim(const ambient::Frame& frame);
    void BroadcastRelease(const ambient::Frame& frame);
    bool Ours(const ambient::Frame& frame);
    bool Clear(const ambient::Frame& frame);
    void Finish(probe::RoutineEnd why, bool abort = false);
};

// Reusable stationary gallery routine (snack, evening bottle, phone/watch pause, vending, roadwork, busker).
class StationaryAct {
public:
    StationaryAct(Game& game, SpotCoordinator& spots) : game(game), spots(spots) {}

    bool Start(int32_t handle, GalleryActKind kind, uint16_t spotId = 0, uint32_t standMs = 350,
               bool allowUnannounced = true);
    void Tick();
    bool Cancel();
    bool Active() const { return phase != probe::RoutinePhase::Idle; }
    int32_t ActiveHandle() const { return Active() ? handle : -1; }
    GalleryActKind Kind() const { return kind; }
    probe::RoutineEnd LastEnd() const { return lastEnd; }
    uint32_t CompletedCount() const { return completedCount; }

private:
    Game& game;
    SpotCoordinator& spots;
    probe::RoutinePhase phase = probe::RoutinePhase::Idle;
    probe::RoutineEnd lastEnd = probe::RoutineEnd::None;
    GalleryActKind kind = GalleryActKind::None;
    int32_t handle = -1;
    int model = -1;
    uint16_t spotId = 0, netId = 0;
    uint32_t seq = 0, world = 0, damageTime = 0, requestedAt = 0, claimAt = 0, renewAt = 0;
    uint32_t standAt = 0, clipAt = 0, seenAt = 0, movedAt = 0, readyAt = 0, standMs = 350;
    float clipTime = 0.0f, clipTotal = 0.0f;
    bool ready = false, unannounced = true, claimHeld = false;
    TaskRef task{};
    Drink prop{};
    uint32_t completedCount = 0;

    const char* ClipBlock() const;
    const char* ClipName() const;
    bool UsesProp(PropSpec* out) const;
    void BroadcastClaim(const ambient::Frame& frame);
    void BroadcastRelease(const ambient::Frame& frame);
    bool Ours(const ambient::Frame& frame);
    bool Clear(const ambient::Frame& frame);
    void Finish(probe::RoutineEnd why, bool abort = false);
};

// Unified owner-only automatic gallery scheduler coordinating all T6/T13/T14 routines.
class GalleryManager {
public:
    GalleryManager(Game& game, SpotCoordinator& spots, GalleryConfig cfg = {});

    void Configure(GalleryConfig cfg);
    void SetAuto(bool enabled) { config.autoSelect = enabled; }
    const GalleryConfig& Config() const { return config; }

    Shopper& GetShopper() { return shoppers[0]; }
    Cleaner& GetCleaner() { return cleaner; }
    RainWalker& GetRain() { return rain; }
    StationaryAct& GetStationary() { return stationary[0]; }

    void Tick(int32_t drinkActiveHandle);
    void Disable();
    void Reset();

    uint32_t AutoStarted() const { return autoStarted; }

private:
    Game& game;
    SpotCoordinator& spots;
    GalleryConfig config{};
    Shopper shoppers[2];
    Cleaner cleaner;
    RainWalker rain;
    StationaryAct stationary[2];

    uint32_t world = 0;
    bool hasWorld = false;
    uint32_t lastScanAt = 0, lastWalkerAt = 0, lastStatAt = 0;
    uint32_t rrPick = 0, autoStarted = 0;
    std::vector<ambient::Ped> enumBuf;
    std::map<int32_t, uint32_t> pedCooldowns;

    bool IsPedOnCooldown(int32_t handle, uint32_t now) const;
    void Scan(const ambient::Frame& frame, int32_t drinkActiveHandle);
};

}  // namespace lively
