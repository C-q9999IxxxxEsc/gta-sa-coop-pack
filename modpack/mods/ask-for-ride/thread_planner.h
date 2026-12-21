#pragma once
#include "trajectory_planning.h"

namespace askride::planning {

DrivingPlan PlanThread(const WorldSnapshot&, const WorldPrediction&, GenerationConfig, TrajectoryConfig,
                       const AxlePhysics&);

} // namespace askride::planning
