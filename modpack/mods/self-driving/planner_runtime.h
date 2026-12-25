#pragma once

#include "plan_follower.h"
#include "driving_arbiter.h"
#include "planner_config.h"
#include "scenery.h"
#include "../../../src/client/shared/api/RoadGeometry.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace selfdrive::sa {
struct CEntity;
struct CVehicle;
}

namespace selfdrive {

constexpr size_t kPlannerHistory = 5; // past snapshots given to prediction, one per replan

struct PlannerRuntimeState {
    planning::DrivingSupervisor supervisor;
    planning::DrivingPlan plan;
    planning::FollowState follow;
    std::vector<planning::WorldSnapshot> history;
    planning::SceneryMemory scenery; // survives a new route
    uint32_t lastPlanMs{};
    uint32_t routeVersion{};
    uint32_t frame{};
    uint32_t candidateCount{};
    uint32_t actorCount{};
    uint32_t objectCount{};
    uint32_t contactRiskCount{};
    float targetSpeedMps{};
    float lateralErrorM{};
    float headingErrorRad{};
    uint8_t planStatus{};
    uint8_t selectedProfile{255};
    uint8_t selectedPathFamily{255};
    float selectedTargetSpeedMps{};
    bool hasPlan{};
    bool lastModeHurry{};
    bool haveMode{};
};

struct PlannerRuntimeOutput {
    planning::ControlInput control;
    uint32_t candidateCount{};
    uint32_t actorCount{};
    uint32_t objectCount{};
    uint32_t contactRiskCount{};
    uint8_t planStatus{};
    uint8_t selectedProfile{255};
    uint8_t selectedPathFamily{255};
    float selectedTargetSpeedMps{};
    float targetSpeedMps{};
    float lateralErrorM{};
    float headingErrorRad{};
    bool hasFeasiblePlan{};
    bool replanned{};
    bool planExpired{};
    // Transferred only on recorded replans; no extra world sampling or prediction.
    planning::WorldPrediction recordedPrediction;
    planning::TrajectoryConfig recordedTrajectory;
    planning::GenerationConfig recordedPath;
    planning::PredictionConfig recordedPredict;
};

// Convert the directed GPS route without accessing game memory.
void BuildLiveRoadAhead(planning::WorldSnapshot& world, const std::vector<drive::RoadPoint>& route,
                        float routeReach, uint32_t routeVersion, float targetX, float targetY);

// The stop line of a CCarPathLink (14 bytes, 1.0 US 0x49D610), if it has a light. `nodes` are its node's area's CPathNodes.
[[nodiscard]] std::optional<planning::StopLine> DecodeStopLine(const uint8_t* link, const uint8_t* nodes);

[[nodiscard]] bool LiveVehicleInRange(const planning::WorldSnapshot& world,
                                      const std::vector<drive::RoadPoint>& route, planning::Vec3 position);

// Optional offline benchmark counters. Live ticks do not read a performance clock.
struct PlannerTiming {
    float predictionUs{};
    float planningUs{};
};

// One control tick: replan when due, predict, plan, follow, or hold the brakes without a feasible plan.
// Contains all driving decisions. The game and the simulator only supply the car and the world.
[[nodiscard]] PlannerRuntimeOutput StepPlanner(
    const planning::Vehicle& ego, const std::function<planning::WorldSnapshot()>& sampleWorld,
    uint32_t routeVersion, bool hurry, const PlannerConfig& config, PlannerRuntimeState& state,
    uint32_t nowMs, bool forceReplan, bool recording, PlannerTiming* timing = nullptr);

// Samples verified GTA SA 1.0 US live entity pools and the current GPS route,
// replans at a bounded interval, then follows the retained plan every game tick.
[[nodiscard]] PlannerRuntimeOutput StepLivePlanner(
    sa::CVehicle* vehicle, const std::vector<drive::RoadPoint>& route, float routeReach,
    uint32_t routeVersion, float targetX, float targetY, bool hurry,
    const PlannerSettings& settings, PlannerRuntimeState& state, uint32_t nowMs,
    bool forceReplan, bool recording);

// The object's exact axes. Levelling a tilted object would stretch it: a raised crossing barrier
// became a wall across the road.
[[nodiscard]] planning::Pose ReadObjectPose(sa::CEntity* entity);

void ResetLivePlanner(PlannerRuntimeState& state);

}  // namespace selfdrive
