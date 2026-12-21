#include "driving_arbiter.h"

namespace askride::planning {
using namespace collision;

DrivingMode DrivingArbiter::Update(ArbiterSensors& s, const FlowDiagnostics& flow,
                                   const ThreadDiagnostics& thread, uint32_t nowMs) {
    if (!anchor_ || Length(s.egoPos-*anchor_) > .6f) anchor_ = s.egoPos;
    s.anchoredDispM = Length(s.egoPos-*anchor_);
    const auto delta = s.egoPos - lastPos_.value_or(s.egoPos);
    lastPos_ = s.egoPos;
    const float deficit = std::max(0.f, s.expectedSpeedMps-s.egoSpeedMps)*s.dt;
    const bool opening = (thread.bestArcLenM > 6.f && (!s.obliqueNpcLock || thread.hasLateralBypass)) ||
                         (s.clearAheadM > 18.f && flow.hasViableForwardPath);
    if (mode_ == DrivingMode::Unstick) {
        auto& u = unstick_;
        u.reversedDistM = std::max(0.f, u.reversedDistM - Dot(delta,HeadingDir(s.headingRad)));
        if (s.egoSpeedMps > 1.5f) reverseMissedM_ = 0.f;
        else if (s.commandedThrottle < -.25f) reverseMissedM_ += deficit;
        if (reverseMissedM_ > .8f && !u.wiggleStartMs) u.wiggleStartMs = nowMs;
        const bool wiggleDone = u.wiggleStartMs && nowMs - *u.wiggleStartMs >= 1000;
        const bool blocked = s.clearBehindM < .8f && s.egoSpeedMps < .2f;
        // A curved witness alone can require steering faster than the wheels
        // can unwind. Wait for room to launch before committing to that turn.
        const bool early = opening && s.clearAheadM > 2.5f &&
                           (!enteredWithOpening_ || u.reversedDistM > 1.5f);
        const bool done = u.reversedDistM >= u.targetReverseDistM-.025f;
        if (!s.allowUnstick || early || done || wiggleDone || blocked) {
            // Don't alternate gears at a completely boxed-in pose. Re-arm
            // after a change in rear space, displacement or a new drive snag.
            if (blocked || (wiggleDone && u.reversedDistM < .6f)) {
                blockedPos_ = s.egoPos;
                blockedRearM_ = s.clearBehindM;
            }
            exitPos_ = s.egoPos;
            exitHeading_ = s.headingRad;
            missedDistM_ = reverseMissedM_ = 0.f;
            mode_ = DrivingMode::Thread;
        }
        return mode_;
    }

    if (s.egoSpeedMps > 1.5f) missedDistM_ = 0.f;
    else if (s.commandedThrottle > .25f) missedDistM_ += deficit;
    if (exitPos_ && Dot(s.egoPos-*exitPos_,HeadingDir(exitHeading_)) > 1.5f) {
        exitPos_.reset();
        unstick_.attempt = 0;
    }
    if (blockedPos_ && (Length(s.egoPos-*blockedPos_) > .6f || s.clearBehindM > blockedRearM_+.5f))
        blockedPos_.reset();
    const bool deadlock = s.egoSpeedMps < .8f &&
        (!thread.hasArcOver2_5m || (s.obliqueNpcLock && !thread.hasLateralBypass));
    const bool snag = missedDistM_ > .8f && s.egoSpeedMps < .8f;
    if (s.allowUnstick && ((deadlock && !blockedPos_) || snag)) {
        const auto attempt = exitPos_ ? unstick_.attempt + 1 : 0;
        const int lastTurn = unstick_.committedTurn.value_or(unstick_.preferredSide);
        unstick_ = {};
        unstick_.attempt = attempt;
        if (attempt) unstick_.preferredSide = lastTurn < 0 ? 1 : -1;
        unstick_.targetReverseDistM = 3.f + std::min(3u, attempt);
        enteredWithOpening_ = opening;
        blockedPos_.reset();
        missedDistM_ = 0.f;
        mode_ = DrivingMode::Unstick;
    } else if (mode_ == DrivingMode::Flow) {
        if (s.egoSpeedMps < 5.f && (!flow.hasViableForwardPath || s.clearAheadM < 12.f))
            mode_ = DrivingMode::Thread;
    } else if (s.clearAheadM > 18.f && flow.hasViableForwardPath && std::abs(flow.headingErrorDeg) < 25.f) {
        mode_ = DrivingMode::Flow;
        exitPos_.reset();
        unstick_.attempt = 0;
    }
    return mode_;
}

void DrivingSupervisor::Observe(WorldSnapshot& world) {
    if (lastTickMs_ && world.gameMs < *lastTickMs_) *this = {};
    actors_.Observe(world);
    field_.Refresh(world);
}

void DrivingSupervisor::Sense(const Vehicle& ego, uint32_t now, const TrajectoryConfig& cfg,
                              const AxlePhysics& physics) {
    const float dt = lastTickMs_ ? std::min(.25f, float(now-*lastTickMs_)*.001f) : 0.f;
    sensors_ = field_.Sense(ego,dt);
    sensors_.allowUnstick &= (cfg.reverseOnStaticStall || cfg.allowReverseEscape) &&
                             cfg.hardStaticObstacles && cfg.clearanceRecoveryM > 0.f;
    thread_ = {};
    if (sensors_.allowUnstick && (sensors_.egoSpeedMps < .8f || Mode() == DrivingMode::Unstick))
        thread_ = field_.ProbeForward(ego, physics, cfg.hardStaticMarginM);
}

bool DrivingSupervisor::NeedsReplan(const Vehicle& ego, uint32_t now, const TrajectoryConfig& cfg,
                                    const AxlePhysics& physics) {
    if (!lastTickMs_ || now < *lastTickMs_) return true;
    Sense(ego,now,cfg,physics);
    // Preview a transition without charging this interval twice when the
    // fresh world arrives. Never promote THREAD on an old FLOW diagnostic.
    auto next = arbiter_;
    const auto mode = next.Update(sensors_, Mode() == DrivingMode::Flow ? flow_ : FlowDiagnostics{}, thread_, now);
    if (mode != Mode() || next.Retreat().wiggleStartMs != arbiter_.Retreat().wiggleStartMs) return true;
    arbiter_ = next;
    lastTickMs_ = now;
    return false;
}

DrivingPlan DrivingSupervisor::Plan(const WorldSnapshot& world, const WorldPrediction& prediction,
                                    const GenerationConfig& paths, const TrajectoryConfig& cfg,
                                    const AxlePhysics& physics, const DrivingPlan* previous) {
    Sense(world.ego,world.gameMs,cfg,physics);
    lastTickMs_ = world.gameMs;
    const auto before = Mode();
    DrivingPlan flowPlan;
    flow_ = {};
    const bool pinched = sensors_.egoSpeedMps < 5.f && sensors_.clearAheadM < 12.f;
    if (sensors_.clearAheadM <= 18.f) lastFailedProbe_.reset();
    const bool probe = before == DrivingMode::Thread && sensors_.clearAheadM > 18.f &&
                       (!lastFailedProbe_ || Length(sensors_.egoPos-*lastFailedProbe_) > 1.f);
    if ((before == DrivingMode::Flow && !pinched) || probe) {
        flowPlan = PlanDriving(world,prediction,paths,cfg,physics,before == DrivingMode::Flow ? previous : nullptr);
        flow_ = DiagnoseFlow(world,flowPlan);
        if (!flow_.hasViableForwardPath || std::abs(flow_.headingErrorDeg) >= 25.f)
            lastFailedProbe_ = sensors_.egoPos;
    }
    // The geometric probe is optimistic about steering slew. When pinched,
    // confirm a marginal departure using the actual crawl rollouts, once.
    // THREAD needs those rollouts anyway: standing still, also believe them
    // when fixed things reject every departure. Traffic alone means waiting.
    std::optional<DrivingPlan> crawl;
    const bool tight = sensors_.clearAheadM < 2.5f || sensors_.obliqueNpcLock;
    if (before != DrivingMode::Unstick && sensors_.allowUnstick && sensors_.egoSpeedMps < .8f &&
        (tight || before == DrivingMode::Thread) && thread_.hasArcOver2_5m) {
        crawl = PlanThread(world,prediction,paths,cfg,physics,clearance_);
        bool open = false, waiting = false, fixed = false;
        for (const auto& c : crawl->candidates) {
            const float travel = c.trajectory.samples.empty() ? 0.f : c.trajectory.samples.back().distanceM;
            const auto& f = c.feasibility;
            if (f.Feasible()) {
                open |= travel > (tight ? 2.5f : .5f);
            } else if (travel > 2.5f) {
                const bool parked = f.conflictActorKind == ActorKind::Vehicle &&
                    std::any_of(world.vehicles.begin(),world.vehicles.end(),[&](const auto& v) {
                        return v.handle == f.conflictActorHandle && v.IsParked();
                    });
                if ((f.violations & kInfeasibleStatic) || ((f.violations & kInfeasibleDynamic) && parked)) fixed = true;
                else if (f.violations & kInfeasibleDynamic) waiting = true;
            }
        }
        if (!open && (tight || (fixed && !waiting))) thread_.hasArcOver2_5m = false;
    }
    switch (arbiter_.Update(sensors_,flow_,thread_,world.gameMs)) {
    case DrivingMode::Flow:
        lastFailedProbe_.reset();
        clearance_ = {};
        return flowPlan;
    case DrivingMode::Thread: {
        auto plan = crawl ? std::move(*crawl) : PlanThread(world,prediction,paths,cfg,physics,clearance_);
        // The latch watches the space straight behind. Someone beside the car
        // can veto every arc too, so also re-arm once one of them is safe.
        if (arbiter_.blockedPos_ && sensors_.allowUnstick && sensors_.egoSpeedMps < .2f && !plan.Output().valid) {
            UnstickState trial;
            auto clearance = clearance_;
            const auto retreat = PlanUnstick(world,prediction,cfg,physics,field_,trial,clearance);
            if (retreat.Selected() && !trial.wiggleStartMs) arbiter_.blockedPos_.reset();
        }
        return plan;
    }
    case DrivingMode::Unstick:
        return PlanUnstick(world,prediction,cfg,physics,field_,arbiter_.unstick_,clearance_);
    }
    return {};
}

} // namespace askride::planning
