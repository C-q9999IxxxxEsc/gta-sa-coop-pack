#pragma once

#include <cstdint>

namespace askride {

// Also used when upgrading an existing INI without a [Planner] section.
struct PlannerSettings {
    bool enabled = true;
    bool whiskerGuard = false;
    bool hardPredictedCollisions = false;
    bool hardStaticObstacles = true;
    bool hardTrackingCutoff = true;
    float previousTailPenalty = 0.15f;
    float laneCenteringWeight = 0.04f;
    float dynamicRiskBufferM = 0.55f;
    float dynamicRiskWeight = 2.5f;
    float comfortWeight = 0.04f;
    float speedWeight = 2.5f;
    float progressWeight = 6.5f;
    float staticBufferWeight = 1.0f;
    uint32_t replanIntervalMs = 75;
    float horizonSec = 2.5f;
    float predictionRangeM = 100.0f;
    float normalSpeedMps = 18.0f;
    float hurrySpeedMps = 45.0f;
    float maxLateralAccelMps2 = 10.5f;
    float roadsideSearchM = 6.5f;
    float roadsideCandidateOffsetM = 2.0f;
    float hardVehicleMarginM = 0.15f;
    float hardPedMarginM = 0.40f;
    float clearanceRecoveryM = 2.5f;
    float followCrossTrackGain = 0.80f;
    float followHeadingGain = 1.05f;
    float followSpeedKp = 3.8f;
};

}  // namespace askride
