#include "unstick_planner.h"
#include "longitudinal_control.h"

namespace selfdrive::planning {
using namespace collision;
namespace {

// Use the measured drivetrain and the follower's signed pedal model. Each
// arc includes its braking tail, including when a replan starts mid-retreat.
CandidateTrajectory EscapeArc(const Vehicle& ego, const AxlePhysics& physics, int turn, float remaining,
                              float steerRate, float wiggleSec = -1.f, bool forward = false) {
    const auto& pose = ego.motion.pose;
    const auto fwd = HeadingDir(pose.headingRad);
    const auto velocity = XY(ego.motion.velocityMps);
    const float lock = float(physics.vehicle.steeringLockRad);
    const float pitch = std::clamp(pose.forward.z, -.33f, .33f);
    const float grade0 = pitch / std::sqrt(1.f-pitch*pitch);
    const bool wiggle = wiggleSec >= 0.f;
    const float cruise = wiggle ? 2.5f : 3.2f;
    const float dir = forward ? 1.f : -1.f;
    constexpr float dt = .05f;
    AxleState a;
    a.x = pose.position.x;
    a.y = pose.position.y;
    a.headingRad = pose.headingRad;
    a.speedMps = Dot(velocity, fwd);
    a.rightMps = Dot(velocity, RightOf(fwd));
    a.yawRateRadS = ego.motion.angularVelocityRadS.z;
    a.gear = ego.gear;
    a.inertiaRatio = ego.transmissionInertiaRatio;
    a.inertiaSmooth = ego.transmissionAccelSmooth;

    CandidateTrajectory arc;
    arc.pathId = {.family = PathFamily::Avoid, .maneuver = turn};
    arc.profile = forward ? SpeedProfileKind::Slow : SpeedProfileKind::ReverseEscape;
    arc.targetSpeedMps = dir * cruise;
    arc.samples.reserve(81);
    float steer = std::clamp(ego.steerRad, -lock, lock);
    arc.samples.push_back({0.f, pose.position, pose.headingRad, float(a.speedMps), 0.f, 0.f, steer});
    float distance = 0.f;
    for (int i = 1; i <= 80; ++i) {
        const float t = (i-1)*dt;
        const float target = lock * turn / 3.f * (wiggle && wiggleSec+t >= .5f ? -1.f : 1.f);
        steer += std::clamp(target-steer, -steerRate*dt, steerRate*dt);
        const float v = float(a.speedMps);
        const float left = std::max(0.f, remaining-distance);
        // Brake to the spatial endpoint, never to a restarted replan clock.
        const bool stop = left <= .025f || (wiggle && wiggleSec+t >= .8f);
        const float reference = stop ? 0.f : dir * std::min(cruise, std::sqrt(8.f*left));
        const float accel = stop ? -v/dt : std::clamp((reference-v)*2.2f, forward ? -5.f : -3.f, forward ? 3.f : 5.f);
        const float grade = grade0 * Dot(HeadingDir(float(a.headingRad)), fwd);
        const auto pedals = ComputePedals(a, physics, grade, dt, {
            .reverse = !forward, .stopTarget = stop, .accelMps2 = accel,
        });
        const double x = a.x, y = a.y;
        a = SimulateAxles(a, {steer, pedals.gas, pedals.brake, pedals.handbrake, grade}, physics, dt);
        const Vec2 p{float(a.x),float(a.y)};
        const float z = pose.position.z + grade0 * Dot(p-XY(pose.position),fwd);
        distance += std::max(0.f, dir * Dot({float(a.x-x),float(a.y-y)},HeadingDir(float(a.headingRad))));
        if (IsSkidding(a)) ++arc.skiddingSteps;
        const float curvature = std::abs(a.speedMps) > .4 ? float(a.yawRateRadS/a.speedMps) : 0.f;
        arc.samples.push_back({i*dt, {p.x,p.y,z}, float(a.headingRad), float(a.speedMps),
                               (float(a.speedMps)-v)/dt, curvature, steer, pedals.gas, pedals.brake, distance});
        if (stop && std::abs(a.speedMps) < .05 && t >= .2f && (!wiggle || wiggleSec+t >= 1.f)) break;
    }
    return arc;
}

} // namespace

void UnstickState::UpdateTarget(const WorldSnapshot& world, const ArbiterSensors& sensors,
                                const AxlePhysics& physics, const NearField& field) {
    if (!committedTurn) {
        // A car across our nose needs room to pass around its end. Try a
        // car length; the swept checks can shorten it to the available gap.
        if (sensors.obliqueNpcLock) {
            const auto body = BoundsToPart(world.ego.profile.bounds.value_or(DefaultEgoBounds()));
            targetReverseDistM = std::max(targetReverseDistM, std::min(6.f,2.f*body.half.y));
        }
        // Use the GPS off-route threshold. In a blind alley a short
        // retreat would send us straight back to the same wall.
        if (world.road.match && world.road.match->distanceXYM > 22.f && sensors.clearAheadM < 2.5f &&
            field.WallBeside(world.ego,physics,-1) && field.WallBeside(world.ego,physics,1)) {
            const auto road = XY(world.road.match->projected)-sensors.egoPos;
            alleyExitSide = Dot(road, RightOf(HeadingDir(sensors.headingRad))) > 0.f ? 1 : -1;
        }
    }
    // Extend only a few metres at a time, checking through a full stop.
    constexpr float kMaxAlleyM = 60.f;
    if (!alleyExitSide || targetReverseDistM-reversedDistM >= 1.5f || targetReverseDistM >= kMaxAlleyM) return;
    targetReverseDistM = std::min(kMaxAlleyM,targetReverseDistM + 3.f);
    if (!field.WallBeside(world.ego,physics,alleyExitSide)) {
        // Swing the nose toward the road. This lock still has to be safe.
        preferredSide = alleyExitSide;
        committedTurn = 3*alleyExitSide;
        alleyExitSide = 0;
    }
}

DrivingPlan PlanUnstick(const WorldSnapshot& world, const WorldPrediction& prediction, TrajectoryConfig cfg,
                        const AxlePhysics& physics, const NearField& field,
                        UnstickState& state) {
    if (field.RearOccupied(world.ego)) return {};
    cfg.hardPredictedCollisions = true;
    cfg.hardParkedVehicles = true;
    cfg.hardPedMarginM = std::max(0.f, cfg.hardPedMarginM);
    cfg.hardVehicleMarginM = std::clamp(cfg.hardVehicleMarginM,.10f,.15f);
    cfg.desiredSpeedMps = 3.2f;
    // Score the nose's new corridor below; no GPS projection is needed.
    cfg.wProgress = cfg.wLane = cfg.wOpposingLane = 0.f;
    auto evaluate = [&](std::vector<CandidateTrajectory> arcs) {
        auto plan = EvaluateTrajectories(world, prediction, std::move(arcs), cfg);
        plan.gear = Gear::Reverse;
        plan.speedCapMps = state.wiggleStartMs ? 2.5f : 3.2f;
        plan.status = PlanStatus::NoCandidates;
        plan.selectedIndex = -1;
        float best = 1e6f;
        for (size_t i = 0; i < plan.candidates.size(); ++i) {
            auto& c = plan.candidates[i];
            const auto& samples = c.trajectory.samples;
            const auto& end = samples.back();
            if (std::abs(end.speedMps) > .1f || std::any_of(samples.begin(),samples.end(),
                    [](const auto& s) { return s.speedMps < -4.f; }))
                c.feasibility.violations |= kInfeasibleTracking;
            if (!c.feasibility.Feasible()) continue;
            const int turn = c.trajectory.pathId.maneuver;
            const float open = field.OpenRoad(end.position,end.headingRad);
            const float rotation = WrapAngle(end.headingRad-samples.front().headingRad);
            const float bias = -.3f * state.preferredSide * turn;
            auto& score = c.score;
            score.progressCost = -end.distanceM - .65f*open;
            score.laneCost = .35f*std::abs(rotation) + bias;
            score.speedCost = score.comfortCost = score.previousTailCost = 0.f;
            score.totalCost = score.progressCost + score.laneCost + score.dynamicRiskCost +
                              score.staticBufferCost + score.trackingCost;
            // Hold the selected lock while its entire braking tail is safe.
            if (plan.Selected() && plan.Selected()->trajectory.pathId.maneuver == state.committedTurn) continue;
            if (turn != state.committedTurn && score.totalCost >= best) continue;
            best = score.totalCost;
            plan.status = PlanStatus::FeasibleOptimal;
            plan.selectedIndex = int(i);
        }
        return plan;
    };

    if (!state.wiggleStartMs) {
        const float remaining = state.targetReverseDistM - state.reversedDistM;
        std::vector<CandidateTrajectory> arcs;
        arcs.reserve(7);
        for (int turn : {0, 1, -1, 2, -2, 3, -3})
            arcs.push_back(EscapeArc(world.ego,physics,turn,remaining,cfg.steerRateRadS));
        auto plan = evaluate(std::move(arcs));
        if (!plan.Selected()) {
            // Estimate room on each curve from its first conflict, then check
            // the shortened rollout again: braking changes the traffic timing.
            std::vector<CandidateTrajectory> shorter;
            for (const auto& c : plan.candidates) {
                const auto& f = c.feasibility;
                for (const auto& s : c.trajectory.samples) {
                    if ((f.firstStaticCollisionS < 0.f || s.tSec < f.firstStaticCollisionS) &&
                        (f.firstDynamicCollisionS < 0.f || s.tSec < f.firstDynamicCollisionS)) continue;
                    const float room = s.distanceM - .35f;
                    if (room >= .6f && room < remaining)
                        shorter.push_back(EscapeArc(world.ego,physics,c.trajectory.pathId.maneuver,room,cfg.steerRateRadS));
                    break;
                }
            }
            if (!shorter.empty()) plan = evaluate(std::move(shorter));
            if (plan.Selected()) {
                state.alleyExitSide = 0;
                state.targetReverseDistM = state.reversedDistM + plan.Selected()->trajectory.samples.back().distanceM;
            }
        }
        if (plan.Selected()) state.committedTurn = plan.Selected()->trajectory.pathId.maneuver;
        return plan;
    }

    // Both mirrored full-lock wiggles get the same traffic and swept-solid
    // checks as a full retreat. Hold the brake if even a short pulse is unsafe.
    const float elapsed = .001f * (world.gameMs - *state.wiggleStartMs);
    const int first = state.preferredSide < 0 ? -3 : 3;
    std::vector<CandidateTrajectory> pulses;
    for (int turn : {first,-first})
        pulses.push_back(EscapeArc(world.ego,physics,turn,1.5f,cfg.steerRateRadS,elapsed));
    auto plan = evaluate(std::move(pulses));
    if (plan.Selected()) state.committedTurn = plan.Selected()->trajectory.pathId.maneuver;
    return plan;
}

DrivingPlan PlanPush(const WorldSnapshot& world, const WorldPrediction& prediction, TrajectoryConfig cfg,
                     const AxlePhysics& physics, const NearField& field, PushState& state) {
    if (!state.forward && field.RearOccupied(world.ego)) return {};
    cfg.hardPredictedCollisions = !state.forward;
    cfg.hardParkedVehicles = false;
    cfg.hardPeople = true;
    cfg.hardPedMarginM = std::max(0.f, cfg.hardPedMarginM);
    if (!state.forward) cfg.hardVehicleMarginM = std::max(.10f, cfg.hardVehicleMarginM);
    cfg.desiredSpeedMps = 3.2f;
    cfg.wProgress = cfg.wLane = cfg.wOpposingLane = 0.f;
    std::vector<CandidateTrajectory> arcs;
    for (int turn : {0, 1, -1, 2, -2, 3, -3})
        arcs.push_back(EscapeArc(world.ego,physics,turn,2.5f,cfg.steerRateRadS,-1.f,state.forward));
    auto plan = EvaluateTrajectories(world, prediction, std::move(arcs), cfg);
    plan.gear = state.forward ? Gear::Forward : Gear::Reverse;
    plan.speedCapMps = 3.2f;
    // A pedal floor overrides braking in the follower. Never apply it to
    // a reverse leg whose clearance depends on the checked braking tail.
    if (state.forward) plan.minThrottle = std::min(1.f, .4f + .4e-3f*float(world.gameMs-state.startMs));
    plan.status = PlanStatus::NoCandidates;
    plan.selectedIndex = -1;
    float best = 1e6f, rotation = 0.f;
    for (size_t i = 0; i < plan.candidates.size(); ++i) {
        auto& c = plan.candidates[i];
        if (!c.feasibility.Feasible()) continue;
        const auto& end = c.trajectory.samples.back();
        const int turn = c.trajectory.pathId.maneuver;
        const float turned = WrapAngle(end.headingRad-world.ego.motion.pose.headingRad);
        c.score.totalCost = c.score.dynamicRiskCost + c.score.staticBufferCost -
                            .65f*field.OpenRoad(end.position,end.headingRad) - 6.f*state.side*turned +
                            (state.turn && *state.turn != turn ? 4.f : 0.f);
        if (c.score.totalCost >= best) continue;
        best = c.score.totalCost;
        rotation = turned;
        plan.status = PlanStatus::FeasibleOptimal;
        plan.selectedIndex = int(i);
    }
    if (plan.Selected()) {
        state.turn = plan.Selected()->trajectory.pathId.maneuver;
        if (state.side == 0.f && std::abs(rotation) > .02f) state.side = rotation > 0.f ? 1.f : -1.f;
    }
    return plan;
}

} // namespace selfdrive::planning
