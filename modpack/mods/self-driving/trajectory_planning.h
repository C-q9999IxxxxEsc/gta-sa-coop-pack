#pragma once
// Pure, deterministic trajectory generation, spatiotemporal collision checking,
// and separated feasibility/desirability evaluation. No hidden state or game I/O.
#include "path_generation.h"
#include "vehicle_physics.h"
#include "world_prediction.h"
#include "world_snapshot.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace selfdrive::planning {

enum class DrivingMode { Flow, Thread, Manoeuvre };
enum class Gear { Forward, Reverse };

enum class SpeedProfileKind : uint8_t {
    Cruise = 0,
    Moderate,
    Slow,
    Follow,
    ComfortStop,
    EmergencyStop,
    PreviousTail,
    ReverseEscape,
};

enum FeasibilityBits : uint32_t {
    kFeasible = 0,
    kInfeasibleEmpty = 1u << 0,
    kInfeasibleStatic = 1u << 1,
    kInfeasibleDynamic = 1u << 2,
    kInfeasibleTracking = 1u << 3,
    kInfeasibleTerminalStop = 1u << 4,
};

enum class PlanStatus : uint8_t {
    FeasibleOptimal = 0,
    FallbackMinimumViolation,
    NoCandidates,
};

// Defaults are the shipped tuning; planner_config.cpp maps the INI onto them.
struct TrajectoryConfig {
    bool operator==(const TrajectoryConfig&) const = default;
    float horizonSec = 1.85f;
    float dtSec = 0.10f;
    float desiredSpeedMps = 18.0f;

    // Achievable velocity profile & comfort envelopes
    float comfortLatAccelMps2 = 11.5f;
    float maxLatAccelMps2 = 11.5f;
    float comfortBrakeMps2 = 9.5f;
    float cornerBrakeMps2 = 12.0f; // correction limit when above the bend's braking envelope
    float emergencyBrakeMps2 = 14.0f;
    float maxAccelMps2 = 9.0f;
    float steerRateRadS = 4.2f;
    float followStandstillGapM = 1.5f;
    float followTimeHeadwaySec = 0.35f;

    // Hard feasibility constraints (strictly separated from desirability)
    float hardStaticMarginM = 0.20f;
    float stepM = kStepM; // the car drives over anything this low
    float hardVehicleMarginM = 0.15f;
    float hardPedMarginM = 0.40f;
    float hardUncSigmaScale = 0.20f; // bounded near-term uncertainty included in hard dynamic check
    float hardPedUncertaintyScale = 1.0f; // multiplier on hard uncertainty inflation for pedestrians
    float hardUncMaxLongM = 1.40f;
    float hardUncMaxLatM = 0.55f;
    float maxTrackingErrorM = 3.00f; // peak error threshold; collisions use the actual rollout poses
    bool hardTrackingCutoff = true;
    bool checkTerminalStop = false;
    bool hardPredictedCollisions = false;
    bool hardParkedVehicles = false;
    bool hardPeople = false;          // reject paths that hit a person or a player's vehicle
    bool hardStaticObstacles = true;
    bool reverseOnStaticStall = true; // allow manoeuvres that reverse

    // Soft desirability buffers & normalized weights
    float softStaticBufferM = 0.85f;
    float softDynamicBufferM = 0.55f;
    float softUncSigmaScale = 0.50f;
    float softUncMaxLongM = 6.0f;
    float softUncMaxLatM = 2.0f;
    float riskTimeDecaySec = 2.0f;
    float huberLaneDeltaM = 1.5f;

    float wProgress = 12.0f;
    float wSpeed = 4.0f;
    float wStuck = 1.5f;     // cost of ending the rollout stopped, fading out by 8 m/s
    float wLane = 0.25f;
    float wOpposingLane = 3.0f;
    float wComfort = 0.025f;
    float wTracking = 0.10f; // cost per squared metre of peak error up to the cutoff
    float wSkid = 3.f;       // cost for skidding throughout the rollout
    float wStaticBuffer = 1.0f;
    float wDynamicRisk = 4.5f;
    float previousTailPenalty = 0.03f;
    float pedestrianRiskScale = 1.0f; // scales only the soft dynamic-risk cost for pedestrians
    float dynamicContactPenalty = 8.0f; // cost of each actor hit, rising with impact speed
    float nearMiss = 0.f, nearPower = 1.f, nearClosing = 0.f, hitRampM = 0.f, avgRisk = 1.f, nearPed = 1.f; // EXPERIMENT
};

