#pragma once
// Read-only planner telemetry exported by SelfDriving.asi (SelfDrivingGetPlannerStateV1) for live tests.
#include <cstdint>

namespace selfdrive::probe {

struct PlannerState {
    uint32_t size;
    uint8_t enabled;
    uint8_t active;
    uint8_t feasible;
    uint8_t status; // selfdrive::planning::PlanStatus
    uint32_t candidateCount;
    uint32_t actorCount;
    uint32_t objectCount;
    uint32_t contactRiskCount;
    uint32_t routeNodes;
    uint32_t lastPlanMs;
    float targetSpeedMps;
    float lateralErrorM;
    float headingErrorRad;
    uint8_t selectedProfile; // selfdrive::planning::SpeedProfileKind, 255 if none
    uint8_t selectedPathFamily; // selfdrive::planning::PathFamily, 255 if none
    uint16_t reserved;
    float selectedTargetSpeedMps;
};
using GetPlannerStateFn = int(__cdecl*)(PlannerState* out);

}  // namespace selfdrive::probe
