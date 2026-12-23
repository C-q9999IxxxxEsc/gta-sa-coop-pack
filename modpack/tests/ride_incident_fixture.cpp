// Exercise the plugin's actual writer without GTA. TEMP points at an isolated test directory.
#include "planner_driver.h"
#include "recorder.h"
#include <cassert>

int main() {
    using namespace selfdrive;
    using namespace selfdrive::planning;
    Config settings;
    PlannerRuntimeState state;
    state.history.emplace_back();
    auto& w = state.history.back();
    w.ego.handle = 1;
    w.ego.profile.modelId = 445;
    w.ego.profile.bounds = Bounds{{-1,-2,-1},{1,2,1}};
    w.ego.profile.wheelbaseM = 3;
    w.ego.profile.steeringLockRad = .55f;
    w.ego.profile.rearAxleYM = -1.5f;
    w.ego.profile.brakeCoefficient = .00364f;
    w.ego.profile.brakeBias = .60f;
    w.ego.profile.tractionMultiplier = .80f;
    w.ego.profile.tractionLoss = .75f;
    w.ego.profile.tractionBias = .45f;
    w.ego.profile.dragMultiplier = 2.2f;
    w.ego.profile.engineAcceleration = .00152f;
    w.ego.profile.engineInertia = 10.f;
    w.ego.profile.maxVelocityMps = 40.f;
    w.ego.profile.maxReverseVelocityMps = -10.f;
    w.ego.profile.driveType = 'F';
    w.ego.profile.gearCount = 5;
    w.ego.profile.boostMultiplier = 3;
    w.ego.profile.transmissionGears = {{{-10.f, -.5f, -10.f}, {12.f, 8.f, -.5f},
                                        {22.f, 16.f, 6.f}, {30.f, 24.f, 13.f},
                                        {36.f, 32.f, 22.f}, {40.f, 40.f, 30.f}}};
    w.ego.gear = 2;
    w.ego.transmissionInertiaRatio = .25f;
    w.ego.transmissionAccelSmooth = .7f;
    w.ego.motion.pose.position.z = 1;
    w.road.target = {0, 1000};
    w.road.truncated = true;
    w.road.match = RoadMatch{12};
    w.road.waypoints = {{1, {0,0,0}}, {2, {0,100,0}}};
    w.road.waypoints[0].exits.push_back({2, {0,100,0}, 12, 100, Vec2{0,1}});
    w.vehicles.push_back(w.ego);
    w.vehicles[0].handle = 22;
    w.vehicles[0].hasDriver = true;
    w.vehicles[0].playerDriven = true;
    w.vehicles[0].profile.brakeBias = .5f;
    w.vehicles[0].motion.pose.position.y = 25;
    PlannerRuntimeOutput out;
    out.recordedTrajectory.wSpeed = 4.f;
    out.recordedTrajectory.wStaticBuffer = 7.25f;
    PredictedActor actor;
    actor.handle = 22;
    actor.modelId = 445;
    actor.modes.emplace_back();
    actor.modes[0].samples = {{0,{0,25,1}}, {1,{0,29,1}}};
    out.recordedPrediction.actors.push_back(actor);
    state.plan.selectedIndex = 0;
    state.plan.status = PlanStatus::FallbackMinimumViolation;
    state.plan.candidates.emplace_back();
    auto& candidate = state.plan.candidates.front();
    candidate.trajectory.samples = {{0,{0,0,1}}, {1,{0,24,1}}};
    candidate.feasibility.violations = kInfeasibleDynamic;
    candidate.feasibility.firstDynamicCollisionS = 1;
    candidate.feasibility.conflictActorHandle = 22;
    PlannerStepResult applied;
    applied.usingDirectPhysics = true;
    applied.brakePedal = 1;
    RideRecorder log;
    auto observe = [&](uint32_t ms, float speed) {
        w.ego.motion.velocityMps.y = speed;
        out.replanned = ms % 200 == 0;
        log.Observe(ms, speed, settings, state, out, {}, applied);
    };
    for (unsigned ms = 0; ms < 900; ms += 100) observe(ms, 0);
    assert(!log.Enabled() && !log.Recording());
    log.Arm(1024 * 1024);
    observe(900, 12); // wait for first complete snapshot
    assert(log.Enabled() && !log.Recording());
    for (unsigned ms = 1000; ms <= 10100; ms += 100) {
        observe(ms, 12);
        observe(ms, 12); // same-tick driver updates must not duplicate commands
    }
    assert(log.Recording());
    log.Stop();
    assert(!log.Enabled() && !log.Recording() && !log.TakeError());
    for (unsigned ms = 10200; ms < 14000; ms += 100) observe(ms, 0);
    log.Arm(1024 * 1024);
    for (unsigned ms = 14000; ms < 16000; ms += 100) observe(ms, 0);
    log.Pause();
    log.Pause();
    assert(log.Enabled() && !log.Recording());
    for (unsigned ms = 20000; ms < 21000; ms += 100) observe(ms, 8);
    log.Stop();
    assert(!log.TakeError());
    // The same file continues while the player drives. The next trip records without re-arming.
    log.Arm(64 * 1024);
    for (unsigned ms = 30000; ms < 30400; ms += 100) observe(ms, 7);
    applied.takeover = Takeover::Shortcut;
    applied.usingDirectPhysics = false;
    applied.steerAngle = .25f;
    for (unsigned ms = 30400; ms < 31000; ms += 100) observe(ms, 7);
    applied.takeover = Takeover::None;
    applied.usingDirectPhysics = true;
    log.EndTrip();
    assert(log.Enabled() && !log.Recording());
    // The ground beside a wall is measured during this trip.
    auto& wall = w.objects.emplace_back();
    wall.model.modelId = 10044;
    wall.pose.position = {5, 6, 7};
    wall.entityType = 1;
    wall.collisionEnabled = true;
    wall.solids = std::vector<SolidPart>{{{0,0,1},{2,.1f,1},0}, {{3,0,1},{2,.1f,1},0}};
    for (unsigned ms = 32000; ms < 33000; ms += 100) {
        if (ms == 32500) (*wall.solids)[0].lowSideM = .5f, (*wall.solids)[0].highSideM = .25f;
        observe(ms, 6);
    }
    w.objects.clear();
    log.Stop();
    assert(!log.TakeError());
    log.Arm(8192);
    for (unsigned ms = 34000; ms < 43000; ms += 100) observe(ms, 9);
    assert(!log.Enabled() && !log.Recording() && log.TakeError());
    assert(!log.TakeError());
}
