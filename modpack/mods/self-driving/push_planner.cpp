#include "push_planner.h"
#include "longitudinal_control.h"

namespace selfdrive::planning {
using namespace collision;
namespace {

// Use the measured drivetrain and the follower's signed pedal model. Each
// leg includes its braking tail, including when a replan starts halfway.
CandidateTrajectory PushLeg(const Vehicle& ego, const AxlePhysics& physics, int turn, float remaining,
                            float steerRate, bool forward) {
    const auto& pose = ego.motion.pose;
    const auto fwd = HeadingDir(pose.headingRad);
    const auto velocity = XY(ego.motion.velocityMps);
    const float lock = float(physics.vehicle.steeringLockRad);
    const float pitch = std::clamp(pose.forward.z, -.33f, .33f);
    const float grade0 = pitch / std::sqrt(1.f-pitch*pitch);
    constexpr float cruise = 3.2f;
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
        const float target = lock * turn / 3.f;
        steer += std::clamp(target-steer, -steerRate*dt, steerRate*dt);
        const float v = float(a.speedMps);
        const float left = std::max(0.f, remaining-distance);
        // Brake to the spatial endpoint, never to a restarted replan clock.
        const bool stop = left <= .025f;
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
        if (stop && std::abs(a.speedMps) < .05 && t >= .2f) break;
    }
    return arc;
}

} // namespace

DrivingPlan PlanPush(const WorldSnapshot& world, const WorldPrediction& prediction, TrajectoryConfig cfg,
                     const AxlePhysics& physics, const NearField& field, PushState& state) {
    cfg.hardPredictedCollisions = cfg.hardParkedVehicles = false;
    cfg.hardPeople = true;
    cfg.hardPedMarginM = std::max(0.f, cfg.hardPedMarginM);
    cfg.desiredSpeedMps = 3.2f;
    cfg.wProgress = cfg.wLane = cfg.wOpposingLane = 0.f;
    std::vector<CandidateTrajectory> arcs;
    for (int turn : {0, 1, -1, 2, -2, 3, -3})
        arcs.push_back(PushLeg(world.ego,physics,turn,2.5f,cfg.steerRateRadS,state.forward));
    auto plan = EvaluateTrajectories(world, prediction, std::move(arcs), cfg);
    plan.gear = state.forward ? Gear::Forward : Gear::Reverse;
    plan.speedCapMps = 3.2f;
    plan.minThrottle = std::min(1.f, .4f + .4e-3f*float(world.gameMs-state.startMs));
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
