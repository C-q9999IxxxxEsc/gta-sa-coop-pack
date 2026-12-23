#pragma once
// Finds one complete way from a standstill to a lane, facing along it: Hybrid A* over forward and reverse arcs.
// Pure geometry around the car. No clock, world or game access, so it can run on a worker thread.
#include "trajectory_geometry.h"

#include <atomic>

namespace selfdrive::planning {

// Part of a lane's centre line where the manoeuvre may end.
struct ManoeuvreGoal {
    Vec2 start, axis;
    float lengthM{};
    float costSec{};    // driving time left from `start`, relative to the best goal
    float seconds{};    // of it, spent along this part
};

// Positions are relative to the car's model origin.
struct ManoeuvreProblem {
    float headingRad{};
    SolidPart car;
    float rearAxleYM = -1.7f, maxCurvature = .18f;
    std::vector<collision::Box2D> boxes; // solid at the height of the ground there
    std::vector<collision::Box2D> steps; // solid as well, but the car can climb them if there is no other way
    std::vector<ManoeuvreGoal> goals;
    int blockedGear{};                   // +1 or -1: the car cannot start this way
};

struct ManoeuvrePoint {
    Vec2 position;       // model origin
    float headingRad{};
    float curvature{};   // of the arc that leads here, at the rear axle, + left
    bool reverse{};
};

struct ManoeuvrePath {
    std::vector<ManoeuvrePoint> points; // the first is the car's own pose
    float seconds{};
    int expanded{};
    bool climbs{};
};

inline constexpr float kManoeuvreStepM = .8f;
inline constexpr float kManoeuvreReachM = 90.f;

[[nodiscard]] std::optional<ManoeuvrePath> SearchManoeuvre(const ManoeuvreProblem& problem,
                                                           const std::atomic<bool>* cancel = nullptr);

} // namespace selfdrive::planning
