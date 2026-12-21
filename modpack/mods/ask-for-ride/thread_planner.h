#pragma once
#include "trajectory_planning.h"

namespace askride::planning {

struct ClearanceRecovery {
    struct Part { Vec3 center; float gap; };
    std::vector<Part> closeParts;
    float travelledM{};
    Vec3 lastPosition{};
};

// Both low-speed modes must preserve the same initial part identities and travel budget.
DrivingPlan EvaluateManeuvers(const WorldSnapshot&, const WorldPrediction&, std::vector<CandidateTrajectory>,
                             const TrajectoryConfig&, ClearanceRecovery&, bool allowInitial = true);
DrivingPlan PlanThread(const WorldSnapshot&, const WorldPrediction&, GenerationConfig, TrajectoryConfig,
                       const AxlePhysics&, ClearanceRecovery&);

} // namespace askride::planning
