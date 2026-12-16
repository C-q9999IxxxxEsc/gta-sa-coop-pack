#pragma once
// Read-only telemetry snapshot exported by AskForRide.asi (AskForRideGetProbeStateV1)
// for live GTA SA 1.0 US gameplay probe verification.
#include <cstdint>

namespace askride::probe {

struct State {
    uint32_t size;
    uint8_t boundToHost;
    uint8_t phase;               // askride::RidePhase
    uint8_t recoveryStage;       // askride::RecoveryStage
    uint8_t primaryThreat;       // askride::ObstacleKind
    uint8_t usingDirectPhysics;
    uint8_t usingGpsRoute;
    uint8_t hurry;
    uint8_t handbrake;
    int32_t driverHandle;
    int32_t vehHandle;
    uint32_t routeNodes;
    uint32_t repositionCount;
    uint32_t reverseCount;
    float distToDest;
    float steerAngle;
    float gasPedal;
    float brakePedal;
    float targetSpeedMps;
};

using GetStateFn = int(__cdecl*)(State* out);

// Optional second export keeps the original probe usable for A/B runs.
struct Plan {
    uint32_t size;
    uint32_t decision;
    float turnMeters;
    float speedCap;
    float shift;
    float freeMeters[3];  // lane, left, right
    uint32_t reason[3];
    float rays[7]; // left outer through right outer, rear left/right
    float laneShift;
    float lookX, lookY;
};
using GetPlanFn = int(__cdecl*)(Plan* out);

}  // namespace askride::probe
