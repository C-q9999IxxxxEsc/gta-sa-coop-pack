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

namespace askride::planning {

enum class DrivingMode { Flow, Thread, Unstick };
enum class Gear { Forward, Reverse };

enum class TrajectoryModel : uint8_t {
    KinematicEnvelope = 0, // T1: grade/curvature/thrust forward-backward profile along path
    AxlesRollout,          // T2: closed-loop rollout through calibrated V2 SimulateAxles()
};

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

struct TrajectoryConfig {
    TrajectoryModel model = TrajectoryModel::AxlesRollout;
    float horizonSec = 3.5f;
    float dtSec = 0.10f;
    float desiredSpeedMps = 18.0f; // Normal ~18 m/s; Hurry ~26 m/s

    // Achievable velocity profile & comfort envelopes
    float comfortLatAccelMps2 = 6.5f;
    float maxLatAccelMps2 = 11.0f;
    float comfortBrakeMps2 = 6.0f;
    float cornerBrakeMps2 = 12.0f; // correction limit when above the bend's braking envelope
    float emergencyBrakeMps2 = 14.0f;
    float maxAccelMps2 = 6.0f;
    float steerRateRadS = 4.2f;
    float followStandstillGapM = 3.0f;
    float followTimeHeadwaySec = 0.90f;

    // Hard feasibility constraints (strictly separated from desirability)
    float hardStaticMarginM = 0.20f;
    float clearanceRecoveryM = 2.5f; // maximum total travel to clear an existing close static part
    float hardVehicleMarginM = 0.30f;
    float hardPedMarginM = 0.65f;
    float hardUncSigmaScale = 0.45f; // bounded near-term uncertainty included in hard dynamic check
    float hardPedUncertaintyScale = 1.0f; // multiplier on hard uncertainty inflation for pedestrians
    float hardUncMaxLongM = 1.40f;
    float hardUncMaxLatM = 0.55f;
    float maxTrackingErrorM = 2.00f; // T2 peak error threshold; collisions use the actual rollout poses
    bool hardTrackingCutoff = true;
    bool checkTerminalStop = true;
    bool hardPredictedCollisions = true;
    bool hardParkedVehicles = false;
    // Let a rollout that starts too close to a parked vehicle, or touching it,
    // leave: never closer than it has been, and past the margin by its end.
    // Nor does a parked vehicle get the margin for where traffic may drift.
    bool clearCloseParked = false;
    bool hardStaticObstacles = true;
    // Historical config names retained for recorded incidents and simulator overrides.
    bool allowReverseEscape = false;
    bool reverseOnStaticStall = false;

    // Soft desirability buffers & normalized weights
    float softStaticBufferM = 0.85f;
    float softDynamicBufferM = 1.00f;
    float softUncSigmaScale = 1.50f;
    float softUncMaxLongM = 6.0f;
    float softUncMaxLatM = 2.0f;
    float riskTimeDecaySec = 2.0f;
    float huberLaneDeltaM = 1.5f;

    float wProgress = 2.6f;
    float wSpeed = 0.7f;
    float wLane = 1.1f;
    float wOpposingLane = 3.0f;
    float wComfort = 0.55f;
    float wTracking = 0.05f; // cost per squared metre of peak error up to the cutoff
    float wSkid = 3.f;       // cost for skidding throughout the rollout
    float wStaticBuffer = 3.0f;
    float wDynamicRisk = 4.5f;
    float previousTailPenalty = 0.f;
    float pedestrianRiskScale = 1.0f; // scales only the soft dynamic-risk cost for pedestrians
    float dynamicContactPenalty = 8.0f; // extra soft cost per tick for physical overlap (dNom < 0)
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
    float maxTrackingErrorM{};  // peak lateral tracking deviation (T2)
    int skiddingSteps{};        // count of V2 steps with skidding/locked axle (T2)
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
};

struct DrivingPlan {
    uint32_t frame{}, gameMs{};
    PlanStatus status = PlanStatus::NoCandidates;
    int selectedIndex = -1;
    std::vector<EvaluatedTrajectory> candidates;
    Gear gear = Gear::Forward;
    float speedCapMps{};

    const EvaluatedTrajectory* Selected() const {
        return (selectedIndex >= 0 && selectedIndex < static_cast<int>(candidates.size()))
            ? &candidates[static_cast<size_t>(selectedIndex)] : nullptr;
    }

    PlanOutput Output() const & {
        const auto* sel = Selected();
        return {sel ? &sel->trajectory : nullptr, gameMs, gear, speedCapMps, gear == Gear::Reverse,
                status == PlanStatus::FeasibleOptimal && sel && sel->feasibility.Feasible()};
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

} // namespace askride::planning
