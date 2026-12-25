#pragma once

#include <cstdint>

namespace selfdrive {

struct PlannerSettings {
    bool hardPredictedCollisions = false;
    bool forecastStops = true;
    bool forecastTurns = false;
    bool hardStaticObstacles = true;
    bool hardTrackingCutoff = true;
    float previousTailPenalty = 0.03f;
    float laneCenteringWeight = 0.25f;
    float opposingLaneWeight = 3.0f;
    float dynamicRiskBufferM = 0.55f;
    float dynamicRiskWeight = 4.5f;
    float comfortWeight = 0.025f;
    float speedWeight = 4.0f;
    float progressWeight = 12.0f;
    float staticBufferWeight = 1.0f;
    uint32_t replanIntervalMs = 75;
    float horizonSec = 1.85f;
    float predictionRangeM = 100.0f;
    float normalSpeedMps = 18.0f;
    float hurrySpeedMps = 45.0f;
    float maxLateralAccelMps2 = 11.5f;
    float maxAccelerationMps2 = 9.0f;
    float roadsideSearchM = 6.5f;
    float roadsideCandidateOffsetM = 2.0f;
    float hardVehicleMarginM = 0.15f;
    float hardPedMarginM = 0.40f;
    float followCrossTrackGain = 0.80f;
    float followHeadingGain = 1.05f;
    float followSpeedKp = 3.8f;
};

}  // namespace selfdrive
