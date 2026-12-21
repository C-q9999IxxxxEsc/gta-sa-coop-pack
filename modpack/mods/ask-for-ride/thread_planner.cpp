#include "thread_planner.h"
#include "trajectory_geometry.h"

#include <limits>

namespace askride::planning {
using namespace collision;
namespace {
// World XY samples are floats (up to 0.24 mm between representable positions
// in San Andreas). Bound roundoff against the best gap, never cumulatively.
constexpr float kPositionRoundoff = .00025f;

struct ClosePart {
    Box2D box;
    float gap;
};

// Audit these parts separately so the normal static test, including all
// newly encountered objects, keeps its full hard margin throughout.
bool ClearsPart(const CandidateTrajectory& cand, const SolidPart& ego, Vec3 origin,
                const ClosePart& part, float distanceLimit, float margin, float& minGap) {
    float required = part.gap;
    minGap = std::min(minGap, required);
    bool clear = false;
    const auto& samples = cand.samples;
    for (size_t i = 1; i < samples.size(); ++i) {
        const auto& a = samples[i-1];
        const auto& b = samples[i];
        Vec2 from = XY(a.position)-XY(origin), to = XY(b.position)-XY(origin);
        float za = a.position.z-origin.z, zb = b.position.z-origin.z;
        const auto car = MakeFootprint(ego, to, b.headingRad, zb);
        const bool overlapZ = part.box.bottom <= car.top && part.box.top >= car.bottom+.30f;
        const float gap = overlapZ ? car.Gap(part.box) : 1e6f;
        minGap = std::min(minGap, gap);
        const float limit = clear ? margin : std::max(std::numeric_limits<float>::min(),
                                                       required-kPositionRoundoff);
        if (gap < limit || SweptConflict(ego, part.box, limit, from, a.headingRad, za,
                                         to, b.headingRad, zb)) return false;
        if (!clear && b.distanceM >= distanceLimit) {
            // The distance deadline can fall between two rollout samples.
            float t = std::clamp((distanceLimit-a.distanceM) / std::max(.00001f,b.distanceM-a.distanceM),0.f,1.f);
            if (SweptConflict(ego, part.box, margin, from+(to-from)*t,
                              a.headingRad + t*WrapAngle(b.headingRad-a.headingRad), za+t*(zb-za),
                              to, b.headingRad, zb)) return false;
        }
        required = std::max(required, gap);
        clear = gap >= margin;
    }
    return clear;
}

} // namespace

DrivingPlan EvaluateManeuvers(const WorldSnapshot& world, const WorldPrediction& prediction,
                             std::vector<CandidateTrajectory> candidates, const TrajectoryConfig& config,
                             ClearanceRecovery& state, bool allowInitial) {
    if (candidates.empty()) return {};
    Vec3 origin = world.ego.motion.pose.position;
    if (!state.closeParts.empty()) state.travelledM += Length(XY(origin) - XY(state.lastPosition));
    state.lastPosition = origin;
    SolidPart egoPart = BoundsToPart(world.ego.profile.bounds.value_or(DefaultEgoBounds()));
    float maxSearch = std::max(55.f, config.desiredSpeedMps * config.horizonSec + 20.f);
    auto staticBoxes = ExtractStaticBoxes(world, maxSearch, candidates, egoPart,
                                         std::max(config.softStaticBufferM, config.hardStaticMarginM));
    std::vector<ClosePart> close;
    if (allowInitial || !state.closeParts.empty()) {
        const auto car = MakeFootprint(egoPart, {}, world.ego.motion.pose.headingRad, 0.f);
        std::vector<ClearanceRecovery::Part> current;
        std::erase_if(staticBoxes, [&](const Box2D& b) {
            if (b.bottom > car.top || b.top < car.bottom+.30f) return false;
            float gap = car.Gap(b);
            if (!(gap > 0.f && gap < config.hardStaticMarginM)) return false;
            Vec3 center{origin.x+b.center.x, origin.y+b.center.y, origin.z+(b.bottom+b.top)*.5f};
            if (!state.closeParts.empty()) {
                const auto& old = state.closeParts;
                auto it = std::find_if(old.begin(),old.end(),[&](const auto& p) {
                    return Length(XY(p.center)-XY(center)) <= kPositionRoundoff &&
                           std::abs(p.center.z-center.z) <= kPositionRoundoff;
                });
                if (it == old.end() || gap < it->gap-kPositionRoundoff) return false;
                gap = std::max(gap,it->gap);
            }
            current.push_back({center,gap});
            close.push_back({b,gap});
            return true;
        });
        // A newly close part or loss of the measured baseline must keep failing
        // on subsequent replans. Release the budget only after full clearance.
        if (!current.empty()) state.closeParts = std::move(current);
        else if (std::none_of(staticBoxes.begin(), staticBoxes.end(), [&](const Box2D& b) {
            return b.bottom <= car.top && b.top >= car.bottom+.30f && car.Gap(b) < config.hardStaticMarginM;
        })) state = {};
    }
    std::vector<FeasibilityReport> checks(candidates.size());
    for (size_t i = 0; i < candidates.size(); ++i) {
        const auto& cand = candidates[i];
        auto& feas = checks[i];
        const float remaining = config.clearanceRecoveryM - state.travelledM;
        for (const auto& part : close) {
            if (remaining <= 0.f || !ClearsPart(cand, egoPart, origin, part, remaining, config.hardStaticMarginM,
                            feas.minStaticClearanceM)) {
                feas.violations |= kInfeasibleStatic;
                break;
            }
        }
    }
    return EvaluateWithBoxes(world, prediction, std::move(candidates), config, staticBoxes, checks);
}

DrivingPlan PlanThread(const WorldSnapshot& world, const WorldPrediction& prediction,
                       GenerationConfig pCfg, TrajectoryConfig trajConfig,
                       const AxlePhysics& physics, ClearanceRecovery& state) {
    pCfg.allowOccupiedBypass = true;
    pCfg.clearanceM = .12f;
    pCfg.localPreviewM = 14.f;
    pCfg.minPreviewM = 12.f;
    trajConfig.desiredSpeedMps = std::min(5.f, trajConfig.desiredSpeedMps);
    trajConfig.horizonSec = std::min(2.f, trajConfig.horizonSec);
    trajConfig.hardVehicleMarginM = .12f;
    trajConfig.hardParkedVehicles = true;
    trajConfig.clearCloseParked = true;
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
    }
    plan.speedCapMps = 5.f;
    if (plan.status == PlanStatus::FeasibleOptimal) {
        state = {};
        return plan;
    }
    if (!trajConfig.hardStaticObstacles || !(trajConfig.clearanceRecoveryM > 0.f)) return plan;
    const auto& ego = world.ego;
    const bool active = !state.closeParts.empty();
    if (ego.motion.SpeedMps() > (active ? 4.f : .8f)) return plan;
    if (state.travelledM >= trajConfig.clearanceRecoveryM) return plan;

