#pragma once
// Exports of SelfDriving.asi for live tests.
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
    uint16_t stopLineCount; // traffic lights near the car
    float selectedTargetSpeedMps;
};
using GetPlannerStateFn = int(__cdecl*)(PlannerState* out);

// SelfDrivingGetSessionStateV1
struct SessionState {
    uint32_t size;
    uint8_t phase;  // 0 off, 1 passenger ride, 2 driving, 3 stopping, 4 taken over
    uint8_t hurry;
    uint8_t recording;
    uint8_t inControl;
    int32_t vehHandle;
    uint32_t routeNodes;
};
using GetSessionStateFn = int(__cdecl*)(SessionState* out);

// SelfDrivingPressKeysV1: act as if these shortcuts were pressed, with the window focused, on the next tick.
enum Keys : uint32_t { kNoKeys = 0, kAutoDrive = 1, kHurry = 2, kRecord = 4 };
using PressKeysFn = void(__cdecl*)(uint32_t keys);

}  // namespace selfdrive::probe
