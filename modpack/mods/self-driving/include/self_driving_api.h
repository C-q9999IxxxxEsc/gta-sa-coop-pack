#pragma once
// C interface of SelfDriving.asi for mods that want a car driven by an NPC, such as AskForRide.asi.
// Game thread only. The module can be hot-reloaded: check running() before use and look it up again
// when it returns 0.
#include <cstdint>

namespace selfdrive::api {

constexpr uint32_t kVersion = 1;

enum class Mode : uint32_t { Hold = 0, Normal, Hurry, PulledOver };

struct Command {
    int32_t vehHandle;
    Mode mode;
    float targetX;
    float targetY;
    uint32_t nowMs;
    uint8_t hasTarget;
    uint8_t newTrip;       // forget the previous route, for a new destination or a resumed ride
    uint8_t refreshRoute;  // ask the GPS again now
    uint8_t reserved;
};

struct Status {
    uint8_t inControl;  // 0: the car did not take the command and the trip must end
    uint8_t onGpsRoute;
    uint8_t handbrake;
    uint8_t reservedV1;
    uint8_t destinationOnOtherLevel;  // near the pin, but on another deck of the road
    uint8_t atClosedRoad;  // no open road leads to the pin, and the car cannot get closer
    uint8_t reserved[2];
    uint32_t routeNodes;
    float steerAngle;
    float gasPedal;
    float brakePedal;
    float targetSpeedMps;
};

struct Api {
    uint32_t size;
    uint32_t version;
    uint8_t(__cdecl* running)();
    // Whether the co-op client can hand over NPC cars.
    uint8_t(__cdecl* available)();
    void(__cdecl* arrival)(float* radius, float* autoClearGraceRadius);
    // Call every tick. One car at a time.
    void(__cdecl* drive)(const Command* command, Status* out);
    // Retired V1 slot. Must remain callable by older passenger mods.
    void(__cdecl* reservedV1)();
    // Stop driving the car. What its driver does next is up to the caller.
    void(__cdecl* release)(int32_t vehHandle);
};

using GetApi = const Api*(__cdecl*)(uint32_t size, uint32_t version);  // SelfDrivingGetApiV1

inline const Api* Bind(GetApi get) {
    const Api* api = get ? get(sizeof(Api), kVersion) : nullptr;
    return api && api->size == sizeof(Api) && api->version == kVersion && api->running() ? api : nullptr;
}

}  // namespace selfdrive::api
