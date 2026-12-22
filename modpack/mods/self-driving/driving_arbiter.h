#pragma once
#include "actor_tracker.h"
#include "unstick_planner.h"

namespace selfdrive::planning {

class DrivingArbiter {
    DrivingMode mode_ = DrivingMode::Flow;
    std::optional<Vec2> lastPos_, exitPos_, blockedPos_;
    float exitHeading_{}, missedDistM_{}, reverseMissedM_{}, blockedRearM_{};
    bool enteredWithOpening_{};
    bool reverseFutile_{}; // the last retreat pushed without moving
    UnstickState unstick_;
public:
    DrivingMode Mode() const { return mode_; }
    const UnstickState& Retreat() const { return unstick_; }
    DrivingMode Update(ArbiterSensors& sensors, const FlowDiagnostics& flow,
                       const ThreadDiagnostics& thread, uint32_t nowMs);
    friend class DrivingSupervisor;
};

// One instance per ride, shared by live driving and the offline plant.
class DrivingSupervisor {
    DrivingArbiter arbiter_;
    ActorTracker actors_;
    NearField field_;
    std::optional<uint32_t> lastTickMs_;
    std::optional<Vec2> lastFailedProbe_;
    FlowDiagnostics flow_;
    ArbiterSensors sensors_;
    ThreadDiagnostics thread_;
    void Sense(const Vehicle&, uint32_t, const TrajectoryConfig&, const AxlePhysics&);
public:
    DrivingMode Mode() const { return arbiter_.Mode(); }
    const ArbiterSensors& Sensors() const { return sensors_; }
    void Observe(WorldSnapshot& world);
    // On a transition, request a fresh snapshot and replan on this same tick.
    bool NeedsReplan(const Vehicle&, uint32_t, const TrajectoryConfig&, const AxlePhysics&);
    DrivingPlan Plan(const WorldSnapshot&, const WorldPrediction&, const GenerationConfig&,
                     const TrajectoryConfig&, const AxlePhysics&, const DrivingPlan* previous);
};

} // namespace selfdrive::planning
