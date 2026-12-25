#include "planner_config.h"

#include <algorithm>

namespace selfdrive {

PlannerConfig MakePlannerConfig(const PlannerSettings& s, bool hurry) {
    PlannerConfig out;
    out.replanIntervalMs = s.replanIntervalMs;

    auto& path = out.path;
    path.previewSeconds = s.horizonSec;
    path.roadsideM = s.roadsideSearchM;
    path.roadsideCandidateOffsetM = s.roadsideCandidateOffsetM;

    auto& prediction = out.prediction;
    prediction.horizonSec = std::max(3.f, s.horizonSec);
    prediction.maxRangeM = s.predictionRangeM;
    prediction.forecastStops = s.forecastStops;
    prediction.forecastTurns = s.forecastTurns;
    // The game always supplies the cars' road points. Without forecastTurns, RoadGuided would steer by them with its old
    // road curve, which brakes too much in bends.
    if (!s.forecastTurns) prediction.model = planning::PredictionModel::DampedCtra;

    auto& t = out.trajectory;
    t.horizonSec = s.horizonSec;
    t.desiredSpeedMps = hurry ? s.hurrySpeedMps : s.normalSpeedMps;
    t.comfortLatAccelMps2 = s.maxLateralAccelMps2;
    t.maxLatAccelMps2 = std::max(t.maxLatAccelMps2, s.maxLateralAccelMps2);
    t.maxAccelMps2 = s.maxAccelerationMps2;
    t.hardVehicleMarginM = s.hardVehicleMarginM;
    t.hardPedMarginM = s.hardPedMarginM;
    t.reverseOnStaticStall = s.hardStaticObstacles;
    t.hardPredictedCollisions = s.hardPredictedCollisions;
    t.hardStaticObstacles = s.hardStaticObstacles;
    t.hardTrackingCutoff = s.hardTrackingCutoff;
    t.previousTailPenalty = s.previousTailPenalty;
    t.wLane = s.laneCenteringWeight;
    t.wOpposingLane = s.opposingLaneWeight;
    t.softDynamicBufferM = s.dynamicRiskBufferM;
    t.wDynamicRisk = s.dynamicRiskWeight;
    t.wComfort = s.comfortWeight;
    t.wSpeed = s.speedWeight;
    t.wStaticBuffer = s.staticBufferWeight;
    t.wProgress = s.progressWeight;

    out.follow.crossTrackGain = s.followCrossTrackGain;
    out.follow.headingGain = s.followHeadingGain;
    out.follow.speedKp = s.followSpeedKp;
    return out;
}

}  // namespace selfdrive
