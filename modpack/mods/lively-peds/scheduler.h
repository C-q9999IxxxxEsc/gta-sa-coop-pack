#pragma once
// Bounded owner-only drink-break scheduler, cooldowns, diagnostics, and testable install guards.
// Pure decision logic (no Win32 calls), tested directly in modpack/tests/test_lively_peds.cpp.
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include "sip.h"

namespace lively {

// Verified GTA SA 1.0 US image gate (LP-34).
constexpr uintptr_t kExpectedBase = 0x400000;
constexpr uint32_t kExpectedEntry = 0x424570;
constexpr uint32_t kExpectedImageSize = 0x1177000;
constexpr uint32_t kExpectedVersionDword = 0x94BF;

inline bool SupportedImage(uintptr_t base, uint32_t entryPoint, uint32_t imageSize, uint32_t versionDword) {
    return base == kExpectedBase && entryPoint == kExpectedEntry && imageSize == kExpectedImageSize &&
           versionDword == kExpectedVersionDword;
}

// Checks for an x86 relative call (E8 rel32), writes a redirect to targetAddr, and outputs the previous target.
// Leaves bytes untouched and returns false if the site does not start with 0xE8.
bool PatchRelativeCall(uint8_t* site, uintptr_t siteAddr, uintptr_t targetAddr, uintptr_t* previousOut);

struct Config {
    bool autoSelect = true;
    uint32_t scanIntervalMs = 1000;
    uint32_t minIntervalMs = 15000;
    uint32_t calmMs = 800;
    uint32_t standMs = 400;
    uint32_t pedCooldownMs = 180000;
    uint32_t areaCooldownMs = 45000;
    float areaCellM = 35.0f;
    float minRangeM = 4.0f;
    float maxRangeM = 38.0f;
    float peerClearM = 2.5f;
    float crowdClearM = 2.0f;
    float dangerRadiusM = 18.0f;
    uint8_t clipMode = 0;  // 0: VendDrink2, 1: VendDrink, 2: alternate

    void Clamp();
};

class Scheduler {
public:
    explicit Scheduler(Game& game, Config cfg = {});

    void Configure(Config cfg);
    void SetAuto(bool enabled);
    bool AutoEnabled() const { return config.autoSelect; }

    // Manual/debug trigger: still goes through Sip's full Blocker and PrePerformBlocker checks.
    bool Start(int32_t handle, Clip clip, uint32_t standMs, bool allowUnannounced = false,
               probe::Fault fault = probe::Fault::None);
    void Tick();
    bool Cancel();
    bool Disable();
    bool Reset();

    const probe::State& State() const { return sip.State(); }
    probe::Stats Stats() const;

private:
    struct PedCooldown {
        int model = -1;
        uint32_t until = 0;
    };
    struct CalmEntry {
        int model = -1;
        uint32_t firstAt = 0;
        uint32_t lastAt = 0;
        uint32_t scans = 0;
    };
    struct RecoveryWatch {
        bool active = false;
        int32_t handle = -1;
        int model = -1;
        uint32_t startedAt = 0;
        uint32_t walkAt = 0;
        bool walking = false;
        ambient::Position walkOrigin{};
    };
    using Cell = std::pair<int32_t, int32_t>;

    Game& game;
    Sip sip;
    Config config{};
    probe::Stats stats{};

    uint32_t world = 0;
    bool hasWorld = false;
    bool hasScan = false;
    uint32_t lastScanAt = 0;
    bool hasLastEnded = false;
    uint32_t lastEndedAt = 0;
    uint32_t minWaitMs = 0;
    uint32_t clipPick = 0;

    bool trackingActive = false;
    int32_t activeHandle = -1;
    int activeModel = -1;
    ambient::Position activePos{};

    std::vector<ambient::Ped> enumBuf;
    std::map<int32_t, PedCooldown> pedCooldowns;
    std::map<Cell, uint32_t> areaCooldowns;
    std::map<int32_t, CalmEntry> calm;
    RecoveryWatch recovery{};

    void ResetTransient();
    void OnSipFinished(const ambient::Frame& f);
    void UpdateRecovery(const ambient::Frame& f);
    void Scan(const ambient::Frame& f);
    void Prune(uint32_t now);
    Cell CellOf(const ambient::Position& pos) const;
    void Skip(Reason r);
};

}  // namespace lively