    // The lattice rejects the start itself inside the margin. Use a short
    // steering fan with a true straight option; the rollout still starts at
    // the measured wheel angle and enforces the steering rate.
    WorldSnapshot start;
    start.ego = ego;
    start.ego.steerRad = 0.f;
    pCfg.minPreviewM = 10.f;
    pCfg.maxPreviewM = 10.f;
    TrajectoryConfig slow = trajConfig;
    slow.desiredSpeedMps = 3.f;
    // Audit rear-corner swing at game-tick resolution while alongside a part.
    slow.dtSec = std::min(slow.dtSec, 1.f/30.f);
    slow.hardPredictedCollisions = true;
    slow.hardTrackingCutoff = true;
    std::vector<CandidateTrajectory> retry;
    for (const auto& path : GeneratePaths(start,pCfg)) {
        if (path.id.family != PathFamily::Straighten && path.id.family != PathFamily::Turn) continue;
        auto c = RolloutAxles(path, SpeedProfileKind::Slow, world, slow.desiredSpeedMps,
                              slow.comfortBrakeMps2, -1.f, slow, physics);
        if (path.id.family == PathFamily::Straighten && ego.motion.SpeedMps() < .25f) {
            // Command centring from the first look-ahead sample. The rollout
            // above still audited the slew from the measured wheel angle.
            for (auto& sample : c.samples) {
                if (sample.tSec > .12f) break;
                sample.steerRad = 0.f;
            }
        }
        if (c.samples.back().distanceM > .1f && std::all_of(c.samples.begin(),c.samples.end(),
                [](const auto& s){ return s.speedMps >= -.01f && s.speedMps <= 4.f; }))
            retry.push_back(std::move(c));
    }
    auto escape = EvaluateManeuvers(world, prediction, std::move(retry), slow, state);
    escape.speedCapMps = 3.f;
    return escape.status == PlanStatus::FeasibleOptimal ? std::move(escape) : std::move(plan);
}

} // namespace askride::planning
