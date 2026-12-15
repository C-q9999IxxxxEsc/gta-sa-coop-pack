#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "VehicleFuelApi.h"
#include "config.h"
#include "coop_sync.h"

namespace gasoline {

constexpr int32_t kGasFull = 1000;
constexpr int32_t kGasEmpty = 55;
constexpr int32_t kGasLowThreshold = 250;  // Gas_full / 4
constexpr int32_t kGasFullBlinkMin = 996;  // Gas_full - fuel < 5

constexpr uint16_t kModelVortex = 539;

struct InputState {
    bool buyCanisterPressed = false;  // rising edge
    bool useCanisterHeld = false;
    bool cheatFullTank = false;
};

struct FuelRecord {
    int32_t fuel = kGasFull;
    float accumMs = 0.0f;
    float refuelFrac = 0.0f;
    float costAccumMs = 0.0f;
    bool stalledByFuel = false;
    bool refueling = false;
    uint32_t lastSyncMs = 0;
    int32_t lastSyncedFuel = -1;
    uint32_t lastSeenMs = 0;
    uint8_t lastOwner = 0xFF;
    uint32_t lastSeq = 0;
};

struct WorldMarker {
    fuel::Position pos{};
    float distance = 0.0f;
    uint8_t kind = fuel::BLIP_BOAT;
};

struct HudState {
    bool showGauge = false;
    int32_t fuel = kGasFull;
    float fraction = 1.0f;
    bool isElectric = false;
    bool isPassenger = false;
    bool lowFuel = false;
    bool lowFuelBlinkOn = false;
    bool fullBlinkOn = false;
    bool refueling = false;
    bool refuelBlinkOn = false;
    bool noMoneyWarning = false;
    bool stalledByFuel = false;

    bool showCanisterIcon = false;
    float canisterHoldProgress = 0.0f;  // 0..1

    std::string promptText;
    std::string toastText;
    float toastAlpha = 0.0f;
    uint32_t toastColorRgb = 0xE8D89A;

    std::vector<WorldMarker> markers3D;
};

struct SoundCommands {
    bool playWarningBeep = false;
    bool refuelLoopActive = false;
    bool playCanisterBuy = false;
    bool playCanisterUse = false;
};

struct RadarBlip {
    float x = 0.0f;
    float y = 0.0f;
    uint8_t r = 235;
    uint8_t g = 20;
    uint8_t b = 0;
    uint8_t a = 255;
    uint8_t shortRange = 1;
    uint8_t kind = fuel::BLIP_GROUND;
};

using LogFn = void (*)(const char* line);

bool IsRcToyModel(uint16_t model);
bool IsBoatLike(uint16_t model, int32_t subclass);
bool IsAirLike(uint16_t model, int32_t subclass);
bool IsGroundSubclass(int32_t subclass);
bool IsVehicleEligible(const Config& cfg, uint16_t model, int32_t subclass);
bool CanUseCanisterOn(uint16_t model, int32_t subclass);

class FuelSim {
public:
    void SetConfig(const Config& cfg);
    const Config& GetConfig() const { return m_cfg; }
    void SetRngSeed(uint32_t seed) { m_rng = seed ? seed : 0x6A5011E1u; }
    void Stop();

    void Receive(uint8_t sender, const void* data, uint32_t len);
    void Tick(const fuel::Api& api, const InputState& input, SendFn send, LogFn log = nullptr);

    const HudState& Hud() const { return m_hud; }
    const SoundCommands& Sound() const { return m_sound; }
    const std::vector<RadarBlip>& RadarBlips() const { return m_blips; }

    bool HasCanister() const { return m_hasCanister; }
    int32_t LastVehicleHandle() const { return m_lastVehicleHandle; }
    int32_t LastFuel() const { return m_lastFuel; }
    int NearbyStationIndex() const { return m_nearbyStationIdx; }

    // Direct inspection / seeding helpers for unit tests and flight replay.
    const FuelRecord* FindByHandle(int32_t handle) const;
    const FuelRecord* FindByNetId(uint16_t netId) const;
    void ForceSetFuel(int32_t handle, uint16_t netId, int32_t fuelValue, bool stalled = false);

private:
    struct DedupEntry {
        uint8_t sender;
        uint32_t seq;
        uint32_t timeMs;
    };

    void ResetWorld(uint32_t newWorld);
    uint32_t NextRandomInt(uint32_t lo, uint32_t hi);
    FuelRecord& GetOrInitRecord(const fuel::Vehicle& v, const fuel::Frame& f, SendFn send, LogFn log, bool& newlyCreated);
    void BroadcastFuelState(const fuel::Vehicle& v, FuelRecord& rec, const fuel::Frame& f, SendFn send, bool force);
    void DrainIncoming(const fuel::Api& api, const fuel::Frame& f, SendFn send, LogFn log);
    void UpdateNearbyBlip(const fuel::Vehicle& v, int32_t fuelVal);
    void BuildRadarBlips(const fuel::Frame& f, const fuel::Vehicle* activeVeh);
    void ShowToast(const std::string& msg, uint32_t rgb, uint32_t durationMs = 2600);
    bool IsDuplicate(uint8_t sender, uint32_t seq, uint32_t now);
    void PruneCaches(uint32_t now);

    Config m_cfg;
    uint32_t m_world = 0;
    uint32_t m_lastTickMs = 0;
    uint32_t m_blinkMs = 0;
    uint32_t m_rng = 0x6A5011E1u;
    uint32_t m_seq = 1;
    bool m_sentQuery = false;

    bool m_hasCanister = false;
    float m_canisterHoldMs = 0.0f;

    int m_nearbyStationIdx = -1;
    float m_nearbyMaxDist = 0.0f;
    int32_t m_lastVehicleHandle = -1;
    int32_t m_lastFuel = -1;

    uint32_t m_toastRemainMs = 0;
    uint32_t m_toastTotalMs = 2600;
    std::string m_toastMsg;
    uint32_t m_toastRgb = 0xE8D89A;

    std::map<int32_t, FuelRecord> m_byHandle;
    std::map<uint16_t, FuelRecord> m_byNetId;
    std::deque<DecodedPacket> m_inbox;
    std::vector<DedupEntry> m_dedup;

    HudState m_hud;
    SoundCommands m_sound;
    std::vector<RadarBlip> m_blips;
};

}  // namespace gasoline
