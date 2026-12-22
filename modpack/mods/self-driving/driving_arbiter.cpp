#include "driving_arbiter.h"

namespace selfdrive::planning {
using namespace collision;

DrivingMode DrivingArbiter::Update(ArbiterSensors& s, const FlowDiagnostics& flow,
                                   const ThreadDiagnostics& thread, uint32_t nowMs) {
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
        const bool blocked = s.clearBehindM < .45f && s.egoSpeedMps < .2f;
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
                reverseFutile_ = reverseMissedM_ > .8f;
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
    sensors_.allowUnstick &= cfg.reverseOnStaticStall && cfg.hardStaticObstacles;
    thread_ = {};
    if (sensors_.allowUnstick && (sensors_.egoSpeedMps < .8f || Mode() == DrivingMode::Unstick))
        thread_ = field_.ProbeForward(ego, physics, cfg.hardStaticMarginM);
}

void DrivingSupervisor::WatchJam(uint32_t now) {
    constexpr uint32_t kJamMs = 3000, kLegMs = 4000;
    constexpr int kLegs = 4;
    constexpr float kLegM = 1.5f, kTouchingM = .3f;
    const bool touching = sensors_.vehicleGapM < kTouchingM;
    if (!jamPos_ || Length(sensors_.egoPos-*jamPos_) > 3.f) {
        jamPos_ = sensors_.egoPos;
        jamMs_ = now;
        retreats_ = 0;
        push_.reset();
    } else if (push_) {
        const bool moved = Length(sensors_.egoPos-push_->startPos) > kLegM;
        if (!moved && now - push_->startMs < kLegMs) return;
        if ((moved && !touching) || push_->legs + 1 >= kLegs) {
            push_.reset();
            jamMs_ = now;
            return;
        }
        push_ = PushState{now, sensors_.egoPos, push_->legs + 1, !push_->forward, push_->side, {}};
    } else if (sensors_.allowUnstick && now - jamMs_ >= kJamMs && (touching || retreats_ >= 2)) {
        // A queue keeps its distance and does not make the car back up, so it is waited for.
        push_ = PushState{now, sensors_.egoPos};
    }
}

bool DrivingSupervisor::NeedsReplan(const Vehicle& ego, uint32_t now, const TrajectoryConfig& cfg,
                                    const AxlePhysics& physics) {
    if (!lastTickMs_ || now < *lastTickMs_) return true;
    Sense(ego,now,cfg,physics);
    if (push_) {
        lastTickMs_ = now;
        return false;
    }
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
    WatchJam(world.gameMs);
    if (push_ && push_->legs && push_->startMs == world.gameMs) {
        // Room made so far may be enough to drive off.
        const auto free = PlanThread(world,prediction,paths,cfg,physics,&field_);
        const auto* out = free.Output().valid ? free.Selected() : nullptr;
        if (out && !out->feasibility.blockedByActor && out->trajectory.samples.back().distanceM > 2.5f) {
            push_.reset();
            jamMs_ = world.gameMs;
        }
    }
    for (int tries = 0; push_ && tries < 2; ++tries) {
        auto plan = PlanPush(world,prediction,cfg,physics,field_,*push_);
        if (plan.Output().valid) return plan;
        push_->forward = !push_->forward;
        push_->turn.reset();
    }
    if (push_) { // no way to push either
        push_.reset();
        jamMs_ = world.gameMs;
    }
    const auto before = Mode();
    DrivingPlan flowPlan;
    flow_ = {};
    const bool pinched = sensors_.egoSpeedMps < 5.f && sensors_.clearAheadM < 12.f;
    if (sensors_.clearAheadM <= 18.f) lastFailedProbe_.reset();
    const bool probe = before == DrivingMode::Thread && sensors_.clearAheadM > 18.f &&
                       (!lastFailedProbe_ || Length(sensors_.egoPos-*lastFailedProbe_) > 1.f);
    if ((before == DrivingMode::Flow && !pinched) || probe) {
        flowPlan = PlanDriving(world,prediction,paths,cfg,physics,before == DrivingMode::Flow ? previous : nullptr);
        // Without a way forward on the lattice, a turn off it may still be open. Try before braking.
        const auto* chosen = flowPlan.Output().valid ? flowPlan.Selected() : nullptr;
        if (before == DrivingMode::Flow && (!chosen || chosen->trajectory.profile == SpeedProfileKind::EmergencyStop ||
                                            chosen->trajectory.profile == SpeedProfileKind::ComfortStop)) {
            auto fan = EvaluateTrajectories(world, prediction,
                GenerateTrajectories(world, prediction, SteeringFan(world,paths), cfg, physics), cfg);
            const auto* turn = fan.Output().valid ? fan.Selected() : nullptr;
            if (turn && turn->trajectory.samples.back().speedMps > .5f && !turn->feasibility.blockedByActor &&
                // Waiting a moment beats leaving the route, unless the car is already across it.
                (turn->feasibility.laneDriftM < 3.f || std::abs(DiagnoseFlow(world,fan).headingErrorDeg) > 45.f) &&
                (!chosen || turn->score.totalCost < chosen->score.totalCost)) flowPlan = std::move(fan);
        }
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
        crawl = PlanThread(world,prediction,paths,cfg,physics,&field_);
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
        return flowPlan;
    case DrivingMode::Thread: {
        auto plan = crawl ? std::move(*crawl) : PlanThread(world,prediction,paths,cfg,physics,&field_);
        // The latch watches the space straight behind. Someone beside the car
        // can veto every arc too, so also re-arm once one of them is safe.
        if (arbiter_.blockedPos_ && !arbiter_.reverseFutile_ && sensors_.allowUnstick && sensors_.egoSpeedMps < .2f &&
            (!plan.Output().valid || plan.Selected()->trajectory.samples.back().distanceM < .1f)) {
            UnstickState trial;
            const auto retreat = PlanUnstick(world,prediction,cfg,physics,field_,trial);
            if (retreat.Selected() && !trial.wiggleStartMs) arbiter_.blockedPos_.reset();
        }
        return plan;
    }
    case DrivingMode::Unstick:
        retreats_ += before != DrivingMode::Unstick;
        return PlanUnstick(world,prediction,cfg,physics,field_,arbiter_.unstick_);
    }
    return {};
}

} // namespace selfdrive::planning
