#include "thread_planner.h"
#include "arbiter_sensors.h"
#include "trajectory_geometry.h"

namespace selfdrive::planning {
using namespace collision;

CandidatePaths SteeringFan(const WorldSnapshot& world, const GenerationConfig& config) {
    WorldSnapshot start;
    start.ego = world.ego;
    // GeneratePaths otherwise emits a reverse fan during the shift back.
    if (Dot(XY(start.ego.motion.velocityMps), HeadingDir(start.ego.motion.pose.headingRad)) < 1.f)
        start.ego.motion.velocityMps = {};
    start.ego.steerRad = 0.f;
    auto fan = GeneratePaths(start, config);
    std::erase_if(fan, [](const auto& p) {
        return p.id.family != PathFamily::Straighten && p.id.family != PathFamily::Turn;
    });
    // The fan is level, which on a hill makes walls out of the road ahead or drives over obstacles.
    const RoadElevation road(world.road);
    const auto here = road.Ego(world.ego.motion.pose.position);
    for (auto& path : fan) {
        auto track = here;
        float z = world.ego.motion.pose.position.z;
        for (auto& point : path.points) point.position.z = z = road.Advance(track, {point.position.x, point.position.y, z});
    }
    return fan;
}

DrivingPlan PlanThread(const WorldSnapshot& world, const WorldPrediction& prediction,
                       GenerationConfig pCfg, TrajectoryConfig trajConfig,
                       const AxlePhysics& physics, const NearField* field) {
    pCfg.allowOccupiedBypass = true;
    pCfg.clearanceM = .12f;
    pCfg.localPreviewM = 14.f;
    pCfg.minPreviewM = 12.f;
    trajConfig.desiredSpeedMps = std::min(5.f, trajConfig.desiredSpeedMps);
    trajConfig.horizonSec = std::min(2.f, trajConfig.horizonSec);
    trajConfig.hardVehicleMarginM = .12f;
    trajConfig.hardParkedVehicles = true;
    // At crawl speed a detour across the lane boundary should beat holding still. Hard checks and
    // the predicted traffic cost still apply. Further out, the full cost steers the car back.
    const auto lanes = geometry::Corridor(world.road, world.ego.motion.pose.position, 10.f);
    const float offLane = lanes.empty() ? 0.f :
        std::abs(Dot(geometry::Guide{lanes, geometry::HomeLane(lanes), 0.f}.At(0.f), RightOf(lanes.front().axis)));
    if (offLane < 5.f) {
        trajConfig.wLane = std::min(trajConfig.wLane, .15f);
        trajConfig.wOpposingLane = std::min(trajConfig.wOpposingLane, .8f);
    } else {
        // On the right no opposing cost leads back, and the usual lane weight loses to progress:
        // the car would follow the route from afar.
        trajConfig.wLane = std::max(trajConfig.wLane, 1.f);
    }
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
        auto result = EvaluateTrajectories(world, prediction, std::move(trajs), trajConfig);
        // Holding still would score about the same and never end.
        float best = 1e6f;
        for (size_t i = 1; i < result.candidates.size(); ++i) {
            auto& c = result.candidates[i];
            // These moves are too short to differ in progress. Turn the nose towards open road.
            if (field) {
                const auto& end = c.trajectory.samples.back();
                c.score.progressCost -= .65f * field->OpenRoad(end.position, end.headingRad);
                c.score.totalCost -= .65f * field->OpenRoad(end.position, end.headingRad);
            }
            if (!c.feasibility.Feasible() || c.feasibility.blockedByActor || c.feasibility.pedestrianHits ||
                c.trajectory.samples.back().distanceM < .2f || c.score.totalCost >= best) continue;
            best = c.score.totalCost;
            result.status = PlanStatus::FeasibleOptimal;
            result.selectedIndex = int(i);
        }
        return result;
    };
    auto paths = GenerateLocalPaths(world, pCfg);
    DrivingPlan plan;
    if (std::any_of(paths.begin(), paths.end(), [](const auto& p) { return p.id.family != PathFamily::Stop; }))
        plan = crawl(paths);
    // A stop-only lattice or a bypass rejected by the rollout also leaves
    // no forward departure. Try the steering fan before declaring a jam.
    if (!plan.Output().valid || plan.Selected()->trajectory.profile == SpeedProfileKind::EmergencyStop) {
        const auto fan = SteeringFan(world, pCfg);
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

} // namespace selfdrive::planning