struct TrajectorySample {
    float tSec{};
    Vec3 position;         // world XYZ (model origin)
    float headingRad{};    // zero north, positive left
    float speedMps{};      // signed longitudinal speed
    float accelMps2{};
    float curvaturePerM{};
    float steerRad{};
    float gas{};
    float brake{};
    float distanceM{};
};

struct CandidateTrajectory {
    PathId pathId;
    SpeedProfileKind profile = SpeedProfileKind::Cruise;
    float lateralOffsetM{};     // signed excursion (+ right, - left)
    float targetSpeedMps{};
    float maxTrackingErrorM{};  // peak lateral tracking deviation
    int skiddingSteps{};        // count of axle steps with a skidding or locked axle
    float remainingPathClearM = 1e6f; // static-clear path distance remaining beyond end of trajectory
    std::vector<TrajectorySample> samples;
};

struct FeasibilityReport {
    uint32_t violations = kFeasible;
    float minStaticClearanceM = 1e6f;
    float minDynamicClearanceM = 1e6f; // nominal OBB SAT gap at matching timestamps
    float minUncClearanceM = 1e6f;     // hard-uncertainty-inflated OBB SAT gap
    float firstStaticCollisionS = -1.f;
    float firstDynamicCollisionS = -1.f;
    int conflictActorHandle = -1;
    ActorKind conflictActorKind = ActorKind::Vehicle;
    float terminalBrakeMarginM = 1e6f;
    float laneDriftM{};                // how much further from the lane it gets than it started
    int pedestrianHits{};              // people this rollout probably runs into
    bool blockedByActor{};             // probably hits a vehicle or player

    bool Feasible() const { return violations == kFeasible; }
};

struct DesirabilityScore {
    float progressCost{};
    float speedCost{};
    float laneCost{};
    float comfortCost{};
    float staticBufferCost{};
    float dynamicRiskCost{};
    float trackingCost{}; // peak tracking error and fraction of time skidding
    float previousTailCost{};
    float totalCost{};
};

struct EvaluatedTrajectory {
    CandidateTrajectory trajectory;
    FeasibilityReport feasibility;
    DesirabilityScore score;
};

// Borrow the selected trajectory for one control tick. DrivingPlan owns the samples.
struct PlanOutput {
    const CandidateTrajectory* path{};
    uint32_t gameMs{};
    Gear gear = Gear::Forward;
    float speedCapMps{}; // zero leaves the trajectory's own envelope in charge
    bool useRearAxleTracking{};
    bool valid{};
    float minThrottle{}; // pedal floor while pushing something out of the way
};

struct DrivingPlan {
    uint32_t frame{}, gameMs{};
    PlanStatus status = PlanStatus::NoCandidates;
    int selectedIndex = -1;
    std::vector<EvaluatedTrajectory> candidates;
    Gear gear = Gear::Forward;
    float speedCapMps{};
    float minThrottle{};

    const EvaluatedTrajectory* Selected() const {
        return (selectedIndex >= 0 && selectedIndex < static_cast<int>(candidates.size()))
            ? &candidates[static_cast<size_t>(selectedIndex)] : nullptr;
    }

    PlanOutput Output() const & {
        const auto* sel = Selected();
        return {sel ? &sel->trajectory : nullptr, gameMs, gear, speedCapMps, gear == Gear::Reverse,
                status == PlanStatus::FeasibleOptimal && sel && sel->feasibility.Feasible(), minThrottle};
    }
    PlanOutput Output() const && = delete;
};

// Stage 1: Combine spatial paths with achievable velocity profiles (plus optional revalidated previous tail).
[[nodiscard]] std::vector<CandidateTrajectory> GenerateTrajectories(
    const WorldSnapshot& world,
    const WorldPrediction& prediction,
    const CandidatePaths& paths,
    const TrajectoryConfig& config = {},
    const AxlePhysics& physics = AdmiralAxlePhysics(),
    const DrivingPlan* previousPlan = nullptr);

// Stage 2: Check hard static/spatiotemporal/terminal feasibility separately from desirability scoring.
[[nodiscard]] DrivingPlan EvaluateTrajectories(
    const WorldSnapshot& world,
    const WorldPrediction& prediction,
    std::vector<CandidateTrajectory> candidates,
    const TrajectoryConfig& config = {});

// FLOW: forward lattice, speed profiles and evaluation only.
[[nodiscard]] DrivingPlan PlanDriving(
    const WorldSnapshot& world,
    const WorldPrediction& prediction,
    const GenerationConfig& pathConfig = {},
    const TrajectoryConfig& trajConfig = {},
    const AxlePhysics& physics = AdmiralAxlePhysics(),
    const DrivingPlan* previousPlan = nullptr);

} // namespace selfdrive::planning
