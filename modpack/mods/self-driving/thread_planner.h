#pragma once
#include "trajectory_planning.h"

namespace selfdrive::planning {
class NearField;

// Turns from the current pose that need no route. Used when the lattice has nothing to offer.
CandidatePaths SteeringFan(const WorldSnapshot&, const GenerationConfig&);
DrivingPlan PlanThread(const WorldSnapshot&, const WorldPrediction&, GenerationConfig, TrajectoryConfig,
                       const AxlePhysics&, const NearField* field = nullptr);

} // namespace selfdrive::planning
