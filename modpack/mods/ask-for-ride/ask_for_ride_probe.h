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
    uint8_t primaryThreat;       // Reserved for V1 ABI compatibility; always zero.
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

}  // namespace askride::probe
