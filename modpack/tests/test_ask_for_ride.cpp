#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "config.h"
#include "driver_ai.h"
#include "game_sa.h"
#include "ride.h"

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

}  // namespace

int main() {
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
        "[Keys]\n"
        "AskRideKey=G\n"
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

    std::puts("AskForRide C++ unit tests: OK");
    return 0;
}
