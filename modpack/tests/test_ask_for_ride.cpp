#include <cassert>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "config.h"
#include "driver_ai.h"
#include "game_sa.h"
#include "path_generation.h"
#include "path_geometry.h"
#include "plan_follower.h"
#include "planner_runtime.h"
#include "ride.h"
#include "trajectory_planning.h"
#include "vehicle_physics.h"
#include "world_prediction.h"

namespace {

using namespace askride;

VehiclePose MakeNorthPose(float x, float y, float speedMps, float upZ = 1.0f) {
    VehiclePose p{};
    p.x = x;
    p.y = y;
    p.z = 1.0f;
    p.fwdX = 0.0f;
    p.fwdY = 1.0f;
    p.rightX = 1.0f;
    p.rightY = 0.0f;
    p.upZ = upZ;
    p.vx = 0.0f;
    p.vy = speedMps;
    p.forwardSpeedMps = speedMps;
    p.maxSteerRad = 0.61f;
    p.wheelbase = 2.65f;
    p.halfWidth = 1.15f;
    p.halfLength = 2.45f;
    return p;
}

WhiskerReadings ClearWhiskers() {
    WhiskerReadings w{};
    w.frontRange = 20.0f;
    w.rearRange = 6.5f;
    w.frontCenterDist = 20.0f;
    w.frontLeftInnerDist = 17.0f;
    w.frontRightInnerDist = 17.0f;
    w.frontLeftOuterDist = 11.0f;
    w.frontRightOuterDist = 11.0f;
    w.rearLeftDist = 6.5f;
    w.rearRightDist = 6.5f;
    return w;
}

void TestSteeringFan() {
    namespace p = askride::planning;
    p::PathGenerator generate = p::GeneratePaths;
    p::WorldSnapshot w;
    p::GenerationConfig cfg;
    assert(generate(w, cfg).empty());
    w.ego.profile.wheelbaseM = 3;
    w.ego.profile.steeringLockRad = .52f;
    w.ego.profile.rearAxleYM = -1.7f;
    w.ego.motion.pose.position = {2, 5, 1};
    const auto paths = generate(w, cfg); // stationary, no GPS or road data
    assert(paths.size() == 15);
    auto find = [&](p::PathFamily family, int variant) -> const p::CandidatePath& {
        for (const auto& path : paths)
            if (path.id.family == family && path.id.maneuver == variant) return path;
        assert(false);
        return paths.front();
    };
    for (const auto& path : paths) {
        assert(path.points.size() == 61 && path.LengthM() == 30);
        const auto& mirror = find(path.id.family, -path.id.maneuver);
        for (size_t i = 0; i < path.points.size(); ++i) {
            const auto& a = path.points[i];
            const auto& b = mirror.points[i];
            assert(a.distanceM == i * .5f && a.position.z == 1);
            assert(std::abs(a.position.x + b.position.x - 4) < .001f);
            assert(std::abs(a.position.y - b.position.y) < .001f);
            assert(std::abs(a.headingRad + b.headingRad) < .001f);
            assert(std::abs(a.curvaturePerM) <= std::tan(.52f) / 3 + .00001f);
        }
    }
    const auto& straight = find(p::PathFamily::Straighten, 0).points.back();
    assert(straight.position.x == 2 && straight.position.y == 35);
    const auto& left = find(p::PathFamily::Turn, 4).points.back();
    assert(left.position.x < -18 && std::abs(left.headingRad - 1.570796f) < .001f);
    const auto& shift = find(p::PathFamily::Shift, 2).points.back();
    assert(shift.position.x < -2 && std::abs(shift.headingRad) < .001f);
    const auto& avoid = find(p::PathFamily::Avoid, 1).points;
    assert(avoid[30].position.x < -1 && std::abs(avoid.back().position.x - 2) < .001f);
    assert(std::abs(avoid.back().headingRad) < .001f);

    w.ego.motion.velocityMps = {0, -3, 0};
    const auto reverse = generate(w, cfg);
    assert(reverse.front().points.back().position.y == -25);
    assert(reverse[1].points.back().headingRad < 0);
    w.ego.motion.velocityMps = {0, 30, 0};
    w.ego.steerRad = -.45f;
    cfg.steerRateRadS = 2;
    for (const auto& path : generate(w, cfg)) {
        assert(path.LengthM() == 105);
        float steer = w.ego.steerRad;
        for (const auto& point : path.points) {
            float next = std::atan(3 * point.curvaturePerM);
            assert(std::abs(next - steer) <= cfg.steerRateRadS * cfg.spacingM / 30 + .00001f);
            if (point.distanceM == 0) assert(std::abs(next - steer) < .00001f);
            steer = next;
        }
    }
    cfg.steerRateRadS = 0;
    assert(generate(w, cfg).empty());
}

void TestVehiclePhysics() {
    namespace p = askride::planning;
    const auto model = p::AdmiralPhysics();
    const p::VehicleState initial{10, 20, 0, 15, 0};
    const auto coast = SimulateVehicle(initial, {}, model, .04);
    assert(coast.speedMps < 15 && coast.speedMps > 14 && coast.x == 10 && coast.y > 20);
    assert(SimulateVehicle(initial, {.gas=1}, model, 0).y == initial.y);
    const auto left = SimulateVehicle(initial, {.steerRad=.15}, model, .04);
    const auto right = SimulateVehicle(initial, {.steerRad=-.15}, model, .04);
    assert(left.x < 10 && right.x > 10 && left.headingRad > 0 && left.headingRad == -right.headingRad);
    assert(std::abs(left.x+right.x-20) < 1e-9 && left.y == right.y);
    assert(SimulateVehicle(initial, {.steerRad=2}, model, .5).x ==
           SimulateVehicle(initial, {.steerRad=model.steeringLockRad}, model, .5).x);
    auto reverse = SimulateVehicle({}, {.steerRad=.2, .gas=-.75}, model, .2);
    assert(reverse.speedMps < 0 && reverse.y < 0 && reverse.headingRad < 0);
    for (auto s : {initial, reverse}) {
        auto stop = SimulateVehicle(s, {.brake=1}, model, 1.);
        assert(stop.speedMps == 0 && stop.yawRateRadS == 0);
        assert(SimulateVehicle(stop, {.brake=1}, model, .1).y == stop.y);
    }
    assert(SimulateVehicle(initial, {.grade=.1}, model, .04).speedMps < coast.speedMps);
    assert(SimulateVehicle(initial, {.grade=-.1}, model, .04).speedMps > coast.speedMps);

    // Recorded runway sweep, from rest. Compare several gear changes and
    // the transition to coast, preserving the measured alternating timestep.
    p::VehicleState launch{};
    for (int i=0; i<135; ++i) {
        launch = SimulateVehicle(launch, {.gas=1}, model, i%2 ? .047 : .033337);
        if (i == 39) assert(std::abs(launch.speedMps-14.84) < .3);
    }
    assert(std::abs(launch.speedMps-31.257) < .3);
    assert(std::abs(SimulateVehicle(launch, {}, model, .047).speedMps-31.102) < .3);
    assert(std::abs(SimulateVehicle(initial, {.brake=.35}, model, .04).speedMps-14.515) < .01);
    assert(std::abs(SimulateVehicle(initial, {.brake=1}, model, .04).speedMps-13.938) < .01);
}

void TestAxlePhysics() {
    namespace p = askride::planning;
    const auto model = p::AdmiralAxlePhysics();
    p::AxleState initial{{0, 0, 0, 17, 0}};
    const double dt = .04;
    assert(SimulateAxles(initial, {}, model, 0).gear == -1);
    auto invalid = model;
    invalid.frontGripShare = 1.5;
    assert(SimulateAxles(initial, {}, invalid, dt).y == 0);

    // Same speed in the overlap range: the previous gear changes thrust.
    auto lower = SimulateAxles(initial, {.gas=1}, model, dt);
    initial.gear = 3;
    auto higher = SimulateAxles(initial, {.gas=1}, model, dt);
    assert(lower.gear == 2 && higher.gear == 3 && lower.speedMps > higher.speedMps);
    auto down = SimulateAxles(initial, {.brake=1}, model, dt);
    auto held = SimulateAxles(down, {.steerRad=.3, .brake=1}, model, dt);
    assert(held.gear == 2 && held.front == p::Grip::Locked && held.rear == p::Grip::Locked);
    assert(held.yawRateRadS == 0 && held.rightMps == 0);
    auto loss = [&](double before, double after) {
        return (before-after)/dt - model.vehicle.dragPerM*before*before;
    };
    assert(std::abs(loss(17, down.speedMps)-29.25) < 1e-8);
    assert(std::abs(loss(down.speedMps, held.speedMps)-26.325) < 1e-8);
    auto release = SimulateAxles(held, {.gas=1}, model, dt);
    assert(release.front == p::Grip::Rolling && release.rear == p::Grip::Rolling);
    assert(std::abs(loss(release.speedMps, SimulateAxles(release, {.brake=1}, model, dt).speedMps)-29.25) < 1e-8);
    auto stop = SimulateAxles(release, {.brake=1}, model, 1);
    assert(stop.speedMps == 0 && SimulateAxles(stop, {.brake=1}, model, dt).y == stop.y);

    p::AxleState reverse{{0, 0, 0, -11.35, 0}};
    reverse = SimulateAxles(reverse, {.gas=-1}, model, .033);
    assert(reverse.gear == 0 && reverse.speedMps < -model.reverseCutoffMps);
    const auto cutoff = SimulateAxles(reverse, {.gas=-1}, model, .047);
    assert(cutoff.speedMps > reverse.speedMps && cutoff.speedMps < -model.reverseCutoffMps);
    assert(SimulateAxles(cutoff, {.brake=1}, model, 1).speedMps == 0);

    const auto left = SimulateAxles(initial, {.steerRad=.3, .gas=.24}, model, dt);
    const auto right = SimulateAxles(initial, {.steerRad=-.3, .gas=.24}, model, dt);
    assert(left.x < 0 && left.x == -right.x && left.y == right.y && left.rightMps == -right.rightMps);
    assert(left.headingRad > 0 && left.headingRad == -right.headingRad);
    assert(left.front == p::Grip::Skidding && left.rear == p::Grip::Rolling);
    assert(initial.speedMps == 17 && initial.front == p::Grip::Rolling);
    // Equal-tick LS airport trial: launch, then alternate steering at 24% gas.
    p::AxleState s{};
    for (int i=0; i<130; ++i) {
        const double steer = i < 50 ? 0 : (i/10)%2 ? .3 : -.3;
        s = SimulateAxles(s, {.steerRad=steer, .gas=i < 50 ? 1. : .24}, model, i%2 ? .047 : .033337);
        if (i == 49) assert(std::abs(s.speedMps-17.87) < .3);
    }
    assert(std::abs(std::hypot(s.speedMps, s.rightMps)-13.09) < .7);
}

void TestRuntimeHandlingPhysics() {
    namespace p = askride::planning;
    p::VehicleProfile taxi;
    taxi.wheelbaseM = 2.7f;
    taxi.rearAxleYM = -1.35f;
    taxi.steeringLockRad = .61f;
    taxi.brakeCoefficient = .00364f;
    taxi.brakeBias = .60f;
    taxi.tractionMultiplier = .80f;
    taxi.tractionBias = .45f;
    taxi.tractionLoss = .75f;
    taxi.dragMultiplier = 2.2f;
    taxi.engineAcceleration = .00152f;
    taxi.engineInertia = 0.f;
    taxi.maxVelocityMps = 40.f;
    taxi.maxReverseVelocityMps = -10.f;
    taxi.driveType = 'F';
    taxi.gearCount = 5;
    taxi.boostMultiplier = 3;
    taxi.transmissionGears = {{{-10.f, -.5f, -10.f}, {12.f, 8.f, -.5f},
                               {22.f, 16.f, 6.f}, {30.f, 24.f, 13.f},
                               {36.f, 32.f, 22.f}, {40.f, 40.f, 30.f}}};

    auto physics = p::WithVehicleProfile(p::AdmiralAxlePhysics(), taxi);
    assert(physics.vehicle.gtaHandling);
    assert(std::abs(physics.vehicle.brakeGainMps2 - 36.4) < 1e-5);
    assert(std::abs(physics.frontBrakeShare - .60) < 1e-6);
    assert(std::abs(physics.vehicle.dragPerM - .0011) < 1e-6);
    assert(std::abs(physics.gripMps2 - 36.0) < 1e-5);
    assert(std::abs(physics.frontGripShare - .45) < 1e-6);
    assert(std::abs(physics.slidingFraction - .75) < 1e-6);
    assert(std::abs(p::MaxForwardAccelerationMps2(2., physics) - 12.16) < 1e-5);

    p::AxleState state{{0, 0, 0, 2, 0}};
    state.gear = 1;
    state.inertiaSmooth = 1;
    auto next = p::SimulateAxles(state, {.gas=1}, physics, .05);
    assert(next.gear == 1 && std::abs(next.speedMps - 2.60778) < .002);
    state.speedMps = 10;
    auto shift = p::SimulateAxles(state, {}, physics, .02);
    assert(shift.gear == 2);
    assert(p::MaxForwardAccelerationMps2(41., physics) == 0.);

    taxi.driveType = 'R';
    auto rearDrive = p::WithVehicleProfile(p::AdmiralAxlePhysics(), taxi);
    state.speedMps = 2;
    state.gear = 1;
    auto rearPowered = p::SimulateAxles(state, {.gas=1}, rearDrive, .05);
    assert(rearPowered.speedMps > state.speedMps && rearPowered.rear == p::Grip::Rolling);

    taxi.driveType = '4';
    taxi.engineAcceleration = .00076f;
    auto allDrive = p::WithVehicleProfile(p::AdmiralAxlePhysics(), taxi);
    assert(std::abs(p::MaxForwardAccelerationMps2(2., allDrive) -
                    p::MaxForwardAccelerationMps2(2., physics)) < 1e-5);

    taxi.engineInertia = 10.f;
    auto inertial = p::WithVehicleProfile(p::AdmiralAxlePhysics(), taxi);
    state.speedMps = 10.;
    state.gear = 1;
    state.inertiaRatio = .8;
    state.inertiaSmooth = .3;
    // The shift itself leaves the inertia fields untouched. At the next
    // tick the smoother resumes from the pre-shift value.
    const auto shifted = p::SimulateAxles(state, {.gas=1}, inertial, .04);
    assert(shifted.gear == 2 && shifted.inertiaRatio == .8 && shifted.inertiaSmooth == .3);
    assert(std::abs(shifted.speedMps - (10. + (3.04*2.6875 - .11)*.04)) < 1e-5);
    const auto resumed = p::SimulateAxles(shifted, {.gas=1}, inertial, .04);
    assert(std::abs(resumed.inertiaSmooth - (.15 + .85*.3)) < 1e-6);
    assert(std::abs(p::FullThrottleMps2(shifted, inertial) - 3.04*2.6875*.405) < 1e-5);
    assert(std::abs(p::MaxForwardAccelerationMps2(2., inertial) - 12.16) < 1e-5);
    state.gear = 2;
    state.speedMps = 7.;  // overlap: preserve second until the downshift threshold
    assert(p::FullThrottleMps2(state, inertial) < p::MaxForwardAccelerationMps2(7., inertial));
    state.speedMps = 5.;
    const auto down = p::SimulateAxles(state, {.gas=1}, inertial, .04);
    assert(down.gear == 1 && down.inertiaRatio == .8 && down.inertiaSmooth == .3);
    auto hand = p::SimulateAxles(state, {.handbrake=true}, inertial, .04);
    assert(hand.front == p::Grip::Rolling && hand.rear == p::Grip::Locked);
    const auto braking = p::SimulateAxles(state, {.brake=.3}, inertial, .04);
    assert(braking.speedMps == p::SimulateAxles(state, {.gas=1, .brake=.3}, inertial, .04).speedMps);
    taxi.gearCount = 6; // six slots include reverse
    assert(!p::WithVehicleProfile(p::AdmiralAxlePhysics(), taxi).vehicle.gtaHandling);
    taxi.gearCount = 5;
    taxi.transmissionGears[3] = {};
    assert(!p::WithVehicleProfile(p::AdmiralAxlePhysics(), taxi).vehicle.gtaHandling);
}

void TestLocalLattice() {
    namespace p = askride::planning;
    p::WorldSnapshot w;
    p::GenerationConfig cfg;
    cfg.minPreviewM = cfg.maxPreviewM = 42;
    assert(p::geometry::Corridor(w.road, {}, 20.f).empty());
    w.ego.profile.bounds = p::Bounds{{-1,-2,-1},{1,2,1}};
    w.ego.profile.wheelbaseM = 3;
    w.ego.profile.steeringLockRad = .52f;
    assert(p::GenerateLocalPaths(w,cfg).empty());
    w.road.match = p::RoadMatch{};
    w.road.waypoints.resize(2);
    w.road.waypoints[1].nodeId = 2;
    w.road.waypoints[1].position = {0,50,0};
    w.road.waypoints[0].exits.push_back({2, {0,50,0}, 1, 50, p::Vec2{0,1},
                                          std::vector<p::Lane>{{0,1,{0,25},0}}});
    const auto clear = p::GenerateLocalPaths(w,cfg);
    assert(clear.size()==1 && clear[0].id.family==p::PathFamily::Follow && !clear[0].trafficOverlap);
    cfg.roadsideM=10.f;
    cfg.roadsideCandidateOffsetM=2.5f;
    const auto roadside=p::GenerateLocalPaths(w,cfg);
    assert(std::any_of(roadside.begin(),roadside.end(),[](const auto& path) {
        return path.id.family==p::PathFamily::Bypass && std::abs(std::abs(path.lateralOffsetM)-2.5f)<.2f;
    }));
    cfg.roadsideCandidateOffsetM=0.f;
    cfg.roadsideM=5.4f;
    auto lead = w.ego;
    lead.motion.pose.position.y = 14;
    lead.motion.velocityMps.y = 2;
    w.vehicles.push_back(lead);
    const auto traffic = p::BuildLattice(w,cfg);
    bool left=false, right=false, follow=false, stop=false;
    for (const auto& path : traffic.paths) {
        if (path.id.family==p::PathFamily::Follow) follow=path.trafficOverlap;
        if (path.id.family==p::PathFamily::Stop) stop=path.LengthM()>5 && path.LengthM()<10;
        if (path.id.family==p::PathFamily::Bypass) {
            assert(!path.trafficOverlap);
            assert(std::abs(path.points.back().position.x)<.01f);
            left |= path.lateralOffsetM<0;
            right |= path.lateralOffsetM>0;
        }
    }
    assert(left && right && follow && stop);
    cfg.roadsideM=0;
    assert(p::GenerateLocalPaths(w,cfg).size()==2);
    cfg.roadsideM=5.4f;
    p::WorldObject wall;
    wall.collisionEnabled=true;
    wall.model.bounds=p::Bounds{{2,0,-1},{8,30,3}};
    w.objects.push_back(wall);
    const auto oneSide=p::GenerateLocalPaths(w,cfg);
    assert(oneSide.size()>2);
    for (const auto& path : oneSide) assert(path.lateralOffsetM<=0);
    w.vehicles.clear();
    w.objects[0].model.bounds=p::Bounds{{-15,8,-1},{15,8.05f,2}};
    const auto blocked=p::GenerateLocalPaths(w,cfg);
    assert(blocked.size()==1 && blocked[0].id.family==p::PathFamily::Stop);
    assert(blocked[0].LengthM()<6);
    // Detailed geometry overrides an aggregate box that spans the roadway.
    w.objects[0].solids=std::vector<p::SolidPart>{{{8,8,0},{.2f,.2f,3},0}};
    assert(p::GenerateLocalPaths(w,cfg).front().id.family==p::PathFamily::Follow);
    w.objects[0].solids.reset();
    w.objects[0].pose.position.z=8;
    assert(p::GenerateLocalPaths(w,cfg).front().id.family==p::PathFamily::Follow);

    // Corridor curvature follows a sampled 90-degree circular bend (R=20 m).
    p::RoadAhead arc;
    constexpr float radius = 20.f;
    constexpr int arcSteps = 32;
    for (int i=0;i<=arcSteps;++i) {
        float angle = (1.57079632679f*i)/arcSteps;
        p::Waypoint wp;
        wp.nodeId = static_cast<uint32_t>(i+1);
        wp.position = {-radius*(1.f-std::cos(angle)), radius*std::sin(angle), 0.f};
        if (i<arcSteps) {
            float nextAngle = (1.57079632679f*(i+1))/arcSteps;
            p::Vec3 next{-radius*(1.f-std::cos(nextAngle)), radius*std::sin(nextAngle), 0.f};
            p::Vec2 delta{next.x-wp.position.x,next.y-wp.position.y};
            float length = std::hypot(delta.x,delta.y);
            p::Vec2 center{(next.x+wp.position.x)*.5f,(next.y+wp.position.y)*.5f};
            wp.exits.push_back({static_cast<uint32_t>(i+2),next, i+1,length,
                                p::Vec2{delta.x/length,delta.y/length},
                                std::vector<p::Lane>{{0,1,center,0.f}}});
        }
        arc.waypoints.push_back(std::move(wp));
    }
    float firstAngle = 1.57079632679f/arcSteps;
    arc.match = p::RoadMatch{0, {-radius*(1.f-std::cos(firstAngle*.5f)),
                                  radius*std::sin(firstAngle*.5f), 0.f},
                             .5f, 0.f, 0.f, 0.f};
    const auto arcSegments = p::geometry::Corridor(arc, {}, 30.f);
    const auto arcTarget = p::geometry::Guide{
        arcSegments,p::geometry::HomeLane(arcSegments),0.f}.Target(12.f);
    assert(std::abs(std::abs(arcTarget.curvature)-1.f/radius)<.01f);

    // Reverse lanes stay out of Corridor's forward lane set, but become
    // available as local bypass guides on the same road link.
    p::WorldSnapshot pass;
    pass.ego.profile.bounds = p::Bounds{{-1,-2,-1},{1,2,1}};
    pass.ego.profile.wheelbaseM = 3.f;
    pass.ego.profile.steeringLockRad = .52f;
    pass.ego.motion.velocityMps = {0,8,0};
    pass.road.match = p::RoadMatch{};
    pass.road.waypoints.resize(2);
    pass.road.waypoints[1].nodeId = 2;
    pass.road.waypoints[1].position = {0,50,0};
    pass.road.waypoints[0].exits.push_back(
        {2,{0,50,0},1,50,p::Vec2{0,1},
         std::vector<p::Lane>{{0,1,{0,25},0.f},{0,-1,{-3.5f,25},-3.5f}}});
    auto blockedLane = pass.ego;
    blockedLane.handle = 2;
    blockedLane.profile.bounds = p::Bounds{{-1,-2,-1},{1,2,1}};
    blockedLane.motion.pose.position = {0,14,0};
    blockedLane.motion.velocityMps = {};
    blockedLane.hasDriver = false;
    blockedLane.status = 4;
    pass.vehicles.push_back(blockedLane);
    cfg.allowOccupiedBypass = true;
    const auto opposingPaths = p::GenerateLocalPaths(pass,cfg);
    assert(std::any_of(opposingPaths.begin(),opposingPaths.end(),[](const auto& path) {
        return path.id.family==p::PathFamily::Bypass && path.lateralOffsetM < -3.f;
    }));
    p::PredictionConfig passPredictionConfig;
    passPredictionConfig.model = p::PredictionModel::ConstantVelocityRaw;
    const auto passPrediction = p::PredictWorld(pass,{},passPredictionConfig);
    p::TrajectoryConfig passTrajectoryConfig;
    passTrajectoryConfig.desiredSpeedMps = 8.f;
    passTrajectoryConfig.wOpposingLane = .8f;
    const auto eitherSide = p::PlanDriving(pass,passPrediction,cfg,passTrajectoryConfig);
    assert(eitherSide.Selected() && eitherSide.Selected()->feasibility.Feasible() &&
           eitherSide.Selected()->trajectory.pathId.family==p::PathFamily::Bypass &&
           std::abs(eitherSide.Selected()->trajectory.lateralOffsetM)>3.f);
    pass.objects.push_back(wall); // only the opposing side is available
    const auto passPlan = p::PlanDriving(pass,passPrediction,cfg,passTrajectoryConfig);
    assert(passPlan.Selected() &&
           passPlan.Selected()->trajectory.pathId.family==p::PathFamily::Bypass &&
           passPlan.Selected()->trajectory.lateralOffsetM < -3.f);
    pass.objects.clear();

    // At full preview the first car needs an early dodge. Short, occupied
    // shifts must not displace a clear pass that stays out through the queue.
    cfg.minPreviewM=cfg.maxPreviewM=cfg.localPreviewM=60;
    cfg.roadsideM=6.5f;
    cfg.roadsideCandidateOffsetM=2.f;
    pass.road.waypoints[1].position.y=65;
    pass.vehicles.clear();
    for (float y : {11.5f,26.f,42.f,58.f}) {
        blockedLane.motion.pose.position.y=y;
        pass.vehicles.push_back(blockedLane);
    }
    const auto queue=p::GenerateLocalPaths(pass,cfg);
    for (const auto& path : queue)
        if (path.id.family==p::PathFamily::Bypass) assert(!path.trafficOverlap);
    assert(std::any_of(queue.begin(),queue.end(),[](const auto& path) {
        return path.id.family==p::PathFamily::Bypass && path.id.maneuver>0 &&
               !path.trafficOverlap && path.points.back().position.x<-3.f;
    }));

    // Already passing: continuing straight has zero lateral variation.
    pass.vehicles.clear();
    pass.ego.motion.pose.position.x=-3.5f;
    const auto alongside=p::GenerateLocalPaths(pass,cfg);
    assert(std::any_of(alongside.begin(),alongside.end(),[](const auto& path) {
        return path.id.family==p::PathFamily::Bypass && path.id.maneuver==1 &&
               std::abs(path.points.back().position.x+3.5f)<.01f;
    }));
    blockedLane.motion.pose.position={-3.5f,12,0};
    pass.vehicles.push_back(blockedLane);
    const auto opposing=p::BuildLattice(pass,cfg);
    assert(std::any_of(opposing.nodes.begin(),opposing.nodes.end(),[](auto n) {
        return n.status==0 && n.point.x<-2.35f; // gap beyond the opposing blocker, relative to ego
    }));

    // Several lane guides plus the left gap used to exhaust the layer budget.
    pass.ego.motion.pose.position.x=0;
    auto& lanes=*pass.road.waypoints[0].exits[0].lanes;
    for (int i=1;i<=3;++i) lanes.push_back({i,1,{3.5f*i,25},3.5f*i});
    pass.vehicles[0].motion.pose.position.x=0;
    blockedLane.motion.pose.position.x=10.5f;
    pass.vehicles.push_back(blockedLane);
    const auto crowded=p::BuildLattice(pass,cfg);
    assert(std::any_of(crowded.nodes.begin(),crowded.nodes.end(),[](auto n) {
        return n.status==0 && n.point.x>4 && n.point.x<6.5f;
    }));
    assert(std::any_of(crowded.nodes.begin(),crowded.nodes.end(),[](auto n) {
        return n.status==0 && n.point.x>13;
    }));
}

void TestLatticeClearance() {
    namespace p = askride::planning;
    p::WorldSnapshot w;
    w.ego.profile.bounds=p::Bounds{{-1,-2,-1},{1,2,1}};
    w.ego.profile.wheelbaseM=3;
    w.ego.profile.steeringLockRad=.52f;
    BuildLiveRoadAhead(w,{{-1.75f,0,0,1.75f,1,1},{-1.75f,60,0}},1,1,0,60);
    p::GenerationConfig cfg;
    cfg.minPreviewM=cfg.maxPreviewM=42;
    w.vehicles={w.ego,w.ego};
    auto placeGap = [&](float left,float right) {
        w.vehicles[0].motion.pose.position={left-2.35f,12.8f,0};
        w.vehicles[1].motion.pose.position={right+2.35f,12.8f,0};
        return p::BuildLattice(w,cfg);
    };
    // Keep the blocked Follow/Stop anchor AND a narrow clear bypass beside it.
    const auto tight=placeGap(.2f,.4f);
    assert(tight.nodes[1].point.x==0 && tight.nodes[1].status==1);
    assert(std::any_of(tight.paths.begin(),tight.paths.end(),[](const auto& path) {
        return path.id.family==p::PathFamily::Bypass && !path.trafficOverlap &&
               std::abs(path.lateralOffsetM-.3f)<.01f;
    }));
    // The opposing guide at -3.5 is first occupied, then clear with less room
    // than the -3.8 gap center. Both cases should update the existing node.
    cfg.minPreviewM=cfg.maxPreviewM=12; // isolate the first connection
    cfg.allowOccupiedBypass=true;
    for (float halfWidth : {.1f,.35f}) {
        const auto gap=placeGap(-3.8f-halfWidth,-3.8f+halfWidth);
        assert(gap.nodes[2].status==0 && std::abs(gap.nodes[2].point.x+3.8f)<.01f);
        assert(std::any_of(gap.paths.begin(),gap.paths.end(),[](const auto& path) {
            return path.id.family==p::PathFamily::Bypass && std::abs(path.lateralOffsetM+3.8f)<.01f;
        }));
    }
}

void TestTrafficOnGrades() {
    namespace p = askride::planning;
    for (float rise : {-18.f, 18.f}) {
        p::WorldSnapshot w;
        w.coverage.vehiclesM=70.f;
        w.ego.motion.pose.position={0,0,1};
        const std::vector<drive::RoadPoint> route{{0,0,0},{0,60,rise},{0,90,rise}};
        const p::Vec3 ahead{0,40,1+rise*2/3};
        assert(!LiveVehicleInRange(w,route,ahead)); // no route match yet
        assert(LiveVehicleInRange(w,route,{0,-10,1}));
        BuildLiveRoadAhead(w,route,1,1,0,90);
        assert(LiveVehicleInRange(w,route,ahead));
        assert(!LiveVehicleInRange(w,route,{0,40,ahead.z+6})); // separate deck
        assert(!LiveVehicleInRange(w,route,{0,71,1+rise}));
        assert(!LiveVehicleInRange(w,route,{30,40,ahead.z}));

        p::CandidatePath path;
        path.points={{{0,0,1},0,0,0},{{0,60,1+rise},0,0,60}};
        auto hasFollow = [&](float z) {
            p::WorldPrediction prediction;
            auto& actor=prediction.actors.emplace_back();
            actor.bounds={{-1,-2,-1},{1,2,1}};
            actor.modes.emplace_back().samples.push_back({0,{0,40,z}});
            const auto trajectories=p::GenerateTrajectories(w,prediction,{path},{});
            return std::any_of(trajectories.begin(),trajectories.end(),[](const auto& t) {
                return t.profile==p::SpeedProfileKind::Follow;
            });
        };
        assert(hasFollow(ahead.z));
        assert(!hasFollow(1.f)); // level with ego but far above/below the path

        // The first sample used to have post-step XY and half-step Z.
        // Check a braking rollout at the same clock instant on both slopes.
        w.ego.motion.velocityMps.y=20.f;
        p::TrajectoryConfig cfg;
        cfg.desiredSpeedMps=5.f;
        cfg.comfortBrakeMps2=9.5f;
        auto physics=p::AdmiralAxlePhysics();
        const auto trajectory=p::GenerateTrajectories(w,{}, {path},cfg,physics).front();
        const auto& first=trajectory.samples[1];
        assert(std::abs(first.position.z-1.f-first.position.y*rise/60.f)<.001f);
        assert(std::abs(first.speedMps-19.05f)<.03f);
        assert((first.brake>.28f)==(rise<0));
        p::DrivingPlan plan;
        plan.selectedIndex=0;
        plan.candidates.push_back({trajectory});
        auto follow=p::FollowPlan(w.ego,plan,0,rise/60.f,{},physics);
        assert((follow.control.brake>.28)==(rise<0));
    }
}

void TestInitialClearanceRecovery() {
    namespace p = askride::planning;
    p::WorldSnapshot w;
    w.ego.profile.bounds=p::Bounds{{-1,-2,-1},{1,2,1}};
    w.ego.profile.wheelbaseM=3.f;
    w.ego.profile.steeringLockRad=.52f;
    auto& obstacle=w.objects.emplace_back();
    obstacle.collisionEnabled=true;
    auto& parts=obstacle.solids.emplace();
    // Pole on the right, two centimetres from the rear quarter.
    parts.push_back({{1.12f,-1,0},{.1f,.1f,2},0});
    p::TrajectoryConfig cfg;
    cfg.hardPredictedCollisions=false;
    auto physics=p::AdmiralAxlePhysics();
    auto plan = [&](uint32_t time, const p::DrivingPlan* prev, const p::WorldPrediction& actors={}) {
        w.gameMs=time;
        return p::PlanDriving(w,actors,{},cfg,physics,prev);
    };
    auto stalled=plan(1000,nullptr);
    assert(stalled.status==p::PlanStatus::FallbackMinimumViolation);
    assert(plan(1499,&stalled).status!=p::PlanStatus::FeasibleOptimal);
    auto launch=plan(1500,&stalled);
    assert(launch.status==p::PlanStatus::FeasibleOptimal && launch.recovery);
    assert(launch.recovery->closeParts.size()==1);
    assert(std::abs(launch.Selected()->feasibility.minStaticClearanceM-.02f)<.0003f);
    for (const auto& s : launch.Selected()->trajectory.samples)
        assert(s.speedMps>=0 && s.speedMps<=4.f);
    w.ego.motion.velocityMps.y=1.f;
    w.ego.motion.pose.position.y=.4f;
    assert(plan(1600,&stalled).status!=p::PlanStatus::FeasibleOptimal);
    auto rolling=plan(1600,&launch);
    assert(rolling.status==p::PlanStatus::FeasibleOptimal && rolling.recovery);
    assert(std::abs(rolling.recovery->travelledM-.4f)<.001f);
    w.ego.motion.pose.position.x=.005f; // loss of clearance must not reset the baseline
    assert(plan(1700,&rolling).status!=p::PlanStatus::FeasibleOptimal);
    w.ego.motion.pose.position={0,2,0};
    auto clear=plan(1800,&rolling);
    assert(clear.status==p::PlanStatus::FeasibleOptimal && !clear.recovery);
    w.ego.motion={};

    // No exemption for another part of the same model, or a predicted actor.
    parts.push_back({{0,3,0},{5,.1f,2},0});
    assert(plan(1500,&stalled).status!=p::PlanStatus::FeasibleOptimal);
    parts.pop_back();
    p::WorldPrediction prediction;
    auto& actor=prediction.actors.emplace_back();
    actor.kind=p::ActorKind::Pedestrian;
    actor.bounds={{-.35f,-.35f,-1},{.35f,.35f,1}};
    actor.modes.emplace_back().samples.push_back({0,{0,3,0}});
    assert(plan(1500,&stalled,prediction).status!=p::PlanStatus::FeasibleOptimal);
    parts.front().center={1.09f,-1,0}; // starts in contact
    assert(plan(1500,&stalled).status!=p::PlanStatus::FeasibleOptimal);
    parts.front().center={0,2.12f,0}; // would move closer
    assert(plan(1500,&stalled).status!=p::PlanStatus::FeasibleOptimal);

    // The guardrail ends 1.25 m ahead, so the rear clears it after ~3.45 m.
    parts.front()={{1.12f,-1.75f,0},{.1f,3,2},0};
    assert(plan(1500,&stalled).status!=p::PlanStatus::FeasibleOptimal);
    cfg.clearanceRecoveryM=ParseConfigText("[Planner]\nClearanceRecoveryMeters=4\n").planner.clearanceRecoveryM;
    assert(cfg.clearanceRecoveryM==4.f);
    assert(plan(1500,&stalled).status==p::PlanStatus::FeasibleOptimal);
    cfg.clearanceRecoveryM=0;
    assert(plan(1500,&stalled).status!=p::PlanStatus::FeasibleOptimal);
}

void TestCliffCollision() {
    namespace p = askride::planning;
    p::Pose pose;
    pose.position={100,0,0};
    pose.right={0,1,0};
    pose.forward={-1,0,0};
    const p::Bounds chunk{{-10,-80,-10},{10,80,10}};
    assert(p::geometry::BoundsInRange(pose,chunk,{0,0,0},60));
    assert(!p::geometry::BoundsInRange(pose,chunk,{0,90,0},60));
    assert(!p::geometry::BoundsInRange(pose,chunk,{0,0,70},60));

    // countryw_10.col, model 17078 face 640. Its foot is beneath the
    // uphill road, and the top corner must remain a real obstacle.
    p::WorldSnapshot w;
    w.ego.profile.bounds=p::Bounds{{-1.205f,-2.95f,-.85f},{1.2f,2.59f,.884f}};
    auto& cliff=w.objects.emplace_back();
    cliff.collisionEnabled=true;
    cliff.pose.position={-1696.84375f,-748.0078125f,39.453125f};
    auto& parts=cliff.solids.emplace();
    const std::array<p::Vec3,3> face{{
        {-30.53125f,20.84375f,-6.671875f},
        {-38.8515625f,16.109375f,-18.9453125f},
        {-34.3828125f,22.46875f,-18.9453125f}}};
    p::geometry::WallParts(face,[&](auto part){ parts.push_back(part); });
    assert(parts.size()==10);
    float z=face[0].z;
    for (const auto& part : parts) {
        assert(part.half.z<=1 && std::abs(part.center.z+part.half.z-z)<.0001f);
        if (z>face[0].z-2) assert(part.half.z<=.25f);
        z=part.center.z-part.half.z;
    }
    assert(std::abs(z-face[1].z)<.0001f);
    auto blocked = [&](p::Vec3 pos, float heading=-2.5f) {
        w.ego.motion.pose.position=pos;
        p::CandidateTrajectory t;
        t.samples={{0,pos,heading},{.1f,pos,heading}};
        return p::EvaluateTrajectories(w,{}, {t},{}).Selected()->feasibility.violations & p::kInfeasibleStatic;
    };
    assert(!blocked({-1738.19f,-727.63f,31.8f}));
    assert(blocked({-1727.375f,-727.1640625f,32.78125f}));

    // Face 338 appears earlier with bounds-based discovery. A single
    // 2 m crest band would span almost the whole 22 m uphill edge.
    parts.clear();
    p::geometry::WallParts({{{-48.5390625f,26.6953125f,-20.9765625f},
                             {-54.234375f,17.6875f,-10.3203125f},
                             {-47.875f,38.3828125f,-12.375f}}},
                           [&](auto part){ parts.push_back(part); });
    assert(!blocked({-1748.35f,-714.51f,29.47f},-2.55f));
    assert(blocked({-1751.078125f,-730.3203125f,29.1328125f}));
}

void TestUphillLampPass() {
    namespace p = askride::planning;
    // Both triangles of the roadsSFSE39 curb rise 2.44 m along the road.
    // Check the 15 cm lip across it, and keep a real wall on the same grade.
    const p::Vec3 a{0,0,0}, b{0,20,2.4375f};
    for (float height : {.1484375f,1.f}) {
        const p::Vec3 c{-.0078125f,0,height}, d{-.0078125f,20,b.z+height};
        int parts=0;
        p::geometry::WallParts({c,a,b},[&](auto){ ++parts; });
        p::geometry::WallParts({b,d,c},[&](auto){ ++parts; });
        assert(parts==(height==1.f ? 2 : 0));
    }

    // Right pass already underway. The lamp base is on the uphill deck,
    // even though the model origin is over five metres above the car.
    p::WorldSnapshot w;
    w.ego.profile.bounds=p::Bounds{{-1.205f,-2.95f,-.82f},{1.2f,2.59f,.88f}};
    w.ego.profile.wheelbaseM=3.49f;
    w.ego.profile.steeringLockRad=.61f;
    w.ego.motion.pose.position.x=2.38f;
    w.ego.motion.pose.headingRad=-.156f;
    w.ego.steerRad=.068f;
    BuildLiveRoadAhead(w,{{-2.68f,0,0,2.68f,1,1},{-2.68f,60,7.2f}},1,1,0,60);
    auto& lamp=w.objects.emplace_back();
    lamp.collisionEnabled=true;
    lamp.pose.position={1.64f,12.7f,5.1f};
    lamp.solids=std::vector<p::SolidPart>{{{1.125f,0,-.8f},{.28f,.28f,3.8f},0}};
    auto& lead=w.vehicles.emplace_back(w.ego);
    lead.motion.pose.position={.56f,10,1.2f};
    p::GenerationConfig cfg;
    cfg.minPreviewM=42;
    cfg.clearanceM=.18f;
    cfg.roadsideM=6.5f;
    cfg.roadsideCandidateOffsetM=2;
    cfg.allowOccupiedBypass=true;
    const auto lattice=p::BuildLattice(w,cfg);
    assert(lattice.obstacles.size()==1);
    bool near=false, wide=false;
    for (const auto& path : lattice.paths) {
        if (path.id.family!=p::PathFamily::Bypass || path.id.maneuver>=0) continue;
        const auto first=std::find_if(path.points.begin(),path.points.end(),[&](const auto& point) {
            return point.position.y>=lattice.nodes[1].point.y;
        });
        assert(first!=path.points.end());
        near |= first->position.x>5 && first->position.x<5.8f;
        wide |= first->position.x>6.3f;
    }
    assert(near && wide);
}

void TestLiveOvertake() {
    namespace p = askride::planning;
    p::WorldSnapshot w;
    w.ego.profile.bounds=p::Bounds{{-1.14f,-2.93f,-1},{1.15f,2.61f,1}};
    w.ego.profile.wheelbaseM=3.48f;
    w.ego.profile.steeringLockRad=.5236f;
    w.ego.motion.pose.position.x=2.1f;
    w.ego.motion.velocityMps.y=32.f;
    BuildLiveRoadAhead(w,{{0,0,0,2.1f,1,2},{0,80,0,2.1f,2,0},{0,120,0}},1,1,0,120);
    const auto road=p::geometry::Corridor(w.road,w.ego.motion.pose.position,120);
    assert(road.size()==2 && road[0].lanes.size()==1 && road[0].opposingLanes.size()==2);
    assert(std::abs(road[0].opposingLanes[0].anchor.x+4.2f)<.01f);
    assert(std::abs(road[0].opposingLanes[1].anchor.x+8.4f)<.01f);
    assert(road[1].lanes.size()==2 && road[1].opposingLanes.empty());

    p::GenerationConfig cfg;
    cfg.localPreviewM=56;
    cfg.roadsideM=6.5f;
    cfg.clearanceM=.18f;
    const auto open=p::BuildLattice(w,cfg);
    assert(std::count_if(open.edges.begin(),open.edges.end(),[&](auto e) {
        return e.from==0 && e.status==0 && std::abs(open.nodes[e.to].point.x+4.2f)<.01f;
    })==4);
    // At 10.5 m/s² lateral acceleration, the three long shifts support
    // roughly 18, 27 and 37 m/s respectively.
    for (float speed : {18.f,27.f,37.f})
        assert(std::any_of(open.paths.begin(),open.paths.end(),[&](const auto& path) {
            return path.id.family==p::PathFamily::Bypass &&
                   std::abs(std::sqrt(10.5f/path.maxAbsCurvaturePerM)-speed)<1.f;
        }));

    auto wide=w;
    BuildLiveRoadAhead(wide,{{0,0,0,2.1f,2,1},{0,80,0}},1,1,0,80);
    const auto options=p::BuildLattice(wide,cfg);
    for (int sign : {1,-1}) {
        int count=0;
        bool immediate=false, smooth=false, reconnect=false;
        for (const auto& path : options.paths) {
            if (path.id.family!=p::PathFamily::Bypass || sign*path.id.maneuver<=0) continue;
            ++count;
            assert(sign*path.id.maneuver==count);
            const auto first=std::find_if(path.points.begin(),path.points.end(),[&](const auto& point) {
                return point.position.y>=options.nodes[1].point.y;
            });
            assert(first!=path.points.end());
            immediate |= std::abs(first->position.x-2.1f)>=.4f;
            smooth |= path.maxAbsCurvaturePerM<.008f;
            reconnect |= std::abs(path.points.back().position.x-2.1f)<.8f;
        }
        assert(count==5 && immediate && smooth && reconnect);
    }

    // The full-length shift must survive pruning and reach speed planning
    // even with a car ahead and shorter roadside offsets competing for slots.
    cfg.roadsideCandidateOffsetM=2;
    auto lead=w.ego;
    lead.motion.pose.position.y=46;
    lead.motion.velocityMps={};
    w.vehicles.push_back(lead);
    p::TrajectoryConfig tc;
    tc.model=p::TrajectoryModel::KinematicEnvelope;
    tc.desiredSpeedMps=45;
    tc.comfortLatAccelMps2=10.5f;
    const auto plan=p::PlanDriving(w,p::PredictWorld(w,{}),cfg,tc);
    assert(std::any_of(plan.candidates.begin(),plan.candidates.end(),[](const auto& candidate) {
        const auto& t=candidate.trajectory;
        return t.profile==p::SpeedProfileKind::Cruise && t.pathId.family==p::PathFamily::Bypass &&
               std::abs(t.lateralOffsetM+4.2f)<.01f && !t.samples.empty() &&
               std::all_of(t.samples.begin(),t.samples.end(),[](auto s){return s.speedMps>=32.f;});
    }));

    // A flat direct curve cannot skip through a crest on the GPS route.
    w.vehicles.clear();
    BuildLiveRoadAhead(w,{{0,0,0,2.1f},{0,12,4,2.1f},{0,80,0}},1,2,0,80);
    const auto hill=p::BuildLattice(w,cfg);
    assert(!hill.paths.empty());
    for (auto e : hill.edges)
        if (e.from==0 && e.status==0) assert(hill.nodes[e.to].point.y<20);
}

void TestSplinePaths() {
    namespace p = askride::planning;
    p::PathGenerator generate = p::GenerateSplinePaths;
    p::WorldSnapshot world;
    p::GenerationConfig cfg;
    assert(generate(world, cfg).empty());
    world.ego.motion.pose.position = {2, 5, 1};
    world.ego.profile.wheelbaseM = 3;
    world.ego.steerRad = .12f;
    world.road.match = p::RoadMatch{9, {0, 5, 0}, .125f, 2, 2, 1};
    world.road.waypoints.resize(2);
    auto& a = world.road.waypoints[0];
    auto& b = world.road.waypoints[1];
    b.nodeId = 2;
    b.position = {0, 40, 0};
    a.exits.push_back({2, b.position, 1, 40});
    assert(generate(world, cfg).empty());
    auto& lanes = a.exits.front().lanes.emplace();
    lanes.push_back({0, -1, {-2, 20}, -2});
    assert(generate(world, cfg).empty());
    lanes.push_back({1, 1, {7, 17}, 7});
    lanes.push_back({0, 1, {2, 17}, 2});
    const auto paths = generate(world, cfg);
    assert(paths.size() == 18);
    assert(lanes[0].direction == -1 && lanes[1].index == 1); // caller's order preserved
    for (const auto& path : paths) {
        const auto& start = path.points.front();
        assert(start.position.x == 2 && start.position.y == 5 && start.position.z == 1);
        assert(start.distanceM == 0 && start.headingRad == 0);
        assert(std::abs(start.curvaturePerM - std::tan(.12f) / 3) < 1e-6f);
        const auto& end = path.points.back();
        assert(std::abs(end.position.x - (2 + 5 * path.id.lane + path.lateralOffsetM)) < .001f);
        assert(std::abs(end.position.y - 35) < .001f && std::abs(end.headingRad) < .001f);
        assert(path.LengthM() >= 29.99f);
        for (size_t i = 1; i < path.points.size(); ++i) {
            const auto& point = path.points[i];
            assert(std::isfinite(point.curvaturePerM) && std::abs(point.curvaturePerM) <= path.maxAbsCurvaturePerM);
            float ds = point.distanceM - path.points[i-1].distanceM;
            assert(ds > 0 && ds <= cfg.spacingM + .001f);
        }
    }

    p::GenerationConfig alternate;
    alternate.spacingM = .25f;
    alternate.lateralStepM = .5f;
    const auto changed = generate(world, alternate);
    assert(changed.front().points.size() > paths.front().points.size());
    assert(changed.front().lateralOffsetM == -.5f);
    world.frame = 99;
    world.vehicles.push_back(world.ego); // generation is independent of collisions
    const auto repeated = generate(world, cfg);
    assert(repeated.size() == paths.size());
    for (size_t i = 0; i < paths.size(); ++i) {
        assert(repeated[i].id == paths[i].id && repeated[i].points.size() == paths[i].points.size());
        for (size_t j = 0; j < paths[i].points.size(); ++j) {
            const auto& u = paths[i].points[j];
            const auto& v = repeated[i].points[j];
            assert(u.position.x == v.position.x && u.position.y == v.position.y && u.position.z == v.position.z);
            assert(u.headingRad == v.headingRad && u.curvaturePerM == v.curvaturePerM && u.distanceM == v.distanceM);
        }
    }

    world.road.match->fraction = .875f;
    world.ego.motion.pose.position.y = 35;
    assert(generate(world, cfg).size() == 6); // only one distinct join per lane and offset
    world.road.match->fraction = 1;
    assert(generate(world, cfg).empty());
    // At the node the two lanes merge into a single elevated westbound lane.
    b.exits.push_back({3, {-40, 40, 4}, 2, 40, p::Vec2{-1, 0}, std::vector<p::Lane>{{0, 1, {-20, 42}, 2}}});
    world.road.waypoints.push_back({3, {-40, 40, 4}});
    world.ego.motion.pose.position.y = 40;
    world.ego.profile.wheelbaseM.reset();
    const auto turn = generate(world, cfg);
    assert(turn.size() == 9);
    for (const auto& path : turn) {
        assert(path.points.front().curvaturePerM == 0);
        const auto& end = path.points.back();
        assert(std::abs(end.position.x + 30) < .001f && std::abs(end.position.z - 4) < .001f);
        assert(std::abs(end.headingRad - 1.570796f) < .001f);
    }
    cfg.spacingM = 0;
    assert(generate(world, cfg).empty());
}

void TestWorldPrediction() {
    namespace p = askride::planning;
    auto makeCar = [](int handle, float x, float y, float hdg, float vx, float vy, int status, bool driver) {
        p::Vehicle v;
        v.handle = handle;
        v.profile.modelId = 445;
        v.profile.bounds = p::Bounds{{-1.0f, -2.5f, -0.8f}, {1.0f, 2.5f, 0.9f}};
        v.profile.wheelbaseM = 2.8f;
        v.motion.pose.position = {x, y, 5.0f};
        v.motion.pose.headingRad = hdg;
        v.motion.velocityMps = {vx, vy, 0.f};
        v.status = status;
        v.hasDriver = driver;
        return v;
    };

    // 1. Purity, determinism, STATUS_SIMPLE scaling vs STATUS_PHYSICS, and parked vs rolling driverless.
    p::WorldSnapshot w0;
    w0.frame = 10;
    w0.elapsedMs = 1000;
    w0.ego = makeCar(1, 0, 0, 0, 0, 0, 3, true);
    w0.vehicles.push_back(makeCar(10, 2.7f, 10.f, 0.f, 0.f, 10.f, 2, true));  // STATUS_SIMPLE
    w0.vehicles.push_back(makeCar(11, -2.7f, 10.f, 0.f, 0.f, 10.f, 3, true)); // STATUS_PHYSICS
    w0.vehicles.push_back(makeCar(12, 8.f, 5.f, 0.f, 0.f, 0.f, 4, false));    // parked
    w0.vehicles.push_back(makeCar(13, 12.f, 5.f, 0.f, 0.f, 4.f, 4, false));   // rolling driverless
    p::Pedestrian ped;
    ped.handle = 10; // same handle as vehicle 10, separate pool
    ped.model.modelId = 7;
    ped.motion.pose.position = {6.f, 8.f, 5.f};
    ped.motion.velocityMps = {0.f, 1.5f, 0.f};
    w0.pedestrians.push_back(ped);

    p::PredictionConfig cfg;
    cfg.model = p::PredictionModel::ConstantVelocityCalibrated;
    cfg.horizonSec = 2.0f;
    cfg.dtSec = 0.2f;
    auto predA = p::PredictWorld(w0, {}, cfg);
    auto predB = p::PredictWorld(w0, {}, cfg);
    assert(predA.actors.size() == 5 && predB.actors.size() == 5);
    // Bit-exact determinism
    assert(predA.actors[0].modes[0].samples.back().position.y ==
           predB.actors[0].modes[0].samples.back().position.y);
    // STATUS_SIMPLE calibrated ~1.195x vs STATUS_PHYSICS 1.0x
    assert(std::abs(predA.actors[0].modes[0].samples.back().position.y - (10.f + 20.f * cfg.statusSimpleSpeedScale)) < 0.05f);
    assert(std::abs(predA.actors[1].modes[0].samples.back().position.y - 30.f) < 0.05f);
    // Parked stays fixed; rolling driverless moves forward
    assert((predA.actors[2].modes[0].flags & p::kPredParked) != 0);
    assert(std::abs(predA.actors[2].modes[0].samples.back().position.y - 5.f) < 0.01f);
    assert((predA.actors[3].modes[0].flags & p::kPredParked) == 0);
    assert(predA.actors[3].modes[0].samples.back().position.y > 10.f);
    // Pedestrian moves at 1.5 m/s CV
    assert(predA.actors[4].kind == p::ActorKind::Pedestrian);
    assert(std::abs(predA.actors[4].modes[0].samples.back().position.y - 11.f) < 0.05f);

    // 2. Road-guided 90-degree left turn from North link to West link + stale-hint rejection.
    p::WorldSnapshot wTurn;
    wTurn.frame = 20;
    wTurn.elapsedMs = 2000;
    wTurn.ego = makeCar(1, 0, 0, 0, 0, 0, 3, true);
    auto turner = makeCar(20, 2.7f, 0.f, 0.f, 0.f, 10.f, 3, true);
    // Link 100 goes North (+Y) along x=0 (1 fwd, 1 opp => lane 0 at x=+2.7)
    // Link 101 goes West (-X) along y=20 (1 fwd, 1 opp => right of West is North => lane 0 at y=22.7)
    turner.autopilotHints.push_back({100, 0, p::Vec2{0.f, 5.f}, p::Vec2{0.f, 1.f}, 1, 1, 0.f});
    turner.autopilotHints.push_back({101, 0, p::Vec2{-15.f, 20.f}, p::Vec2{-1.f, 0.f}, 1, 1, 0.f});
    auto stale = makeCar(21, 30.f, 0.f, 0.f, 0.f, 10.f, 3, true);
    stale.autopilotHints = turner.autopilotHints; // 27 m off lane -> must be rejected as stale!
    wTurn.vehicles.push_back(turner);
    wTurn.vehicles.push_back(stale);

    cfg.model = p::PredictionModel::RoadGuided;
    cfg.horizonSec = 4.0f;
    auto turnPred = p::PredictWorld(wTurn, {}, cfg);
    const auto& tm = turnPred.actors[0].modes[0];
    assert((tm.flags & (p::kPredHintCurrent | p::kPredHintNext | p::kPredTurning)) ==
           (p::kPredHintCurrent | p::kPredHintNext | p::kPredTurning));
    auto endTurn = p::InterpolateMode(tm, 3.5f);
    assert(endTurn.position.x < -2.0f && std::abs(endTurn.headingRad - 1.570796f) < 0.25f);
    // Stale hint rejected -> continues straight North kinematically
    const auto& sm = turnPred.actors[1].modes[0];
    assert((sm.flags & p::kPredHintCurrent) == 0);
    assert(std::abs(sm.samples.back().position.x - 30.f) < 0.5f && sm.samples.back().position.y > 35.f);

    // 3. Lead-vehicle headway cap stops trailing car behind stopped blocker in same lane,
    //    but ignores car in adjacent lane.
    p::WorldSnapshot wQueue;
    wQueue.frame = 30;
    wQueue.elapsedMs = 3000;
    wQueue.ego = makeCar(1, -20.f, 0.f, 0.f, 0.f, 0.f, 3, true);
    auto trailer = makeCar(30, 2.7f, 0.f, 0.f, 0.f, 12.f, 3, true);
    trailer.autopilotHints.push_back({200, 0, p::Vec2{0.f, 15.f}, p::Vec2{0.f, 1.f}, 1, 1, 0.f});
    auto blocker = makeCar(31, 2.7f, 18.f, 0.f, 0.f, 0.f, 3, true);
    auto sideCar = makeCar(32, 8.1f, 18.f, 0.f, 0.f, 0.f, 3, true);
    wQueue.vehicles.push_back(trailer);
    wQueue.vehicles.push_back(blocker);
    wQueue.vehicles.push_back(sideCar);

    auto qPred = p::PredictWorld(wQueue, {}, cfg);
    assert((qPred.actors[0].modes[0].flags & p::kPredLeadCapped) != 0);
    assert(qPred.actors[0].modes[0].samples.back().position.y < 14.0f);

    // Remove blocker -> sideCar alone must NOT cap trailer
    wQueue.vehicles.erase(wQueue.vehicles.begin() + 1);
    auto freePred = p::PredictWorld(wQueue, {}, cfg);
    assert((freePred.actors[0].modes[0].flags & p::kPredLeadCapped) == 0);
    assert(freePred.actors[0].modes[0].samples.back().position.y > 40.f);

    // 4. InterpolateMode wraps heading across +/-pi cleanly.
    p::PredictedMode wrapMode;
    wrapMode.samples.push_back({0.f, {0, 0, 0}, 3.0f, 5.f, 0.f, 0.f, 0.f});
    wrapMode.samples.push_back({1.f, {0, 5, 0}, -3.0f, 5.f, 1.f, 0.5f, 0.2f});
    auto mid = p::InterpolateMode(wrapMode, 0.5f);
    assert(std::abs(std::abs(mid.headingRad) - 3.1415926f) < 0.02f);
    assert(std::abs(mid.sigmaLongM - 0.5f) < 1e-4f);
}

void TestTrajectoryPlanning() {
    namespace p = askride::planning;
    auto makeStraightRoad = []() {
        p::RoadAhead road;
        road.routeVersion = 1;
        road.revision = 1;
        road.match = p::RoadMatch{0, {0, 0, 0}, 0.f, 0.f, 0.f, 0.f};
        road.availableM = 120.f;
        road.truncated = true;
        for (int i = 0; i < 4; ++i) {
            p::Waypoint wp;
            wp.nodeId = static_cast<uint32_t>(i + 1);
            wp.position = {0.f, static_cast<float>(i * 40), 0.f};
            if (i < 3) {
                p::RoadLink link;
                link.destinationId = static_cast<uint32_t>(i + 2);
                link.end = {0.f, static_cast<float>((i + 1) * 40), 0.f};
                link.linkId = i + 1;
                link.lengthM = 40.f;
                link.direction = p::Vec2{0.f, 1.f};
                link.lanes = std::vector<p::Lane>{
                    {0, 1, {0.f, static_cast<float>(i * 40 + 20)}, 0.f},
                };
                wp.exits.push_back(link);
            }
            road.waypoints.push_back(wp);
        }
        return road;
    };

    p::WorldSnapshot w;
    w.frame = 1;
    w.gameMs = 1000;
    w.elapsedMs = 1000;
    w.ego.handle = 1;
    w.ego.profile.modelId = 445;
    w.ego.profile.bounds = p::Bounds{{-1.14f, -2.93f, -0.99f}, {1.15f, 2.61f, 0.87f}};
    w.ego.profile.wheelbaseM = 3.48f;
    w.ego.profile.steeringLockRad = 0.5236f;
    w.ego.profile.rearAxleYM = -1.74f;
    w.ego.motion.pose.position = {0.f, 0.f, 0.f};
    w.ego.motion.pose.headingRad = 0.f;
    w.ego.motion.velocityMps = {0.f, 12.f, 0.f};
    w.ego.hasDriver = true;
    w.ego.status = 3;
    w.road = makeStraightRoad();

    // Crossing car starts at x=+20, y=+25 moving West at 10 m/s -> crosses x=0, y=25 at t=2.0 s!
    p::Vehicle crosser;
    crosser.handle = 99;
    crosser.profile.modelId = 445;
    crosser.profile.bounds = p::Bounds{{-1.0f, -2.4f, -0.8f}, {1.0f, 2.4f, 0.9f}};
    crosser.motion.pose.position = {20.f, 25.f, 0.f};
    crosser.motion.pose.headingRad = 1.5707963f; // facing West (-X)
    crosser.motion.velocityMps = {-10.f, 0.f, 0.f};
    crosser.hasDriver = true;
    crosser.status = 3;
    w.vehicles.push_back(crosser);

    p::PredictionConfig predCfg;
    predCfg.model = p::PredictionModel::ConstantVelocityRaw;
    predCfg.horizonSec = 4.0f;
    auto pred = p::PredictWorld(w, {}, predCfg);

    p::TrajectoryConfig tCfg;
    tCfg.model = p::TrajectoryModel::AxlesRollout;
    tCfg.horizonSec = 3.5f;
    tCfg.dtSec = 0.10f;
    tCfg.desiredSpeedMps = 12.5f; // reaches y=25 right at t=2.0 s!

    auto planA = p::PlanDriving(w, pred, {}, tCfg);
    auto planB = p::PlanDriving(w, pred, {}, tCfg);
    assert(planA.status == p::PlanStatus::FeasibleOptimal);
    assert(planA.selectedIndex == planB.selectedIndex);
    assert(planA.Selected() != nullptr && planA.Selected()->feasibility.Feasible());

    // Verify center Cruise trajectory was rejected by spatiotemporal check against crosser #99 near t=2.0s!
    bool foundRejectedCruise = false;
    for (const auto& c : planA.candidates) {
        if (c.trajectory.pathId.family == p::PathFamily::Follow &&
            c.trajectory.profile == p::SpeedProfileKind::Cruise) {
            assert((c.feasibility.violations & p::kInfeasibleDynamic) != 0);
            assert(c.feasibility.conflictActorHandle == 99);
            assert(c.feasibility.firstDynamicCollisionS > 1.3f && c.feasibility.firstDynamicCollisionS < 2.6f);
            foundRejectedCruise = true;
        }
    }
    assert(foundRejectedCruise);

    // Soft-collision mode still prefers a clean gap to a graze, and a graze to
    // a deeper overlap. A shallow moving contact can beat stopping outright.
    p::TrajectoryConfig softContactCfg = tCfg;
    softContactCfg.hardPredictedCollisions = false;
    softContactCfg.checkTerminalStop = false;
    softContactCfg.desiredSpeedMps = 8.f;
    softContactCfg.horizonSec = 1.f;
    softContactCfg.wProgress = 6.5f;
    softContactCfg.wSpeed = 2.5f;
    softContactCfg.wDynamicRisk = 2.5f;
    softContactCfg.softDynamicBufferM = 0.55f;
    softContactCfg.dynamicContactPenalty = 8.f;

    auto contactPrediction = [&](float lateralOffset) {
        p::WorldPrediction result;
        result.dtSec = 0.25f;
        result.horizonSec = 1.f;
        p::PredictedActor actor;
        actor.kind = p::ActorKind::Vehicle;
        actor.handle = 123;
        actor.bounds = crosser.profile.bounds.value();
        p::PredictedMode mode;
        mode.probability = 1.f;
        for (int i = 0; i <= 4; ++i) {
            mode.samples.push_back({i * 0.25f, {lateralOffset, 4.f, 0.f}, 0.f, 0.f});
        }
        actor.modes.push_back(std::move(mode));
        result.actors.push_back(std::move(actor));
        return result;
    };
    auto contactCandidate = [](float speedMps, bool stop) {
        p::CandidateTrajectory candidate;
        candidate.profile = stop ? p::SpeedProfileKind::ComfortStop : p::SpeedProfileKind::Cruise;
        candidate.targetSpeedMps = stop ? 0.f : speedMps;
        for (int i = 0; i <= 4; ++i) {
            const float distance = stop ? 0.f : i * 2.f;
            candidate.samples.push_back({i * 0.25f, {0.f, distance, 0.f}, 0.f,
                                         stop ? 0.f : speedMps, 0.f, 0.f, 0.f, 0.f, 0.f, distance});
        }
        return candidate;
    };
    auto evaluateContact = [&](float lateralOffset, p::CandidateTrajectory candidate) {
        return p::EvaluateTrajectories(w, contactPrediction(lateralOffset), {std::move(candidate)},
                                       softContactCfg).candidates.front();
    };
    const auto cleanGap = evaluateContact(5.f, contactCandidate(8.f, false));
    const auto shallowGraze = evaluateContact(2.2f, contactCandidate(8.f, false));
    const auto deepOverlap = evaluateContact(0.f, contactCandidate(8.f, false));
    const auto boxedStop = evaluateContact(2.2f, contactCandidate(0.f, true));
    assert(cleanGap.feasibility.Feasible() && shallowGraze.feasibility.Feasible() &&
           deepOverlap.feasibility.Feasible());
    assert(cleanGap.score.dynamicRiskCost < shallowGraze.score.dynamicRiskCost);
    assert(shallowGraze.score.dynamicRiskCost < deepOverlap.score.dynamicRiskCost);
    assert(shallowGraze.score.totalCost < boxedStop.score.totalCost);

    // Previous-plan revalidation: advance 200 ms along selected trajectory -> PreviousTail emitted & feasible!
    p::WorldSnapshot wNext = w;
    wNext.frame = 2;
    wNext.gameMs = 1200;
    wNext.elapsedMs = 1200;
    const auto& selSamples = planA.Selected()->trajectory.samples;
    wNext.ego.motion.pose.position = selSamples[2].position;
    wNext.ego.motion.pose.headingRad = selSamples[2].headingRad;
    wNext.ego.motion.velocityMps = {0.f, selSamples[2].speedMps, 0.f};
    wNext.vehicles[0].motion.pose.position.x -= 2.0f; // moved 0.2s West
    auto predNext = p::PredictWorld(wNext, {}, predCfg);
    auto planNext = p::PlanDriving(wNext, predNext, {}, tCfg, p::AdmiralAxlePhysics(), &planA);
    bool hasPrevTail = false;
    for (const auto& c : planNext.candidates) {
        if (c.trajectory.profile == p::SpeedProfileKind::PreviousTail) {
            hasPrevTail = true;
            assert(c.feasibility.Feasible());
        }
    }
    assert(hasPrevTail);

    // A lateral disturbance puts the measured car closer to a thin pole.
    // Reusing the old XY samples would report over 1 m clearance.
    auto shifted = wNext;
    shifted.vehicles.clear();
    shifted.ego.motion.pose.position.x += 1.f;
    shifted.ego.motion.velocityMps.y = 11.f;
    p::WorldObject pole;
    pole.collisionEnabled = true;
    pole.pose.position = shifted.ego.motion.pose.position;
    pole.pose.position.x += 1.25f;
    pole.pose.position.y += 2.f;
    pole.solids = std::vector<p::SolidPart>{{{}, {.04f,.04f,2.f}, 0.f}};
    shifted.objects.push_back(pole);
    auto shiftedPlan = p::PlanDriving(shifted, {}, {}, tCfg, p::AdmiralAxlePhysics(), &planA);
    bool audited = false;
    for (const auto& c : shiftedPlan.candidates) {
        if (c.trajectory.profile != p::SpeedProfileKind::PreviousTail) continue;
        const auto& start = c.trajectory.samples.front();
        assert(start.position.x == shifted.ego.motion.pose.position.x);
        assert(std::abs(start.speedMps - 11.f) < .01f);
        assert(c.feasibility.violations & p::kInfeasibleStatic);
        audited = true;
    }
    assert(audited);

    // Both samples miss a pole at the midpoint. The volume swept between
    // them must still invalidate the candidate, even with a coarse timestep.
    auto sweep = w;
    pole.pose.position = {0, 5, 0};
    sweep.objects = {pole};
    p::CandidateTrajectory coarse;
    coarse.samples = {{0.f,{0,0,0}}, {.5f,{0,10,0}}};
    auto swept = p::EvaluateTrajectories(sweep, {}, {coarse}, tCfg);
    assert(swept.Selected()->feasibility.violations & p::kInfeasibleStatic);
    sweep.objects.front().solids = std::vector<p::SolidPart>{};
    sweep.objects.front().model.bounds = p::Bounds{{-10,-10,-1},{10,10,1}};
    assert(p::EvaluateTrajectories(sweep, {}, {coarse}, tCfg).Selected()->feasibility.Feasible());

    // HoldStopped AND launch-from-rest when stationary (v=0):
    // ComfortStop stays at s=0 (zero creep), while Cruise launches cleanly (> 15 m in 3.5 s)!
    p::WorldSnapshot wStopped = w;
    wStopped.vehicles.clear();
    wStopped.ego.motion.velocityMps = {0.f, 0.f, 0.f};
    auto predEmpty = p::PredictWorld(wStopped, {}, predCfg);
    auto planStop = p::PlanDriving(wStopped, predEmpty, {}, tCfg);
    bool foundHold = false, foundLaunch = false;
    for (const auto& c : planStop.candidates) {
        if (c.trajectory.profile == p::SpeedProfileKind::ComfortStop) {
            assert(c.trajectory.samples.back().distanceM < 0.05f);
            assert(c.trajectory.samples.back().speedMps < 0.05f);
            foundHold = true;
        }
        if (c.trajectory.pathId.family == p::PathFamily::Follow &&
            c.trajectory.profile == p::SpeedProfileKind::Cruise) {
            assert(c.trajectory.samples.back().distanceM > 15.0f);
            assert(c.trajectory.samples.back().speedMps > 8.0f);
            foundLaunch = true;
        }
    }
    assert(foundHold && foundLaunch);
    assert(planStop.Selected() != nullptr && planStop.Selected()->trajectory.samples.back().distanceM > 15.0f);

    p::CandidatePath stopOnly;
    stopOnly.id.family = p::PathFamily::Stop;
    stopOnly.points = {{{0,0,0},0,0,0}, {{0,8,0},0,0,8}};
    auto stopping = p::GenerateTrajectories(wStopped, predEmpty, {stopOnly}, tCfg);
    assert(stopping.size() == 2 && stopping[1].profile == p::SpeedProfileKind::EmergencyStop);
    assert(stopping[1].samples.back().distanceM == 0.f);

    // A close stopped vehicle violates the hard margin on every option.
    // Do not accelerate from rest when no departure is feasible.
    auto queue = wStopped;
    auto leader = queue.ego;
    leader.handle = 2;
    leader.motion.pose.position.y = 5.7f;
    queue.vehicles.push_back(leader);
    auto queued = p::PlanDriving(queue, p::PredictWorld(queue, {}, predCfg), {}, tCfg);
    assert(queued.status == p::PlanStatus::FallbackMinimumViolation);
    assert(queued.Selected()->trajectory.profile == p::SpeedProfileKind::EmergencyStop);
    auto command = p::FollowPlan(queue.ego, queued, queue.gameMs, 0.f, {});
    assert(command.control.gas == 0.f && command.control.brake == 1.f);

    // Forward overshoot past guideLine.back() is not lateral error and does not cap progress.
    {
        auto straight = [](float stepM, float speed, p::SpeedProfileKind kind) {
            p::CandidateTrajectory c;
            c.profile = kind;
            c.targetSpeedMps = speed;
            for (int i = 0; i <= 35; ++i) {
                const float d = i * stepM;
                c.samples.push_back({i * 0.1f, {0.f, d, 0.f}, 0.f, speed, 0.f, 0.f, 0.f, 0.f, 0.f, d});
            }
            return c;
        };
        p::TrajectoryConfig oCfg = tCfg;
        oCfg.hardPredictedCollisions = false;
        auto inside = p::EvaluateTrajectories(w, {}, {straight(1.f, 12.f, p::SpeedProfileKind::Cruise)}, oCfg)
                          .candidates.front();
        // 35 steps * 5 m = 175 m: far beyond the end of the route corridor.
        auto beyond = p::EvaluateTrajectories(w, {}, {straight(5.f, 12.f, p::SpeedProfileKind::Cruise)}, oCfg)
                          .candidates.front();
        assert(std::abs(inside.score.laneCost) < 0.05f);
        assert(std::abs(beyond.score.laneCost) < 0.05f);
        assert(beyond.score.progressCost < inside.score.progressCost);

        auto tail = p::EvaluateTrajectories(w, {}, {straight(5.f, 12.f, p::SpeedProfileKind::PreviousTail)}, oCfg)
                        .candidates.front();
        assert((tail.feasibility.violations & p::kInfeasibleTracking) == 0);

        p::TrajectoryConfig opposingCfg = oCfg;
        opposingCfg.wLane = 0.f;
        opposingCfg.wOpposingLane = 1.f;
        p::CandidateTrajectory oncoming;
        oncoming.profile = p::SpeedProfileKind::Cruise;
        oncoming.targetSpeedMps = 8.f;
        for (int i=0;i<=8;++i) {
            float d = static_cast<float>(i);
            oncoming.samples.push_back({i*.1f,{-4.f,d,0.f},0.f,8.f,0.f,0.f,0.f,0.f,0.f,d});
        }
        const auto oncomingScore = p::EvaluateTrajectories(
            w, {}, {std::move(oncoming)}, opposingCfg).candidates.front();
        assert(oncomingScore.score.laneCost > .4f);
    }

    // High desired speed must still offer a ~8 m/s roll-through (no 0.35..stop dead zone).
    {
        p::CandidatePath lane;
        lane.id.family = p::PathFamily::Follow;
        lane.points = {{{0,0,0},0,0,0}, {{0,100,0},0,0,100}};
        p::TrajectoryConfig fast = tCfg;
        fast.desiredSpeedMps = 45.f;
        auto fastTrajs = p::GenerateTrajectories(wStopped, predEmpty, {lane}, fast);
        int rollThrough = 0, at18 = 0;
        for (const auto& t : fastTrajs) {
            if (t.profile != p::SpeedProfileKind::Slow) continue;
            if (std::abs(t.targetSpeedMps - 8.f) < 1e-3f) ++rollThrough;
            if (std::abs(t.targetSpeedMps - 18.f) < 1e-3f) ++at18;
        }
        assert(rollThrough == 1 && at18 == 0);

        // Low desired speed does not get the extra candidate.
        p::TrajectoryConfig slowCfg = tCfg;
        slowCfg.desiredSpeedMps = 20.f;
        int slowCount = 0;
        for (const auto& t : p::GenerateTrajectories(wStopped, predEmpty, {lane}, slowCfg))
            if (t.profile == p::SpeedProfileKind::Slow) ++slowCount;
        assert(slowCount == 1);

        // Crossing traffic makes every >=15 m/s option collide; planner must pick the 8 m/s
        // roll-through rather than ComfortStop / EmergencyStop.
        p::WorldSnapshot wCross = w;
        wCross.vehicles.front().motion.pose.position = {20.f, 30.f, 0.f};
        auto predCross = p::PredictWorld(wCross, {}, predCfg);
        auto crossPlan = p::PlanDriving(wCross, predCross, {}, fast);
        for (const auto& c : crossPlan.candidates) {
            if (c.trajectory.profile != p::SpeedProfileKind::Cruise &&
                c.trajectory.profile != p::SpeedProfileKind::Moderate &&
                c.trajectory.profile != p::SpeedProfileKind::Slow) continue;
            if (c.trajectory.targetSpeedMps >= 15.f) assert(!c.feasibility.Feasible());
        }
        assert(crossPlan.status == p::PlanStatus::FeasibleOptimal);
        const auto* chosen = crossPlan.Selected();
        assert(chosen != nullptr && chosen->trajectory.profile == p::SpeedProfileKind::Slow);
        assert(std::abs(chosen->trajectory.targetSpeedMps - 8.f) < 1e-3f);
    }

    // Axles rollout's cornering speed responds to the configured lateral-accel
    // envelope (the 10 m-radius arc is capped at sqrt(aLat * R)).
    {
        p::CandidatePath arc;
        arc.id.family = p::PathFamily::Follow;
        constexpr float radius = 10.f;
        constexpr float step = .25f;
        for (int i=0;i<=400;++i) {
            float distance = i*step;
            float angle = distance/radius;
            arc.points.push_back({{-radius*(1.f-std::cos(angle)),radius*std::sin(angle),0.f},
                                  angle,1.f/radius,distance});
        }
        p::TrajectoryConfig lowLat = tCfg;
        lowLat.horizonSec = 4.5f;
        lowLat.desiredSpeedMps = 22.f;
        lowLat.comfortLatAccelMps2 = 2.5f;
        p::TrajectoryConfig highLat = lowLat;
        highLat.comfortLatAccelMps2 = 8.f;
        auto cruisePeak = [&](const p::TrajectoryConfig& config) {
            auto trajectories = p::GenerateTrajectories(
                wStopped,predEmpty,{arc},config,p::AdmiralAxlePhysics());
            float peak = 0.f;
            for (const auto& candidate : trajectories) {
                if (candidate.profile != p::SpeedProfileKind::Cruise) continue;
                for (const auto& sample : candidate.samples) peak = std::max(peak,sample.speedMps);
            }
            return peak;
        };
        assert(cruisePeak(highLat) > cruisePeak(lowLat)+1.5f);
    }
}

void TestFollowPlanAndClosedLoop() {
    namespace p = askride::planning;

    auto makeRoad = [](const std::vector<p::Vec3>& pts, int fwdLanes = 1, int oppLanes = 1) {
        p::RoadAhead road;
        road.routeVersion = 1;
        road.revision = 1;
        road.truncated = false;
        road.target = {pts.back().x, pts.back().y};
        for (size_t i = 0; i < pts.size(); ++i) {
            p::Waypoint wp;
            wp.nodeId = static_cast<uint32_t>(i + 1);
            wp.position = pts[i];
            if (i + 1 < pts.size()) {
                p::Vec3 a = pts[i], b = pts[i + 1];
                float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
                float len2d = std::hypot(dx, dy);
                p::RoadLink link;
                link.destinationId = static_cast<uint32_t>(i + 2);
                link.end = b;
                link.linkId = static_cast<int>(i + 1);
                link.lengthM = std::sqrt(dx * dx + dy * dy + dz * dz);
                link.direction = p::Vec2{dx / len2d, dy / len2d};
                std::vector<p::Lane> lanes;
                float mx = 0.5f * (a.x + b.x), my = 0.5f * (a.y + b.y);
                for (int l = 0; l < fwdLanes; ++l) {
                    lanes.push_back({l, 1, {mx, my}, 0.f});
                }
                for (int l = 0; l < oppLanes; ++l) {
                    lanes.push_back({l, -1, {mx - (dy / len2d) * 5.4f, my + (dx / len2d) * 5.4f}, -5.4f});
                }
                link.lanes = std::move(lanes);
                wp.exits.push_back(std::move(link));
            }
            road.waypoints.push_back(std::move(wp));
        }
        return road;
    };

    auto projectRoad = [](p::RoadAhead& road, p::Vec3 pos) {
        float bestD = 1e9f;
        std::optional<p::RoadMatch> best;
        float totalRem = 0.f;
        for (size_t i = 0; i + 1 < road.waypoints.size(); ++i) {
            p::Vec3 a = road.waypoints[i].position, b = road.waypoints[i + 1].position;
            float dx = b.x - a.x, dy = b.y - a.y;
            float len = std::hypot(dx, dy);
            if (len < 1e-3f) continue;
            float frac = std::clamp(((pos.x - a.x) * dx + (pos.y - a.y) * dy) / (len * len), 0.f, 1.f);
            p::Vec3 q{a.x + frac * dx, a.y + frac * dy, a.z + frac * (b.z - a.z)};
            float dxy = std::hypot(pos.x - q.x, pos.y - q.y);
            if (dxy < bestD) {
                bestD = dxy;
                float lat = ((pos.x - a.x) * dy - (pos.y - a.y) * dx) / len;
                best = p::RoadMatch{static_cast<uint32_t>(i), q, frac, dxy, lat, pos.z - q.z};
            }
        }
        road.match = best;
        if (best) {
            size_t sIdx = best->segmentIndex;
            totalRem = std::hypot(road.waypoints[sIdx + 1].position.x - best->projected.x,
                                  road.waypoints[sIdx + 1].position.y - best->projected.y);
            for (size_t j = sIdx + 1; j + 1 < road.waypoints.size(); ++j) {
                totalRem += std::hypot(road.waypoints[j + 1].position.x - road.waypoints[j].position.x,
                                       road.waypoints[j + 1].position.y - road.waypoints[j].position.y);
            }
            road.availableM = totalRem;
            // Trim passed prefix segments just like GTA GPS
            if (sIdx > 0) {
                road.waypoints.erase(road.waypoints.begin(), road.waypoints.begin() + static_cast<ptrdiff_t>(sIdx));
                road.match->segmentIndex = 0;
            }
        }
    };

    auto makeEgo = [](float x, float y, float hdg, float spd) {
        p::Vehicle v;
        v.handle = 1;
        v.profile.modelId = 445;
        v.profile.bounds = p::Bounds{{-1.14f, -2.93f, -0.99f}, {1.15f, 2.61f, 0.87f}};
        v.profile.wheelbaseM = 3.47896f;
        v.profile.steeringLockRad = 0.523599f;
        v.profile.rearAxleYM = -1.74265f;
        v.motion.pose.position = {x, y, 0.f};
        v.motion.pose.headingRad = hdg;
        v.motion.pose.forward = {-std::sin(hdg), std::cos(hdg), 0.f};
        v.motion.pose.right = {std::cos(hdg), std::sin(hdg), 0.f};
        v.motion.velocityMps = {-spd * std::sin(hdg), spd * std::cos(hdg), 0.f};
        v.hasDriver = true;
        v.status = 3;
        return v;
    };

    struct SimMetrics {
        bool arrived{};
        float elapsedSec{};
        float minDynDistM = 1e9f;
        float minSpeedMps = 1e9f;
        float maxDisturbanceMps2{};
        int reversePlans{};
    };

    auto runClosedLoop = [&](const std::vector<p::Vec3>& routePts, p::Vehicle egoInit,
                             std::vector<p::Vehicle> traffic, std::vector<p::Pedestrian> peds,
                             float maxSec, const p::AxlePhysics& plantPhys, float desiredSpeed = 14.f) {
        SimMetrics m;
        const p::AxlePhysics nominalPhys = p::AdmiralAxlePhysics();
        p::RoadAhead road = makeRoad(routePts);
        p::Vec2 goal{routePts.back().x, routePts.back().y};

        p::AxleState st;
        st.x = egoInit.motion.pose.position.x;
        st.y = egoInit.motion.pose.position.y;
        st.headingRad = egoInit.motion.pose.headingRad;
        st.speedMps = std::hypot(egoInit.motion.velocityMps.x, egoInit.motion.velocityMps.y);
        st.gear = -1;

        p::FollowState fState{};
        std::optional<p::DrivingPlan> activePlan;
        p::PredictionConfig predCfg;
        predCfg.model = p::PredictionModel::ConstantVelocityRaw;
        predCfg.horizonSec = 4.0f;

        p::TrajectoryConfig tCfg;
        tCfg.model = p::TrajectoryModel::AxlesRollout;
        tCfg.horizonSec = 3.5f;
        tCfg.dtSec = 0.10f;
        tCfg.desiredSpeedMps = desiredSpeed;

        constexpr float kDt = 0.04f; // 25 Hz control/physics
        constexpr int kReplanEvery = 3; // ~8.3 Hz replanning
        p::Vec2 stuckAnchor{static_cast<float>(st.x), static_cast<float>(st.y)};
        float stuckTimer = 0.f;
        float reverseUntil = -1.f;

        int totalSteps = static_cast<int>(maxSec / kDt);
        for (int step = 0; step <= totalSteps; ++step) {
            float tSec = step * kDt;
            uint32_t ms = 1000u + static_cast<uint32_t>(std::round(tSec * 1000.f));

            p::WorldSnapshot w;
            w.frame = static_cast<uint32_t>(step);
            w.gameMs = ms;
            w.elapsedMs = ms - 1000u;
            w.ego = egoInit;
            w.ego.motion.pose.position = {static_cast<float>(st.x), static_cast<float>(st.y), 0.f};
            w.ego.motion.pose.headingRad = static_cast<float>(st.headingRad);
            float c = std::cos(static_cast<float>(st.headingRad)), s = std::sin(static_cast<float>(st.headingRad));
            w.ego.motion.pose.forward = {-s, c, 0.f};
            w.ego.motion.pose.right = {c, s, 0.f};
            w.ego.motion.velocityMps = {static_cast<float>(st.rightMps * c - st.speedMps * s),
                                        static_cast<float>(st.rightMps * s + st.speedMps * c), 0.f};
            w.ego.motion.angularVelocityRadS = {0.f, 0.f, static_cast<float>(st.yawRateRadS)};
            w.ego.steerRad = fState.initialized ? fState.prevSteerRad : 0.f;
            w.vehicles = traffic;
            w.pedestrians = peds;

            p::RoadAhead localRoad = road;
            projectRoad(localRoad, w.ego.motion.pose.position);
            w.road = localRoad;

            float distGoal = std::hypot(static_cast<float>(st.x) - goal.x, static_cast<float>(st.y) - goal.y);
            if (distGoal < 8.0f) {
                m.arrived = true;
                m.elapsedSec = tSec;
                break;
            }

            // Track stuck progress to activate reverse escape cleanly
            if (std::hypot(static_cast<float>(st.x) - stuckAnchor.x, static_cast<float>(st.y) - stuckAnchor.y) > 1.2f) {
                stuckAnchor = {static_cast<float>(st.x), static_cast<float>(st.y)};
                stuckTimer = 0.f;
            } else {
                stuckTimer += kDt;
            }
            if (stuckTimer > 1.2f && reverseUntil < tSec) {
                reverseUntil = tSec + 2.0f;
                stuckTimer = 0.f;
            }

            // Replan periodically
            if (step % kReplanEvery == 0 || !activePlan) {
                auto pred = p::PredictWorld(w, {}, predCfg);
                p::TrajectoryConfig stepCfg = tCfg;
                stepCfg.allowReverseEscape = (tSec < reverseUntil);
                const p::DrivingPlan* prevPtr = activePlan ? &(*activePlan) : nullptr;
                activePlan = p::PlanDriving(w, pred, {}, stepCfg, nominalPhys, prevPtr);
                if (activePlan->Selected() &&
                    activePlan->Selected()->trajectory.profile == p::SpeedProfileKind::ReverseEscape) {
                    ++m.reversePlans;
                }
            }

            auto fol = p::FollowPlan(w.ego, *activePlan, ms, 0.f, fState, nominalPhys);
            fState = fol.nextState;
            m.maxDisturbanceMps2 = std::max(m.maxDisturbanceMps2, std::abs(fState.disturbanceEstMps2));
            m.minSpeedMps = std::min(m.minSpeedMps, static_cast<float>(st.speedMps));

            // Advance ego through V2 plant physics & actors through constant velocity
            st = p::SimulateAxles(st, fol.control, plantPhys, kDt);
            for (auto& v : traffic) {
                v.motion.pose.position.x += v.motion.velocityMps.x * kDt;
                v.motion.pose.position.y += v.motion.velocityMps.y * kDt;
                float d = std::hypot(static_cast<float>(st.x) - v.motion.pose.position.x,
                                     static_cast<float>(st.y) - v.motion.pose.position.y);
                m.minDynDistM = std::min(m.minDynDistM, d);
            }
            for (auto& ped : peds) {
                ped.motion.pose.position.x += ped.motion.velocityMps.x * kDt;
                ped.motion.pose.position.y += ped.motion.velocityMps.y * kDt;
                float d = std::hypot(static_cast<float>(st.x) - ped.motion.pose.position.x,
                                     static_cast<float>(st.y) - ped.motion.pose.position.y);
                m.minDynDistM = std::min(m.minDynDistM, d);
            }
        }
        return m;
    };

    const auto nominal = p::AdmiralAxlePhysics();

    // Scenario A: Launch from rest + 90-deg cornering to (-55, 60)
    auto scA = runClosedLoop({{0, 0, 0}, {0, 60, 0}, {-55, 60, 0}}, makeEgo(0, 0, 0, 0), {}, {}, 16.f, nominal);
    assert(scA.arrived && scA.elapsedSec < 16.f);

    // Scenario B: Fast crossing vehicle across y=32 -> ego yields smoothly and reaches y=80 without hitting it
    p::Vehicle crosser = makeEgo(22.f, 32.f, 1.5707963f, 9.f);
    crosser.handle = 50;
    auto scB = runClosedLoop({{0, 0, 0}, {0, 45, 0}, {0, 90, 0}}, makeEgo(0, 0, 0, 12.f), {crosser}, {}, 14.f, nominal, 13.f);
    assert(scB.arrived && scB.minDynDistM > 3.2f); // center-to-center > 3.2m (no overlap)

    // Scenario C: Pedestrian crossing at y=28 -> ego avoids/yields cleanly
    p::Pedestrian walker;
    walker.handle = 77;
    walker.model.modelId = 7;
    walker.motion.pose.position = {-4.0f, 28.f, 0.f};
    walker.motion.velocityMps = {1.5f, 0.f, 0.f};
    auto scC = runClosedLoop({{0, 0, 0}, {0, 45, 0}, {0, 85, 0}}, makeEgo(0, 0, 0, 10.f), {}, {walker}, 14.f, nominal, 12.f);
    assert(scC.arrived && scC.minDynDistM > 2.0f);

    // Scenario D: Wedged nose-to-corner behind stationary blocker (frame 975 style) -> reverse escape & pass!
    p::Vehicle frontBlock = makeEgo(0.3f, 6.2f, 0.f, 0.f);
    frontBlock.handle = 61;
    frontBlock.hasDriver = false;
    frontBlock.status = 4;
    p::Vehicle rightBlock = makeEgo(3.2f, 2.5f, 0.f, 0.f);
    rightBlock.handle = 62;
    rightBlock.hasDriver = false;
    rightBlock.status = 4;
    auto scD = runClosedLoop({{0, 0, 0}, {0, 35, 0}, {0, 70, 0}}, makeEgo(0, 0, 0, 0.f),
                             {frontBlock, rightBlock}, {}, 20.f, nominal, 12.f);
    assert(scD.reversePlans > 0 && scD.minSpeedMps < -0.5f && scD.arrived);

    // Scenario E: -20% plant grip & thrust mismatch -> disturbance observer adapts & still completes turn!
    auto perturbed = nominal;
    perturbed.gripMps2 *= 0.80;
    for (double& g : perturbed.vehicle.fullGasMps2) g *= 0.80;
    for (double& g : perturbed.vehicle.partialGasMps2) g *= 0.80;
    auto scE = runClosedLoop({{0, 0, 0}, {0, 60, 0}, {-55, 60, 0}}, makeEgo(0, 0, 0, 0), {}, {}, 18.f, perturbed);
    assert(scE.arrived && scE.maxDisturbanceMps2 > 0.15f);
}

}  // namespace

