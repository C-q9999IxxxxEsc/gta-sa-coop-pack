#pragma once
// RandomEventsGetTestApiV1: what the gameplay test probe (tools/gameplay_tests/probe) asks of RandomEvents.asi.
// Game thread only. Plain C layout: the probe lives in coop.dll, the mod in its own module.
#include <cstdint>

namespace revents {

struct RandomEventsStatus {
    int32_t type = 0;          // the running event's EventType, 0 none
    int32_t active = 0;        // the player reached it
    int32_t phase = 0;         // the event's own step
    int32_t variant = 0;
    int32_t peds[4] = {-1, -1, -1, -1};
    int32_t cars[2] = {-1, -1};
    float spotX = 0, spotY = 0, spotZ = 0;
    float destX = 0, destY = 0, destZ = 0;
    int32_t hasDest = 0;
    int32_t lastType = 0;      // the last event that ended
    int32_t lastOutcome = 0;   // Outcome
    int32_t lastReward = 0;
    int32_t finished = 0;      // events ended since the mod loaded
    int32_t questionBlipSprite = -1;  // RADAR_SPRITE_QMARK (37) while the "?" exists
    int32_t questionBlipType = -1;    // 4, a coordinate blip (never 5: coop's story contact point)
};

struct RandomEventsTestApi {
    uint32_t size, version;
    // An event of type now (variant -1: random), at x, y, z when hasPoint, else on a spot near the player. 1: started.
    int(__cdecl* force)(int type, int variant, int hasPoint, float x, float y, float z);
    // The accept key, the decline key or the horn pressed once on the next tick.
    void(__cdecl* input)(int accept, int decline, int honk);
    void(__cdecl* status)(RandomEventsStatus* out);
};

constexpr uint32_t kTestApiVersion = 1;
using GetTestApi = const RandomEventsTestApi*(__cdecl*)(uint32_t size, uint32_t version);

}  // namespace revents
