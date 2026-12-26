#pragma once
// Experimental T6 routines: moving bag-carrying shopper and scheduled spot-anchored street cleaner.
// Pure decision logic (no Win32 calls), tested directly in modpack/tests/test_lively_peds.cpp.
// Both routines remain disabled by default in LivelyPeds.ini until asset/placement gaps are resolved.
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
constexpr const char* kShopperClipBlock = "C_LIVELY_PEDS";
constexpr const char* kShopperClipName = "lp_carry_bag";
constexpr const char* kCleanerPropModel = "CJ_MOP";
constexpr const char* kCleanerClipBlock = "C_LIVELY_PEDS";
constexpr const char* kCleanerClipName = "lp_sweep_loop";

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

struct ShopperConfig {
    bool enabled = false;  // unsupported routine: disabled by default
    // Validated Idlewood commercial/shopping strip (Pizza Stack / Barber / Tattoo / 24-7)
    float minX = 1915.0f, maxX = 2120.0f;
    float minY = -1820.0f, maxY = -1740.0f;
    float minZ = 10.0f, maxZ = 18.0f;
    uint8_t startHour = 8;
    uint8_t endHour = 21;
    uint32_t defaultCarryMs = 15000;

    bool InZone(const ambient::Position& p) const {
        return p.x >= minX && p.x <= maxX && p.y >= minY && p.y <= maxY && p.z >= minZ && p.z <= maxZ;
    }
    bool InHours(uint8_t hour) const { return hour >= startHour && hour < endHour; }
};

struct CleaningSpot {
    uint16_t spotId = 1;
    ambient::Position pos{1946.0f, -1769.5f, 13.5f};  // validated flat Idlewood storefront sidewalk apron
    float approachRadiusM = 6.0f;
    float occupyRadiusM = 2.0f;
    float playerClearM = 2.5f;
    float vehicleRadiusM = 4.0f;
    uint8_t startHour = 5;
    uint8_t endHour = 9;

    bool InHours(uint8_t hour) const { return hour >= startHour && hour < endHour; }
};

struct CleanerConfig {
    bool enabled = false;  // unsupported routine: disabled by default
    CleaningSpot spot{};
    uint32_t standMs = 400;
    uint32_t contentionMs = 150;
    uint32_t leaseMs = 8000;
    uint32_t renewMs = 3000;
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
    // Returns true if packet was valid and accepted.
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
               probe::RoutineFault fault = probe::RoutineFault::None);
    void Tick();
    bool Cancel();
    const probe::ShopperState& State() const { return state; }
    bool Active() const { return state.phase != probe::RoutinePhase::Idle; }

private:
    Game& game;
    ShopperConfig config{};
    probe::ShopperState state{};
    uint32_t world = 0, damageTime = 0, requestedAt = 0, activeAt = 0, carryMs = 15000;
    int model = -1;
    bool unannounced = false, hasPrevPos = false, partialBlended = false;
    ambient::Position prevPos{};
    Drink prop{};
    probe::RoutineFault fault = probe::RoutineFault::None;

    void Finish(probe::RoutineEnd why);
    bool Clear(const ambient::Frame& frame);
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

}  // namespace lively