int main() {
    TestVehiclePhysics();
    TestAxlePhysics();
    TestRuntimeHandlingPhysics();
    TestLocalLattice();
    TestLatticeClearance();
    TestTrafficOnGrades();
    TestInitialClearanceRecovery();
    TestCliffCollision();
    TestUphillLampPass();
    TestLiveOvertake();
    TestSteeringFan();
    TestSplinePaths();
    // 1. Key parsing (HOST inheritance & custom keybinds).
    assert(ParseKeyOrHost("HOST", 'G') == kUseHostKey);
    assert(ParseKeyOrHost("  default ", 'G') == kUseHostKey);
    assert(ParseKeyOrHost("g", kUseHostKey) == 'G');
    assert(ParseKeyOrHost("0x47", kUseHostKey) == 0x47);
    assert(ParseKeyOrHost("SPACE", kUseHostKey) == 0x20);
    assert(ParseKeyOrHost("F6", kUseHostKey) == 0x75);
    assert(ParseKeyOrHost("not-a-key", 'K') == 'K');

    assert(KeyLabel('G') == "G");
    assert(KeyLabel(0x20) == "SPC");
    assert(KeyLabel(0x75) == "F6");

    // 2. INI parsing, clamping, DriverAI section, and key overrides.
    const std::string ini =
        "; AskForRide config test\n"
        "[General]\n"
        "Enabled=1\n"
        "NormalCruiseSpeed=20.0\n"
        "HurryCruiseSpeed=15.0 ; clamped up to NormalCruiseSpeed\n"
        "NormalDrivingStyle=1\n"
        "HurryDrivingStyle=9 ; clamped to 3\n"
        "ArrivalRadius=22.0\n"
        "WaypointAutoClearGraceRadius=10.0 ; clamped up to ArrivalRadius\n"
        "StuckTimeoutSeconds=4.5\n"
        "BoardingTimeoutSeconds=12.0\n"
        "AllowCops=true\n"
        "AllowRivalGangs=0\n"
        "[DriverAI]\n"
        "LaneOffsetMeters=2.2\n"
        "MinLookaheadMeters=7.0\n"
        "MaxLookaheadMeters=5.0 ; clamped up to MinLookaheadMeters\n"
        "NormalMaxLatAccel=6.0\n"
        "HurryMaxLatAccel=4.0 ; clamped up to NormalMaxLatAccel\n"
        "EnableEmergencyReposition=0\n"
        "[Planner]\n"
        "DebugLogging=1\n"
        "MaxLogMiB=512\n"
        "Enabled=1\n"
        "ReplanIntervalMs=90\n"
        "HorizonSeconds=3.8\n"
        "PredictionRangeMeters=75\n"
        "NormalSpeedMps=29 ; clamped to 28\n"
        "HurrySpeedMps=20 ; clamped up to normal speed\n"
        "MaxLateralAccelMps2=6.2\n"
        "RoadsideSearchMeters=1.5\n"
        "HardVehicleMarginMeters=0.7\n"
        "HardPedMarginMeters=1.0\n"
        "FollowCrossTrackGain=0.8\n"
        "FollowHeadingGain=0.9\n"
        "FollowSpeedKp=3.1\n"
        "[Keys]\n"
        "AskRideKey=G\n"
        "DebugLoggingKey=F8\n"
        "HurryKey=HOST\n"
        "PullOverKey=P\n"
        "ExitKey=SPACE\n";
    Config cfg = ParseConfigText(ini);
    assert(cfg.enabled == true);
    assert(std::fabs(cfg.normalCruiseSpeed - 20.0f) < 0.01f);
    assert(std::fabs(cfg.hurryCruiseSpeed - 20.0f) < 0.01f);
    assert(cfg.normalDrivingStyle == 1);
    assert(cfg.hurryDrivingStyle == 3);
    assert(std::fabs(cfg.arrivalRadius - 22.0f) < 0.01f);
    assert(std::fabs(cfg.waypointAutoClearGraceRadius - 22.0f) < 0.01f);
    assert(std::fabs(cfg.stuckTimeoutSeconds - 4.5f) < 0.01f);
    assert(std::fabs(cfg.boardingTimeoutSeconds - 12.0f) < 0.01f);
    assert(cfg.allowCops == true);
    assert(cfg.allowRivalGangs == false);
    assert(std::fabs(cfg.laneOffsetMeters - 2.2f) < 0.01f);
    assert(std::fabs(cfg.minLookaheadMeters - 7.0f) < 0.01f);
    assert(std::fabs(cfg.maxLookaheadMeters - 8.0f) < 0.01f);  // ParseFloat floor 8.0 >= minLookahead 7.0
    assert(std::fabs(cfg.normalMaxLatAccel - 6.0f) < 0.01f);
    assert(std::fabs(cfg.hurryMaxLatAccel - 6.0f) < 0.01f);
    assert(cfg.enableEmergencyReposition == false);
    assert(cfg.planner.enabled);
    assert(Config{}.planner.enabled);
    assert(ParseConfigText("[General]\nEnabled=1\n").planner.enabled);
    assert(!ParseConfigText("[Planner]\nEnabled=0\n").planner.enabled);
    assert(cfg.debugLogging && cfg.maxLogMiB == 512 && cfg.debugLoggingKey == 0x77);
    assert(!Config{}.debugLogging && Config{}.debugLoggingKey == 0x75);
    assert(!ParseConfigText("[Planner]\nRecordSlowdowns=1\n").debugLogging);
    assert(ParseConfigText("[Planner]\nMaxLogMiB=0\n").maxLogMiB == 1);
    assert(ParseConfigText("[Keys]\nDebugLoggingKey=OFF\n").debugLoggingKey == 0);
    assert(cfg.planner.replanIntervalMs == 90);
    assert(std::fabs(cfg.planner.horizonSec - 3.8f) < 0.01f);
    assert(std::fabs(cfg.planner.predictionRangeM - 75.f) < 0.01f);
    assert(std::fabs(cfg.planner.normalSpeedMps - 28.f) < 0.01f);
    assert(std::fabs(cfg.planner.hurrySpeedMps - 28.f) < 0.01f);
    assert(std::fabs(cfg.planner.maxLateralAccelMps2 - 6.2f) < 0.01f);
    assert(std::fabs(cfg.planner.roadsideSearchM - 1.5f) < 0.01f);
    assert(std::fabs(cfg.planner.hardVehicleMarginM - 0.7f) < 0.01f);
    assert(std::fabs(cfg.planner.hardPedMarginM - 1.0f) < 0.01f);
    assert(std::fabs(cfg.planner.followCrossTrackGain - 0.8f) < 0.01f);
    assert(std::fabs(cfg.planner.followHeadingGain - 0.9f) < 0.01f);
    assert(std::fabs(cfg.planner.followSpeedKp - 3.1f) < 0.01f);
    assert(cfg.askRideKey == 'G');
    assert(cfg.hurryKey == kUseHostKey);
    assert(cfg.pullOverKey == 'P');
    assert(cfg.exitKey == 0x20);

    // 3. Ride eligibility & driver acceptance rules.
    assert(CanOfferRide(false, true, true, true, 0) == true);
    assert(CanOfferRide(false, true, true, true, 1) == true);
    assert(CanOfferRide(false, true, true, true, 2) == false);
    assert(CanOfferRide(false, true, true, true, 6) == false);
    assert(CanOfferRide(true, true, true, true, 0) == false);
    assert(CanOfferRide(false, false, true, true, 0) == false);
    assert(CanOfferRide(false, true, false, true, 0) == false);
    assert(CanOfferRide(false, true, true, false, 0) == false);

    assert(EvaluateDriverResponse(sa::PED_TYPE_CIVMALE, false, false, false, false) == DriverResponse::Accept);
    assert(EvaluateDriverResponse(sa::PED_TYPE_COP, false, false, false, false) == DriverResponse::RefuseCop);
    assert(EvaluateDriverResponse(sa::PED_TYPE_COP, false, false, true, false) == DriverResponse::Accept);
    assert(EvaluateDriverResponse(7, true, false, false, false) == DriverResponse::RefuseRivalGang);
    assert(EvaluateDriverResponse(7, true, false, false, true) == DriverResponse::Accept);
    assert(EvaluateDriverResponse(8, true, true, false, false) == DriverResponse::Accept);

    // 4. Waypoint distance, arrival, and issue #20 auto-clear compatibility.
    assert(std::fabs(RideDistance2D(0.0f, 0.0f, 3.0f, 4.0f) - 5.0f) < 0.001f);
    assert(HasArrivedAtWaypoint(12.0f, 18.0f) == true);
    assert(HasArrivedAtWaypoint(18.0f, 18.0f) == true);
    assert(HasArrivedAtWaypoint(18.5f, 18.0f) == false);
    assert(HasArrivedAtWaypoint(-1.0f, 18.0f) == false);

    assert(ClassifyWaypointState(true, true, 120.0f, 18.0f, 45.0f) == WaypointState::Present);
    assert(ClassifyWaypointState(false, true, 30.0f, 18.0f, 45.0f) == WaypointState::MissingAutoClearedAtArrival);
    assert(ClassifyWaypointState(false, true, 150.0f, 18.0f, 45.0f) == WaypointState::MissingManualClear);
    assert(ClassifyWaypointState(false, false, 10.0f, 18.0f, 45.0f) == WaypointState::MissingManualClear);

    // 5. Pure Pursuit path tracking (verified GTA SA 1.0 US steering sign: + = LEFT, - = RIGHT).
    DriverAiSettings ai{};
    ai.laneOffsetMeters = 0.0f;  // test pure centerline geometry first

    std::vector<RoadPoint> straightNorth = {{0.0f, 0.0f}, {0.0f, 50.0f}, {0.0f, 150.0f}};
    PurePursuitOutput ppStraight = ComputePurePursuit(MakeNorthPose(0.0f, 0.0f, 15.0f), straightNorth, ai, 0);
    assert(std::fabs(ppStraight.steerAngleRad) < 0.01f);
    assert(ppStraight.maxAheadCurvature < 0.01f);

    // Car displaced to the RIGHT of path (x = +4) -> target is to the LEFT -> steer POSITIVE (LEFT).
    PurePursuitOutput ppNeedLeft = ComputePurePursuit(MakeNorthPose(4.0f, 0.0f, 10.0f), straightNorth, ai, 0);
    assert(ppNeedLeft.steerAngleRad > 0.05f);

    // Car displaced to the LEFT of path (x = -4) -> target is to the RIGHT -> steer NEGATIVE (RIGHT).
    PurePursuitOutput ppNeedRight = ComputePurePursuit(MakeNorthPose(-4.0f, 0.0f, 10.0f), straightNorth, ai, 0);
    assert(ppNeedRight.steerAngleRad < -0.05f);

    // Right-hand lane offset shifts straight North road target to +X (East / right lane).
    DriverAiSettings aiLane = ai;
    aiLane.laneOffsetMeters = 2.0f;
    PurePursuitOutput ppLaneFromCenter = ComputePurePursuit(MakeNorthPose(0.0f, 0.0f, 10.0f), straightNorth, aiLane, 0);
    assert(ppLaneFromCenter.lookaheadPoint.x > 1.5f);
    assert(ppLaneFromCenter.steerAngleRad < -0.02f);  // gently steers right into right lane
    PurePursuitOutput ppInRightLane = ComputePurePursuit(MakeNorthPose(2.0f, 0.0f, 10.0f), straightNorth, aiLane, 0);
    assert(std::fabs(ppInRightLane.steerAngleRad) < 0.02f);

    // Sharp 90-degree left turn ahead -> positive steer + elevated ahead curvature -> Speed Controller slows down!
    std::vector<RoadPoint> sharpLeftTurn = {{0.0f, 0.0f}, {0.0f, 20.0f}, {-20.0f, 20.0f}, {-60.0f, 20.0f}};
    PurePursuitOutput ppCorner = ComputePurePursuit(MakeNorthPose(0.0f, 10.0f, 18.0f), sharpLeftTurn, ai, 0);
    assert(ppCorner.steerAngleRad > 0.10f);
    assert(ppCorner.maxAheadCurvature > 0.03f);

    // 6. Speed Controller (cruise vs cornering vs arrival vs longitudinal actuators).
    ObstacleAssessment clearObs{};
    float vStraightNormal = ComputeTargetSpeed(DriveMode::DrivingNormal, ppStraight, clearObs, ai);
    float vStraightHurry = ComputeTargetSpeed(DriveMode::DrivingHurry, ppStraight, clearObs, ai);
    float vCornerNormal = ComputeTargetSpeed(DriveMode::DrivingNormal, ppCorner, clearObs, ai);
    assert(std::fabs(vStraightNormal - ai.normalCruiseSpeed) < 0.05f);
    assert(std::fabs(vStraightHurry - ai.hurryCruiseSpeed) < 0.05f);
    assert(vCornerNormal < ai.normalCruiseSpeed - 4.0f);  // proactively slows for 90 deg turn
    assert(vCornerNormal >= 5.5f);                        // never stalls mid-corner

    // Final arrival ramp slows down smoothly as remainingPathDist shrinks.
    PurePursuitOutput ppNearGoal = ppStraight;
    ppNearGoal.remainingPathDist = 14.0f;
    float vNearGoal = ComputeTargetSpeed(DriveMode::DrivingNormal, ppNearGoal, clearObs, ai);
    assert(vNearGoal < 10.0f);

    float gas = 0.0f, brake = 0.0f;
    bool hb = false;
    ComputeLongitudinalControl(5.0f, 18.0f, 0.0f, false, false, gas, brake, hb);
    assert(gas > 0.4f && brake == 0.0f && !hb);

    // Overspeeding entering a corner -> applies smooth service brake without locking handbrake.
    ComputeLongitudinalControl(24.0f, 10.0f, 0.3f, false, false, gas, brake, hb);
    assert(gas == 0.0f && brake > 0.5f && !hb);

    // Holding stationary -> full brake + handbrake engaged.
    ComputeLongitudinalControl(0.2f, 0.0f, 0.0f, false, true, gas, brake, hb);
    assert(gas == 0.0f && brake == 1.0f && hb);

    // 7. Obstacle Avoidance (static wall, side wall repulsion, pedestrian stop, police margin, car dodge + wall guard).
    VehiclePose fastPose = MakeNorthPose(0.0f, 0.0f, 14.0f);

    // 7a. Front wall imminent -> hard stop.
    WhiskerReadings wallFront = ClearWhiskers();
    wallFront.frontCenterDist = 2.8f;
    ObstacleAssessment obsWall = EvaluateObstacles(fastPose, wallFront, {}, ai);
    assert(obsWall.hardStop && obsWall.speedCapMps == 0.0f && obsWall.primaryThreat == ObstacleKind::StaticWall);

    // 7b. Wall close on right, open on left -> steer LEFT (+).
    WhiskerReadings wallRight = ClearWhiskers();
    wallRight.frontRightInnerDist = 4.0f;
    wallRight.frontRightOuterDist = 2.5f;
    ObstacleAssessment obsSideWall = EvaluateObstacles(fastPose, wallRight, {}, ai);
    assert(obsSideWall.steerBiasRad > 0.05f);

    // 7c. Pedestrian directly ahead: actively swerves around them when clear; when boxed in on both sides,
    //     applies evasive steer bias and does NOT stop dead in front of them!
    std::vector<DynamicObstacle> pedAhead = {{ObstacleKind::Pedestrian, 0.2f, 10.0f, 0.0f, 0.0f, 0.75f}};
    ObstacleAssessment obsPed = EvaluateObstacles(fastPose, ClearWhiskers(), pedAhead, ai);
    assert(!obsPed.hardStop && obsPed.desiredLaneShift < -2.4f);  // ped slightly right -> swerve LEFT
    assert(obsPed.speedCapMps >= 7.0f && obsPed.primaryThreat == ObstacleKind::Pedestrian);

    WhiskerReadings blockedBothSides = ClearWhiskers();
    blockedBothSides.frontLeftOuterDist = 2.0f;
    blockedBothSides.frontRightOuterDist = 2.0f;
    ObstacleAssessment obsPedBoxed = EvaluateObstacles(fastPose, blockedBothSides, pedAhead, ai);
    assert(!obsPedBoxed.hardStop && obsPedBoxed.speedCapMps >= 5.5f && obsPedBoxed.primaryThreat == ObstacleKind::Pedestrian);
    ObstacleAssessment obsPedHurry = EvaluateObstacles(fastPose, blockedBothSides, pedAhead, ai, DriveMode::DrivingHurry);
    assert(!obsPedHurry.hardStop && obsPedHurry.speedCapMps >= 14.0f);

    // 7d. Police car ahead with clear left lane -> smoothly shifts left to overtake; Hurry passes faster.
    //     When both sides are blocked -> brakes conservatively with Police threat classification.
    std::vector<DynamicObstacle> copAhead = {{ObstacleKind::Police, 0.0f, 13.0f, 0.0f, 4.0f, 1.05f}};
    ObstacleAssessment obsCopClear = EvaluateObstacles(fastPose, ClearWhiskers(), copAhead, ai);
    assert(obsCopClear.desiredLaneShift < -3.0f && !obsCopClear.hardStop);
    assert(obsCopClear.speedCapMps >= 10.0f && obsCopClear.primaryThreat == ObstacleKind::Police);

    ObstacleAssessment obsCopHurry = EvaluateObstacles(fastPose, ClearWhiskers(), copAhead, ai, DriveMode::DrivingHurry);
    assert(obsCopHurry.desiredLaneShift < -3.0f && obsCopHurry.speedCapMps > obsCopClear.speedCapMps + 4.0f);

    ObstacleAssessment obsCopBlocked = EvaluateObstacles(fastPose, blockedBothSides, copAhead, ai);
    assert(obsCopBlocked.desiredLaneShift == 0.0f && obsCopBlocked.speedCapMps < 10.0f &&
           obsCopBlocked.primaryThreat == ObstacleKind::Police);

    // 7e. Stopped civilian car ahead -> smoothly changes lanes instead of braking to a stop!
    std::vector<DynamicObstacle> stoppedCar = {{ObstacleKind::Vehicle, 0.4f, 15.0f, 0.0f, 0.0f, 1.05f}};
    ObstacleAssessment obsCarFree = EvaluateObstacles(fastPose, ClearWhiskers(), stoppedCar, ai);
    assert(obsCarFree.desiredLaneShift < -3.0f);  // overtake on the LEFT
    assert(!obsCarFree.hardStop && obsCarFree.speedCapMps >= 12.0f);

    ObstacleAssessment obsCarHurry = EvaluateObstacles(fastPose, ClearWhiskers(), stoppedCar, ai, DriveMode::DrivingHurry);
    assert(obsCarHurry.desiredLaneShift < -3.0f && obsCarHurry.speedCapMps >= 22.0f);

    // Left wall blocked, right open -> shifts RIGHT instead of swerving into left wall!
    WhiskerReadings blockedLeft = ClearWhiskers();
    blockedLeft.frontLeftOuterDist = 2.0f;
    ObstacleAssessment obsCarBlockedLeft = EvaluateObstacles(fastPose, blockedLeft, stoppedCar, ai);
    assert(obsCarBlockedLeft.desiredLaneShift > 2.5f && !obsCarBlockedLeft.hardStop);

    // Both sides blocked -> no lane shift, brakes cleanly.
    ObstacleAssessment obsCarTrapped = EvaluateObstacles(fastPose, blockedBothSides, stoppedCar, ai);
    assert(obsCarTrapped.desiredLaneShift == 0.0f && obsCarTrapped.speedCapMps < 10.0f);

    // 7f. Adjacent-lane traffic (3.4 m to our left, realistic 1.05 m half-width) -> ignored (no phantom braking!).
    std::vector<DynamicObstacle> adjacentCar = {{ObstacleKind::Vehicle, -3.4f, 10.0f, 0.0f, 0.0f, 1.05f}};
    ObstacleAssessment obsAdjacent = EvaluateObstacles(fastPose, ClearWhiskers(), adjacentCar, ai);
    assert(!obsAdjacent.hardStop && obsAdjacent.speedCapMps > 50.0f && obsAdjacent.desiredLaneShift == 0.0f);

    // 7f-2. Screenshot repro: stopped oncoming car close on our LEFT (-2.3 m, +3.2 m) + stopped car beside our
    //       RIGHT door (+2.5 m, +0.8 m) with open road straight ahead -> MUST NOT stall or hard-stop!
    VehiclePose squeezePose = MakeNorthPose(0.0f, 0.0f, 0.0f);
    std::vector<DynamicObstacle> squeezeTraffic = {
        {ObstacleKind::Vehicle, -2.30f, 3.2f, 0.0f, 0.0f, 1.05f},  // oncoming car beside left front fender
        {ObstacleKind::Vehicle, +2.50f, 0.8f, 0.0f, 0.0f, 1.05f},  // car beside right door
    };
    ObstacleAssessment obsSqueeze = EvaluateObstacles(squeezePose, ClearWhiskers(), squeezeTraffic, ai);
    assert(!obsSqueeze.hardStop && obsSqueeze.speedCapMps > 50.0f);
    DriverAiState sqSt{};
    ActuatorOutput sqAct = StepAutonomousDriver(DriveMode::DrivingNormal, squeezePose, straightNorth, ClearWhiskers(),
                                                squeezeTraffic, ai, sqSt, 1000);
    assert(sqAct.gasPedal > 0.3f && sqAct.brakePedal == 0.0f && !sqAct.handbrake);

    // 7g. StepAutonomousDriver smoothly ramps activeLaneShift & steers LEFT around a stopped car via Pure Pursuit
    //     without braking, then holds lane shift while passing alongside the car (sideOccupiedRight).
    DriverAiState passSt{};
    DriverAiSettings aiPass = ai;
    aiPass.laneOffsetMeters = 2.0f;
    VehiclePose inRightLane = MakeNorthPose(2.0f, 0.0f, 12.0f);
    std::vector<DynamicObstacle> stoppedInRightLane = {{ObstacleKind::Vehicle, 2.0f, 18.0f, 0.0f, 0.0f, 1.05f}};
    ActuatorOutput pOut{};
    for (int step = 0; step < 8; ++step) {
        pOut = StepAutonomousDriver(DriveMode::DrivingNormal, inRightLane, straightNorth, ClearWhiskers(),
                                    stoppedInRightLane, aiPass, passSt, 1000 + step * 50);
    }
    assert(passSt.activeLaneShift < -2.5f);
    assert(pOut.steerAngleRad > 0.05f);   // steering LEFT (+) into passing lane
    assert(pOut.brakePedal == 0.0f && pOut.gasPedal > 0.0f);  // keeps rolling, does NOT brake!

    // Alongside the passed car (car is now at x=2.0, y=0.0 while we are in left lane at x=-1.4, y=0.0):
    // activeLaneShift stays held even after hold window elapses until we clear the car!
    VehiclePose alongsidePose = MakeNorthPose(-1.4f, 0.0f, 12.0f);
    std::vector<DynamicObstacle> carOnRight = {{ObstacleKind::Vehicle, 2.0f, 0.0f, 0.0f, 0.0f, 1.05f}};
    float shiftBefore = passSt.activeLaneShift;
    StepAutonomousDriver(DriveMode::DrivingNormal, alongsidePose, straightNorth, ClearWhiskers(), carOnRight, aiPass,
                         passSt, 3000);
    assert(std::fabs(passSt.activeLaneShift - shiftBefore) < 0.01f);

    // A row of slow cars is one pass. A vehicle in the intended passing lane
    // further ahead must veto the pass even when the immediate gap looks open.
    std::vector<DynamicObstacle> queue = {
        {ObstacleKind::Vehicle, 2, 14, 0, 3, 1.05f},
        {ObstacleKind::Vehicle, 2, 24, 0, 3, 1.05f},
        {ObstacleKind::Vehicle, 5.3f, 19, 0, 0, 1.05f},
        {ObstacleKind::Vehicle, 2, 34, 0, 2, 1.05f},
    };
    auto queuePass = EvaluateObstacles(inRightLane, ClearWhiskers(), queue, aiPass, DriveMode::DrivingHurry);
    assert(queuePass.desiredLaneShift < -3 && !queuePass.hardStop);
    queue.push_back({ObstacleKind::Vehicle, -1.3f, 21, 0, 0, 1.05f});
    auto queueBlocked = EvaluateObstacles(inRightLane, ClearWhiskers(), queue, aiPass, DriveMode::DrivingHurry);
    assert(queueBlocked.desiredLaneShift == 0 && queueBlocked.speedCapMps < aiPass.normalCruiseSpeed);
    queue.back() = {ObstacleKind::Vehicle, -1.3f, -7, 0, 23, 1.05f};
    auto closingCar = EvaluateObstacles(inRightLane, ClearWhiskers(), queue, aiPass, DriveMode::DrivingHurry);
    assert(closingCar.desiredLaneShift == 0);

    // Controlled junction variants. Northbound approach then a left turn;
    // the car blocking the exit is invisible to straight bumper probes.
    TrafficPlan turn{};
    auto approach = MakeNorthPose(0, 0, 12);
    PlanTraffic(approach, sharpLeftTurn, 0, {}, true, 1000, turn);
    assert(turn.decision == Decision::Approach && turn.trace.speedCap < ai.hurryCruiseSpeed);
    std::vector<DynamicObstacle> blockedExit{{ObstacleKind::Vehicle, -7, 20, 0, 0, 1.05f}};
    PlanTraffic(approach, sharpLeftTurn, 0, blockedExit, true, 1200, turn);
    assert(turn.decision == Decision::Queue && turn.trace.speedCap < 14);
    PlanTraffic(MakeNorthPose(0, 14, 8), sharpLeftTurn, 0, {}, true, 1500, turn);
    assert(turn.decision == Decision::Commit);
    PlanTraffic(MakeNorthPose(-6, 20, 8), sharpLeftTurn, 1, {}, true, 2100, turn);
    assert(turn.decision == Decision::Clear);

    // The same cross street can be occupied at arrival or already empty.
    std::vector<DynamicObstacle> crossingCar{{ObstacleKind::Vehicle, -12, 14, 10, 0, 1.05f}};
    PlanTraffic(approach, straightNorth, 0, crossingCar, true, 4500, turn);
    assert(turn.decision == Decision::Yield && turn.trace.speedCap < 12);
    crossingCar[0].vx = -10;
    PlanTraffic(approach, straightNorth, 0, crossingCar, true, 4700, turn);
    assert(turn.decision == Decision::Cruise);
    crossingCar[0].vx = 10;
    crossingCar[0].z = 7;
    PlanTraffic(approach, straightNorth, 0, crossingCar, true, 4900, turn);
    assert(turn.decision == Decision::Cruise);

    // Repro from a stalled ride: the route bends toward a car 5.1 m
    // ahead and 2.85 m right. A second car can close the gap from behind.
    TrafficPlan gap{};
    std::vector<RoadPoint> bend{{0, 0, 0}, {2, 6, 0}, {4, 17, 0}, {-18, 19, 0}};
    std::vector<DynamicObstacle> staggered{{ObstacleKind::Vehicle, 2.85f, 5.1f, 0, 0, 1.05f}};
    auto pause = MakeNorthPose(0, 0, 0);
    PlanTraffic(pause, bend, 0, staggered, true, 1000, gap);
    assert(gap.trace.shift < 0 && gap.trace.freeMeters[1] > 12 && gap.trace.freeMeters[0] < 2);
    staggered.push_back({ObstacleKind::Vehicle, -5.14f, -1.52f, 1.7f, 9.96f, 1.05f});
    PlanTraffic(pause, bend, 0, staggered, true, 1150, gap);
    assert(gap.trace.shift == 0 && gap.decision == Decision::Queue);
    assert(gap.trace.reason[1] == static_cast<uint32_t>(Conflict::Rear));

    TrafficPlan pass{};
    PlanTraffic(fastPose, straightNorth, 0, stoppedCar, true, 1000, pass, blockedLeft);
    assert(pass.trace.shift > 0 && pass.trace.reason[1] == static_cast<uint32_t>(Conflict::Wall));
    PlanTraffic(fastPose, straightNorth, 0, stoppedCar, true, 1150, pass);
    assert(pass.trace.shift > 0); // don't switch sides just because the left opened up
    PlanTraffic(fastPose, straightNorth, 0, stoppedCar, true, 1350, pass, blockedBothSides);
    assert(pass.trace.shift == 0 && pass.decision == Decision::Queue);
    PlanTraffic(fastPose, straightNorth, 0, {}, true, 1500, pass);
    assert(pass.trace.shift == 0 && pass.decision == Decision::Cruise);

    // A temporary stop at a queue is not a failed recovery. When a gap
    // opens we should accelerate immediately and never have backed up.
    DriverAiState waiting{};
    auto queued = MakeNorthPose(0, 0, 0);
    std::vector<DynamicObstacle> queueFront{{ObstacleKind::Vehicle, 0, 6, 0, 0, 1.05f}};
    for (uint32_t t = 1000; t <= 5000; t += 100) {
        auto cmd = StepAutonomousDriver(DriveMode::DrivingHurry, queued, straightNorth, blockedBothSides,
                                        queueFront, ai, waiting, t);
        assert(cmd.stage == RecoveryStage::Normal && cmd.gasPedal == 0 && cmd.brakePedal > 0);
    }
    auto released = StepAutonomousDriver(DriveMode::DrivingHurry, queued, straightNorth, ClearWhiskers(),
                                         {}, ai, waiting, 5200);
    assert(released.gasPedal > 0 && released.stage == RecoveryStage::Normal);

    DriverAiState boxed{};
    std::vector<DynamicObstacle> rearCar{{ObstacleKind::Vehicle, 0, -8, 0, 7, 1.05f}};
    for (uint32_t t : {1000u, 2400u, 4000u}) {
        auto cmd = StepAutonomousDriver(DriveMode::DrivingHurry, queued, straightNorth, wallFront,
                                        rearCar, ai, boxed, t);
        assert(cmd.stage == RecoveryStage::Normal && cmd.gasPedal == 0);
    }
    auto safeReverse = StepAutonomousDriver(DriveMode::DrivingHurry, queued, straightNorth, wallFront,
                                            {}, ai, boxed, 4200);
    assert(safeReverse.stage == RecoveryStage::Reversing);
    auto interrupted = StepAutonomousDriver(DriveMode::DrivingHurry, queued, straightNorth, wallFront,
                                            rearCar, ai, boxed, 4400);
    assert(interrupted.gasPedal == 0);

    // 8. Compact Multi-stage Stuck Recovery Watchdog & Emergency Reposition.
    DriverAiState st{};
    ai.stuckTimeoutSeconds = 1.6f;
    ai.flippedTimeoutSeconds = 1.3f;
    ai.enableEmergencyReposition = true;

    // 8a. Brief polite yield to a slowly moving car blocking both sides does NOT trigger reversing immediately.
    VehiclePose stoppedPose = MakeNorthPose(0.0f, 0.0f, 0.0f);
    std::vector<DynamicObstacle> slowCarBlocking = {{ObstacleKind::Vehicle, 0.0f, 7.0f, 0.0f, 1.8f, 1.05f}};
    ActuatorOutput y0 = StepAutonomousDriver(DriveMode::DrivingNormal, stoppedPose, straightNorth, blockedBothSides,
                                             slowCarBlocking, ai, st, 1000);
    ActuatorOutput y1 = StepAutonomousDriver(DriveMode::DrivingNormal, stoppedPose, straightNorth, blockedBothSides,
                                             slowCarBlocking, ai, st, 2000);
    assert(y0.stage == RecoveryStage::Normal && y1.stage == RecoveryStage::Normal);

    // 8b. Reverse-until-clear recovery: keeps backing out until BOTH walls AND cars ahead are clear,
    //     then resumes Normal Pure Pursuit immediately (no blind ForwardSwing).
    ResetDriverAiState(st);
    WhiskerReadings trappedWall = ClearWhiskers();
    trappedWall.frontCenterDist = 2.0f;
    trappedWall.frontRightInnerDist = 2.5f;
    trappedWall.frontRightOuterDist = 2.0f;

    StepAutonomousDriver(DriveMode::DrivingNormal, stoppedPose, straightNorth, trappedWall, {}, ai, st, 1000);
    ActuatorOutput r1 = StepAutonomousDriver(DriveMode::DrivingNormal, stoppedPose, straightNorth, trappedWall, {}, ai, st, 2700);
    assert(r1.stage == RecoveryStage::Reversing);
    assert(r1.gasPedal < -0.5f);
    assert(r1.steerAngleRad < 0.0f);  // steer right while reversing swings nose toward open left side

    // Even after 1.5 s, if a blocking car is still 3.5 m ahead (whiskers clear, car NOT clear), KEEP reversing!
    std::vector<DynamicObstacle> carStillBlocking = {{ObstacleKind::Vehicle, 0.0f, 8.0f, 0.0f, 0.0f, 1.05f, 0.0f, 0.0f, 1.0f}};
    ActuatorOutput rKeepRev = StepAutonomousDriver(DriveMode::DrivingNormal, stoppedPose, straightNorth, ClearWhiskers(),
                                                   carStillBlocking, ai, st, 4200);
    assert(rKeepRev.stage == RecoveryStage::Reversing && rKeepRev.gasPedal < -0.5f);

    // Once front is genuinely clear of both walls & cars AND aligned with road -> immediately resumes Normal!
    ActuatorOutput rEarlyDone = StepAutonomousDriver(DriveMode::DrivingNormal, stoppedPose, straightNorth, ClearWhiskers(), {}, ai, st, 4400);
    assert(rEarlyDone.stage == RecoveryStage::Normal && rEarlyDone.gasPedal > 0.0f);

    // If aligned straight with open sides while backing away from a centered wall -> backs straight (|steer| < 0.05)!
    ResetDriverAiState(st);
    WhiskerReadings flatFrontWall = ClearWhiskers();
    flatFrontWall.frontCenterDist = 2.0f;
    StepAutonomousDriver(DriveMode::DrivingNormal, stoppedPose, straightNorth, flatFrontWall, {}, ai, st, 1000);
    ActuatorOutput rStraight = StepAutonomousDriver(DriveMode::DrivingNormal, stoppedPose, straightNorth, flatFrontWall, {}, ai, st, 2700);
    assert(rStraight.stage == RecoveryStage::Reversing && std::fabs(rStraight.steerAngleRad) < 0.05f);

    // If still angled perpendicular to the road (facing east while path is north) -> keeps reversing to align nose!
    ResetDriverAiState(st);
    VehiclePose sidewaysPose = MakeNorthPose(0.0f, 0.0f, 0.0f);
    sidewaysPose.fwdX = 1.0f;
    sidewaysPose.fwdY = 0.0f;
    sidewaysPose.rightX = 0.0f;
    sidewaysPose.rightY = -1.0f;
    StepAutonomousDriver(DriveMode::DrivingNormal, sidewaysPose, straightNorth, trappedWall, {}, ai, st, 1000);
    StepAutonomousDriver(DriveMode::DrivingNormal, sidewaysPose, straightNorth, trappedWall, {}, ai, st, 2700);
    ActuatorOutput rAlign = StepAutonomousDriver(DriveMode::DrivingNormal, sidewaysPose, straightNorth, ClearWhiskers(), {}, ai, st, 3300);
    assert(rAlign.stage == RecoveryStage::Reversing && rAlign.steerAngleRad < -0.1f);

    // Hurry mode triggers recovery even faster (1.2 s) than Normal!
    ResetDriverAiState(st);
    StepAutonomousDriver(DriveMode::DrivingHurry, stoppedPose, straightNorth, trappedWall, {}, ai, st, 1000);
    ActuatorOutput rHurryFast = StepAutonomousDriver(DriveMode::DrivingHurry, stoppedPose, straightNorth, trappedWall, {}, ai, st, 2250);
    assert(rHurryFast.stage == RecoveryStage::Reversing);

    // Complete 2 recovery cycles without moving -> 3rd stuck timeout triggers EmergencyReposition!
    st.recoveryStage = RecoveryStage::Normal;
    st.consecutiveRecoveryCycles = 2;
    st.progressInit = true;
    st.anchorX = 0.0f;
    st.anchorY = 0.0f;
    st.anchorMs = 10000;
    ActuatorOutput rEmerg = StepAutonomousDriver(DriveMode::DrivingNormal, stoppedPose, straightNorth, trappedWall, {}, ai, st, 11800);
    assert(rEmerg.stage == RecoveryStage::EmergencyReposition);
    assert(rEmerg.requestEmergencyReposition == true);

    // 8c. Flipped upside-down car -> triggers EmergencyReposition after flippedTimeoutSeconds (1.3s).
    ResetDriverAiState(st);
    VehiclePose flippedPose = MakeNorthPose(0.0f, 0.0f, 0.0f, -0.8f);
    ActuatorOutput f0 = StepAutonomousDriver(DriveMode::DrivingNormal, flippedPose, straightNorth, ClearWhiskers(), {}, ai, st, 20000);
    assert(!f0.requestEmergencyReposition);
    ActuatorOutput f1 = StepAutonomousDriver(DriveMode::DrivingNormal, flippedPose, straightNorth, ClearWhiskers(), {}, ai, st, 21400);
    assert(f1.requestEmergencyReposition == true && f1.stage == RecoveryStage::EmergencyReposition);

    // 8d. HoldStopped mode (used by Boarding/PulledOver/Arrived/Exiting) never triggers stuck recovery.
    ResetDriverAiState(st);
    ActuatorOutput h0 = StepAutonomousDriver(DriveMode::HoldStopped, stoppedPose, straightNorth, trappedWall, {}, ai, st, 30000);
    ActuatorOutput h1 = StepAutonomousDriver(DriveMode::HoldStopped, stoppedPose, straightNorth, trappedWall, {}, ai, st, 45000);
    assert(h0.stage == RecoveryStage::Normal && h1.stage == RecoveryStage::Normal);
    assert(h1.gasPedal == 0.0f && h1.brakePedal == 1.0f && h1.handbrake);

    // 9. Uphill road-slope whisker filtering & GPS route hysteresis (no mid-ride route switching).
    assert(IsDrivableGroundHit(0.85f, 14.2f, 14.0f, false) == true);   // sloped uphill pavement
    assert(IsDrivableGroundHit(0.70f, 14.5f, 14.0f, false) == true);   // steep San Fierro hill (~45 deg)
    assert(IsDrivableGroundHit(0.10f, 13.7f, 14.0f, false) == true);   // low curb graze below vehicle center
    assert(IsDrivableGroundHit(0.05f, 14.5f, 14.0f, false) == false);  // vertical wall/building
    assert(IsDrivableGroundHit(0.95f, 14.2f, 14.0f, true) == false);   // another vehicle's flat hood is NOT ground

    DriverAiState rSt{};
    DriveTarget farDest{0.0f, 500.0f, 14.0f, true};
    std::vector<RoadPoint> routeA = {{0.0f, 0.0f}, {0.0f, 200.0f}, {0.0f, 500.0f}};
    std::vector<RoadPoint> routeB = {{0.0f, 0.0f}, {80.0f, 100.0f}, {80.0f, 400.0f}, {0.0f, 500.0f}};
    // Initial route is always adopted.
    assert(ShouldAdoptNewRoute(MakeNorthPose(0.0f, 5.0f, 12.0f), farDest, rSt, routeA, 1.0f, 1000, false) == true);
    rSt.cachedRoute = routeA;
    rSt.routeLocked = true;
    rSt.lockedRouteTarget = {0.0f, 500.0f};
    rSt.lockedRouteReach = 1.0f;
    rSt.routeLockedMs = 1000;

    // 1 Hz GPS tie-break switching to alternate street routeB while car is on routeA -> REJECTED!
    assert(ShouldAdoptNewRoute(MakeNorthPose(2.0f, 40.0f, 15.0f), farDest, rSt, routeB, 1.0f, 6000, false) == false);

    // Destination changed (> 15m) -> ADOPTED!
    DriveTarget newDest{200.0f, 500.0f, 14.0f, true};
    assert(ShouldAdoptNewRoute(MakeNorthPose(2.0f, 40.0f, 15.0f), newDest, rSt, routeB, 1.0f, 2000, false) == true);

    // Genuinely off-route (> 22 m) for >= 0.5 s -> ADOPTED immediately even within 3 s cooldown!
    rSt.offRouteSinceMs = 1500;
    assert(ShouldAdoptNewRoute(MakeNorthPose(30.0f, 100.0f, 12.0f), farDest, rSt, routeB, 1.0f, 2100, false) == true);

    // Endpoint extension: locked route ended 80 m short of target even with reach == 1.0 -> adopts closer route!
    rSt.cachedRoute = {{0.0f, 0.0f}, {0.0f, 420.0f}};
    rSt.lockedRouteReach = 1.0f;
    rSt.offRouteSinceMs = 0;
    std::vector<RoadPoint> fullToEnd = {{0.0f, 50.0f}, {0.0f, 495.0f}};
    assert(ShouldAdoptNewRoute(MakeNorthPose(0.0f, 50.0f, 15.0f), farDest, rSt, fullToEnd, 1.0f, 6000, false) == true);

    // Partial frontier (< 0.95 reach) adopts longer forward route, rejects backward U-turn.
    rSt.cachedRoute = {{0.0f, 0.0f}, {0.0f, 150.0f}};
    rSt.lockedRouteReach = 0.35f;
    rSt.offRouteSinceMs = 0;
    std::vector<RoadPoint> extendedFwd = {{0.0f, 50.0f}, {0.0f, 300.0f}, {0.0f, 500.0f}};
    std::vector<RoadPoint> extendedBack = {{0.0f, 50.0f}, {0.0f, 10.0f}, {0.0f, 500.0f}};
    assert(ShouldAdoptNewRoute(MakeNorthPose(0.0f, 50.0f, 15.0f), farDest, rSt, extendedFwd, 0.95f, 6000, false) == true);
    assert(ShouldAdoptNewRoute(MakeNorthPose(0.0f, 50.0f, 15.0f), farDest, rSt, extendedBack, 0.95f, 6000, false) == false);

    // Overlapping loop: look ahead along the lower road, then use the upper
    // road after ascending. The passing offset must preserve elevation.
    std::vector<RoadPoint> loop = {{0,-30,5}, {0,30,5}, {40,30,9}, {40,0,12}, {-40,0,12}};
    auto crossing = MakeNorthPose(4, 0, 12);
    crossing.z = 6;
    auto below = ComputePurePursuit(crossing, loop, aiLane, 0);
    assert(below.closestSegment == 0 && below.lookaheadPoint.y > 10 && below.lookaheadPoint.z == 5);
    crossing.z = 13;
    auto above = ComputePurePursuit(crossing, loop, aiLane, 0);
    assert(above.closestSegment == 3 && above.lookaheadPoint.z == 12);
    rSt.routeLockedMs = 5900;
    assert(ShouldAdoptNewRoute(crossing, farDest, rSt, loop, 1.f, 6000, false));

    // 10. Lane-aware Pure Pursuit, oncoming traffic closing prediction, and multi-lane passing preference.
    // 10a. Single-lane one-way ramp (laneOffset = 0) drives dead center; divided median boulevard uses its laneOffset.
    std::vector<RoadPoint> oneWayRamp = {
        {0.f, 0.f, 0.f, 0.0f, 1u, 0u},
        {0.f, 40.f, 0.f, 0.0f, 1u, 0u},
        {0.f, 80.f, 0.f, 0.0f, 1u, 0u},
    };
    PurePursuitOutput ppRamp = ComputePurePursuit(MakeNorthPose(0.0f, 5.0f, 12.0f), oneWayRamp, aiLane, 0);
    assert(std::fabs(ppRamp.lookaheadPoint.x) < 0.1f && std::fabs(ppRamp.steerAngleRad) < 0.02f);

    std::vector<RoadPoint> dividedBlvd = {
        {0.f, 0.f, 0.f, 3.4f, 2u, 2u},
        {0.f, 40.f, 0.f, 3.4f, 2u, 2u},
        {0.f, 80.f, 0.f, 3.4f, 2u, 2u},
    };
    PurePursuitOutput ppBlvd = ComputePurePursuit(MakeNorthPose(0.0f, 5.0f, 12.0f), dividedBlvd, aiLane, 0);
    assert(ppBlvd.lookaheadPoint.x > 3.0f);

    // 10b. Fast oncoming car 42 m ahead in the left lane (-18 m/s) MUST block left overtaking in PlanTraffic
    //      and EvaluateObstacles so the driver does not swerve head-on into oncoming traffic!
    std::vector<RoadPoint> twoLaneNorth;
    for (int i = 0; i <= 10; ++i) {
        twoLaneNorth.push_back({2.0f, i * 10.0f, 0.0f, 2.0f, 1u, 1u});
    }
    VehiclePose rightLaneFast = MakeNorthPose(2.0f, 0.0f, 18.0f);
    std::vector<DynamicObstacle> stoppedPlusOncoming = {
        {ObstacleKind::Vehicle, 2.0f, 18.0f, 0.0f, 0.0f, 1.05f, 0.0f, 0.0f, 1.0f},     // stopped car in our lane
        {ObstacleKind::Vehicle, -1.4f, 42.0f, 0.0f, -18.0f, 1.05f, 0.0f, 0.0f, -1.0f}, // oncoming car in left lane!
    };
    TrafficPlan onPlan{};
    WhiskerReadings wallOnRight = ClearWhiskers();
    wallOnRight.frontRightOuterDist = 2.0f;  // sidewalk/curb blocks passing right
    PlanTraffic(rightLaneFast, twoLaneNorth, 0, stoppedPlusOncoming, false, 1000, onPlan, wallOnRight, 2.0f);
    assert(onPlan.evaluated && onPlan.trace.freeMeters[1] < 16.0f && onPlan.trace.shift == 0.0f);
    ObstacleAssessment obsOncoming = EvaluateObstacles(rightLaneFast, wallOnRight, stoppedPlusOncoming, ai);
    assert(obsOncoming.desiredLaneShift == 0.0f);

    // 10c. Two-way 4-lane boulevard (forwardLanes=2, oppositeLanes=2): when a car stops ahead in our inner lane,
    //      prefers passing RIGHT into the legal same-direction outer lane instead of crossing into oncoming traffic!
    std::vector<RoadPoint> fourLaneNorth;
    for (int i = 0; i <= 10; ++i) {
        fourLaneNorth.push_back({2.0f, i * 10.0f, 0.0f, 2.0f, 2u, 2u});
    }
    std::vector<DynamicObstacle> stoppedInner = {
        {ObstacleKind::Vehicle, 2.0f, 18.0f, 0.0f, 0.0f, 1.05f, 0.0f, 0.0f, 1.0f},
    };
    TrafficPlan blvdPlan{};
    PlanTraffic(rightLaneFast, fourLaneNorth, 0, stoppedInner, false, 1000, blvdPlan, ClearWhiskers(), 2.0f);
    assert(blvdPlan.evaluated && blvdPlan.trace.shift > 2.0f);  // chooses legal same-direction RIGHT lane!

    // 10d. Oncoming car approaching while we're out in the left lane -> aborts left hold and merges right!
    DriverAiState abortSt{};
    abortSt.activeLaneShift = -3.4f;
    abortSt.laneShiftHoldUntilMs = 5000;
    VehiclePose inLeftLane = MakeNorthPose(-1.4f, 0.0f, 14.0f);
    std::vector<DynamicObstacle> headOn = {
        {ObstacleKind::Vehicle, -1.4f, 30.0f, 0.0f, -16.0f, 1.05f, 0.0f, 0.0f, -1.0f},
        {ObstacleKind::Vehicle, 2.0f, 2.0f, 0.0f, 0.0f, 1.05f, 0.0f, 0.0f, 1.0f},
    };
    StepAutonomousDriver(DriveMode::DrivingNormal, inLeftLane, straightNorth, ClearWhiskers(), headOn, aiPass, abortSt, 1000);
    assert(abortSt.activeLaneShift > -3.4f);  // moving back RIGHT away from oncoming car!

    TestWorldPrediction();
    TestTrajectoryPlanning();
    TestFollowPlanAndClosedLoop();
    std::puts("AskForRide C++ unit tests: OK");
    return 0;
}
