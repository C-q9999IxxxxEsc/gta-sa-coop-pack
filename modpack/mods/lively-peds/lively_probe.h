#pragma once
// Debug exports of LivelyPeds.asi for the gameplay probe. All return 0 unless LivelyPeds.ini has Debug=1.
#include <cstddef>
#include <cstdint>

namespace lively::probe {

enum class Clip : uint8_t { VendDrink2, VendDrink };
inline const char* BlockName(Clip) { return "VENDING"; }
inline const char* ClipName(Clip c) { return c == Clip::VendDrink2 ? "VEND_Drink2_P" : "VEND_Drink_P"; }

enum class Phase : uint8_t { Idle, Prepare, Stand, Drink };

enum class End : uint8_t {
    None,
    Completed,       // the clip itself reached its end
    NotReady,        // never eligible, or the clip/can never loaded, or pre-perform check refused
    NotAssigned,     // the game did not take our task
    StandEnded,      // the stand-still went before the clip began
    NoClip,          // our task ran, but its animation never appeared
    Frozen,          // the animation appeared and did not advance
    Cut,             // our task ended early and nothing took its place
    Danger,          // the game's own reaction (slot 0 or 2) or new damage
    Replaced,        // another task is in our slot
    Unavailable,     // a mission, a scene, a save or a disabled mod
    Lost,            // the ped died, left, became ineligible (e.g. m_giveAway) or changed hands
    WorldChanged,
    NoDrink,         // the can could not be made or put into the hand
    DrinkLost,       // the can or its hold task went during the clip: no empty-handed sip
};

enum class Reason : uint8_t {
    World = 0,
    NotOurs,
    NotAnnounced,
    Dead,
    NotCivilian,
    Ineligible,
    Vehicle,
    Interior,
    Hurt,
    Reacting,
    NotWandering,
    Running,
    Crossing,
    HandsBusy,
    Scripted,
    Hazard,
    Obstructed,
    TaskPool,
    OutOfRange,
    TooClose,
    DangerNearby,
    Crowded,
    PedCooldown,
    AreaCooldown,
    Unsettled,
    ClipLoading,
    DrinkLoading,
    Count
};
inline constexpr size_t kReasonCount = static_cast<size_t>(Reason::Count);

inline const char* ReasonName(Reason r) {
    static constexpr const char* kNames[] = {
        "world",       "not ours",     "not announced", "dead",         "not a civilian", "ineligible",
        "vehicle",     "interior",     "hurt",          "reacting",     "not wandering",  "running",
        "crossing",    "hands busy",   "script",        "hazard",       "obstructed",     "task pool",
        "out of range","too close",    "danger nearby", "crowded",      "ped cooldown",   "area cooldown",
        "unsettled",   "clip loading", "drink loading",
    };
    static_assert(sizeof(kNames) / sizeof(kNames[0]) == kReasonCount);
    size_t i = static_cast<size_t>(r);
    return i < kReasonCount ? kNames[i] : "unknown";
}

// Faults the tests ask for: the checks must notice them.
enum class Fault : uint8_t { None, KeepDrink /* the end leaves the can behind */ };

struct Start {
    uint32_t size;
    int32_t handle;
    uint32_t standMs;  // keeps standing this long before the clip
    Clip clip;
    uint8_t allowUnannounced;  // no other player is near enough to see it: its network ID is 0
    Fault fault;
};

// Clip time, stand-still and slot lifetime are apart on purpose: an empty slot does not prove a finished sip.
struct State {
    uint32_t size, sequence;
    Phase phase;
    End end;
    Clip clip;
    uint8_t loadedAtStart;
    int32_t handle;
    uint16_t netId;
    uint8_t owner, reactedAfterEnd;
    uint32_t prepareMs, standMs, slotMs;  // game time
    float clipTime, clipTotal;            // seconds, of the animation itself
    char blocker[24];                     // the last reason it could not start
    int32_t drink;                        // script handle of the last can, -1: none was made
    uint8_t drinkOut;                     // the mod has still to remove it
    uint32_t drinksMade, drinksRemoved, drinksGone;  // since the game began; gone: something else had removed it
};

struct Stats {
    uint32_t size;
    uint32_t scans;
    uint32_t candidates;
    uint32_t eligible;
    uint32_t autoStarted;
    uint32_t completed;
    uint32_t interrupted;
    uint32_t prePerformRefused;
    uint32_t recovered;
    uint32_t worldResets;
    uint32_t activePedCooldowns;
    uint32_t activeAreaCooldowns;
    uint32_t skipped[kReasonCount];
    uint8_t autoEnabled;
    uint8_t pad[3];
};

using StartFn = int(__cdecl*)(const Start*);
using StateFn = int(__cdecl*)(State*);
using CancelFn = int(__cdecl*)();  // the same as switching the mod off
using StatsFn = int(__cdecl*)(Stats*);
using SetAutoFn = int(__cdecl*)(int);
using ResetFn = int(__cdecl*)();

// T6 experimental prototype routines (disabled by default in LivelyPeds.ini; Debug=1 probe exports only).
enum class RoutinePhase : uint8_t { Idle, Prepare, Stand, Active };

enum class RoutineEnd : uint8_t {
    None,
    Completed,
    OutsideHours,
    OutsideZone,
    SpotOccupied,
    SpotClaimed,
    SpotYielded,
    NotReady,
    NotAssigned,
    StandEnded,
    NoClip,
    Frozen,
    Cut,
    Danger,
    Running,
    Replaced,
    Unavailable,
    Lost,
    WorldChanged,
    NoProp,
    PropLost,
};

enum class RoutineFault : uint8_t { None, KeepProp, KeepClaim };

struct ShopperStart {
    uint32_t size;
    int32_t handle;
    uint32_t carryMs;
    uint8_t allowUnannounced;
    RoutineFault fault;
};

struct ShopperState {
    uint32_t size, sequence;
    RoutinePhase phase;
    RoutineEnd end;
    int32_t handle;
    uint16_t netId;
    uint8_t owner;
    uint8_t gaitPreserved;
    int32_t startWalkGroup;
    int32_t lastWalkGroup;
    uint32_t prepareMs, activeMs;
    float walkDistM;
    char blocker[24];
    int32_t prop;
    uint8_t propOut;
    uint32_t propsMade, propsRemoved, propsGone;
};

struct CleanerStart {
    uint32_t size;
    int32_t handle;
    uint32_t standMs;
    uint16_t spotId;
    uint8_t allowUnannounced;
    RoutineFault fault;
};

struct CleanerState {
    uint32_t size, sequence;
    RoutinePhase phase;
    RoutineEnd end;
    uint16_t spotId;
    int32_t handle;
    uint16_t netId;
    uint8_t owner;
    uint8_t claimHeld;
    uint32_t prepareMs, standMs, activeMs;
    float clipTime, clipTotal;
    char blocker[24];
    int32_t prop;
    uint8_t propOut;
    uint32_t propsMade, propsRemoved, propsGone;
    uint32_t claimsSent, releasesSent, remoteClaimsSeen;
};

using ShopperStartFn = int(__cdecl*)(const ShopperStart*);
using ShopperStateFn = int(__cdecl*)(ShopperState*);
using ShopperCancelFn = int(__cdecl*)();
using CleanerStartFn = int(__cdecl*)(const CleanerStart*);
using CleanerStateFn = int(__cdecl*)(CleanerState*);
using CleanerCancelFn = int(__cdecl*)();

}  // namespace lively::probe
