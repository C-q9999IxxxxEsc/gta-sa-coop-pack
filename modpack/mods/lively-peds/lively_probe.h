#pragma once
// Debug exports of LivelyPeds.asi for the gameplay probe. Both return 0 unless LivelyPeds.ini has Debug=1.
#include <cstdint>

namespace lively::probe {

enum class Clip : uint8_t { VendDrink2, VendDrink };
inline const char* BlockName(Clip) { return "VENDING"; }
inline const char* ClipName(Clip c) { return c == Clip::VendDrink2 ? "VEND_Drink2_P" : "VEND_Drink_P"; }

enum class Phase : uint8_t { Idle, Prepare, Stand, Drink };

enum class End : uint8_t {
    None,
    Completed,       // the clip itself reached its end
    NotReady,        // never eligible, or the clip never loaded: the walker was not touched
    NotAssigned,     // the game did not take our task
    StandEnded,      // the stand-still went before the clip began
    NoClip,          // our task ran, but its animation never appeared
    Frozen,          // the animation appeared and did not advance
    Cut,             // our task ended early and nothing took its place
    Danger,          // the game's own reaction (slot 0 or 2) or new damage
    Replaced,        // another task is in our slot
    Unavailable,     // a mission, a scene, a save or a disabled mod
    Lost,            // the ped died, left or changed hands
    WorldChanged,
    NoDrink,         // the can could not be made or put into the hand
    DrinkLost,       // the can or its hold task went during the clip: no empty-handed sip
};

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

using StartFn = int(__cdecl*)(const Start*);
using StateFn = int(__cdecl*)(State*);
using CancelFn = int(__cdecl*)();  // the same as switching the mod off

}  // namespace lively::probe
