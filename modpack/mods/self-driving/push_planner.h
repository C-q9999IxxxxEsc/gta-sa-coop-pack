#pragma once
#include "arbiter_sensors.h"
#include "thread_planner.h"

namespace selfdrive::planning {

// Last resort for a jam: short legs forward and back at full lock, straight through vehicles if need be,
// but never through a person or a player's vehicle.
struct PushState {
    uint32_t startMs{};
    Vec2 startPos;
    int legs{};
    bool forward = true;
    float side{};               // which way the first leg turned the nose, kept for the rest
    std::optional<int> turn;    // steering of this leg
};
DrivingPlan PlanPush(const WorldSnapshot&, const WorldPrediction&, TrajectoryConfig, const AxlePhysics&,
                     const NearField&, PushState&);

} // namespace selfdrive::planning
