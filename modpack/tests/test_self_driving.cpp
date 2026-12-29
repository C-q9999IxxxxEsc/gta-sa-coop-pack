#include <cassert>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "config.h"
#include "blood_driver.h"
#include "planner_driver.h"
#include "game_sa.h"
#include "ini_text.h"
#include "path_generation.h"
#include "path_geometry.h"
#include "plan_follower.h"
#include "planner_runtime.h"
#include "trajectory_planning.h"
#include "vehicle_physics.h"
#include "waypoint.h"
#include "world_prediction.h"
#include "../../src/client/entities/vehicle/PlayerSteering.h"
#include "../../src/client/shared/api/VehicleDriveApi.h"
#include "NativeCases.h"
#include "SelfDrivingProperties.h"

namespace {

using namespace selfdrive;
using drive::RoadPoint;

// Expected coordinates below are worked out for these values, not for the shipped tuning.
planning::GenerationConfig FixedGeometry() {
    planning::GenerationConfig cfg;
    cfg.previewSeconds = 3.5f;
    cfg.minPreviewM = 30.f;
    cfg.localPreviewM = 48.f;
    cfg.clearanceM = .35f;
    cfg.roadsideM = 5.4f;
    cfg.roadsideCandidateOffsetM = 0.f;
    cfg.allowOccupiedBypass = false;
    return cfg;
}

// The simulator uses MakePlannerConfig() and most tests use default structs. Both must be the shipped INI.
void TestSharedDefaults() {
    const auto shipped = MakePlannerConfig();
    assert(shipped.path == planning::GenerationConfig{});
    assert(shipped.trajectory == planning::TrajectoryConfig{});
    assert(shipped.follow == planning::FollowConfig{});
    assert(shipped.prediction.horizonSec == planning::PredictionConfig{}.horizonSec);
    assert(shipped.prediction.maxRangeM == planning::PredictionConfig{}.maxRangeM);
    assert(shipped.replanIntervalMs == PlannerSettings{}.replanIntervalMs);
    assert(MakePlannerConfig({}, true).trajectory.desiredSpeedMps == PlannerSettings{}.hurrySpeedMps);
    const auto& t = shipped.trajectory;
    assert(t.comfortBrakeMps2 < t.cornerBrakeMps2 && t.cornerBrakeMps2 < t.emergencyBrakeMps2);
}

planning::RoadAhead StraightRoad() {
    namespace p = selfdrive::planning;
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
}

void TestPlayerDriveHandoff() {
    // SampleVehiclePose reads the placement and velocity via the 1.0 US vehicle view.
    struct CarFixture : sa::CVehicle { unsigned char fields[0xA18]; } car{};
    PlannerDriverState state;
    drive::Api api{};
    api.setControlOverride = [](int32_t handle, const drive::ControlOverride* cmd) {
        assert(handle == 42 && cmd->brakePedal == 1.f && cmd->gasPedal == 0.f && cmd->handbrake);
        return 1;
    };
    auto hold = [&] {
        return TickLivePlannerDriver(&car, 42, RideDriveMode::HoldStopped,
                                     {}, {}, nullptr, state, &api, 5000, true);
    };
    assert(hold().usingDirectPhysics);
    api.setControlOverride = [](int32_t, const drive::ControlOverride*) { return 0; };
    assert(!hold().usingDirectPhysics);
    // Without the bridge the driver reports no control. A script command would crash here.
    api.setControlOverride = nullptr;
    assert(!hold().usingDirectPhysics);
    const auto result = TickLivePlannerDriver(&car, 42, RideDriveMode::DrivingNormal,
                                              {0, 100, true}, {}, nullptr, state, nullptr, 5000, true);
    assert(!result.usingDirectPhysics && !result.usingPlanner);
}

void TestStopsAtClosedRoad() {
    PlannerDriverState state;
    state.hasRoute = true;
    state.route = {{0, 0, 10}, {0, 100, 10}, {0, 110, 10}};
    state.routeReach = drive::kRoadClosed;
    assert(!AtClosedRoad(state, {2, 50, 10}, 0));    // a long way to go
    assert(!AtClosedRoad(state, {2, 98, 10}, 8));    // still rolling
    assert(AtClosedRoad(state, {2, 98, 10}, .2f));   // held up 12 m before it
    assert(AtClosedRoad(state, {2, 108, 10}, 3));
    assert(AtClosedRoad(state, {2, 114, 10}, 3));    // past its end
    assert(!AtClosedRoad(state, {60, 110, 10}, 0));  // on another road
    state.routeReach = 1.f;
    assert(!AtClosedRoad(state, {2, 110, 10}, 0));
}

// The raised barrier at the San Fierro crossing (-1988, -587), model 1374, 78 degrees up.
void TestRaisedBarrier() {
    struct Fixture : sa::CEntity { unsigned char fields[0x100]; } barrier{};
    sa::CMatrix matrix{};
    matrix.right = {1.f, 0.f, 0.f};
    matrix.forward = {0.f, .2f, .98f};
    matrix.up = {0.f, -.98f, .2f};
    barrier.Matrix() = &matrix;
    const planning::SolidPart arm{{0.f, 2.65f, .15f}, {.12f, 3.89f, .23f}, 0.f};
    const auto box = planning::geometry::Upright(ReadObjectPose(&barrier), arm, {});
    assert(box.half.y < 1.1f);                            // not 3.9 m across the road
    assert(box.top > 6.f && box.center.y - box.half.y > -1.f);
}

void TestSteeringFan() {
    namespace p = selfdrive::planning;
    const auto generate = p::GeneratePaths;
    p::WorldSnapshot w;
    p::GenerationConfig cfg = FixedGeometry();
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

void TestAxlePhysics() {
    namespace p = selfdrive::planning;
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

void TestPlayerSteeringFactor() {
    namespace p = selfdrive::planning;
    const auto model = p::AdmiralAxlePhysics();
    const double lock = model.vehicle.steeringLockRad;
    auto at = [](double speed, double right = 0) {
        p::AxleState s{{0, 0, 0, speed, 0}};
        s.rightMps = right;
        return s;
    };
    auto factor = [&](double steer, p::AxleState s, bool hand = false) {
        return p::PlayerSteeringFactor(steer, s, hand, model);
    };
    assert(factor(.1, at(0)) == 1 && factor(.1, at(-28)) == 1 && factor(.1, at(14)) == 1);
    // The same sum in GTA units: tarmac 4.5, traction multiplier .65, speed in m/s / 50.
    const double traction = .65 * .004 * .25;
    for (double speed : {18., 22., 28., 34.}) {
        const double gta = std::asin(std::min(1., 4.5 * traction * 4 * 4 / (speed * speed / 2500))) / lock;
        assert(gta < 1 && std::abs(factor(.1, at(speed)) - gta) < 1e-9);
        assert(factor(.01, at(speed)) == factor(-.5, at(speed)));
    }
    // Countersteering and the handbrake keep the whole angle; sliding into the turn does not.
    assert(factor(-.1, at(28, 2.6)) == 1 && factor(.1, at(28, -2.6)) == 1);
    assert(factor(-.1, at(28, 2.4)) < 1 && factor(.1, at(28, -2.4)) < 1);
    assert(factor(.1, at(28, 2.6)) < 1 && factor(-.1, at(28, -2.6)) < 1);
    assert(factor(.1, at(28), true) == 1);

    // Off by default: NPC drivers and our present override. When on, it equals sending the narrowed angle.
    const auto full = p::SimulateAxles(at(28), {.steerRad=.1}, model, .04);
    const auto cut = p::SimulateAxles(at(28), {.steerRad=.1, .playerSteeringCut=true}, model, .04);
    const auto sent = p::SimulateAxles(at(28), {.steerRad=.1*factor(.1, at(28))}, model, .04);
    assert(cut.yawRateRadS == sent.yawRateRadS && cut.yawRateRadS < full.yawRateRadS);
}

// Runs the code that replaces GTA's multiplication, with esi and st0 as at 0x6B2A2E.
float SteerThroughStub(void* car, float factor) {
    float out{};
    __asm__ volatile("flds %1\n\tcalll *%2\n\tfstps %0"
                     : "=m"(out) : "m"(factor), "r"(&CoopPlayerSteerStub), "S"(car)
                     : "cc", "memory", "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
    return out;
}

void TestPlayerSteeringStub() {
    assert(coop::kPlayerSteerFactorCode[0] == 0xD8 && coop::kPlayerSteerFactorCode[2] == 0x94);
    alignas(4) unsigned char ours[0x500]{}, other[0x500]{};
    const float steer = .2f;
    std::memcpy(ours + 0x494, &steer, sizeof steer);
    std::memcpy(other + 0x494, &steer, sizeof steer);
    // Manual driving: nothing named, GTA's factor stands.
    CoopFullSteerCar = nullptr;
    assert(SteerThroughStub(ours, .5f) == .1f);
    // Another car neither gains the full angle nor uses up our turn.
    CoopFullSteerCar = ours;
    assert(SteerThroughStub(other, .5f) == .1f && CoopFullSteerCar == ours);
    assert(SteerThroughStub(ours, .5f) == steer);
    // One tick only.
    assert(!CoopFullSteerCar && SteerThroughStub(ours, .5f) == .1f);
}

void TestRuntimeHandlingPhysics() {
    namespace p = selfdrive::planning;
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
    namespace p = selfdrive::planning;
    p::WorldSnapshot w;
    p::GenerationConfig cfg = FixedGeometry();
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
    // Match the lattice's 12 m horizon plus the guide's 4 m derivative window.
    const auto arcSegments = p::geometry::Corridor(arc, {}, 16.f);
    const auto arcTarget = p::geometry::Guide{
        arcSegments,p::geometry::HomeLane(arcSegments),0.f}.Target(12.f);
    assert(std::abs(arcTarget.curvature-1.f/radius)<.01f);

    // One layer ends on the bend. The inside offset must turn more sharply
    // and the outside offset more gently, including opposing-lane anchors.
    p::WorldSnapshot curved;
    curved.ego.profile = w.ego.profile;
    curved.road = arc;
    auto arcCfg = cfg;
    arcCfg.minPreviewM = arcCfg.maxPreviewM = 12.f;
    arcCfg.roadsideCandidateOffsetM = 2.2f;
    auto checkOffset = [&](float offset) {
        const auto paths = p::GenerateLocalPaths(curved, arcCfg);
        const auto it = std::find_if(paths.begin(), paths.end(), [&](const auto& path) {
            return path.id.family == p::PathFamily::Bypass && std::abs(path.lateralOffsetM-offset)<.05f;
        });
        assert(it != paths.end());
        const float k = arcTarget.curvature;
        const float expected = k / (1.f + k * it->lateralOffsetM);
        assert(std::abs(it->points.back().curvaturePerM - expected) < .0001f);
    };
    checkOffset(2.2f);
    checkOffset(-2.2f);
    arcCfg.roadsideCandidateOffsetM = 0.f;
    for (auto& wp : curved.road.waypoints) {
        if (wp.exits.empty()) continue;
        auto& link = wp.exits.front();
        const auto center = link.lanes->front().anchor;
        const auto dir = *link.direction;
        link.lanes->push_back({0,-1,{center.x-2.2f*dir.y,center.y+2.2f*dir.x},-2.2f});
    }
    checkOffset(-2.2f);

    // At a very tight corner the inside sample crosses the centre of
    // curvature. Reject it before building edges, but keep the outside node.
    for (float sign : {-1.f,1.f}) {
        BuildLiveRoadAhead(curved, {{0,0,0,0,1,0},{0,10,0,0,1,0},{0,12,0,0,1,0},
                                   {2*sign,12,0,0,1,0},{10*sign,12,0}}, 1,1,10*sign,12);
        arcCfg.roadsideM = arcCfg.roadsideCandidateOffsetM = 6.5f;
        const auto segments = p::geometry::Corridor(curved.road, {}, 16.f);
        const auto mid = p::geometry::Guide{segments,0,0.f}.Target(12.f);
        assert(1.f + mid.curvature*sign*6.5f < 0.f);
        const auto lattice = p::BuildLattice(curved,arcCfg);
        bool outside = false;
        for (size_t i=1;i<lattice.nodes.size();++i) {
            const auto point = lattice.nodes[i].point;
            const float d = (point.x-mid.p.x)*mid.tangent.y - (point.y-mid.p.y)*mid.tangent.x;
            assert(1.f + mid.curvature*d > 0.f);
            outside |= std::abs(d+sign*6.5f)<.01f;
        }
        assert(outside);
    }

    // On this short approach the copied curvature pushed the outside spline
    // past steering lock, leaving PlanDriving with only the steering fan.
    curved.ego.profile.wheelbaseM = 3.48f;
    curved.ego.profile.steeringLockRad = .523599f;
    curved.ego.motion.velocityMps.y = 7.f;
    BuildLiveRoadAhead(curved, {{0,0,0,0,1,0},{0,3,0,0,1,0},{-2,6,0,0,1,0},
                               {-14,6,0,0,1,0},{-60,6,0}}, 1,1,-60,6);
    auto turnCfg = cfg;
    turnCfg.roadsideCandidateOffsetM = 2.f;
    turnCfg.roadsideM = 6.5f;
    const auto turn = p::PlanDriving(curved,{},turnCfg);
    assert(turn.status == p::PlanStatus::FeasibleOptimal && turn.Selected());
    assert(turn.Selected()->trajectory.pathId.family == p::PathFamily::Bypass);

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
    namespace p = selfdrive::planning;
    constexpr float a=.021f, b=.121f;
    static_assert(b-a>=.1f && a+.05f>b-.05f);
    static_assert(p::geometry::GapEntryOffset(0.f,a,b)==std::midpoint(a,b));
    static_assert(p::geometry::GapEntryOffset(1.f,a,b)==std::midpoint(a,b));
    static_assert(p::geometry::GapEntryOffset(.3f,.2f,.4f)==.3f);
    p::WorldSnapshot w;
    w.ego.profile.bounds=p::Bounds{{-1,-2,-1},{1,2,1}};
    w.ego.profile.wheelbaseM=3;
    w.ego.profile.steeringLockRad=.52f;
    BuildLiveRoadAhead(w,{{-1.75f,0,0,1.75f,1,1},{-1.75f,60,0}},1,1,0,60);
    p::GenerationConfig cfg = FixedGeometry();
    cfg.minPreviewM=cfg.maxPreviewM=42;
    w.vehicles={w.ego,w.ego};
    for (auto& car : w.vehicles) car.hasDriver=true; // queued traffic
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

    // Eleven lane guides compete for ten slots. The only reachable opening
    // admits centers from x=.5 to 2; retain both its center and nearest entry.
    w.vehicles.clear();
    auto& lanes=*w.road.waypoints.front().exits.front().lanes;
    lanes.clear();
    for (int i=0;i<7;++i) lanes.push_back({i,1,{2.5f*i,30},2.5f*i});
    for (int i=1;i<=4;++i) lanes.push_back({i,-1,{-2.5f*i,30},-2.5f*i});
    cfg.roadsideM=10.5f;
    for (auto bounds : {p::Bounds{{-7.8f,11.9f,-1},{-.85f,12.1f,1}},
                        p::Bounds{{3.35f,11.9f,-1},{12.5f,12.1f,1}}}) {
        auto& wall=w.objects.emplace_back();
        wall.collisionEnabled=true;
        wall.model.bounds=bounds;
    }
    const auto full=p::BuildLattice(w,cfg);
    assert(full.nodes.size()==11 && full.nodes[1].point.x==0 && full.nodes[1].status==2);
    for (float x : {15.f,-10.f,1.25f,.55f}) {
        assert(std::any_of(full.nodes.begin()+1,full.nodes.end(),[&](const auto& n) {
            return n.status==0 && std::abs(n.point.x-x)<.01f;
        }));
    }
    assert(std::any_of(full.edges.begin(),full.edges.end(),[&](const auto& edge) {
        return edge.from==0 && edge.status==0 && std::abs(full.nodes[edge.to].point.x-1.25f)<.01f;
    }));
    // The two entries are close enough for path selection to merge them.
    assert(std::any_of(full.paths.begin(),full.paths.end(),[](const auto& path) {
        return path.id.family==p::PathFamily::Bypass && path.lateralOffsetM>=.5f && path.lateralOffsetM<=2.f;
    }));

    // With traffic across the entire right side, discard solid non-home knots first.
    w.objects.back().model.bounds->max.x=26.f;
    w.objects.back().velocityMps=p::Vec3{0,1,0};
    const auto mixed=p::BuildLattice(w,cfg);
    assert(mixed.nodes.size()==11 && mixed.nodes[1].status==2);
    assert(std::none_of(mixed.nodes.begin()+2,mixed.nodes.end(),[](auto n){ return n.status==2; }));
    assert(std::any_of(mixed.nodes.begin()+2,mixed.nodes.end(),[](auto n){ return n.status==1; }));
}

void TestLatticeNonfiniteInputs() {
    namespace p = selfdrive::planning;
    p::WorldSnapshot w;
    w.ego.profile.bounds=p::Bounds{{-1,-2,-1},{1,2,1}};
    w.ego.profile.wheelbaseM=3.f;
    w.ego.profile.steeringLockRad=.52f;
    BuildLiveRoadAhead(w,{{0,0,0,0,1,0},{0,60,0}},1,1,0,60);
    const float nan=std::numeric_limits<float>::quiet_NaN();
    const float inf=std::numeric_limits<float>::infinity();
    p::GenerationConfig cfg;
    auto reject = [&](float& field, float value) {
        const float saved=field;
        field=value;
        const auto lattice=p::BuildLattice(w,cfg);
        assert(lattice.nodes.empty() && lattice.paths.empty());
        field=saved;
    };
    reject(w.ego.motion.velocityMps.x,nan);
    reject(w.ego.motion.pose.position.y,inf);
    reject(w.ego.motion.pose.headingRad,nan);
    reject(w.ego.steerRad,nan);
    reject(w.ego.profile.bounds->max.x,nan);
    reject(w.road.match->fraction,nan);
    reject(w.road.waypoints.front().exits.front().lanes->front().anchor.x,nan);
    reject(cfg.clearanceM,nan);
    reject(cfg.roadsideM,inf);
    reject(cfg.previewSeconds,inf);

    // Ignore only the malformed parts, keeping the real blocker in the search.
    auto& object=w.objects.emplace_back();
    object.collisionEnabled=true;
    auto& parts=object.solids.emplace();
    parts.push_back({{0,14,0},{1,2,1},0});
    const auto clean=p::BuildLattice(w,cfg);
    assert(clean.obstacles.size()==1 && !clean.paths.empty());
    parts.push_back({{nan,14,0},{1,2,1},0});
    parts.push_back({{3,14,0},{1,inf,1},0});
    parts.push_back({{-3,14,0},{1,2,1},nan});
    auto& traffic=w.vehicles.emplace_back(w.ego);
    traffic.motion.pose.position.x=nan;
    const auto filtered=p::BuildLattice(w,cfg);
    assert(filtered.obstacles.size()==1 && filtered.nodes.size()==clean.nodes.size());
    assert(filtered.paths.size()==clean.paths.size());
    for (size_t i=0;i<clean.paths.size();++i) {
        assert(filtered.paths[i].id==clean.paths[i].id);
        assert(filtered.paths[i].lateralOffsetM==clean.paths[i].lateralOffsetM);
        assert(filtered.paths[i].staticGapM==clean.paths[i].staticGapM);
    }
}

void TestStaticClearanceGracefulDegradation() {
    namespace p = selfdrive::planning;
    auto makeRoad = [] {
        p::WorldSnapshot w;
        w.ego.profile.bounds=p::Bounds{{-1,-2,-1},{1,2,1}};
        w.ego.profile.wheelbaseM=3.f;
        w.ego.profile.steeringLockRad=.52f;
        BuildLiveRoadAhead(w,{{-1.75f,0,0,1.75f,1,1},{-1.75f,60,0}},1,1,0,60);
        return w;
    };
    auto addStaticBox = [](p::WorldSnapshot& w, p::Vec3 position, p::Vec3 half) {
        p::WorldObject object;
        object.collisionEnabled=true;
        object.pose.position=position;
        object.solids=std::vector<p::SolidPart>{{{},half,0}};
        w.objects.push_back(std::move(object));
    };
    p::GenerationConfig cfg;
    cfg.minPreviewM=cfg.maxPreviewM=42.f;
    cfg.clearanceM=.40f;

    // Comfort clearance prunes the narrow corridor. The hard-margin retry
    // must retain the center path and report its true 15 cm separating gap.
    auto corridor=makeRoad();
    addStaticBox(corridor,{1.25f,20,0},{.1f,25,3});
    addStaticBox(corridor,{-1.25f,20,0},{.1f,25,3});
    const auto squeezed=p::BuildLattice(corridor,cfg);
    auto squeezePath=std::find_if(squeezed.paths.begin(),squeezed.paths.end(),[](const auto& path) {
        return path.id.family==p::PathFamily::Follow || path.id.family==p::PathFamily::Bypass;
    });
    assert(squeezePath!=squeezed.paths.end() && squeezePath->points.size()>=2);
    assert(std::abs(squeezePath->staticGapM-.15f)<.025f);

    // The only way around a parked car is a 2.5 m opening on its right.
    // Follow straight through the car must not suppress the hard-margin retry.
    auto parked=makeRoad();
    addStaticBox(parked,{-1.6f,20,0},{.1f,25,3});
    addStaticBox(parked,{3.6f,20,0},{.1f,25,3});
    auto& car=parked.vehicles.emplace_back(parked.ego);
    car.motion.pose.position.y=18.f;
    car.motion.velocityMps.y=.1f;
    auto parkingCfg=cfg;
    parkingCfg.allowOccupiedBypass=true;
    parkingCfg.roadsideCandidateOffsetM=2.25f;
    const auto pass=p::GenerateLocalPaths(parked,parkingCfg);
    assert(std::none_of(pass.begin(),pass.end(),[](const auto& path) {
        return path.id.family==p::PathFamily::Follow || path.trafficOverlap;
    }));
    assert(std::any_of(pass.begin(),pass.end(),[&](const auto& path) {
        return path.id.family==p::PathFamily::Bypass && path.lateralOffsetM>2.f &&
               path.staticGapM>=.05f && path.staticGapM<parkingCfg.clearanceM;
    }));
    assert(std::any_of(pass.begin(),pass.end(),[](const auto& path) {
        return path.id.family==p::PathFamily::Stop && path.points.back().position.y<14.f;
    }));

    // A waiting driver or a rolling driverless car can vacate the lane.
    for (bool queued : {true,false}) {
        car.hasDriver=queued;
        car.motion.velocityMps.y=queued ? 0.f : .25f;
        const auto traffic=p::GenerateLocalPaths(parked,parkingCfg);
        assert(std::any_of(traffic.begin(),traffic.end(),[](const auto& path) {
            return path.id.family==p::PathFamily::Follow && path.trafficOverlap;
        }));
    }

    // Starting inside the comfort buffer is recoverable only when the first
    // edge moves clear of the wall; parallel and closing edges remain blocked.
    auto encroached=makeRoad();
    encroached.ego.motion.pose.position.x=-.4637f;
    encroached.ego.motion.pose.headingRad=.25f;
    BuildLiveRoadAhead(encroached,{{-2.25f,0,0,1.75f,1,1},{-2.25f,60,0}},1,1,0,60);
    addStaticBox(encroached,{1.25f,20,0},{.1f,25,3});
    cfg.roadsideCandidateOffsetM=1.5f;
    const auto escape=p::BuildLattice(encroached,cfg);
    assert(!escape.nodes.empty() && escape.nodes.front().status==2);
    assert(std::any_of(escape.edges.begin(),escape.edges.end(),[&](const auto& edge) {
        return edge.from==0 && escape.nodes[edge.to].point.x<-.5f && edge.status<2;
    }));

    // A parallel start has no room to clear the buffer; closing-side edges
    // also remain solid even though the hard-margin retry adds tight paths.
    auto parallelWorld=makeRoad();
    addStaticBox(parallelWorld,{1.25f,20,0},{.1f,25,3});
    const auto rejected=p::BuildLattice(parallelWorld,cfg);
    assert(!rejected.nodes.empty() && rejected.nodes.front().status==2);
    auto parallel=std::find_if(rejected.edges.begin(),rejected.edges.end(),[](const auto& edge) {
        return edge.from==0 && edge.to==1;
    });
    assert(parallel!=rejected.edges.end() && parallel->status==2);
    assert(std::any_of(rejected.edges.begin(),rejected.edges.end(),[&](const auto& edge) {
        return edge.from==0 && rejected.nodes[edge.to].point.x>.1f && edge.status==2;
    }));

    // A block inside the comfort-braking buffer must not erase the Stop path.
    auto nearBlock=makeRoad();
    addStaticBox(nearBlock,{0,2.7f,0},{10,.1f,3});
    const auto nearLattice=p::BuildLattice(nearBlock,cfg);
    auto stop=std::find_if(nearLattice.paths.begin(),nearLattice.paths.end(),[](const auto& path) {
        return path.id.family==p::PathFamily::Stop;
    });
    assert(stop!=nearLattice.paths.end() && stop->points.size()>=2);

    // Already touching a wall across the road: hold, never drive into it.
    auto collision=makeRoad();
    addStaticBox(collision,{0,2.04f,0},{10,.1f,3});
    const auto collided=p::BuildLattice(collision,cfg);
    assert(std::none_of(collided.paths.begin(),collided.paths.end(),[](const auto& path) {
        return path.id.family==p::PathFamily::Follow || path.id.family==p::PathFamily::Bypass;
    }));
    auto prediction=p::PredictWorld(collision,{});
    const auto plan=p::PlanDriving(collision,prediction,cfg,{});
    assert(plan.Selected()->trajectory.samples.back().distanceM < .1f);
}

void TestTrafficOnGrades() {
    namespace p = selfdrive::planning;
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
        auto hasFollow = [&](float z, bool entering=false) {
            p::WorldPrediction prediction;
            auto& actor=prediction.actors.emplace_back();
            actor.bounds={{-1,-2,-1},{1,2,1}};
            auto& samples=actor.modes.emplace_back().samples;
            samples.push_back({0,{entering ? 10.f : 0.f,40,z}});
            if (entering) samples.push_back({1.5f,{0,40,z}});
            const auto trajectories=p::GenerateTrajectories(w,prediction,{path},{});
            return std::any_of(trajectories.begin(),trajectories.end(),[](const auto& t) {
                return t.profile==p::SpeedProfileKind::Follow;
            });
        };
        assert(hasFollow(ahead.z));
        assert(!hasFollow(1.f)); // level with ego but far above/below the path
        path.points.back().position.z=1.f; // steering paths can have flat Z
        assert(hasFollow(ahead.z));
        assert(!hasFollow(1.f));
        assert(hasFollow(ahead.z,true));
        assert(!hasFollow(1.f,true));
        path.points.back().position.z=1+rise;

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
        plan.status=p::PlanStatus::FeasibleOptimal;
        plan.candidates.push_back({trajectory});
        auto follow=p::FollowPlan(w.ego,plan.Output(),0,rise/60.f,{},physics);
        assert((follow.control.brake>.28)==(rise<0));
    }
}

void TestRecordedDecks() {
    namespace p = selfdrive::planning;
    // Keep only the measured poses, local GPS links and one encounter per
    // recording. Drive the raw predictor to the recorded forecast XY to
    // isolate the height gate from speed estimation and candidate selection.
    auto sees = [](int handle, float t, p::Vec3 ego, p::Vec3 end, p::Vec3 car, p::Vec3 forward,
                   p::Vec2 forecast, const std::vector<RoadPoint>& route, bool bridge) {
        p::WorldSnapshot w;
        w.coverage.vehiclesM=70.f;
        w.ego.motion.pose.position=ego;
        BuildLiveRoadAhead(w,route,1,1,0,0);
        assert(w.road.match && LiveVehicleInRange(w,route,car)!=bridge);
        // Inject even the vehicles excluded by live sampling.
        auto& v=w.vehicles.emplace_back();
        v.handle=handle;
        v.hasDriver=true;
        v.motion.pose.position=car;
        v.motion.pose.forward=forward;
        v.motion.pose.headingRad=std::atan2(-forward.x,forward.y);
        v.motion.velocityMps={(forecast.x-car.x)/t,(forecast.y-car.y)/t,0};
        p::PredictionConfig cfg;
        cfg.model=p::PredictionModel::ConstantVelocityRaw;
        auto prediction=p::PredictWorld(w,{},cfg);
        assert(prediction.actors.size()==1);
        auto& mode=prediction.actors.front().modes.front();
        assert(mode.samples.front().position.z==car.z);
        p::CandidateTrajectory candidate;
        candidate.samples={{0,ego},{t,end}};
        auto detected=[&] {
            auto plan=p::EvaluateTrajectories(w,prediction,{candidate},{});
            return plan.candidates.front().feasibility.minDynamicClearanceM<10.f;
        };
        bool seen=detected();
        if (bridge) {
            for (auto& sample : mode.samples) sample.position.z=end.z;
            assert(detected()); // same XY, lowered to our deck
        }
        if (seen==bridge) std::fprintf(stderr,"unexpected height rejection/admission for #%d\n",handle);
        return seen;
    };
    // 415e5649 37.474 s and e7216205 2.767 s: forecast across the driven road.
    assert(!sees(4868,1.4f,{1683.947f,-1438.609f,13.258f},{1643.371f,-1438.729f,13.258f},
                 {1654.749f,-1453.528f,26.317f},{-.6434f,.7622f,.0714f},{1642.095f,-1436.987f},
                 {{1684.75f,-1440.75f,12.375f},{1657.75f,-1440.75f,12.375f},{1640.625f,-1440.875f,12.375f}},true));
    assert(!sees(6658,1.4f,{1858.613f,-1498.204f,3.290f},{1845.666f,-1497.604f,3.671f},
                 {1846.452f,-1476.883f,13.249f},{-.0133f,-.9999f,-.0025f},{1846.030f,-1497.821f},
                 {{1864.375f,-1500.375f,2.25f},{1851.75f,-1500.375f,2.5f},{1833.5f,-1500.75f,3.625f}},true));

    // Ride 5, 43.447 + 1.4 s: even correcting traffic alone misses the flat previous tail.
    const std::vector<RoadPoint> hill{{-1799.125f,-33.75f,14.125f},{-1799,-50.625f,12.625f},
        {-1799.125f,-65.75f,10.75f},{-1799.125f,-74.25f,9.375f},{-1799.125f,-86.125f,7.5f},
        {-1799.125f,-96.625f,5.875f},{-1799.125f,-106.25f,4.5f},{-1799.125f,-116.25f,4.5f},
        {-1799.125f,-134.25f,4.875f}};
    bool oncoming=sees(14609,1.4f,{-1796.726f,-36.787f,14.940f},{-1796.917f,-67.041f,14.940f},
                       {-1796.446f,-84.506f,8.565f},{-.00057f,1,.15844f},{-1796.163f,-67.333f},hill,false);
    // Ride 4, 81.675 + 1.8 s; ride 2, 92.722 + 1.6 s.
    bool ahead=sees(15623,1.8f,{-1799.183f,-64.793f,11.698f},{-1799.219f,-117.304f,3.809f},
                    {-1801.451f,-77.380f,9.764f},{-.08425f,-.99644f,-.16729f},{-1801.011f,-118.351f},hill,false);
    bool passing=sees(11012,1.6f,{-1620.539f,733.026f,14.131f},{-1582.684f,729.293f,7.731f},
                      {-1603.053f,725.734f,11.075f},{1,-.005f,-.17795f},{-1586.014f,726.071f},
                      {{-1621.625f,731.125f,13.375f},{-1618.625f,731.125f,13.125f},{-1601.625f,731.25f,10},
                       {-1592.875f,731.125f,8.5f},{-1577.625f,731.125f,6.125f}},false);
    assert(oncoming && ahead && passing);
}

void TestForecastGrades() {
    namespace p = selfdrive::planning;
    p::WorldSnapshot w;
    w.ego.motion.pose.position={0,0,1};
    auto& car=w.vehicles.emplace_back();
    car.hasDriver=true;
    car.motion.pose.position={2,0,1.5f};
    car.motion.velocityMps.y=10;
    p::PredictionConfig cfg;
    cfg.model=p::PredictionModel::ConstantVelocityRaw;
    auto z=[&](float t) {
        auto pred=p::PredictWorld(w,{},cfg);
        return p::InterpolateMode(pred.actors[0].modes[0],t).position.z;
    };
    auto near=[](float a,float b) { return std::abs(a-b)<.002f; };
    for (float rise : {-3.f,3.f}) {
        w.road={};
        BuildLiveRoadAhead(w,{{0,0,0},{0,10,rise},{0,20,0}},1,1,0,20);
        assert(near(z(1),1.5f+rise) && near(z(2),1.5f)); // dip and crest
    }
    car.motion.pose.position.z=8;
    assert(near(z(1),8)); // same XY on a different deck
    car.motion.pose.position.z=1.5f;
    car.motion.pose.forward={1,0,.196116f};
    car.motion.velocityMps={10,0,0};
    assert(near(z(1),3.5f)); // crossing traffic uses its own pitch
    car.hasDriver=false;
    car.motion.velocityMps={};
    assert(near(z(2),1.5f));
    w.road={};
    car.hasDriver=true;
    car.motion.velocityMps={-10,0,0};
    assert(near(z(1),-.5f) && near(z(2),-1.5f)); // signed reverse, capped
    car.motion.pose.forward.z=std::numeric_limits<float>::quiet_NaN();
    assert(near(z(1),1.5f));
    car.motion.pose.forward={0,1,.0995037f};
    car.motion.velocityMps={0,10,0};
    BuildLiveRoadAhead(w,{{0,0,0},{0,10,3}},1,1,0,10);
    assert(near(z(2),5.5f)); // last trusted sample + 1 m beyond preview

    // An upper ramp becomes closer in XY at y=10. Never jump to it or
    // reacquire the lower link after crossing it.
    w.road={};
    BuildLiveRoadAhead(w,{{0,0,0},{0,30,6},{20,30,10},{20,10,12},{-20,10,12}},1,1,0,30);
    car.motion.pose.forward.z=0;
    assert(near(z(.8f),3.1f) && near(z(2),3.1f));

    // At a shallow crossing the Z step alone need not expose the branch
    // change. Both links here run north; their stations are far apart.
    car.motion.pose.position.x=1;
    BuildLiveRoadAhead(w,{{0,0,0},{0,30,6},{20,30,6},{20,0,1},{1,7.5f,1.6f},{1,30,1.6f}},1,1,0,30);
    assert(near(z(2),2.7f)); // last lower-link projection at y=6
}

void TestDynamicHeightOnly() {
    namespace p = selfdrive::planning;
    p::WorldSnapshot w;
    w.ego.motion.pose.position={0,0,1};
    BuildLiveRoadAhead(w,{{0,0,0},{0,40,8}},1,1,0,40);
    p::CandidateTrajectory flat;
    flat.samples={{0,{0,0,1}},{1,{0,20,1}}};
    p::WorldPrediction prediction;
    auto& actor=prediction.actors.emplace_back();
    actor.bounds={{-1,-2,-1},{1,2,1}};
    actor.modes.emplace_back().samples={{0,{0,20,10}}};
    actor.modes.emplace_back().samples={{0,{0,20,8}}};
    auto seen=[&] {
        auto plan=p::EvaluateTrajectories(w,prediction,{flat},{});
        assert(plan.candidates[0].trajectory.samples.back().position.z==1);
        return plan.candidates[0].feasibility.minDynamicClearanceM<1.f;
    };
    assert(seen()); // second mode at exactly 3 m
    auto& z=actor.modes.back().samples.front().position.z;
    z=8.01f;
    assert(!seen());
    z=5;
    actor.kind=p::ActorKind::Pedestrian;
    assert(!seen()); // pedestrians still compare against the original sample
    z=1;
    assert(seen());
    actor.kind=p::ActorKind::Vehicle;
    assert(!seen());
    w.road.match->projected.z+=.02f;
    assert(seen()); // nearest link disagrees with the matched deck
    w.road.match.reset();
    assert(seen());
}

// Collision boxes are approximate, so a stopped car can start inside a margin or touching something.
void TestStartInsideMargin() {
    namespace p = selfdrive::planning;
    p::WorldSnapshot w;
    w.ego.profile.bounds=p::Bounds{{-1,-2,-1},{1,2,1}};
    w.ego.profile.wheelbaseM=3.f;
    w.ego.profile.steeringLockRad=.52f;
    BuildLiveRoadAhead(w, {{0,0,0,0,1,0},{0,60,0}}, 1,1,0,60);
    auto& obstacle=w.objects.emplace_back();
    obstacle.collisionEnabled=true;
    auto& parts=obstacle.solids.emplace();
    const auto physics=p::AdmiralAxlePhysics();
    // Let the driver run for five seconds from rest and report where it gets to.
    struct Outcome { float forwardM, closestM; };
    auto drive = [&](p::SolidPart part) {
        parts.assign(1,part);
        auto world = w;
        PlannerRuntimeState state;
        p::AxleState car;
        Outcome out{0.f, 1e6f};
        const auto config = MakePlannerConfig();
        for (uint32_t t=1000; t<6000; t+=40) {
            world.gameMs = world.elapsedMs = t;
            world.frame = state.frame+1;
            const auto step = StepPlanner(world.ego, [&] { return world; }, 1, false, config, state, t, false, false);
            car = p::SimulateAxles(car, step.control, physics, .04);
            world.ego.motion.pose.position = {float(car.x),float(car.y),0};
            world.ego.motion.pose.headingRad = float(car.headingRad);
            world.ego.motion.pose.forward = {-std::sin(float(car.headingRad)),std::cos(float(car.headingRad)),0};
            world.ego.motion.pose.right = {std::cos(float(car.headingRad)),std::sin(float(car.headingRad)),0};
            world.ego.motion.velocityMps = {-std::sin(float(car.headingRad))*float(car.speedMps),
                                            std::cos(float(car.headingRad))*float(car.speedMps),0};
            world.ego.steerRad = float(step.control.steerRad);
            world.ego.gas = float(step.control.gas);
            world.ego.gear = car.gear;
            namespace c = p::collision;
            const auto body = c::MakeFootprint(c::BoundsToPart(*w.ego.profile.bounds), {float(car.x),float(car.y)},
                                               float(car.headingRad), 0.f);
            const c::Box2D box{{part.center.x,part.center.y},{1,0},{0,1},{part.half.x,part.half.y},-2.f,2.f,1.55f};
            out.closestM = std::min(out.closestM, body.Gap(box));
            out.forwardM = float(car.y);
        }
        return out;
    };
    // A long wall alongside: two centimetres away, touching, and slightly inside our box.
    for (float gap : {.02f, 0.f, -.05f}) {
        const auto out = drive({{1.1f+gap,10,0},{.1f,40,2},0});
        assert(out.forwardM > 15.f && out.closestM > gap-.06f);
    }
    // Nose against the end of a wall. Back off and go round it.
    for (float gap : {.02f, 0.f, -.05f}) {
        const auto out = drive({{0,2.1f+gap,0},{1.2f,.1f,2},0});
        assert(out.forwardM > 5.f && out.closestM > gap-.06f);
    }
    // The car cannot really be a metre inside something solid.
    assert(drive({{0,0,0},{3,3,2},0}).forwardM > 15.f);
}

void TestArbiterSensorsAndTransitions() {
    namespace p = selfdrive::planning;
    using Mode = p::DrivingMode;
    p::WorldSnapshot world;
    world.ego.profile.bounds = p::Bounds{{-1,-2,-1},{1,2,1}};
    auto& car = world.vehicles.emplace_back();
    car.handle = 41;
    car.hasDriver = true;
    car.profile.bounds = world.ego.profile.bounds;
    car.motion.pose.position.y = 5.f;
    car.motion.pose.headingRad = 1.5707963f;
    p::ActorTracker actors;
    p::NearField field;
    auto sense = [&](uint32_t t) {
        world.gameMs = t;
        actors.Observe(world);
        field.Refresh(world);
        return field.Sense(world.ego,.04f);
    };
    assert(sense(0).clearAheadM > 18.f);
    car.motion.pose.position.x = .49f;
    assert(!sense(1500).obliqueNpcLock);
    auto s = sense(1501);
    assert(s.obliqueNpcLock && std::abs(s.clearAheadM-2.f)<.001f);
    car.motion.pose.position.x = .51f;
    assert(!sense(1600).obliqueNpcLock); // cumulative displacement, not frame-to-frame
    car.hasDriver = false;
    assert(sense(1700).obliqueNpcLock);
    car.motion.pose.position.z = 8.f;
    assert(sense(1800).clearAheadM > 18.f);
    world.vehicles.clear();

    p::DrivingArbiter arbiter;
    p::FlowDiagnostics flow{true,25.f,0.f};
    p::ThreadDiagnostics thread{true,true,7.f};
    auto tick = [&] { return arbiter.Update(s,flow); };
    auto stuck = [&] { return arbiter.Stuck(s,thread); };
    s = sense(2100);
    s.egoSpeedMps = 5.f;
    s.clearAheadM = 5.f;
    assert(tick() == Mode::Flow);
    s.egoSpeedMps = 4.99f;
    assert(tick() == Mode::Thread);
    s.clearAheadM = 18.f;
    assert(tick() == Mode::Thread);
    s.clearAheadM = 19.f;
    flow.headingErrorDeg = -25.f;
    assert(tick() == Mode::Thread);
    flow.headingErrorDeg = 0.f;
    flow.hasViableForwardPath = false;
    assert(tick() == Mode::Thread);
    flow.hasViableForwardPath = true;
    assert(tick() == Mode::Flow);

    s.egoSpeedMps = 0.f;
    s.clearAheadM = 2.f;
    s.obliqueNpcLock = true;
    thread.hasLateralBypass = false;
    assert(stuck());
    s.egoSpeedMps = 1.f;
    assert(!stuck());
    s.egoSpeedMps = 0.f;
    thread.hasLateralBypass = true;
    assert(!stuck());
    thread.hasArcOver2_5m = false;
    assert(stuck());
    s.allowManoeuvre = false;
    assert(!stuck());
    s.allowManoeuvre = thread.hasArcOver2_5m = true;

    // Neither elapsed time nor rocking without drive effort is a physics snag.
    for (int i=0; i<100; ++i) tick();
    assert(!stuck());
    s.commandedThrottle = 1.f;
    s.expectedSpeedMps = 1.f;
    s.dt = .075f;
    for (int i=0; i<10; ++i) tick();
    assert(!stuck());
    s.egoSpeedMps = 1.6f;
    tick();
    s.egoSpeedMps = 0.f;
    for (int i=0; i<10; ++i) tick();
    assert(!stuck());
    tick();
    assert(stuck());}

// Which stopped cars may be driven round or backed away from as if they were walls.
void TestStoppedCars() {
    namespace p = selfdrive::planning;
    auto fixedAfter = [](bool driver, float headingRad, float speedMps, uint32_t ms) {
        p::WorldSnapshot w;
        auto& car = w.vehicles.emplace_back();
        car.handle = 5;
        car.hasDriver = driver;
        car.motion.pose.headingRad = headingRad;
        car.motion.velocityMps.y = speedMps;
        p::ActorTracker tracker;
        for (uint32_t t = 0; t <= ms; t += 100) {
            w.gameMs = t;
            car.motion.pose.position.y = speedMps * t * .001f;
            tracker.Observe(w);
        }
        return car.staticObstacle;
    };
    assert(fixedAfter(false, 0.f, 0.f, 0));      // parked
    assert(!fixedAfter(false, 0.f, 3.f, 3000));  // empty but rolling
    assert(!fixedAfter(true, .1f, 0.f, 3000));   // waiting at the lights, facing our way
    assert(fixedAfter(true, .1f, 0.f, 7000));    // not a queue any more
    assert(fixedAfter(true, 1.57f, 0.f, 2000));  // across the road
}

// Losing the lattice at speed must not mean full braking while a turn is still open.
void TestFanAtSpeed() {
    namespace p = selfdrive::planning;
    p::WorldSnapshot w;
    w.gameMs = 1000;
    w.ego.profile.bounds = p::Bounds{{-1,-2,-1},{1,2,1}};
    w.ego.profile.wheelbaseM = 3.f;
    w.ego.profile.steeringLockRad = .52f;
    w.ego.motion.velocityMps.y = 10.f;
    w.road = StraightRoad();
    auto& wall = w.objects.emplace_back();
    wall.collisionEnabled = true;
    // The only gap is 3 m wide and 4.5 m to the left.
    wall.solids = std::vector<p::SolidPart>{{{10.f,22,0},{13.f,.2f,2},0}, {{-10.f,22,0},{4.f,.2f,2},0}};
    p::DrivingSupervisor driver;
    driver.Observe(w);
    // Look far enough ahead to reach the gap in one rollout, whatever the shipped horizon is.
    p::GenerationConfig paths;
    p::TrajectoryConfig cfg;
    paths.previewSeconds = cfg.horizonSec = 2.5f;
    const auto plan = driver.Plan(w, {}, paths, cfg, p::AdmiralAxlePhysics(), nullptr);
    assert(driver.Mode() == p::DrivingMode::Flow && plan.Output().valid);
    assert(plan.Selected()->trajectory.samples.back().speedMps > 2.f);
    assert(plan.Selected()->trajectory.samples.back().position.x < -2.f);

    // Sliding across the road: the lattice has no path, but the car can steer back.
    w.objects.clear();
    w.ego.motion.pose.headingRad = 1.4f;
    w.ego.motion.pose.forward = {-std::sin(1.4f),std::cos(1.4f),0};
    w.ego.motion.pose.right = {std::cos(1.4f),std::sin(1.4f),0};
    w.ego.motion.velocityMps = {-8.f*std::sin(1.4f),8.f*std::cos(1.4f),0};
    p::DrivingSupervisor across;
    across.Observe(w);
    const auto turn = across.Plan(w, {}, {}, {}, p::AdmiralAxlePhysics(), nullptr);
    assert(turn.Output().valid && turn.Selected()->trajectory.samples.back().speedMps > 2.f);
    assert(turn.Selected()->trajectory.samples.back().headingRad < 1.f);
}

// Boxed in between two cars: wait, then push one aside. Never a player's car, and never a queue.
void TestPushOutOfJam() {
    namespace p = selfdrive::planning;
    auto pushesAfter = [](float gapM, bool behind, bool player) -> std::optional<uint32_t> {
        const auto physics = p::AdmiralAxlePhysics();
        p::DrivingSupervisor driver;
        for (uint32_t t = 0; t <= 6000; t += 100) {
            p::WorldSnapshot w;
            w.gameMs = 1000 + t;
            w.ego.profile.bounds = p::Bounds{{-1,-2,-1},{1,2,1}};
            w.ego.profile.wheelbaseM = 3.f;
            w.ego.profile.steeringLockRad = .52f;
            w.road = StraightRoad();
            for (float side : {1.f,-1.f}) {
                if (side < 0.f && !behind) continue;
                auto& car = w.vehicles.emplace_back();
                car.handle = side > 0.f ? 5 : 6;
                car.profile.bounds = w.ego.profile.bounds;
                car.motion.pose.position.y = side * (4.f + gapM);
                car.hasDriver = true;
                car.playerDriven = player;
            }
            driver.Observe(w);
            const auto plan = driver.Plan(w, p::PredictWorld(w, {}, {}), {}, {}, physics, nullptr);
            if (driver.Pushing()) {
                assert(plan.Output().valid && plan.Output().minThrottle > .3f);
                return t;
            }
        }
        return {};
    };
    const auto boxed = pushesAfter(.15f, true, false);
    assert(boxed && *boxed >= 3000 && *boxed < 4000);
    assert(!pushesAfter(.15f, true, true));
    assert(!pushesAfter(2.f, false, false));
}

// Crawling must lead back to the route, not off into the distance.
void TestCrawlReturnsToLane() {
    namespace p = selfdrive::planning;
    p::WorldSnapshot w;
    w.ego.profile.bounds = p::Bounds{{-1,-2,-1},{1,2,1}};
    w.ego.profile.wheelbaseM = 3.f;
    w.ego.profile.steeringLockRad = .52f;
    w.ego.motion.pose.position.x = -14.f;
    w.ego.motion.velocityMps.y = 4.f;
    w.road = StraightRoad();
    const auto plan = p::PlanThread(w, {}, {}, {}, p::AdmiralAxlePhysics());
    assert(plan.Output().valid);
    const auto& end = plan.Selected()->trajectory.samples.back();
    assert(end.position.x > -13.f && end.headingRad < -.3f);
}

// Drives the shared planner against walls with the car model.
class Bay {
    static void Turn(planning::Pose& pose, float heading) {
        pose.headingRad = heading;
        pose.forward = {-std::sin(heading),std::cos(heading),0};
        pose.right = {std::cos(heading),std::sin(heading),0};
    }
public:
    planning::WorldSnapshot world;
    PlannerRuntimeState state;
    PlannerConfig config = MakePlannerConfig();
    planning::AxleState car;
    uint32_t ms = 1000, route = 1;
    float reversedM{}, topReverseMps{};

    explicit Bay(std::vector<drive::RoadPoint> road, float y = 0.f, float heading = 0.f) {
        config.searchOnWorker = false;
        world.ego.profile.bounds = planning::Bounds{{-1,-2,-1},{1,2,1}};
        world.ego.profile.wheelbaseM = 3.f;
        world.ego.profile.steeringLockRad = .52f;
        car.y = y;
        car.headingRad = heading;
        world.ego.motion.pose.position = {0,y,0};
        Turn(world.ego.motion.pose,heading);
        BuildLiveRoadAhead(world, road, 1,1, road.back().x,road.back().y);
        world.objects.emplace_back().collisionEnabled = true;
        world.objects.front().solids.emplace();
    }
    void Wall(planning::SolidPart part) { world.objects.front().solids->push_back(part); }
    planning::DrivingMode Mode() const { return state.supervisor.Mode(); }
    // Smallest distance to any wall.
    float Gap() const {
        namespace c = planning::collision;
        const auto body = c::MakeFootprint(c::BoundsToPart(*world.ego.profile.bounds), {float(car.x),float(car.y)},
                                           float(car.headingRad), 0.f);
        float gap = 1e6f;
        for (const auto& part : *world.objects.front().solids)
            gap = std::min(gap, body.Gap({{part.center.x,part.center.y},{1,0},{0,1},{part.half.x,part.half.y},-2.f,2.f,1.55f}));
        return gap;
    }
    void Step() {
        const auto physics = planning::AdmiralAxlePhysics();
        ms += 40;
        world.gameMs = world.elapsedMs = ms;
        world.frame = state.frame+1;
        const auto step = StepPlanner(world.ego, [&] { return world; }, route, false, config, state, ms, false, false);
        const double x = car.x, y = car.y;
        car = planning::SimulateAxles(car, step.control, physics, .04);
        const float heading = float(car.headingRad), speed = float(car.speedMps);
        if (speed < 0.f) reversedM += float(std::hypot(car.x-x,car.y-y));
        topReverseMps = std::max(topReverseMps,-speed);
        world.ego.motion.pose.position = {float(car.x),float(car.y),0};
        Turn(world.ego.motion.pose,heading);
        world.ego.motion.velocityMps = {-std::sin(heading)*speed,std::cos(heading)*speed,0};
        world.ego.motion.angularVelocityRadS.z = float(car.yawRateRadS);
        world.ego.steerRad = float(step.control.steerRad);
        world.ego.gas = float(step.control.gas);
        world.ego.gear = car.gear;
    }
    // Runs until `done`, and returns the seconds it took.
    template<class Done> float Until(float seconds, Done done, float least = -.06f) {
        const uint32_t from = ms;
        while (ms - from < uint32_t(seconds*1000.f)) {
            if (done()) return (ms - from) * .001f;
            Step();
            assert(Gap() > least);
        }
        return 1e6f;
    }
};

const std::vector<drive::RoadPoint> kTwoWayRoad{{-1.75f,-60,0,1.75f,1,1},{-1.75f,60,0}};

void TestManoeuvre() {
    namespace p = selfdrive::planning;
    using Mode = p::DrivingMode;
    // Two centimetres off a wall across the lane: back off once until 10 m of it are free, then go round.
    {
        Bay bay({{0,-40,0,0,1,0},{0,80,0}});
        bay.Wall({{0,2.12f,0},{3,.1f,2},0});
        assert(bay.Until(12.f, [&] { return bay.car.y > 10.; }) < 9.f);
        assert(bay.reversedM > 1.f && bay.reversedM < 13.f);
    }
    // The end of a narrow alley: only a long way back leads to the road.
    {
        Bay bay({{8,-40,0,0,1,0},{8,80,0}});
        bay.Wall({{0,2.5f,0},{2.3f,.1f,2},0});
        for (float x : {-2.3f,2.3f}) bay.Wall({{x,-11.f,0},{.1f,13.5f,2},0});
        assert(bay.Until(25.f, [&] { return bay.car.x > 6. && bay.car.y > 0.; }) < 20.f);
        assert(bay.reversedM > 22.f && bay.topReverseMps < 6.5f);
    }
    // The route leads away behind the car: turn round, without waiting to be stuck.
    {
        Bay bay(kTwoWayRoad, 0.f, 3.1415927f);
        assert(bay.Until(12.f, [&] { return std::abs(p::collision::WrapAngle(float(bay.car.headingRad))) < .5f; }) < 8.f);
        assert(bay.Until(6.f, [&] { return bay.Mode() != Mode::Manoeuvre; }) < 6.f);
    }
    // A new route to the same place does not interrupt it, another destination does.
    {
        Bay bay(kTwoWayRoad, 0.f, 3.1415927f);
        assert(bay.Until(3.f, [&] { return std::abs(bay.car.speedMps) > 1.; }) < 3.f && bay.Mode() == Mode::Manoeuvre);
        bay.world.road.revision = bay.world.road.routeVersion = bay.route = 2;
        bay.Step();
        bay.Step();
        assert(bay.Mode() == Mode::Manoeuvre && std::abs(bay.car.speedMps) > 1.);
        // The other lane leads straight on to the new place.
        BuildLiveRoadAhead(bay.world, {{1.75f,60,0,1.75f,1,1},{1.75f,-260,0}}, 3,3, 1.75f,-260);
        bay.route = 3;
        bay.Until(.3f, [] { return false; });
        assert(bay.Mode() != Mode::Manoeuvre);
    }
    // Someone behind the car: wait for them to leave, then go.
    {
        Bay bay({{0,-40,0,0,1,0},{0,80,0}});
        bay.Wall({{0,2.12f,0},{5,.1f,2},0});
        for (float x : {-2.3f,2.3f}) bay.Wall({{x,-11.f,0},{.1f,13.f,2},0});
        auto& person = bay.world.pedestrians.emplace_back();
        person.handle = 9;
        person.motion.pose.position = {0,-3.f,0};
        bay.Until(5.f, [] { return false; });
        assert(bay.reversedM < .3f);
        bay.world.pedestrians.clear();
        bay.Until(6.f, [] { return false; });
        assert(bay.reversedM > 5.f);
    }
    // Walled in: no way out, so no rocking to and fro. It finds one once a wall is gone.
    {
        Bay bay(kTwoWayRoad);
        for (float y : {-3.f,3.f}) bay.Wall({{0,y,0},{4,.1f,2},0});
        for (float x : {-2.f,2.f}) bay.Wall({{x,0,0},{.1f,4,2},0});
        bay.Until(6.f, [] { return false; });
        assert(std::abs(bay.car.y) < 1.2);
        bay.world.objects.front().solids->erase(bay.world.objects.front().solids->begin()+1);
        assert(bay.Until(8.f, [&] { return bay.car.y > 10.; }) < 8.f);
    }
}

// Steps count by their height above the ground on either side.
void TestManoeuvreSteps() {
    namespace p = selfdrive::planning;
    const auto physics = p::AdmiralAxlePhysics();
    auto search = [&](float low, float high, float top, bool climb) {
        Bay bay({{0,20,0,0,1,0},{0,80,0}});
        for (float x : {-6.f,6.f}) bay.Wall({{x,0,0},{.1f,10,2},0});
        bay.Wall({{0,-10,0},{6,.1f,2},0});
        // The fourth side is the step.
        bay.Wall({{0,10,top-1.f},{6,.1f,1.f},0,low,high});
        auto problem = p::BuildManoeuvre(bay.world, nullptr, physics);
        if (!climb) problem.boxes.insert(problem.boxes.end(), problem.steps.begin(), problem.steps.end());
        return p::SearchManoeuvre(problem).has_value();
    };
    const float ground = -.9f; // below the origin of a car with these bounds
    assert(search(.3f,.1f,ground+.3f,false));                                        // a curb
    assert(!search(.37f,0.f,ground+.37f,false) && search(.37f,0.f,ground+.37f,true)); // only in need
    assert(!search(.8f,0.f,ground+.8f,true));                                        // a retaining wall, from below
    assert(!search(2.f,0.f,ground,true));                                            // and from above: a drop
}

void TestManoeuvreSearch() {
    namespace p = selfdrive::planning;
    namespace c = p::collision;
    using namespace p::collision;
    p::ManoeuvreProblem problem;
    problem.car = {{0,0,0},{1,2,1}};
    problem.goals.push_back({{3,-60},{0,1},120.f,10.f,10.f});
    problem.boxes = {{{0,3},{1,0},{0,1},{2.f,.2f},-1,1,1}, {{-2,-4},{1,0},{0,1},{.1f,8.f},-1,1,1}};
    const auto path = p::SearchManoeuvre(problem);
    assert(path && !path->climbs && path->points.size() > 5);
    const auto axle = [&](const p::ManoeuvrePoint& at) { return at.position + c::HeadingDir(at.headingRad)*problem.rearAxleYM; };
    for (size_t i = 0; i < path->points.size(); ++i) {
        const auto& at = path->points[i];
        const auto car = c::MakeFootprint(problem.car, at.position, at.headingRad, 0.f);
        for (const auto& box : problem.boxes) assert(car.Gap(box) > .15f);
        assert(std::abs(at.curvature) <= problem.maxCurvature + 1e-4f);
        if (!i) continue;
        const auto& from = path->points[i-1];
        assert(p::collision::Length(axle(at)-axle(from)) < p::kManoeuvreStepM + .01f);
        const float ds = at.reverse ? -p::kManoeuvreStepM : p::kManoeuvreStepM;
        assert(std::abs(p::collision::WrapAngle(at.headingRad-from.headingRad-at.curvature*ds)) < .001f);
    }
    const auto& end = path->points.back();
    assert(!end.reverse && std::abs(end.position.x-3.f) < 1.3f && std::abs(end.headingRad) < .35f);

    // It has to start the other way when the car is held in one direction.
    problem.boxes.clear();
    assert(!p::SearchManoeuvre(problem)->points[1].reverse);
    problem.blockedGear = 1;
    assert(p::SearchManoeuvre(problem)->points[1].reverse);

    problem.goals.clear();
    assert(!p::SearchManoeuvre(problem));
    problem.goals.push_back({{200,0},{0,1},10.f,1.f,1.f}); // out of reach: every pose is tried
    std::atomic<bool> cancel{true};
    assert(!p::SearchManoeuvre(problem, &cancel));
}

// The game searches on a thread. It must give the same way out and stop when the ride ends meanwhile.
void TestManoeuvreWorker() {
    using Mode = planning::DrivingMode;
    for (bool finish : {true,false}) {
        Bay bay(kTwoWayRoad, 0.f, 3.1415927f);
        bay.config.searchOnWorker = true;
        assert(bay.Until(1.f, [&] { return bay.Mode() == Mode::Manoeuvre; }) < 1.f);
        if (!finish) continue; // destroyed while the thread may still run
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::abs(bay.car.speedMps) < 1. && std::chrono::steady_clock::now() < until) {
            bay.Step();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        assert(bay.Until(12.f, [&] { return std::abs(planning::collision::WrapAngle(float(bay.car.headingRad))) < .5f; }) < 12.f);
    }
}
void TestCliffCollision() {
    namespace p = selfdrive::planning;
    p::Pose pose;
    pose.position={100,0,0};
    pose.right={0,1,0};
    pose.forward={-1,0,0};
    const p::Bounds chunk{{-10,-80,-10},{10,80,10}};
    assert(p::geometry::BoundsInRange(pose,chunk,{0,0,0},60));
    assert(!p::geometry::BoundsInRange(pose,chunk,{0,90,0},60));
    assert(!p::geometry::BoundsInRange(pose,chunk,{0,0,70},60));

    int walls = 0;
    p::geometry::WallParts({{{-60,0,0},{60,0,0},{-60,0,4}}}, [&](p::SolidPart wall) {
        assert(wall.half.x == 60.f && p::geometry::ValidSolidPart(wall));
        wall.half.x = 0.f;
        assert(!p::geometry::ValidSolidPart(wall));
        ++walls;
    });
    assert(walls == 1);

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
        // Arrive from outside: a car starting deep inside a box would ignore it.
        const p::Vec3 from{pos.x+6*std::sin(heading),pos.y-6*std::cos(heading),pos.z};
        w.ego.motion.pose.position=from;
        w.ego.motion.pose.headingRad=heading;
        p::CandidateTrajectory t;
        t.samples={{0,from,heading},{.1f,pos,heading}};
        return p::EvaluateTrajectories(w,{}, {t},{}).Selected()->feasibility.minStaticClearanceM < .2f;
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

// Both are from Flint County, where the car braked hard for solids it was driving past.
void TestSolidsHugTheFace() {
    namespace p = selfdrive::planning;
    auto topAt = [](const std::array<p::Vec3,3>& face, float x, float y) {
        float top = -1e6f;
        p::geometry::WallParts(face, [&](const p::SolidPart& part) {
            const float dx = x-part.center.x, dy = y-part.center.y, c = std::cos(part.yaw), s = std::sin(part.yaw);
            if (std::abs(dx*c+dy*s) <= part.half.x+.05f && std::abs(dy*c-dx*s) <= part.half.y+.05f)
                top = std::max(top, part.center.z+part.half.z);
        });
        return top;
    };
    // cuntwroad29: a .32 m curb falling .21 m over 21 m is lower at its low end.
    const std::array<p::Vec3,3> curb{{{-972.38f,-396.86f,35.59f},{-967.74f,-376.37f,35.06f},{-967.61f,-376.41f,35.38f}}};
    assert(topAt(curb,-967.8f,-376.9f) > 35.3f && topAt(curb,-967.8f,-376.9f) < 35.5f);
    // cuntwland07b: at the height of the road, the hillside is still five metres away from it.
    const std::array<p::Vec3,3> hill{{{-1410.84f,-835.05f,102.87f},{-1441.07f,-829.55f,75.86f},{-1410.59f,-827.79f,80.44f}}};
    assert(topAt(hill,-1424.f,-825.6f) < 0.f);
    assert(topAt(hill,-1424.f,-829.3f) > 79.f);
}

// Heights beside a wall decide what it is, so that planned heights a little off do not.
void TestWallsBesideTheGround() {
    namespace p = selfdrive::planning;
    // A face along x with its top at `top`, with ground at `left` for y > 0 and `right` for y < 0.
    auto measured = [](float top, std::optional<float> left, std::optional<float> right) {
        p::SolidPart part{{0, 0, top - 2.f}, {5, .025f, 2}, 0.f};
        p::MeasureSides(p::Pose{}, part, [&](float, float y, float z) {
            const auto ground = y > 0 ? left : right;
            return ground && *ground <= z ? ground : std::nullopt;
        });
        return part;
    };
    // The bottom of the car's box when it stands on the ground.
    auto solid = [](const p::SolidPart& part, float top, float ground, float error = 0.f) {
        return ground - p::kBoxBelowRoadM + error <= p::PassHeight(part, top);
    };
    // Model 10754, San Fierro: a support whose top ends just under the road on both sides.
    const auto buried = measured(13.96f, 14.18f, 14.11f);
    for (float error : {-1.f, 0.f, 1.f}) assert(!solid(buried, 13.96f, 14.18f, error));
    // The tallest curb is driven over, from either side.
    const auto curb = measured(.32f, .32f, 0.f);
    for (float error : {-.3f, 0.f, .3f}) assert(!solid(curb, .32f, 0.f, error));
    // Model 10044, a park: a step of .37 m blocks, but does not hold a car that is already on it.
    const auto step = measured(6.19f, 6.19f, 5.82f);
    for (float error : {-.5f, -.15f, 0.f, .15f}) assert(solid(step, 6.19f, 5.82f, error));
    for (float error : {-.15f, 0.f, .5f}) assert(!solid(step, 6.19f, 6.19f, error));
    // A retaining wall below the road: solid from below, and no wall for a car on the road planned 80 cm too low.
    const auto retaining = measured(14.f, 14.f, 9.5f);
    assert(solid(retaining, 14.f, 9.5f) && solid(retaining, 14.f, 9.5f, 2.f));
    assert(!solid(retaining, 14.f, 14.f, -.8f) && solid(retaining, 14.f, 14.f, -1.5f));
    // A wall with ground on both sides stays solid, also for a car planned a little too high.
    const auto wall = measured(1.f, 0.f, 0.f);
    assert(solid(wall, 1.f, 0.f, .6f) && !solid(wall, 1.f, 1.5f));
    // Without ground on one side the old rule holds.
    const auto unknown = measured(.4f, 0.f, std::nullopt);
    assert(unknown.lowSideM < 0.f && !solid(unknown, .4f, 0.f, .1f) && solid(unknown, .6f, 0.f));
}

void TestSceneryMemory() {
    namespace p = selfdrive::planning;
    p::SceneryMemory memory;
    p::WorldSnapshot w;
    w.coverage.objectsM = 60;
    auto object = [](int model, float y) {
        p::WorldObject o;
        o.model.modelId = model;
        o.collisionEnabled = true;
        o.pose.position = {0, y, 0};
        o.solids = std::vector<p::SolidPart>{{{0, 0, 1}, {2, .1f, 1}, 0.f}};
        return o;
    };
    auto at = [&](float y, std::vector<p::WorldObject> objects) {
        w.ego.motion.pose.position = {0, y, 0};
        w.objects = std::move(objects);
        memory.Observe(w);
        return memory.Size();
    };
    const auto wall = object(1, 0), lamp = object(2, 5);
    assert(at(0, {wall, lamp}) == 2);
    memory.Find(wall)->measured[0] = true;
    assert(at(80, {}) == 2);                     // out of view, still known
    assert(at(0, {wall, lamp}) == 2 && memory.Find(wall)->measured[0]);
    assert(at(0, {wall}) == 1 && !memory.Find(lamp)); // knocked away while in view
    assert(at(0, {wall, object(2, 6)}) == 2);    // the lamp lies elsewhere now
    w.coverage.objectsAtCapacity = true;
    assert(at(0, {wall}) == 2);                  // the game did not list everything
    assert(at(101, {}) == 2 && at(110, {}) == 0);
    // A new route forgets the plan, not the scenery.
    selfdrive::PlannerRuntimeState state;
    state.hasPlan = true;
    state.scenery.Observe(w = p::WorldSnapshot{.objects = {wall}});
    selfdrive::ResetLivePlanner(state);
    assert(!state.hasPlan && state.scenery.Size() == 1);
}

void TestUphillLampPass() {
    namespace p = selfdrive::planning;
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
    lead.hasDriver=true; // the lamp is the only fixed obstacle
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

void TestSkipEdgeReturnToHome() {
    namespace p = selfdrive::planning;
    p::WorldSnapshot w;
    w.ego.profile.bounds = p::Bounds{{-1,-2,-1},{1,2,1}};
    w.ego.profile.wheelbaseM = 3.f;
    w.ego.profile.steeringLockRad = .52f;
    BuildLiveRoadAhead(w, {{0,0,0,0,1,0},{0,80,0}}, 1,1,0,80);
    p::GenerationConfig cfg = FixedGeometry();
    cfg.minPreviewM = cfg.maxPreviewM = cfg.localPreviewM = 56.f;
    // Every layer has only a home knot. A long quintic can still leave the
    // lane at a skipped section and return to it from either side.
    for (float sign : {-1.f,1.f}) {
        w.ego.motion.pose.headingRad = sign*.22f;
        const auto lattice = p::BuildLattice(w,cfg);
        assert(lattice.nodes.size()==5);
        bool returned = false;
        for (const auto& path : lattice.paths) {
            if (path.id.family != p::PathFamily::Bypass) continue;
            assert(std::abs(path.points.back().position.x)<.001f);
            assert(sign*path.id.maneuver > 0);
            float peak = 0.f;
            for (size_t i=1;i+1<lattice.nodes.size();++i) {
                const float y = lattice.nodes[i].point.y;
                const auto b = std::find_if(path.points.begin(),path.points.end(),
                    [y](const auto& point){ return point.position.y>=y; });
                assert(b!=path.points.begin() && b!=path.points.end());
                const auto a = b-1;
                const float x = std::lerp(a->position.x,b->position.x,
                    (y-a->position.y)/(b->position.y-a->position.y));
                if (std::abs(x)>std::abs(peak)) peak=x;
            }
            assert(std::abs(path.lateralOffsetM-peak)<.001f);
            returned |= sign*peak < -1.f;
        }
        assert(returned);
    }

    // Starting off-center, a chord to a roadside knot can also peak earlier.
    w.ego.motion.pose.position.x = .5f;
    w.ego.motion.pose.headingRad = -.22f;
    cfg.roadsideCandidateOffsetM = 1.f;
    const auto paths = p::GenerateLocalPaths(w,cfg);
    assert(std::any_of(paths.begin(),paths.end(),[](const auto& path) {
        return path.id.family==p::PathFamily::Bypass && path.id.maneuver<0 &&
               std::abs(path.points.back().position.x-1.f)<.001f && path.lateralOffsetM>2.f;
    }));
}

void TestLiveOvertake() {
    namespace p = selfdrive::planning;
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

    p::GenerationConfig cfg = FixedGeometry();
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
    tc.desiredSpeedMps=45;
    tc.comfortLatAccelMps2=10.5f;
    const auto plan=p::PlanDriving(w,p::PredictWorld(w,{}),cfg,tc);
    assert(std::any_of(plan.candidates.begin(),plan.candidates.end(),[](const auto& candidate) {
        const auto& t=candidate.trajectory;
        return t.profile==p::SpeedProfileKind::Cruise && t.pathId.family==p::PathFamily::Bypass &&
               std::abs(t.lateralOffsetM+4.2f)<.01f && !t.samples.empty() &&
               std::all_of(t.samples.begin(),t.samples.end(),[](auto s){return s.speedMps>=32.f;});
    }));

    // A long direct curve goes over a crest on the GPS route, not flat through it.
    w.vehicles.clear();
    BuildLiveRoadAhead(w,{{0,0,0,2.1f},{0,12,4,2.1f},{0,80,0}},1,2,0,80);
    const auto hill=p::BuildLattice(w,cfg);
    assert(!hill.paths.empty());
    for (const auto& path : hill.paths)
        for (const auto& q : path.points) {
            const float y=q.position.y, z=y<12 ? y/3 : 4*(80-y)/68;
            assert(std::abs(q.position.z-w.ego.motion.pose.position.z-z)<.1f);
        }
}


void TestWorldPrediction() {
    namespace p = selfdrive::planning;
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

    for (float grade : {-.25f,.25f}) {
        p::WorldSnapshot hill;
        hill.ego=makeCar(1,0,0,0,0,0,3,true);
        BuildLiveRoadAhead(hill,{{0,0,4},{0,60,4+60*grade}},1,1,0,60);
        hill.vehicles={trailer,blocker};
        hill.vehicles.back().motion.pose.position.z+=18*grade;
        auto capped=p::PredictWorld(hill,{},cfg);
        const auto& mode=capped.actors[0].modes[0];
        assert(mode.flags & p::kPredLeadCapped);
        for (const auto& s : mode.samples)
            assert(std::abs(s.position.z-5-grade*s.position.y)<.001f);
        // Same initial height as the trailer, on a separate level at the blocker.
        hill.vehicles.back().motion.pose.position.z=5;
        assert(!(p::PredictWorld(hill,{},cfg).actors[0].modes[0].flags & p::kPredLeadCapped));

        // The trailer only catches up after the ego proxy has climbed or
        // descended more than 3 m from its initial height.
        hill.vehicles.pop_back();
        hill.ego=makeCar(1,2.7f,34,0,0,6,3,true);
        hill.ego.motion.pose.position.z+=34*grade;
        BuildLiveRoadAhead(hill,{{0,0,4},{0,60,4+60*grade}},1,1,0,60);
        auto proxy=cfg;
        proxy.includeEgoAsLeader=true;
        assert(p::PredictWorld(hill,{},proxy).actors[0].modes[0].flags & p::kPredLeadCapped);
    }

    // 4. InterpolateMode wraps heading across +/-pi cleanly.
    p::PredictedMode wrapMode;
    wrapMode.samples.push_back({0.f, {0, 0, 0}, 3.0f, 5.f, 0.f, 0.f, 0.f});
    wrapMode.samples.push_back({1.f, {0, 5, 0}, -3.0f, 5.f, 1.f, 0.5f, 0.2f});
    auto mid = p::InterpolateMode(wrapMode, 0.5f);
    assert(std::abs(std::abs(mid.headingRad) - 3.1415926f) < 0.02f);
    assert(std::abs(mid.sigmaLongM - 0.5f) < 1e-4f);
}

// What the car does about something in its way, on the shipped settings.
void TestCollisionPriority() {
    namespace p = selfdrive::planning;
    enum class Kind { Person, Player, Car };
    struct Result { bool stops, hits; float endM, sideM; };
    auto drive = [](Kind kind, bool walled, p::Vec3 at, p::Vec3 velocity, float speed) {
        p::WorldSnapshot w;
        w.frame = 1;
        w.gameMs = w.elapsedMs = 1000;
        w.ego.handle = 1;
        w.ego.hasDriver = true;
        w.ego.profile.bounds = p::Bounds{{-1.14f, -2.93f, -.99f}, {1.15f, 2.61f, .87f}};
        w.ego.profile.wheelbaseM = 3.48f;
        w.ego.profile.steeringLockRad = .5236f;
        w.ego.profile.rearAxleYM = -1.74f;
        w.ego.motion.velocityMps = {0.f, speed, 0.f};
        w.road = StraightRoad();
        if (kind == Kind::Car) {
            p::Vehicle car;
            car.handle = 7;
            car.hasDriver = true;
            car.profile.bounds = p::Bounds{{-1.f, -2.4f, -.8f}, {1.f, 2.4f, .9f}};
            car.motion = {.pose = {.position = at}, .velocityMps = velocity};
            w.vehicles.push_back(car);
        } else {
            p::Pedestrian person;
            person.handle = 7;
            person.player = kind == Kind::Player;
            person.motion = {.pose = {.position = at}, .velocityMps = velocity};
            w.pedestrians.push_back(person);
        }
        if (walled) {
            p::WorldObject walls;
            walls.collisionEnabled = true;
            walls.solids = std::vector<p::SolidPart>{{{-2.f, 40.f, 0.f}, {.2f, 60.f, 2.f}, 0.f},
                                                     {{2.f, 40.f, 0.f}, {.2f, 60.f, 2.f}, 0.f}};
            w.objects.push_back(walls);
        }
        const auto plan = p::PlanDriving(w, p::PredictWorld(w, {}));
        assert(plan.Output().valid);
        const auto& c = *plan.Selected();
        const auto& end = c.trajectory.samples.back();
        return Result{end.speedMps < .5f, c.feasibility.conflictActorHandle == 7 && c.feasibility.minDynamicClearanceM < 0.f,
                      end.position.y, end.position.x};
    };
    for (float speed : {6.f, 12.f, 18.f}) {
        // With room, go round everyone and keep moving.
        for (auto kind : {Kind::Person, Kind::Player, Kind::Car}) {
            const auto round = drive(kind, false, {0.f, 24.f, 0.f}, {}, speed);
            assert(!round.hits);
        }
        const auto open = drive(Kind::Person, false, {0.f, 24.f, 0.f}, {}, speed);
        assert(!open.stops);
        // Someone crossing leaves in time for a slower approach.
        const auto crossing = drive(Kind::Person, true, {-.5f, 20.f, 0.f}, {2.5f, 0.f, 0.f}, speed);
        assert(!crossing.hits && !crossing.stops);
        // Nowhere else to go: do not stop for a pedestrian, but do for a car or a player.
        const auto blocked = drive(Kind::Person, true, {0.f, 12.f, 0.f}, {}, speed);
        if (speed <= 12.f) assert(blocked.hits && !blocked.stops);
        for (auto kind : {Kind::Player, Kind::Car}) {
            const auto wait = drive(kind, true, {0.f, 28.f, 0.f}, {}, speed);
            assert(!wait.hits);
        }
    }
}

void TestBloodClearances() {
    namespace b = planning::blood;
    namespace c = planning::collision;
    const auto car = c::BoundsToPart(c::DefaultEgoBounds());
    const auto ego = c::MakeFootprint(car, {1.f, -2.f}, .7f, 0.f);
    const b::Body body{ego.center, ego.right, ego.half};
    std::vector<b::Obstacle> boxes;
    std::vector<c::Box2D> check;
    for (int i = 0; i < 80; ++i) {
        const auto box = c::MakeFootprint(car, {float(i % 8) - 3.f, float(i / 8) - 5.f}, .173f*i, 0.f);
        boxes.push_back({{box.center, box.right, box.half}, 0.f, 0, {1.4f, 3.2f}, {1.9f, 4.f}, 20.f, 0.f});
        check.push_back(box);
    }
    std::vector<b::Gaps> gaps(boxes.size());
    b::sd_clearances(&body, 0, 0, 0, boxes.data(), boxes.size(), gaps.data(), gaps.size());
    for (size_t i = 0; i < boxes.size(); ++i) {
        auto box = check[i];
        assert(!gaps[i].skip && std::abs(gaps[i].nominal - ego.Gap(box)) < 1e-5f);
        box.half = boxes[i].hard;
        assert(std::abs(gaps[i].hard - ego.Gap(box)) < 1e-5f);
        box.half = boxes[i].soft;
        assert(std::abs(gaps[i].soft - ego.Gap(box)) < 1e-5f);
    }
    boxes[0].body.center.x = 40.f;
    boxes[1].pedestrian = 1;
    b::sd_clearances(&body, 5, 0, 0, boxes.data(), boxes.size(), gaps.data(), gaps.size());
    assert(gaps[0].skip == 1 && gaps[1].skip == 2 && !gaps[2].skip);
}

void TestParallelTrials() {
    namespace p = planning;
    p::WorldSnapshot w;
    w.road = StraightRoad();
    w.ego.handle = 1;
    w.ego.profile.bounds = p::collision::DefaultEgoBounds();
    w.ego.profile.wheelbaseM = 3.48f;
    w.ego.profile.steeringLockRad = .52f;
    w.ego.motion.velocityMps.y = 12.f;
    w.ego.hasDriver = true;
    for (int i = 0; i < 36; ++i) {
        auto& other = w.vehicles.emplace_back(w.ego);
        other.handle = i + 2;
        other.motion.pose.position = {(i % 2 ? -1.f : 1.f) * (4.f + 4.f * (i % 6 / 2)), 4.f + 10.f * (i / 6), 0};
        other.motion.velocityMps.y = 5.f;
    }
    const auto pred = p::PredictWorld(w, {});
    const auto paths = p::GenerateLocalPaths(w, {});
    auto trials = p::GenerateTrajectories(w, pred, paths);
    assert(pred.actors.size() == 36 && paths.size() >= 8 && trials.size() >= 24);
    // Single-path calls take the serial path and may append one fallback stop.
    size_t cursor = 0;
    for (const auto& path : paths) {
        const auto serial = p::GenerateTrajectories(w, pred, {path});
        for (const auto& expected : serial) {
            if (path.id.family == p::PathFamily::Bypass && expected.profile == p::SpeedProfileKind::EmergencyStop) continue;
            assert(cursor < trials.size());
            const auto& actual = trials[cursor++];
            assert(actual.pathId == expected.pathId && actual.profile == expected.profile);
            assert(actual.samples.size() == expected.samples.size());
            assert(std::memcmp(actual.samples.data(), expected.samples.data(), actual.samples.size()*sizeof(p::TrajectorySample)) == 0);
        }
    }
    assert(cursor == trials.size());
    // One different clock in the middle must not contaminate the next group.
    for (auto& sample : trials[12].samples) sample.tSec *= .7f;
    const auto together = p::EvaluateTrajectories(w, pred, trials);
    for (size_t i = 0; i < trials.size(); ++i) {
        const auto single = p::EvaluateTrajectories(w, pred, {trials[i]});
        const auto& a = together.candidates[i];
        const auto& b = single.candidates.front();
        assert(a.score.totalCost == b.score.totalCost && a.feasibility.violations == b.feasibility.violations);
        assert(a.feasibility.minDynamicClearanceM == b.feasibility.minDynamicClearanceM);
        assert(a.feasibility.firstDynamicCollisionS == b.feasibility.firstDynamicCollisionS);
    }
}

void TestBloodPipeline() {
    namespace p = planning;
    auto cfg = MakePlannerConfig();
    p::WorldSnapshot world;
    world.road = StraightRoad();
    world.ego.handle = 2;
    world.ego.motion.velocityMps.y = 12.f;
    world.ego.profile.steeringLockRad = .52f;
    world.ego.profile.wheelbaseM = 3.48f;
    PlannerRuntimeState state;
    int samples = 0;
    auto tick = [&](uint32_t t) {
        world.gameMs = t;
        return StepPlanner(world.ego, [&] { ++samples; return world; }, 1, false, cfg, state, t, false, false);
    };
    assert(tick(100).replanned && !tick(130).replanned && samples == 1);
    assert(tick(120).replanned && state.history.size() == 1);
    world.ego.handle = 3;
    assert(tick(125).replanned && state.history.size() == 1 && state.history[0].ego.handle == 3);
    world.ego.handle = -1;
    auto invalid = tick(140);
    assert(!state.hasPlan && !invalid.hasFeasiblePlan && invalid.control.brake == 1.0 && samples == 3);

    p::CandidateTrajectory hold;
    hold.samples = {{0.f,{}}, {.5f,{}}};
    auto bad = hold;
    bad.samples.back().position.x = std::numeric_limits<float>::quiet_NaN();
    auto plan = p::EvaluateTrajectories({}, {}, {bad, hold});
    assert(plan.selectedIndex == 1 && plan.Output().valid);
    bad = hold;
    bad.samples.back().tSec = 0.f;
    plan = p::EvaluateTrajectories({}, {}, {bad});
    assert(!plan.Output().valid);

    // Empty alternatives neither hide the next real forecast nor create a phantom at the origin.
    p::WorldPrediction traffic;
    auto& actor = traffic.actors.emplace_back();
    actor.handle = 42;
    actor.bounds = {{-.5f,-.5f,-.5f},{.5f,.5f,.5f}};
    actor.modes.resize(2);
    actor.modes[1].samples = {{0.f,{-16,0,0}}, {.5f,{22,0,0}}};
    cfg.trajectory.hardPredictedCollisions = true;
    auto evaluate = [&] { return p::EvaluateTrajectories({}, traffic, {hold}, cfg.trajectory); };
    plan = evaluate();
    assert(!plan.Output().valid && plan.Selected()->feasibility.conflictActorHandle == 42);
    actor.modes[0].samples = {{0.f,{20,0,0}}};
    actor.modes[1].samples.clear();
    plan = evaluate();
    assert(plan.Output().valid);
    // An initially overlapping mode is allowed to retreat. That allowance
    // must not leak into an independent mode which starts at a safe gap.
    actor.modes[0].samples = {{0.f,{0,0,0}}, {.5f,{0,0,0}}};
    actor.modes[1].samples = {{0.f,{5,0,0}}, {.5f,{1.7f,0,0}}};
    plan = evaluate();
    assert(!plan.Output().valid);
    std::swap(actor.modes[0],actor.modes[1]);
    plan = evaluate();
    assert(!plan.Output().valid);
}

void TestTrajectoryPlanning() {
    namespace p = selfdrive::planning;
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
    w.road = StraightRoad();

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
    tCfg.hardPredictedCollisions = true;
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
    assert(stopping[0].profile == p::SpeedProfileKind::ComfortStop);
    assert(stopping[0].samples.back().distanceM == 0.f);
    assert(stopping[1].samples.back().distanceM == 0.f);

    // A distant stop point must not raise the approach speed.
    auto approaching = wStopped;
    approaching.ego.motion.velocityMps = {0.f, 13.f, 0.f};
    stopOnly.points = {{{0,0,0},0,0,0}, {{0,10,0},0,0,10}, {{0,30,0},0,0,30}};
    auto stopCfg = tCfg;
    stopCfg.desiredSpeedMps = 45.f;
    auto approach = p::GenerateTrajectories(approaching, predEmpty, {stopOnly}, stopCfg);
    assert(approach[0].targetSpeedMps == 13.f);
    assert(approach[0].samples[1].speedMps <= 13.01f);

    // Do not accelerate from rest into a stopped vehicle inside the hard margin.
    auto queue = wStopped;
    auto leader = queue.ego;
    leader.handle = 2;
    leader.motion.pose.position.y = 5.6f;
    queue.vehicles.push_back(leader);
    auto queued = p::PlanDriving(queue, p::PredictWorld(queue, {}, predCfg), {}, tCfg);
    assert(queued.Selected()->trajectory.samples.back().distanceM < .1f);
    auto command = p::FollowPlan(queue.ego, queued.Output(), queue.gameMs, 0.f, {});
    assert(command.control.gas == 0.f && command.control.brake > 0.f);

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

void TestCornerBraking() {
    namespace p = selfdrive::planning;
    auto bend = [](float approachCurvature, float turnCurvature) {
        p::CandidatePath path;
        path.id.family = p::PathFamily::Follow;
        float heading = 0.f;
        p::Vec3 pos{};
        for (int i = 0; i <= 100; ++i) {
            const float s = .5f * i;
            const float k = s < 18.f ? approachCurvature : (s < 38.f ? turnCurvature : 0.f);
            path.points.push_back({pos, heading, k, s});
            pos.x -= .5f * std::sin(heading + .25f * k);
            pos.y += .5f * std::cos(heading + .25f * k);
            heading += .5f * k;
        }
        return path;
    };
    p::TrajectoryConfig cfg;
    cfg.desiredSpeedMps = 45.f;
    cfg.comfortLatAccelMps2 = 10.5f;
    cfg.comfortBrakeMps2 = 9.5f;
    cfg.emergencyBrakeMps2 = 9.f; // live settings
    p::WorldSnapshot w;
    w.road.truncated = true;
    cfg.maxLatAccelMps2 = 11.f;
    w.ego.motion.velocityMps.y = 25.f;
    const auto corner = p::GenerateTrajectories(w, {}, {bend(0.f, .08f)}, cfg);
    const auto straight = p::GenerateTrajectories(w, {}, {bend(0.f, 0.f)}, cfg);
    assert(corner.size() == straight.size() && corner.size() >= 5);
    for (size_t i = 0; i < corner.size(); ++i) {
        const auto& c = corner[i];
        const float decel = -c.samples[1].accelMps2;
        if (c.profile == p::SpeedProfileKind::ComfortStop || c.profile == p::SpeedProfileKind::EmergencyStop) {
            const float limit = c.profile == p::SpeedProfileKind::EmergencyStop
                ? cfg.emergencyBrakeMps2 : cfg.comfortBrakeMps2;
            assert(decel <= limit + .1f);
            continue;
        }
        assert(decel > cfg.comfortBrakeMps2 + 1.f && decel <= cfg.cornerBrakeMps2 + .1f);
        assert(-straight[i].samples[1].accelMps2 <= cfg.comfortBrakeMps2 + .1f);
        assert(c.samples[1].brake > .30f);
    }

    // Compare speed at the same point on the approach, where the bend starts.
    auto turnInSpeed = [](const p::CandidateTrajectory& c) {
        for (size_t i = 1; i < c.samples.size(); ++i) {
            const auto& a = c.samples[i - 1];
            const auto& b = c.samples[i];
            if (b.distanceM >= 18.f)
                return std::lerp(a.speedMps, b.speedMps, (18.f - a.distanceM) / (b.distanceM - a.distanceM));
        }
        assert(false);
        return 0.f;
    };
    auto limited = cfg;
    limited.cornerBrakeMps2 = cfg.comfortBrakeMps2;
    const auto comfort = p::GenerateTrajectories(w, {}, {bend(0.f, .08f)}, limited);
    assert(turnInSpeed(corner.front()) + 2.f < turnInSpeed(comfort.front()));

    // Same local cornering speed cap, different remaining braking grip on the approach.
    w.ego.motion.velocityMps.y = 20.f;
    const auto tightening = bend(.019f, .08f);
    auto entrySpeed = [&]() {
        return p::GenerateTrajectories(w, {}, {tightening}, cfg).front().samples[1].speedMps;
    };
    const float loaded = entrySpeed();
    cfg.maxLatAccelMps2 = 25.f;
    assert(loaded + .1f < entrySpeed());

    // At high yaw, the axle contacts can saturate. Keep requesting emergency braking.
    cfg.dtSec = .05f;
    w.ego.motion.velocityMps.y = 25.f;
    const auto aligned = p::GenerateTrajectories(w, {}, {bend(0.f, 0.f)}, cfg);
    w.ego.motion.angularVelocityRadS.z = 1.5f;
    const auto sliding = p::GenerateTrajectories(w, {}, {bend(0.f, 0.f)}, cfg);
    assert(sliding.back().profile == p::SpeedProfileKind::EmergencyStop);
    assert(sliding.back().samples[1].brake > 0.f);
    assert(sliding.back().samples[1].brake == aligned.back().samples[1].brake);
}

void TestTrackingCosts() {
    namespace p = selfdrive::planning;
    p::TrajectoryConfig cfg;
    cfg.maxTrackingErrorM = 3.f;
    cfg.wComfort = 0.f;
    auto score = [&](float error, int skids, float dt = .1f, float speed = 10.f) {
        p::CandidateTrajectory c;
        c.maxTrackingErrorM = error;
        c.skiddingSteps = skids;
        for (int i = 0; i <= 10; ++i) {
            const float distance = i * dt * speed;
            c.samples.push_back({i * dt, {0.f, distance, 0.f}, 0.f, speed, 0.f, 0.f, 0.f, 0.f, 0.f, distance});
        }
        auto rollout = cfg;
        rollout.dtSec = dt;
        return p::EvaluateTrajectories({}, {}, {c}, rollout).candidates.front();
    };

    const auto clean = score(0.f, 0);
    const auto slight = score(.5f, 0);
    const auto wide = score(2.f, 0);
    assert(clean.score.trackingCost == 0.f && slight.score.trackingCost > 0.f);
    assert(wide.feasibility.Feasible() && wide.score.totalCost > slight.score.totalCost);
    assert(wide.score.trackingCost == 4.f * cfg.wTracking);
    assert(score(3.f, 0).feasibility.Feasible());
    assert(score(3.1f, 0).feasibility.violations & p::kInfeasibleTracking);
    cfg.hardTrackingCutoff = false;
    const auto over = score(3.1f, 0);
    assert(over.feasibility.Feasible() && over.score.trackingCost > score(3.f, 0).score.trackingCost);
    cfg.hardTrackingCutoff = true;

    // Equal fractions of simulated time must cost the same at different sample rates.
    const auto brief = score(0.f, 1);
    const auto skid = score(0.f, 10);
    assert(brief.score.totalCost > clean.score.totalCost && skid.score.totalCost > brief.score.totalCost);
    assert(skid.feasibility.Feasible() && skid.score.comfortCost == 0.f);
    assert(skid.score.trackingCost == .5f * cfg.wSkid);
    assert(skid.score.trackingCost == score(0.f, 5, .05f).score.trackingCost);
    assert(skid.score.trackingCost == score(0.f, 20, .2f).score.trackingCost);
    cfg.wComfort = .04f;
    assert(score(0.f, 10).score.trackingCost == skid.score.trackingCost);

    // A little extra progress must not outweigh metre-scale drift or prolonged skidding.
    const auto better = score(0.f, 0, .1f, 9.f).trajectory;
    for (const auto& worse : {score(3.f, 0).trajectory, skid.trajectory}) {
        const auto plan = p::EvaluateTrajectories({}, {}, {worse, better}, cfg);
        assert(plan.selectedIndex == 1 && plan.candidates[0].feasibility.Feasible());
    }
}

void TestReversePedals() {
    namespace p = selfdrive::planning;
    const auto physics = p::AdmiralAxlePhysics();
    // The profile is intentionally ordinary: gear and axle come from PlanOutput.
    p::CandidateTrajectory path;
    path.samples = {{0.f, {}, 0.f, -3.f}, {1.f, {0,-3,0}, 0.f, -3.f}};
    p::Vehicle yawed;
    yawed.motion.pose.headingRad = .2f;
    yawed.profile.rearAxleYM = -2.f;
    p::PlanOutput view{&path,0,p::Gear::Reverse,2.f,true,true};
    auto tracking = p::FollowPlan(yawed,view,50,0.f,{});
    assert(tracking.reversing && tracking.targetSpeedMps == -2.f);
    assert(std::abs(tracking.lateralErrorM-2.f*std::sin(.2f))<.0001f);
    assert(tracking.control.steerRad > 0.f && tracking.control.gas < 0.f);
    view.useRearAxleTracking = false;
    assert(p::FollowPlan(yawed,view,50,0.f,{}).lateralErrorM == 0.f);
    auto follow = [&](float speed, float target, float accel = 0.f, float grade = 0.f,
                      bool reverse = true, p::FollowState previous = {}) {
        p::Vehicle ego;
        ego.motion.velocityMps.y = speed;
        p::DrivingPlan plan;
        plan.selectedIndex = 0;
        plan.status = p::PlanStatus::FeasibleOptimal;
        plan.gear = reverse ? p::Gear::Reverse : p::Gear::Forward;
        auto& trajectory = plan.candidates.emplace_back().trajectory;
        trajectory.profile = reverse ? p::SpeedProfileKind::ReverseEscape : p::SpeedProfileKind::Cruise;
        trajectory.samples = {{0.f, {}, 0.f, target, accel}, {1.f, {0, target, 0}, 0.f, target, accel}};
        return p::FollowPlan(ego, plan.Output(), 50, grade, previous, physics);
    };

    // A jam push must still brake before reversing and hold at its endpoint.
    view.minThrottle = .8f;
    yawed.motion.velocityMps.y = .6f;
    const auto changing = p::FollowPlan(yawed,view,50,0.f,{});
    assert(changing.control.gas == 0.f && changing.control.brake > 0.f);
    yawed.motion.velocityMps = {};
    path.samples = {{0.f,{}}, {1.f,{}}};
    const auto parked = p::FollowPlan(yawed,view,50,0.f,{});
    assert(parked.control.gas == 0.f && parked.control.handbrake);

    const auto drive = follow(-2.f, -2.f, -30.f);
    const auto stop = follow(-2.f, -2.f, 30.f);
    assert(drive.nextState.prevAccelCmdMps2 == -8.f && drive.control.gas < 0.f);
    assert(stop.nextState.prevAccelCmdMps2 == 18.f && stop.control.brake > 0.f);

    // At matching speed, small feedforward requests must still reach the pedals.
    const auto gas = follow(-2.f, -2.f, -.4f).control;
    const auto brake = follow(-2.f, -2.f, .4f).control;
    assert(gas.gas < 0.f && gas.gas > -.15f && gas.brake == 0.f);
    assert(brake.brake > 0.f && brake.brake < .10f && brake.gas == 0.f);
    const auto coast = follow(-2.f, -2.f).control;
    assert(coast.gas == 0.f && coast.brake == 0.f);

    // Nose uphill: gravity accelerates the car backward despite a slower-than-planned reverse.
    const auto downhill = follow(-2.f, -2.2f, 0.f, .10f).control;
    const double expected = (p::GradeResistance(.10, physics.vehicle.gravityMps2) -
        4. * physics.vehicle.dragPerM - .2 * p::FollowConfig{}.speedKp) / physics.vehicle.brakeGainMps2;
    assert(downhill.gas == 0.f && std::abs(downhill.brake - expected) < 1e-5);
    const auto uphill = follow(-2.2f, -2.f, 0.f, -.10f).control;
    assert(uphill.gas < 0.f && uphill.brake == 0.f);

    // Service brake first, then release it and launch in the requested direction.
    for (bool reverse : {true, false}) {
        const float dir = reverse ? -1.f : 1.f;
        for (float target : {0.f, dir * 2.f}) {
            const auto rolling = follow(-dir * .4f, target, 0.f, 0.f, reverse).control;
            assert(rolling.gas == 0.f && rolling.brake > 0.f && !rolling.handbrake);
        }
        p::FollowState previous{};
        previous.initialized = true;
        previous.prevReverse = !reverse;
        previous.disturbanceEstMps2 = -dir * 3.f;
        const auto launch = follow(0.f, dir * .2f, 0.f, 0.f, reverse, previous);
        assert(launch.nextState.disturbanceEstMps2 == 0.f && launch.nextState.prevReverse == reverse);
        assert(dir * launch.control.gas > 0.f && launch.control.brake == 0.f && !launch.control.handbrake);
    }
    assert(follow(0.f, -.08f, -1.f).control.gas < 0.f);
    const auto hold = follow(0.f, 0.f).control;
    assert(hold.gas == 0.f && hold.brake == 1.f && hold.handbrake);
}

void TestDisturbanceObserver() {
    namespace p = selfdrive::planning;
    for (float dir : {1.f, -1.f}) {
        p::DrivingPlan plan;
        plan.selectedIndex = 0;
        plan.status = p::PlanStatus::FeasibleOptimal;
        plan.gear = dir < 0.f ? p::Gear::Reverse : p::Gear::Forward;
        auto& trajectory = plan.candidates.emplace_back().trajectory;
        trajectory.profile = dir < 0.f ? p::SpeedProfileKind::ReverseEscape : p::SpeedProfileKind::Cruise;
        p::Vehicle ego;
        p::FollowState state;
        auto step = [&](float accel, float grade = 0.f, float speed = 4.f) {
            ego.motion.velocityMps.y = dir * speed;
            p::TrajectorySample sample{};
            sample.speedMps = dir * speed;
            sample.accelMps2 = dir * accel;
            trajectory.samples = {sample, sample};
            trajectory.samples.back().tSec = 1.f;
            const auto out = p::FollowPlan(ego, plan.Output(), state.lastGameMs + 50, dir * grade, state);
            state = out.nextState;
            return out.control;
        };

        // Speed stays constant despite the drive request. Only that powered interval
        // should contribute to the estimate, even when the next command is braking.
        const auto drive = step(2.f);
        const auto brake = step(-2.f);
        assert(dir * drive.gas > 0.f && brake.brake > 0.f);
        const float learned = state.disturbanceEstMps2;
        assert(std::abs(learned - dir * 2.f * .05f * p::FollowConfig{}.disturbanceKi) < 1e-5f);
        const auto coast = step(0.f);
        assert(coast.gas == 0.f && coast.brake == 0.f);
        assert(state.disturbanceEstMps2 == learned);
        const float gasCap = dir < 0.f ? .85f : 1.f;
        const auto saturated = step(7.f, .35f, 3.9f);
        assert(std::abs(saturated.gas) == gasCap);
        assert(state.disturbanceEstMps2 == learned);
        const auto limited = step(30.f);
        assert(dir * limited.gas > 0.f && std::abs(limited.gas) < gasCap);
        assert(state.disturbanceEstMps2 == learned);
        const auto resumed = step(2.f);
        assert(dir * resumed.gas > 0.f);
        assert(state.disturbanceEstMps2 == learned);
        step(2.f);
        assert(dir * state.disturbanceEstMps2 > dir * learned);

        assert(p::FollowPlan(ego, plan.Output(), 2000, 0.f, state).nextState.disturbanceEstMps2 == 0.f);
        assert(p::FollowPlan(ego, {}, state.lastGameMs + 50, 0.f, state).nextState.disturbanceEstMps2 == 0.f);
        const auto hold = step(0.f, 0.f, 0.f);
        assert(hold.handbrake && state.disturbanceEstMps2 == 0.f);
    }
}

void TestFollowPlanAndClosedLoop() {
    namespace p = selfdrive::planning;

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
    tCfg.hardPredictedCollisions = true;
        tCfg.horizonSec = 3.5f;
        tCfg.dtSec = 0.10f;
        tCfg.desiredSpeedMps = desiredSpeed;

        constexpr float kDt = 0.04f; // 25 Hz control/physics
        constexpr int kReplanEvery = 3; // ~8.3 Hz replanning
        p::DrivingSupervisor driver;
        tCfg.reverseOnStaticStall = true;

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

            if (step % kReplanEvery == 0 || !activePlan || driver.NeedsReplan(w.ego,ms,tCfg,nominalPhys)) {
                driver.Observe(w);
                auto pred = p::PredictWorld(w, {}, predCfg);
                const p::DrivingPlan* prevPtr = activePlan ? &(*activePlan) : nullptr;
                activePlan = driver.Plan(w, pred, {}, tCfg, nominalPhys, prevPtr);
                if (activePlan->Selected() &&
                    activePlan->Selected()->trajectory.profile == p::SpeedProfileKind::ReverseEscape) {
                    ++m.reversePlans;
                }
            }

            auto fol = p::FollowPlan(w.ego, activePlan->Output(), ms, 0.f, fState, nominalPhys);
            egoInit.gas = float(fol.control.gas);
            egoInit.gear = st.gear;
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

    // Scenario F: a car we scraped is abandoned against our front-left corner
    // (downtown-junction, live). Contact must not veto the ways out.
    p::Vehicle scraped = makeEgo(-3.6f, 4.0f, .92f, 0.f);
    scraped.handle = 63;
    scraped.hasDriver = false;
    scraped.status = 4;
    p::Pedestrian owner;
    owner.handle = 78;
    owner.model.modelId = 103;
    owner.motion.pose.position = {-3.2f, 1.1f, 0.f};
    auto scF = runClosedLoop({{0, 0, 0}, {0, 35, 0}, {0, 70, 0}}, makeEgo(0, 0, 0, 0.f),
                             {scraped}, {owner}, 20.f, nominal, 12.f);
    assert(scF.arrived);

    // Scenario G: wedged alongside a stopped car whose driver stays in, open
    // road ahead (downtown-junction, live). Forward and right is the way out.
    for (float side : {-3.06f, -3.10f, -3.16f, -3.20f, -3.22f, -3.28f}) {
        const auto wedgedEgo = makeEgo(0, 0, .26f, 0.f);
        const auto& pose = wedgedEgo.motion.pose;
        p::Vehicle beside = makeEgo(side * pose.right.x + .7f * pose.forward.x,
                                    side * pose.right.y + .7f * pose.forward.y, -.13f, 0.f);
        beside.handle = 64;
        beside.profile.modelId = 546;
        beside.profile.bounds = p::Bounds{{-1.06f, -2.66f, -.9f}, {1.06f, 2.66f, .8f}};
        auto scG = runClosedLoop({{0, 0, 0}, {-6, 35, 0}, {-12, 70, 0}}, wedgedEgo, {beside}, {}, 14.f, nominal, 12.f);
        assert(scG.arrived);
    }

    // Scenario E: -20% plant grip & thrust mismatch -> disturbance observer adapts & still completes turn!
    auto perturbed = nominal;
    perturbed.gripMps2 *= 0.80;
    for (double& g : perturbed.vehicle.fullGasMps2) g *= 0.80;
    for (double& g : perturbed.vehicle.partialGasMps2) g *= 0.80;
    auto scE = runClosedLoop({{0, 0, 0}, {0, 60, 0}, {-55, 60, 0}}, makeEgo(0, 0, 0, 0), {}, {}, 18.f, perturbed);
    assert(scE.arrived && scE.maxDisturbanceMps2 > 0.15f);
}

void TestConfig() {
    assert(ini::ParseKey(" off ", 'G', "OFF") == 0);
    assert(ini::ParseKey("g", 0, "OFF") == 'G');
    assert(ini::ParseKey("0x47", 0, "OFF") == 0x47);
    assert(ini::ParseKey("SPACE", 0, "OFF") == 0x20);
    assert(ini::ParseKey("F6", 0, "OFF") == 0x75);
    assert(ini::ParseKey("not-a-key", 'K', "OFF") == 'K');

    assert(ini::KeyLabel('G') == "G");
    assert(ini::KeyLabel(0x20) == "SPC");
    assert(ini::KeyLabel(0x75) == "F6");

    const std::string ini =
        "; SelfDriving config test\n"
        "[General]\n"
        "Enabled=1\n"
        "ArrivalRadius=22.0\n"
        "WaypointAutoClearGraceRadius=10.0 ; clamped up to ArrivalRadius\n"
        "[Planner]\n"
        "DebugLogging=1\n"
        "MaxLogMiB=512\n"
        "Enabled=0 ; ignored: planner enablement is not configurable\n"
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
        "AutoDriveKey=P\n"
        "DebugLoggingKey=F8\n"
        "HurryKey=SPACE\n";
    Config cfg = ParseConfigText(ini);
    assert(cfg.enabled == true);
    assert(std::fabs(cfg.arrivalRadius - 22.0f) < 0.01f);
    assert(std::fabs(cfg.waypointAutoClearGraceRadius - 22.0f) < 0.01f);
    assert(ParseConfigText("[Planner]\nEnabled=0\nDebugLogging=1\n").debugLogging);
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
    assert(cfg.autoDriveKey == 'P');
    assert(ParseConfigText("[Keys]\nDebugLoggingKey=F6\n").autoDriveKey == 'I');
    assert(ParseConfigText("[Keys]\nAutoDriveKey=OFF\n").autoDriveKey == 0);
    assert(cfg.hurryKey == 0x20);
}

void TestConfigUpgrade() {
    // A default nobody edited moves to the current value, an edited one stays, comments and line endings survive.
    const std::string old = "; my notes\r\n[Planner]\r\nLaneCenteringWeight=0.04\r\nComfortWeight=0.04\r\n";
    const std::string upgraded = UpgradeConfigText(old);
    assert(upgraded.find("; my notes\r\n[Planner]\r\nLaneCenteringWeight=0.25\r\nComfortWeight=0.025\r\n") != std::string::npos);
    assert(UpgradeConfigText(upgraded) == upgraded);
    const std::string edited = "ConfigVersion=0\n[Planner]\nLaneCenteringWeight=0.3\n";
    assert(UpgradeConfigText(edited) == "ConfigVersion=3\n[Planner]\nLaneCenteringWeight=0.3\n");
    const std::string prior = "ConfigVersion=2\n[Planner]\nNormalSpeedMps=18 ; pace\n";
    assert(UpgradeConfigText(prior) == "ConfigVersion=3\n[Planner]\nNormalSpeedMps=25.0 ; pace\n");
    const std::string custom = "ConfigVersion=2\n[Planner]\nNormalSpeedMps=21.5\n";
    assert(ParseConfigText(UpgradeConfigText(custom)).planner.normalSpeedMps == 21.5f);
    // Choosing the old value on a current file is an edit too.
    const std::string chosen = "ConfigVersion=3\n[Planner]\nLaneCenteringWeight=0.04\nNormalSpeedMps=18\n";
    assert(UpgradeConfigText(chosen) == chosen);
}

void TestLegacySettings() {
    std::string ride =
        "; Rides\n[General]\nEnabled=0\n; Metres\nArrivalRadius=25\nAllowCops=1\n"
        "\n[Planner]\n; Old default\nLaneCenteringWeight=0.04\nClearanceRecoveryMeters=2.5\n"
        "HurrySpeedMps=30\nNormalSpeedMps=18\n"
        "\n[Keys]\nAskRideKey=HOST\nHurryKey=H\nAutoDriveKey=P\nDebugLoggingKey=F6\n";
    std::string drive =
        "ConfigVersion=1\n[General]\nEnabled=1\nArrivalRadius=18.0\n[Planner]\nLaneCenteringWeight=1.10\n"
        "NormalSpeedMps=18.0\nHurrySpeedMps=45.0\n[Keys]\nAutoDriveKey=I\nHurryKey=Y\nDebugLoggingKey=F6\n";
    assert(MoveLegacySettings(ride, drive));
    assert(ride == "; Rides\n[General]\nEnabled=0\nAllowCops=1\n\n[Keys]\nAskRideKey=HOST\nHurryKey=H\n");
    assert(drive ==
           "ConfigVersion=1\n[General]\nEnabled=1\nArrivalRadius=25\n[Planner]\nLaneCenteringWeight=1.10\n"
           "NormalSpeedMps=18.0\nHurrySpeedMps=30\n[Keys]\nAutoDriveKey=P\nHurryKey=H\nDebugLoggingKey=F6\n");
    // Later loads leave both files alone.
    const std::string settled = drive;
    assert(!MoveLegacySettings(ride, drive) && drive == settled);
}

void TestWaypoint() {
    assert(std::fabs(WaypointDistance(0.0f, 0.0f, 3.0f, 4.0f) - 5.0f) < 0.001f);
    assert(HasArrivedAtWaypoint(12.0f, 18.0f) == true);
    assert(HasArrivedAtWaypoint(18.0f, 18.0f) == true);
    assert(HasArrivedAtWaypoint(18.5f, 18.0f) == false);
    assert(HasArrivedAtWaypoint(-1.0f, 18.0f) == false);

    assert(ClassifyWaypointState(true, true, 120.0f, 18.0f, 45.0f) == WaypointState::Present);
    assert(ClassifyWaypointState(false, true, 30.0f, 18.0f, 45.0f) == WaypointState::MissingAutoClearedAtArrival);
    assert(ClassifyWaypointState(false, true, 150.0f, 18.0f, 45.0f) == WaypointState::MissingManualClear);
    assert(ClassifyWaypointState(false, false, 10.0f, 18.0f, 45.0f) == WaypointState::MissingManualClear);
}

void TestRoutes() {
    assert(IsDrivableGroundHit(0.85f, 14.2f, 14.0f, false));
    assert(IsDrivableGroundHit(0.70f, 14.5f, 14.0f, false));
    assert(IsDrivableGroundHit(0.10f, 13.7f, 14.0f, false));
    assert(!IsDrivableGroundHit(0.05f, 14.5f, 14.0f, false));
    assert(!IsDrivableGroundHit(0.95f, 14.2f, 14.0f, true));

    // The GPS drops passed points and may reveal more of a long route. Neither restarts the planner.
    const std::vector<RoadPoint> route = {{0, 0}, {0, 200}, {0, 500}, {80, 500}};
    assert(ContinuesRoute(route, route));
    assert(ContinuesRoute(route, {{0, 200}, {0, 500}, {80, 500}}));
    assert(ContinuesRoute(route, {{0, 200}, {0, 500}, {80, 500}, {160, 500}}));
    // Knocked back along its road, the car gets the points it had passed again.
    assert(ContinuesRoute({{0, 200}, {0, 500}, {80, 500}}, route));
    assert(!ContinuesRoute(route, {{0, 0}, {80, 100}, {80, 500}}));
    assert(!ContinuesRoute(route, {{0, 200}, {0, 500}, {-80, 500}}));
    assert(!ContinuesRoute(route, {{0, 200}, {0, 0}}));             // turned round
    assert(!ContinuesRoute(route, {{0, 200, 8}, {0, 500, 8}}));     // the deck above
    assert(!ContinuesRoute({}, route) && !ContinuesRoute(route, {}));
    // Out and back on one road: past the tip only the way back is left.
    const std::vector<RoadPoint> turnaround = {{0, 0}, {0, 100}, {0, 200}, {0, 100}, {0, 0}, {90, 0}};
    assert(ContinuesRoute(turnaround, {{0, 200}, {0, 100}, {0, 0}, {90, 0}}));
}

}  // namespace

int main(int argc, char** argv) {
    NativeCases cases(argc, argv);
    if (cases("axle-physics")) TestAxlePhysics();
    if (cases("player-steering-factor")) TestPlayerSteeringFactor();
    if (cases("player-steering-stub")) TestPlayerSteeringStub();
    if (cases("runtime-handling-physics")) TestRuntimeHandlingPhysics();
    if (cases("local-lattice")) TestLocalLattice();
    if (cases("skip-edge-return-to-home")) TestSkipEdgeReturnToHome();
    if (cases("lattice-clearance")) TestLatticeClearance();
    if (cases("shared-defaults")) TestSharedDefaults();
    if (cases("player-drive-handoff")) TestPlayerDriveHandoff();
    if (cases("raised-barrier")) TestRaisedBarrier();
    if (cases("stops-at-closed-road")) TestStopsAtClosedRoad();
    if (cases("lattice-nonfinite-inputs")) TestLatticeNonfiniteInputs();
    if (cases("static-clearance-graceful-degradation")) TestStaticClearanceGracefulDegradation();
    if (cases("recorded-decks")) TestRecordedDecks();
    if (cases("forecast-grades")) TestForecastGrades();
    if (cases("dynamic-height-only")) TestDynamicHeightOnly();
    if (cases("traffic-on-grades")) TestTrafficOnGrades();
    if (cases("start-inside-margin")) TestStartInsideMargin();
    if (cases("arbiter-sensors-and-transitions")) TestArbiterSensorsAndTransitions();
    if (cases("stopped-cars")) TestStoppedCars();
    if (cases("fan-at-speed")) TestFanAtSpeed();
    if (cases("push-out-of-jam")) TestPushOutOfJam();
    if (cases("crawl-returns-to-lane")) TestCrawlReturnsToLane();
    if (cases("manoeuvre")) TestManoeuvre();
    if (cases("manoeuvre-steps")) TestManoeuvreSteps();
    if (cases("manoeuvre-search")) TestManoeuvreSearch();
    if (cases("manoeuvre-worker")) TestManoeuvreWorker();
    if (cases("cliff-collision")) TestCliffCollision();
    if (cases("solids-hug-the-face")) TestSolidsHugTheFace();
    if (cases("walls-beside-the-ground")) TestWallsBesideTheGround();
    if (cases("scenery-memory")) TestSceneryMemory();
    if (cases("uphill-lamp-pass")) TestUphillLampPass();
    if (cases("live-overtake")) TestLiveOvertake();
    if (cases("steering-fan")) TestSteeringFan();
    if (cases("config")) TestConfig();
    if (cases("config-upgrade")) TestConfigUpgrade();
    if (cases("legacy-settings")) TestLegacySettings();
    if (cases("waypoint")) TestWaypoint();
    if (cases("routes")) TestRoutes();
    if (cases("world-prediction")) TestWorldPrediction();
    if (cases("collision-priority")) TestCollisionPriority();
    if (cases("blood-clearances")) TestBloodClearances();
    if (cases("parallel-trials")) TestParallelTrials();
    if (cases("blood-pipeline")) TestBloodPipeline();
    if (cases("trajectory-planning")) TestTrajectoryPlanning();
    if (cases("corner-braking")) TestCornerBraking();
    if (cases("tracking-costs")) TestTrackingCosts();
    if (cases("reverse-pedals")) TestReversePedals();
    if (cases("disturbance-observer")) TestDisturbanceObserver();
    if (cases("follow-plan-and-closed-loop")) TestFollowPlanAndClosedLoop();
    using namespace planner_properties;
    cases.Generate("property-context", Context);
    cases.Generate("property-clear-of-scenery", ClearOfScenery);
    cases.Generate("property-rollouts", Rollouts);
    cases.Generate("property-more-obstacles", MoreObstacles);
    cases.Generate("property-paths", Paths);
    cases.Generate("property-forecasts", Forecasts);
    cases.Generate("property-follower", Follower);
    cases.Generate("property-journey", Journey, 24);
    cases.Generate("property-hill-scenery", HillScenery, 8);
    cases.Generate("property-moving-scenery", MovingScenery, 8);
    cases.Generate("property-crossing-traffic", CrossingTraffic, 8);
    cases.Generate("property-boxed-in", BoxedIn, 8);
    cases.Generate("property-beside-the-route", BesideTheRoute, 8);
    return cases.Result();
}
