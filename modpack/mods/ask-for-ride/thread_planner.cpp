#include "thread_planner.h"
#include "trajectory_geometry.h"

namespace askride::planning {
using namespace collision;

DrivingPlan PlanThread(const WorldSnapshot& world, const WorldPrediction& prediction,
                       GenerationConfig pCfg, TrajectoryConfig trajConfig,
                       const AxlePhysics& physics) {
    pCfg.allowOccupiedBypass = true;
    pCfg.clearanceM = .12f;
    pCfg.localPreviewM = 14.f;
    pCfg.minPreviewM = 12.f;
    trajConfig.desiredSpeedMps = std::min(5.f, trajConfig.desiredSpeedMps);
    trajConfig.horizonSec = std::min(2.f, trajConfig.horizonSec);
    trajConfig.hardVehicleMarginM = .12f;
    trajConfig.hardParkedVehicles = true;
    // At crawl speed a detour across the lane boundary should beat holding
    // still. Hard checks and the predicted traffic cost still apply.
    trajConfig.wLane = std::min(trajConfig.wLane, .15f);
    trajConfig.wOpposingLane = std::min(trajConfig.wOpposingLane, .8f);
    trajConfig.wProgress = std::max(trajConfig.wProgress, 5.f);
    // One crawl profile per spatial option and one emergency stop. Avoid
    // duplicating FLOW's cruise, follow and yield families for every turn.
    auto crawl = [&](const CandidatePaths& paths) {
        auto trajs = GenerateTrajectories(world, prediction, {}, trajConfig, physics);
        for (const auto& path : paths) {
            if (path.id.family == PathFamily::Stop || path.points.size() < 2) continue;
            const bool atEnd = !world.road.truncated && world.road.availableM &&
                               *world.road.availableM < path.LengthM()+4.f;
            const float stop = atEnd ? std::max(0.f,*world.road.availableM-1.f) : -1.f;
            trajs.push_back(RolloutAxles(path, SpeedProfileKind::Slow, world, trajConfig.desiredSpeedMps,
                                         trajConfig.comfortBrakeMps2, stop, trajConfig, physics));
        }
        return EvaluateTrajectories(world, prediction, std::move(trajs), trajConfig);
    };
    // With no room for a full crawl, use what there is: drive each path up to the obstacle and stop.
    // Alternating this with UNSTICK turns the car round in several points.
    auto nudge = [&](const CandidatePaths& paths, const DrivingPlan& blocked) {
        auto trajs = GenerateTrajectories(world, prediction, {}, trajConfig, physics);
        for (const auto& path : paths) {
            float room = 1e6f;
            for (const auto& c : blocked.candidates) {
                const auto& f = c.feasibility;
                if (c.trajectory.pathId.family != path.id.family || c.trajectory.pathId.maneuver != path.id.maneuver) continue;
                for (const auto& s : c.trajectory.samples)
                    if ((f.firstStaticCollisionS >= 0.f && s.tSec >= f.firstStaticCollisionS) ||
                        (f.firstDynamicCollisionS >= 0.f && s.tSec >= f.firstDynamicCollisionS)) {
                        room = std::min(room, s.distanceM);
                        break;
                    }
            }
            const float stop = room - .35f;
            if (stop < .3f || stop > 6.f || path.points.size() < 2) continue;
            trajs.push_back(RolloutAxles(path, SpeedProfileKind::Slow, world, 2.f, trajConfig.comfortBrakeMps2,
                                         stop, trajConfig, physics));
        }
        return EvaluateTrajectories(world, prediction, std::move(trajs), trajConfig);
    };
    auto paths = GenerateLocalPaths(world, pCfg);
    DrivingPlan plan;
    if (std::any_of(paths.begin(), paths.end(), [](const auto& p) { return p.id.family != PathFamily::Stop; }))
        plan = crawl(paths);
    // A stop-only lattice or a bypass rejected by the rollout also leaves
    // no forward departure. Try the steering fan before declaring a jam.
    if (!plan.Output().valid || plan.Selected()->trajectory.profile == SpeedProfileKind::EmergencyStop) {
        WorldSnapshot start;
        start.ego = world.ego;
        // GeneratePaths otherwise emits a reverse fan during the shift back.
        start.ego.motion.velocityMps = {};
        start.ego.steerRad = 0.f;
        auto fan = GeneratePaths(start, pCfg);
        std::erase_if(fan, [](const auto& p) {
            return p.id.family != PathFamily::Straighten && p.id.family != PathFamily::Turn;
        });
        plan = crawl(fan);
        if ((!plan.Output().valid || plan.Selected()->trajectory.profile == SpeedProfileKind::EmergencyStop) &&
            world.ego.motion.SpeedMps() < 2.5f) {
            auto shuffle = nudge(fan, plan);
            if (shuffle.Output().valid) plan = std::move(shuffle);
        }
    }
    plan.speedCapMps = 5.f;
    return plan;
}

} // namespace askride::planning
