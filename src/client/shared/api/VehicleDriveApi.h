#pragma once
// CoopGetVehicleDriveApiV1 (NPC) and CoopGetPlayerDriveApiV1 (local driver): game thread only.
// No borrowed game objects or C++ containers across modules.
//
// Bridges verified GPS road routing (Gps.cpp / GpsLogic.cpp) and a TTL-expiring physics steering/pedal
// override inside CCarCtrl::SteerAICarWithPhysics (Vehicles.cpp) to optional driving sub-mods such as
// SelfDriving.asi.
#include <cstdint>
#include "shared/api/RoadGeometry.h"

namespace drive {

constexpr uint32_t Version = 1;

// A route's reach when no open road leads to the target: the route ends in front of the closed road.
constexpr float kRoadClosed = 2.0f;

struct RouteMeta {
    uint8_t active;
    uint8_t pad[3];
    float targetX;
    float targetY;
    float reach;  // [0..1] fraction of straight-line distance covered, < 0 if none, or kRoadClosed
};

struct ControlOverride {
    float steerAngle;    // radians (+ = left, - = right in GTA SA 1.0 US)
    float gasPedal;      // [-1.0, +1.0] (+ forward, - reverse)
    float brakePedal;    // [0.0, +1.0]
    uint8_t handbrake;   // 0 or 1
    uint8_t pad[3];
};

struct Api {
    uint32_t size;
    uint32_t version;
    uint32_t pointSize;

    // Copies the active custom/partner map waypoint GPS road route computed by Gps.cpp.
    // Returns the number of points written (up to capacity).
    uint32_t(__cdecl* copyWaypointRoute)(RoadPoint* outPoints, uint32_t capacity, RouteMeta* outMeta);

    // Plans a road route for the car the player sits in, from the whole-map table (RoadTable.h), or over the loaded
    // roads without it. Useful immediately on boarding or when radar GPS drawing is disabled.
    // Returns the number of points written (up to capacity).
    uint32_t(__cdecl* planRoadRoute)(float fromX, float fromY, float fromZ, float toX, float toY,
                                     RoadPoint* outPoints, uint32_t capacity, float* outReach);

    // Finds the nearest valid drivable road node (GpsLogic::IsValidDrivableNode) to (x, y, z) and an
    // appropriate road heading in radians (GTA heading: 0 = +Y North, +pi/2 = -X West). Returns 1 if found.
    int(__cdecl* nearestRoadPoint)(float x, float y, float z, float* outX, float* outY, float* outZ,
                                   float* outHeadingRad);

    // Refresh a 250 ms override for the selected driver type. The player API yields
    // to manual input. On a zero return, clear the override and end the trip.
    int(__cdecl* setControlOverride)(int32_t vehHandle, const ControlOverride* ctrl);

    // Immediately clears any active physics control override for vehHandle.
    void(__cdecl* clearControlOverride)(int32_t vehHandle);
};

using GetApi = const Api*(__cdecl*)(uint32_t size, uint32_t version);

inline const Api* Bind(GetApi get) {
    const Api* api = get ? get(sizeof(Api), Version) : nullptr;
    return (api && api->version == Version && api->size == sizeof(Api) && api->pointSize == sizeof(RoadPoint)) ? api : nullptr;
}

}  // namespace drive
