#pragma once
// Read-only telemetry snapshot exported by AskForRide.asi (AskForRideGetProbeStateV1)
// for live GTA SA 1.0 US gameplay probe verification.
#include <cstdint>

namespace askride::probe {

struct State {
    uint32_t size;
    uint8_t boundToHost;
    uint8_t phase;               // askride::RidePhase
    uint8_t recoveryStage;       // Reserved for V1 ABI compatibility; always zero.
    uint8_t primaryThreat;       // 1 when the optional static planner guard intervened, otherwise zero.
    uint8_t usingDirectPhysics;
    uint8_t usingGpsRoute;
    uint8_t hurry;
    uint8_t handbrake;
    int32_t driverHandle;
    int32_t vehHandle;
    uint32_t routeNodes;
    uint32_t repositionCount;    // Reserved for V1 ABI compatibility; always zero.
    uint32_t reverseCount;       // Reserved for V1 ABI compatibility; always zero.
    float distToDest;
    float steerAngle;
    float gasPedal;
    float brakePedal;
    float targetSpeedMps;
};

using GetStateFn = int(__cdecl*)(State* out);

// Additive planner telemetry export. Kept separate from State V1 so existing probes retain their ABI.
struct PlannerState {
    uint32_t size;
    uint8_t enabled;
    uint8_t active;
    uint8_t feasible;
    uint8_t status; // askride::planning::PlanStatus
    uint32_t candidateCount;
    uint32_t actorCount;
    uint32_t objectCount;
    uint32_t contactRiskCount;
    uint32_t routeNodes;
    uint32_t lastPlanMs;
    float targetSpeedMps;
    float lateralErrorM;
    float headingErrorRad;
    uint8_t selectedProfile; // askride::planning::SpeedProfileKind, 255 if none
    uint8_t selectedPathFamily; // askride::planning::PathFamily, 255 if none
    uint16_t reserved;
    float selectedTargetSpeedMps;
};
using GetPlannerStateFn = int(__cdecl*)(PlannerState* out);

}  // namespace askride::probe
