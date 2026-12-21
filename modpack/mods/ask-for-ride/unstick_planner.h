#pragma once
#include "arbiter_sensors.h"
#include "thread_planner.h"

namespace askride::planning {

struct UnstickState {
    unsigned attempt{};
    int preferredSide{};
    float targetReverseDistM = 3.f;
    float reversedDistM{};
    std::optional<int> committedTurn;
    std::optional<uint32_t> wiggleStartMs;
};

DrivingPlan PlanUnstick(const WorldSnapshot&, const WorldPrediction&, TrajectoryConfig,
                        const AxlePhysics&, const NearField&, UnstickState&, ClearanceRecovery&);

} // namespace askride::planning
