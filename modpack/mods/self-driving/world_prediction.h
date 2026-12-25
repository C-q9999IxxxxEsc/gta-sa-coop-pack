#pragma once
// Pure, deterministic surrounding-actor prediction. No hidden state, clocks, I/O or RNG.
#include "world_snapshot.h"

#include <cstdint>
#include <span>
#include <vector>

namespace selfdrive::planning {

enum class PredictionModel : uint8_t {
    ConstantPosition = 0,       // P0: stationary floor
    ConstantVelocityRaw,        // P1a: raw snapshot vel_mps
    ConstantVelocityHistory,    // P1b: causal position-history velocity (no status scaling)
    ConstantVelocityCalibrated, // P1c: STATUS_SIMPLE-calibrated velocity fused with history
    DampedCtra,                 // P2: damped yaw-rate + damped longitudinal acceleration
    RoadGuided,                 // P3: validated hint/lane geometry + curvature speed + lead cap
    RoadGuidedNoLeadCap,        // P3 ablation: RoadGuided without lead-vehicle headway cap
};

enum class ActorKind : uint8_t {
    Vehicle = 0,
    Pedestrian = 1,
};

enum PredictionFlags : uint8_t {
    kPredParked = 1u << 0,
    kPredQueued = 1u << 1,
    kPredHintCurrent = 1u << 2,
    kPredHintNext = 1u << 3,
    kPredTurning = 1u << 4,
    kPredLaneChange = 1u << 5,
    kPredLeadCapped = 1u << 6,
    kPredHistoryUsed = 1u << 7,
};

// Actor-frame 1-sigma uncertainty parameters (leave-one-run-out cross-validated on Downtown runs).
struct UncertaintyParams {
    // Moving vehicle aligned on a validated lane
    float vehLaneLong0 = 0.25f, vehLaneLong1 = 0.65f, vehLaneLong2 = 2.10f, vehLaneLongMax = 11.0f;
    float vehLaneLat0 = 0.10f, vehLaneLat1 = 0.65f, vehLaneLatMax = 2.4f;
    // Turning, lane-changing, or off-hint moving vehicle
    float vehTurnLongScale = 1.15f;
    float vehTurnLat0 = 0.15f, vehTurnLat1 = 1.25f, vehTurnLatMax = 3.8f;
    // Stationary vehicle with driver (queued / waiting)
    float vehQueuedLong0 = 0.10f, vehQueuedLong1 = 0.05f, vehQueuedLong2 = 0.42f, vehQueuedLongMax = 7.0f;
    float vehQueuedLatMax = 0.60f;
    // Driverless / parked / abandoned vehicle
    float vehParkedSigma = 0.25f;
    // Pedestrians
    float pedWalkLong0 = 0.08f, pedWalkLong1 = 0.42f, pedWalkLongMax = 3.5f;
    float pedWalkLat0 = 0.08f, pedWalkLat1 = 0.28f, pedWalkLatMax = 2.5f;
    float pedStat0 = 0.08f, pedStat1 = 0.48f, pedStatMax = 2.5f;
    // Heading uncertainty growth (rad/s, capped)
    float headingRateRadS = 0.10f, headingTurnRateRadS = 0.28f, headingMaxRad = 0.80f;
};

struct PredictionConfig {
    PredictionModel model = PredictionModel::RoadGuided;
    float horizonSec = 3.0f;            // prediction horizon in seconds (typically 3.0..5.0)
    float dtSec = 0.20f;                // uniform sample interval in seconds
    float maxRangeM = 100.0f;           // skip actors further horizontally from ego
    bool includeVehicles = true;
    bool includePedestrians = true;

    // Kinematic / state estimation parameters
    float statusSimpleSpeedScale = 1.195f; // GTA SA 1.0 US STATUS_SIMPLE MoveSpeed scaling
    float yawDecaySec = 1.4f;              // exponential decay constant for kinematic yaw rate
    float maxKinematicTurnRad = 1.5707963f;// cap unguided turn angle at 90 deg
    float accelDecaySec = 0.9f;            // exponential decay constant for observed acceleration
    float maxAccelMps2 = 4.5f;
    float maxBrakeMps2 = 8.5f;
    float maxVehicleSpeedMps = 35.0f;
    float cornerLatAccelMps2 = 5.5f;       // ambient cornering lateral acceleration cap

