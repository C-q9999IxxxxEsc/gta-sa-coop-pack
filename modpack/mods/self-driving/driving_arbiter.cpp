#include "driving_arbiter.h"

namespace selfdrive::planning {
using namespace collision;

DrivingMode DrivingArbiter::Update(const ArbiterSensors& s, const FlowDiagnostics& flow) {
    const float deficit = std::max(0.f, s.expectedSpeedMps-s.egoSpeedMps)*s.dt;
    if (s.egoSpeedMps > 1.5f) missedDistM_ = 0.f;
    else if (s.commandedThrottle > .25f) missedDistM_ += deficit;
    if (mode_ == DrivingMode::Flow) {
        if (s.egoSpeedMps < 5.f && (!flow.hasViableForwardPath || s.clearAheadM < 12.f))
            mode_ = DrivingMode::Thread;
    } else if (s.clearAheadM > 18.f && flow.hasViableForwardPath && std::abs(flow.headingErrorDeg) < 25.f) {
        mode_ = DrivingMode::Flow;
    }
    return mode_;
}

bool DrivingArbiter::Stuck(const ArbiterSensors& s, const ThreadDiagnostics& thread) const {
    return s.allowManoeuvre && s.egoSpeedMps < .8f &&
           (!thread.hasArcOver2_5m || (s.obliqueNpcLock && !thread.hasLateralBypass) || missedDistM_ > .8f);
}

namespace {

// The route leads away behind the car, here and over the next metres. A sharp bend does not.
bool RouteBehind(const WorldSnapshot& world) {
    const auto& [match, nodes] = std::tie(world.road.match, world.road.waypoints);
    if (!match || match->distanceXYM > 30.f || nodes.size() < 2) return false;
    const Vec2 forward = HeadingDir(world.ego.motion.pose.headingRad);
    float ahead = -match->fraction * Length(XY(nodes[1].position) - XY(nodes[0].position));
    for (size_t i = 0; i + 1 < nodes.size() && ahead < 15.f; ++i) {
        const Vec2 along = XY(nodes[i + 1].position) - XY(nodes[i].position);
        const float length = Length(along);
        if (Dot(forward, along) > -.34f * length) return false; // 110 degrees
        ahead += length;
    }
    return true;
}

} // namespace
void DrivingSupervisor::Observe(WorldSnapshot& world) {
    if (lastTickMs_ && world.gameMs < *lastTickMs_) *this = {};
    actors_.Observe(world);
    field_.Refresh(world);
}

void DrivingSupervisor::NewRoute() {
    auto manoeuvre = std::move(manoeuvre_);
    *this = {};
    manoeuvre_ = std::move(manoeuvre);
}

void DrivingSupervisor::Sense(const Vehicle& ego, uint32_t now, const TrajectoryConfig& cfg,
                              const AxlePhysics& physics) {
    const float dt = lastTickMs_ ? std::min(.25f, float(now-*lastTickMs_)*.001f) : 0.f;
    sensors_ = field_.Sense(ego,dt);
    sensors_.allowManoeuvre &= cfg.reverseOnStaticStall && cfg.hardStaticObstacles;
    thread_ = {};
    if (sensors_.allowManoeuvre && sensors_.egoSpeedMps < .8f && !manoeuvre_.Active())
        thread_ = field_.ProbeForward(ego, physics, cfg.hardStaticMarginM);
}

void DrivingSupervisor::WatchJam(uint32_t now) {
    constexpr uint32_t kTouchingJamMs = 3000, kJamMs = 10000, kLegMs = 4000;
    constexpr int kLegs = 4;
    constexpr float kLegM = 1.5f, kTouchingM = .3f;
    const bool touching = sensors_.vehicleGapM < kTouchingM;
    if (manoeuvre_.Active() || !jamPos_ || Length(sensors_.egoPos-*jamPos_) > 3.f) {
        // A search that finds nothing must not start the wait again.
        if (manoeuvre_.Active() && !manoeuvre_.Driving() && jamPos_) return;
        jamPos_ = sensors_.egoPos;
        jamMs_ = now;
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
    } else if (sensors_.allowManoeuvre && ((touching && now - jamMs_ >= kTouchingJamMs) ||
                                          (hopelessPos_ && now - jamMs_ >= kJamMs))) {
        // Cars that box this one in without touching it are mostly queueing, so they get time to leave.
        push_ = PushState{now, sensors_.egoPos};
    }
}

bool DrivingSupervisor::NeedsReplan(const Vehicle& ego, uint32_t now, const TrajectoryConfig& cfg,
                                    const AxlePhysics& physics) {
    if (!lastTickMs_ || now < *lastTickMs_) return true;
    if (manoeuvre_.Active()) return false; // the next regular replan is soon enough
    Sense(ego,now,cfg,physics);
    if (push_) {
        lastTickMs_ = now;
        return false;
    }
    // Preview a transition without charging this interval twice when the
    // fresh world arrives. Never promote THREAD on an old FLOW diagnostic.
    auto next = arbiter_;
    if (next.Update(sensors_, Mode() == DrivingMode::Flow ? flow_ : FlowDiagnostics{}) != Mode()) return true;
    arbiter_ = next;
    lastTickMs_ = now;
    return false;
}

// Decide on one while driving away from the route. A car that cannot move at all is found out in Plan.
bool DrivingSupervisor::WantsManoeuvre(const WorldSnapshot& world) {
    constexpr uint32_t kAwayMs = 100;
    constexpr float kFastMps = 12.f; // it has to stop first
    if (!sensors_.allowManoeuvre || sensors_.egoSpeedMps > kFastMps || !RouteBehind(world)) {
        awayMs_.reset();
        return false;
    }
    if (hopelessPos_ && Length(sensors_.egoPos-*hopelessPos_) < 15.f) return false;
    if (!awayMs_) awayMs_ = world.gameMs;
    // On the move it may be a passing glitch at a junction. Standing costs nothing to look.
    return sensors_.egoSpeedMps < .5f || world.gameMs - *awayMs_ >= kAwayMs;
}

std::optional<DrivingPlan> DrivingSupervisor::Leave(const WorldSnapshot& world, const WorldPrediction& prediction,
                                                    const TrajectoryConfig& cfg, const AxlePhysics& physics,
                                                    const ManoeuvreSource& source) {
    if (!manoeuvre_.Active()) return {};
    auto plan = manoeuvre_.Plan(world, prediction, cfg, physics, source);
    if (plan) return plan;
    arbiter_ = {};
    awayMs_.reset();
    hopelessPos_.reset();
    if (manoeuvre_.Failed()) {
        hopelessPos_ = sensors_.egoPos;
        hopelessMs_ = world.gameMs;
    }
    Sense(world.ego,world.gameMs,cfg,physics);
    return {};
}

DrivingPlan DrivingSupervisor::Plan(const WorldSnapshot& world, const WorldPrediction& prediction,
                                    const GenerationConfig& paths, const TrajectoryConfig& cfg,
                                    const AxlePhysics& physics, const DrivingPlan* previous,
                                    const ManoeuvreSource& source) {
    constexpr uint32_t kRetryMs = 2000;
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
    if (!manoeuvre_.Active() && WantsManoeuvre(world)) manoeuvre_.Start(world);
    if (auto plan = Leave(world,prediction,cfg,physics,source)) return std::move(*plan);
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
    if (sensors_.allowManoeuvre && sensors_.egoSpeedMps < .8f &&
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
    const auto mode = arbiter_.Update(sensors_,flow_);
    if (arbiter_.Stuck(sensors_,thread_) &&
        (!hopelessPos_ || world.gameMs - hopelessMs_ >= kRetryMs || Length(sensors_.egoPos-*hopelessPos_) > 2.f)) {
        manoeuvre_.Start(world);
        if (auto plan = Leave(world,prediction,cfg,physics,source)) return std::move(*plan);
    }
    if (mode == DrivingMode::Flow) {
        lastFailedProbe_.reset();
        return flowPlan;
    }
    return crawl ? std::move(*crawl) : PlanThread(world,prediction,paths,cfg,physics,&field_);
}

} // namespace selfdrive::planning