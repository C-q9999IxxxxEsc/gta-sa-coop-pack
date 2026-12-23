#pragma once
#include "actor_tracker.h"
#include "arbiter_sensors.h"
#include "manoeuvre_planner.h"
#include "push_planner.h"
#include "thread_planner.h"

namespace selfdrive::planning {

// FLOW or THREAD, and whether neither can move the car.
class DrivingArbiter {
    DrivingMode mode_ = DrivingMode::Flow;
    float missedDistM_{};
public:
    DrivingMode Mode() const { return mode_; }
    DrivingMode Update(const ArbiterSensors& sensors, const FlowDiagnostics& flow);
    // Nothing fixed leaves a way forward, or the car pushes without moving.
    [[nodiscard]] bool Stuck(const ArbiterSensors& sensors, const ThreadDiagnostics& thread) const;
};

// One instance per ride, shared by live driving and the offline plant.
class DrivingSupervisor {
    DrivingArbiter arbiter_;
    Manoeuvre manoeuvre_;
    ActorTracker actors_;
    NearField field_;
    std::optional<uint32_t> lastTickMs_;
    std::optional<Vec2> lastFailedProbe_;
    FlowDiagnostics flow_;
    ArbiterSensors sensors_;
    ThreadDiagnostics thread_;
    // Time spent within 3 m of one spot, and the push that ends it.
    std::optional<Vec2> jamPos_;
    uint32_t jamMs_{};
    std::optional<PushState> push_;
    // Where and when no manoeuvre was found, to try again later or elsewhere.
    std::optional<Vec2> hopelessPos_;
    uint32_t hopelessMs_{};
    std::optional<uint32_t> awayMs_; // since when the route has been behind the car
    void WatchJam(uint32_t now);
    void Sense(const Vehicle&, uint32_t, const TrajectoryConfig&, const AxlePhysics&);
    bool WantsManoeuvre(const WorldSnapshot&);
    std::optional<DrivingPlan> Leave(const WorldSnapshot&, const WorldPrediction&, const TrajectoryConfig&,
                                     const AxlePhysics&, const ManoeuvreSource&);
public:
    DrivingMode Mode() const { return manoeuvre_.Active() ? DrivingMode::Manoeuvre : arbiter_.Mode(); }
    const ArbiterSensors& Sensors() const { return sensors_; }
    bool Pushing() const { return push_.has_value(); }
    // The GPS changed the route to the same place. A manoeuvre under way still leads back to a lane.
    void NewRoute();
    void Observe(WorldSnapshot& world);
    // On a transition, request a fresh snapshot and replan on this same tick.
    bool NeedsReplan(const Vehicle&, uint32_t, const TrajectoryConfig&, const AxlePhysics&);
    DrivingPlan Plan(const WorldSnapshot&, const WorldPrediction&, const GenerationConfig&,
                     const TrajectoryConfig&, const AxlePhysics&, const DrivingPlan* previous,
                     const ManoeuvreSource& source = {});
};

} // namespace selfdrive::planning
