#pragma once
// The only place that builds a driving configuration. The game, simulator, viewer and tests share it.
#include "path_generation.h"
#include "plan_follower.h"
#include "planner_settings.h"
#include "trajectory_planning.h"
#include "world_prediction.h"

namespace selfdrive {

struct PlannerConfig {
    planning::GenerationConfig path;
    planning::PredictionConfig prediction;
    planning::TrajectoryConfig trajectory;
    planning::FollowConfig follow;
    uint32_t replanIntervalMs{};
    bool searchOnWorker{}; // in the game. Replays search at once, for the same result every time.
};

// Default settings reproduce the shipped INI and leave every struct at its own defaults.
[[nodiscard]] PlannerConfig MakePlannerConfig(const PlannerSettings& settings = {}, bool hurry = false);

}  // namespace selfdrive