    // Navigation hint validation thresholds
    float hintMaxLateralM = 4.2f;
    float hintMaxAngleRad = 0.85f;         // ~48.7 deg alignment gate

    // Inter-vehicle lead headway cap (RoadGuided)
    bool includeEgoAsLeader = false;       // keep false for ego-agnostic planning predictions
    float leadStandstillGapM = 2.5f;
    float leadTimeHeadwaySec = 0.55f;

    // Forecast a car to stop at a red or yellow light and behind the car in front.
    bool forecastStops = false;
    // Lead a car to the next road point the game has chosen for it, at today's speed. Replaces the road curve of RoadGuided,
    // which brakes too much in bends. Beyond that point the game has not decided yet.
    bool forecastTurns = false;

    UncertaintyParams uncertainty;
};

struct PredictedPose {
    float tSec{};
    Vec3 position;          // predicted model origin
    float headingRad{};     // zero north, positive left
    float speedMps{};       // horizontal speed
    float sigmaLongM{};     // 1-sigma along predicted actor forward axis
    float sigmaLatM{};      // 1-sigma along predicted actor right axis
    float sigmaHeadingRad{};
};

struct PredictedMode {
    float probability = 1.0f;
    uint8_t flags{};
    std::vector<PredictedPose> samples; // k = 0..N at t = k * dtSec
};

struct PredictedActor {
    ActorKind kind = ActorKind::Vehicle;
    int handle{};
    int modelId{};
    int status{};
    bool hasDriver{};
    bool player{};          // a co-op player, on foot or driving, never an acceptable hit
    Bounds bounds;          // local collision box (fallback cylinder/box for peds)
    float initialSpeedMps{};
    std::vector<PredictedMode> modes;
};

struct WorldPrediction {
    uint32_t frame{}, gameMs{};
    float dtSec{}, horizonSec{};
    std::vector<PredictedActor> actors;
};

// Vehicle comparisons only. Index the trimmed preview once per planning stage.
// Each forecast starts at its measured origin and owns a copy of the track.
class RoadElevation {
public:
    explicit RoadElevation(const RoadAhead& road);
    struct Track {
        Vec2 xy, forward;
        float z{}, grade{}, station{}, roadZ{}, offset{};
        bool ego{}, trusted{};
    };
    Track Ego(Vec3 position) const;
    Track Traffic(const Pose& pose) const;
    float Advance(Track& track, Vec3 point) const;

private:
    struct Link {
        Vec2 start, tangent;
        float length, station, z, grade;
    };
    struct Group { Vec2 lo, hi; };
    struct Projection {
        Vec2 tangent;
        float station{}, z{}, overshoot{};
        bool valid{};
    };
    // The third lane of a two-way road is 13.5 m from its centre line. Traffic that far out can be on another road.
    static constexpr float kReachM = 12.6f, kEgoReachM = 17.f;
    Projection Project(Vec2 xy, float reachM = kReachM) const;
    std::vector<Link> links;
    std::vector<Group> groups;
    float matchedZ{}, elevationError{};
};

// Leaders may be visited in any station order. Cache the continuous prefix
// at each vertex; finish the partial segment on a copy for each query.
class PathElevation {
public:
    PathElevation(const RoadElevation& road, RoadElevation::Track start) : road(road), start(start) {}

    template<class Vertex>
    float At(size_t segment, Vec3 point, Vertex vertex) {
        while (prefix.size() <= segment) {
            auto track = prefix.empty() ? start : prefix.back();
            road.Advance(track, vertex(prefix.size()));
            prefix.push_back(track);
        }
        auto track = prefix[segment];
        return road.Advance(track, point);
    }

private:
    const RoadElevation& road;
    RoadElevation::Track start;
    std::vector<RoadElevation::Track> prefix;
};

// Whether traffic must wait at a light at this game time. Yellow counts (1.0 US 0x49D610).
[[nodiscard]] bool LightStopsCars(int light, uint32_t gameMs);

// Pure: history holds chronologically ordered prior snapshots (elapsedMs < current.elapsedMs).
[[nodiscard]] WorldPrediction PredictWorld(
    const WorldSnapshot& current,
    std::span<const WorldSnapshot* const> history,
    const PredictionConfig& config = {});

// O(1) linear interpolation (with wrapped heading) for collision checking at arbitrary tSec.
[[nodiscard]] PredictedPose InterpolateMode(const PredictedMode& mode, float tSec);

} // namespace selfdrive::planning
