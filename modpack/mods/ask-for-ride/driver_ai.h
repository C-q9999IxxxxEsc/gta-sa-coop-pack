#pragma once
// Autonomous NPC Driver AI for AskForRide.asi.
//
// Unit-testable components driven from verified GPS road routes (CoopGetVehicleDriveApiV1):
//   1. Pure Pursuit path tracker (adaptive speed-based lookahead + right-hand lane offset).
//   2. Curvature-, arrival-, and obstacle-aware longitudinal Speed Controller (gas / brake / handbrake).
//   3. Obstacle Avoidance (forward/rear world lidar whiskers + dynamic ped/car/police TTC & dodging).
//   4. Multi-stage Stuck Recovery watchdog (reverse & turn -> forward swing -> emergency road reposition).
//   5. Route-relative junction decisions and local path selection.
#include <cstddef>
#include <cstdint>
#include <vector>
#include "ask_for_ride_probe.h"
#include "planner_runtime.h"
#include "ride_incidents.h"
#include "../../../src/client/shared/api/RoadGeometry.h"

namespace drive {
struct Api;
}  // namespace drive

namespace askride {

namespace sa {
struct CPed;
struct CVehicle;
}  // namespace sa

using drive::RoadPoint;

enum class DriveMode : uint8_t {
    HoldStopped = 0,
    DrivingNormal,
    DrivingHurry,
    PulledOver,
};

struct DriveTarget {
    float x = 0.0f;
    float y = 0.0f;
    float fallbackZ = 0.0f;
    bool valid = false;
};

struct VehiclePose {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float fwdX = 0.0f;
    float fwdY = 1.0f;
    float fwdZ = 0.0f;
    float rightX = 1.0f;
    float rightY = 0.0f;
    float upZ = 1.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float forwardSpeedMps = 0.0f;
    float maxSteerRad = 0.61f;
    float wheelbase = 2.65f;
    float halfWidth = 1.15f;
    float halfLength = 2.45f;
    bool isBike = false;
};

enum class ObstacleKind : uint8_t {
    None = 0,
    StaticWall,
    Vehicle,
    Pedestrian,
    Police,
};

struct DynamicObstacle {
    ObstacleKind kind = ObstacleKind::Vehicle;
    float x = 0.0f;
    float y = 0.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float radius = 1.5f;  // half-width for corridor checks (half-length derived by kind)
    float z = 0.f;
    float dirX = 0.f, dirY = 0.f;
};

struct WhiskerReadings {
    float frontRange = 18.0f;
    float rearRange = 6.5f;
    float frontCenterDist = 18.0f;
    float frontLeftInnerDist = 15.0f;
    float frontRightInnerDist = 15.0f;
    float frontLeftOuterDist = 10.0f;
    float frontRightOuterDist = 10.0f;
    float rearLeftDist = 6.5f;
    float rearRightDist = 6.5f;
};

struct DriverAiSettings {
    float normalCruiseSpeed = 18.0f;
    float hurryCruiseSpeed = 38.0f;
    int normalDrivingStyle = 0;   // used only for fallback / traffic handoff
    int hurryDrivingStyle = 2;
    float arrivalRadius = 18.0f;
    float laneOffsetMeters = 2.0f;
    float minLookaheadMeters = 6.0f;
    float lookaheadTimeSec = 0.50f;
    float maxLookaheadMeters = 24.0f;
    float normalMaxLatAccel = 5.4f;
    float hurryMaxLatAccel = 11.5f;
    float comfortDecel = 6.0f;
    float emergencyDecel = 12.5f;
    float maxSteerRateRadPerSec = 4.2f;
    float stuckTimeoutSeconds = 1.6f;
    float flippedTimeoutSeconds = 1.3f;
    float stuckMinProgressMeters = 1.8f;
    bool enableEmergencyReposition = true;
    PlannerSettings planner;
    RideRecorder* recorder = nullptr;
};

struct PurePursuitOutput {
    RoadPoint lookaheadPoint{};
    float steerAngleRad = 0.0f;   // + = left, - = right (GTA SA 1.0 US convention)
    float curvature = 0.0f;
    float crossTrackError = 0.0f;
    float maxAheadCurvature = 0.0f;
    float remainingPathDist = 0.0f;
    size_t closestSegment = 0;
};

struct ObstacleAssessment {
    float speedCapMps = 100.0f;
    float steerBiasRad = 0.0f;       // + = steer left, - = steer right (static wall repulsion)
    float desiredLaneShift = 0.0f;   // meters added to laneOffsetMeters (- = pass left, + = pass right)
    bool sideOccupiedLeft = false;   // vehicle currently alongside on our left (hold right shift)
    bool sideOccupiedRight = false;  // vehicle currently alongside on our right (hold left shift)
    bool oncomingThreat = false;     // oncoming car approaching head-on in our current corridor
    bool hardStop = false;
    bool yieldingToMover = false;
    ObstacleKind primaryThreat = ObstacleKind::None;
};

enum class RecoveryStage : uint8_t {
    Normal = 0,
    Reversing,
    ForwardSwing,
    EmergencyReposition,
};

enum class Decision : uint32_t { Cruise, Approach, Yield, Commit, Clear, Queue, Recover };
enum class Conflict : uint32_t { None, Traffic, Crossing, Pedestrian, Wall, Rear, Bend };

struct TrafficPlan {
    Decision decision = Decision::Cruise;
    uint32_t nextMs = 0;
    uint32_t clearUntilMs = 0;
    uint32_t holdUntilMs = 0;
    bool evaluated = false;
    probe::Plan trace{};
};

struct DriverAiState {
    TrafficPlan traffic;
    float prevSteerRad = 0.0f;
    float activeLaneShift = 0.0f;
    uint32_t laneShiftHoldUntilMs = 0;
    size_t lastClosestSeg = 0;
    RecoveryStage recoveryStage = RecoveryStage::Normal;
    uint32_t recoveryStageStartMs = 0;
    float reverseSteerSign = 1.0f;
    int consecutiveRecoveryCycles = 0;
    bool progressInit = false;
    float anchorX = 0.0f;
    float anchorY = 0.0f;
    uint32_t anchorMs = 0;
    uint32_t flippedSinceMs = 0;
    uint32_t yieldingSinceMs = 0;
    uint32_t lastTickMs = 0;
    uint32_t lastRepositionMs = 0;
    uint32_t lastFallbackCmdMs = 0;
    uint32_t lastRoutePlanMs = 0;
    bool routeLocked = false;
    RoadPoint lockedRouteTarget{};
    float lockedRouteReach = -1.0f;
    uint32_t routeLockedMs = 0;
    uint32_t offRouteSinceMs = 0;
    std::vector<RoadPoint> cachedRoute;
    PlannerRuntimeState planner;
};

void PlanTraffic(const VehiclePose& pose, const std::vector<RoadPoint>& lane, size_t hint,
                 const std::vector<DynamicObstacle>& obstacles, bool hurry, uint32_t nowMs, TrafficPlan& plan,
                 const WhiskerReadings& rays = {}, float laneOffset = 0.f);

struct ActuatorOutput {
    float steerAngleRad = 0.0f;   // + = left, - = right
    float gasPedal = 0.0f;        // [-1.0, +1.0]
    float brakePedal = 0.0f;      // [0.0, +1.0]
    bool handbrake = false;
    float targetSpeedMps = 0.0f;
    RecoveryStage stage = RecoveryStage::Normal;
    ObstacleKind primaryThreat = ObstacleKind::None;
    bool requestEmergencyReposition = false;
};

// Pure helpers for slope filtering and GPS route hysteresis (unit-testable without GTA SA).
bool IsDrivableGroundHit(float hitNormalZ, float hitZ, float vehicleZ, bool isVehicleEntity);

bool ShouldAdoptNewRoute(const VehiclePose& pose, const DriveTarget& target, const DriverAiState& state,
                         const std::vector<RoadPoint>& candidate, float candidateReach, uint32_t nowMs, bool forceRefresh);

void ResetDriverAiState(DriverAiState& state);

PurePursuitOutput ComputePurePursuit(const VehiclePose& pose, const std::vector<RoadPoint>& path,
                                     const DriverAiSettings& settings, size_t hintSegment,
                                     float dynamicLaneShift = 0.0f);

ObstacleAssessment EvaluateObstacles(const VehiclePose& pose, const WhiskerReadings& whiskers,
                                     const std::vector<DynamicObstacle>& dynamics, const DriverAiSettings& settings,
                                     DriveMode mode = DriveMode::DrivingNormal);

float ComputeTargetSpeed(DriveMode mode, const PurePursuitOutput& pursuit, const ObstacleAssessment& obs,
                         const DriverAiSettings& settings);

void ComputeLongitudinalControl(float currentSpeedMps, float targetSpeedMps, float steerAbsNorm, bool hardStop,
                                bool holdStopped, float& outGas, float& outBrake, bool& outHandbrake,
                                bool aggressive = false);

ActuatorOutput StepAutonomousDriver(DriveMode mode, const VehiclePose& pose, const std::vector<RoadPoint>& path,
                                    const WhiskerReadings& whiskers, const std::vector<DynamicObstacle>& dynamics,
                                    const DriverAiSettings& settings, DriverAiState& state, uint32_t nowMs);

// Thin GTA SA 1.0 US runtime adapter (reads VehicleDriveApi GPS route, casts whiskers, scans pools,
// and applies direct physics overrides inside CCarCtrl::SteerAICarWithPhysics).
struct RuntimeStepResult {
    RecoveryStage stage = RecoveryStage::Normal;
    ObstacleKind primaryThreat = ObstacleKind::None;
    bool repositioned = false;
    bool usingDirectPhysics = false;
    bool usingGpsRoute = false;
    bool usingExperimentalPlanner = false;
    float steerAngle = 0.0f;
    float gasPedal = 0.0f;
    float brakePedal = 0.0f;
    bool handbrake = false;
    float targetSpeedMps = 0.0f;
    uint32_t plannerCandidates = 0;
    uint32_t plannerActors = 0;
    uint32_t plannerObjects = 0;
    uint32_t plannerContactRisks = 0;
    uint8_t plannerStatus = 0;
    uint8_t plannerSelectedProfile = 255;
    uint8_t plannerSelectedPathFamily = 255;
    float plannerSelectedTargetSpeedMps = 0.0f;
    float plannerLateralErrorM = 0.0f;
};

RuntimeStepResult TickRuntimeDriver(sa::CVehicle* veh, int vehHandle, sa::CPed* driver, sa::CPed* playerPed,
                                    DriveMode mode, const DriveTarget& target, const DriverAiSettings& settings,
                                    DriverAiState& state, const drive::Api* driveApi, uint32_t nowMs,
                                    bool forceRouteRefresh);

void ReleaseDriverToTraffic(sa::CVehicle* veh, int vehHandle, sa::CPed* playerPed, const drive::Api* driveApi);

}  // namespace askride
