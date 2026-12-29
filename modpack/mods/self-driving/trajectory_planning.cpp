#include "trajectory_planning.h"
#include "blood_driver.h"
#include "planner_batch.h"
#include "trajectory_geometry.h"

#include <algorithm>
#include <cmath>

namespace selfdrive::planning {
using namespace collision;
namespace {

// The rounded preferred lane, shared by every rollout. Each suffix box bounds
// the remaining legs, even when the route doubles back at a junction.
std::vector<blood::Leg> BuildGuide(const RoadAhead& road, Vec3 origin, float range, float& left) {
    std::vector<blood::Leg> legs;
    if (!road.match || road.waypoints.empty()) return legs;
    const auto segments = geometry::Corridor(road, origin, range);
    if (segments.empty()) return legs;
    geometry::Guide guide{segments, geometry::HomeLane(segments), 0.f};
    const auto& first = segments.front();
    for (const auto& lane : first.lanes) {
        Vec2 offset = lane.anchor - first.lanes[guide.lane].anchor;
        left = std::min(left, Dot(offset, RightOf(first.axis)) - 2.7f);
    }
    const float start = std::max(-10.f, first.start), end = segments.back().end;
    const int count = std::max(1, static_cast<int>(std::ceil((end - start) / 2.f)));
    legs.reserve(count);
    Vec2 a = guide.At(start);
    for (int i = 0; i < count; ++i) {
        const float from = start + i * 2.f, to = std::min(end, from + 2.f);
        const Vec2 b = guide.At(to), delta = b - a;
        const float size = Length(delta);
        if (size >= .05f)
            legs.push_back({a, delta * (1.f / size), size, from, to, std::min(a.x, b.x), std::max(a.x, b.x),
                            std::min(a.y, b.y), std::max(a.y, b.y)});
        a = b;
    }
    for (size_t i = legs.size(); i > 1; --i) {
        auto& leg = legs[i - 2];
        const auto& next = legs[i - 1];
        leg.minX = std::min(leg.minX, next.minX);
        leg.maxX = std::max(leg.maxX, next.maxX);
        leg.minY = std::min(leg.minY, next.minY);
        leg.maxY = std::max(leg.maxY, next.maxY);
    }
    return legs;
}

// Never hand malformed samples to collision geometry or the follower. In
// particular, NaN comparisons would otherwise pass hard feasibility tests.
bool Valid(const CandidateTrajectory& c) {
    if (c.samples.size() < 2 || !std::isfinite(c.maxTrackingErrorM) || !std::isfinite(c.targetSpeedMps) ||
        !std::isfinite(c.lateralOffsetM) || !std::isfinite(c.remainingPathClearM))
        return false;
    float previous = -1.f;
    for (const auto& s : c.samples) {
        if (!std::isfinite(s.tSec) || s.tSec < 0.f || s.tSec <= previous || !std::isfinite(s.position.x) ||
            !std::isfinite(s.position.y) || !std::isfinite(s.position.z) || !std::isfinite(s.headingRad) ||
            !std::isfinite(s.speedMps) || !std::isfinite(s.accelMps2) || !std::isfinite(s.curvaturePerM) ||
            !std::isfinite(s.steerRad) || !std::isfinite(s.distanceM) || !std::isfinite(s.gas) ||
            !std::isfinite(s.brake))
            return false;
        previous = s.tSec;
    }
    return true;
}

struct Obstacle {
    const Box2D* box;
    float allowed;
};

// The initial margin belongs to this rollout. A car already touching a box
// may move away, but the normal margin applies again once it has escaped.
void Nearby(std::vector<Obstacle>& out, const std::vector<Box2D>& boxes, const SolidPart& car, Vec3 origin,
            const CandidateTrajectory& c, const TrajectoryConfig& cfg) {
    out.clear();
    if (boxes.empty()) return;
    Vec2 lo{1e9f, 1e9f}, hi{-1e9f, -1e9f};
    float longest = 0.f;
    const auto& start = c.samples.front();
    Vec2 prev = XY(start.position) - XY(origin);
    const auto initial = MakeFootprint(car, prev, start.headingRad, start.position.z - origin.z);
    for (const auto& s : c.samples) {
        const Vec2 p = XY(s.position) - XY(origin);
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y)};
        longest = std::max(longest, Length(p - prev));
        prev = p;
    }
    const float reach = std::abs(car.center.x) + std::abs(car.center.y) + car.half.x + car.half.y +
                        std::max(cfg.softStaticBufferM, cfg.hardStaticMarginM) + .51f + longest;
    for (const auto& b : boxes) {
        const float r = reach + b.half.x + b.half.y + Length(b.velocity);
        if (b.center.x < lo.x - r || b.center.x > hi.x + r || b.center.y < lo.y - r || b.center.y > hi.y + r) continue;
        const bool level = b.bottom <= initial.top && initial.bottom <= b.pass;
        out.push_back({&b, level ? AllowedGap(initial.Gap(b), cfg.hardStaticMarginM) : cfg.hardStaticMarginM});
    }
}

struct Step {
    const TrajectorySample& now;
    const TrajectorySample& prior;
    Vec2 pos, from;
    float z, fromZ, travel;
    Box2D ego;
};

void CheckScenery(std::vector<Obstacle>& nearby, const Step& s, const SolidPart& car, const TrajectoryConfig& cfg,
                  FeasibilityReport& f) {
    bool hit = false;
    for (auto& obstacle : nearby) {
        auto box = *obstacle.box;
        if (box.bottom > s.ego.top + std::max(0.f, s.fromZ - s.z) ||
            s.ego.bottom + std::min(0.f, s.fromZ - s.z) > box.pass)
            continue;
        // Sweep in the object's moving frame. Its motion matters to the
        // broad phase too: a sliding object can pass right through the car.
        const Vec2 drift = box.Drift(s.now.tSec), change = drift - box.Drift(s.prior.tSec);
        box.center = box.center + drift;
        const Vec2 d = box.center - s.ego.center;
        const float r = box.half.x + box.half.y + car.half.x + car.half.y +
                        std::max(cfg.softStaticBufferM, cfg.hardStaticMarginM) + .5f + s.travel;
        if (std::abs(d.x) > r + std::abs(change.x) || std::abs(d.y) > r + std::abs(change.y)) {
            obstacle.allowed = cfg.hardStaticMarginM;
            continue;
        }
        const float gap = s.ego.Gap(box);
        if (box.bottom <= s.ego.top && s.ego.bottom <= box.pass) {
            f.minStaticClearanceM = std::min(f.minStaticClearanceM, gap);
            hit |= gap < obstacle.allowed;
        }
        if (!hit)
            hit = SweptConflict(car, box, obstacle.allowed, s.from + change, s.prior.headingRad, s.fromZ, s.pos,
                                s.now.headingRad, s.z);
        if (gap >= cfg.hardStaticMarginM) obstacle.allowed = cfg.hardStaticMarginM;
    }
    if (hit) {
        if (cfg.hardStaticObstacles) f.violations |= kInfeasibleStatic;
        if (f.firstStaticCollisionS < 0.f) f.firstStaticCollisionS = s.now.tSec;
    }
}

struct Forecast {
    const PredictedActor* actor;
    const PredictedMode* mode;
    size_t index;
    SolidPart part;
    float margin, risk, sigma;
    bool ped, hard, parked;
};
struct Placement {
    PredictedPose pose;
    Vec2 forward;
    float scale;
};
struct Slice {
    float time = -1.f, prior = -1.f, discount{};
    std::vector<Placement> poses;
    std::vector<blood::Obstacle> boxes;
};

// Each non-empty prediction mode owns a separate start allowance. A parked
// alternative must not forgive a collision in another mode of the same actor.
struct Allowance {
    float gap, initial;
};
struct Hit {
    float cost{}, probability{};
};

struct alignas(64) Scratch {
    std::vector<Allowance> allowed;
    std::vector<Hit> hits;
    std::vector<blood::Gaps> gaps;
    std::vector<Obstacle> nearby;
};

struct Traffic {
    Vec3 origin;
    SolidPart car;
    const TrajectoryConfig& cfg;
    std::vector<Forecast> modes;
    std::vector<Slice> slices;

    Traffic(const WorldPrediction& prediction, Vec3 origin, SolidPart car, const TrajectoryConfig& cfg)
        : origin(origin), car(car), cfg(cfg) {
        for (size_t i = 0; i < prediction.actors.size(); ++i) {
            const auto& actor = prediction.actors[i];
            const bool ped = actor.kind == ActorKind::Pedestrian;
            for (const auto& mode : actor.modes) {
                if (mode.samples.empty()) continue;
                const bool parked = (mode.flags & kPredParked) && cfg.hardParkedVehicles;
                modes.push_back({&actor, &mode, i, BoundsToPart(actor.bounds),
                                 ped ? cfg.hardPedMarginM : cfg.hardVehicleMarginM, ped ? cfg.pedestrianRiskScale : 1.f,
                                 cfg.hardUncSigmaScale * (ped ? cfg.hardPedUncertaintyScale : 1.f), ped,
                                 cfg.hardPredictedCollisions || (cfg.hardPeople && (ped || actor.player)) || parked,
                                 parked});
            }
        }
    }

    // Freeze the forecast before sharing it between trials on the same clock.
    void Prepare(const std::vector<TrajectorySample>& samples) {
        if (modes.empty()) return;
        slices.resize(samples.size());
        for (size_t k = 0; k < samples.size(); ++k)
            Place(k, samples[k].tSec, samples[k ? k-1 : 0].tSec);
    }

    void Place(size_t k, float time, float prior) {
        auto& slice = slices[k];
        if (slice.time == time && slice.prior == prior) return;
        slice.time = time;
        slice.prior = prior;
        slice.discount = std::exp(-slice.time / std::max(.2f, cfg.riskTimeDecaySec));
        slice.poses.clear();
        slice.poses.reserve(modes.size());
        slice.boxes.clear();
        slice.boxes.reserve(modes.size());
        for (const auto& m : modes) {
            const auto p = InterpolateMode(*m.mode, slice.time);
            const auto box = MakeFootprint(m.part, XY(p.position) - XY(origin), p.headingRad, p.position.z - origin.z);
            const float lat = std::min(cfg.softUncMaxLatM, cfg.softUncSigmaScale * p.sigmaLatM);
            const float along = std::min(cfg.softUncMaxLongM, cfg.softUncSigmaScale * p.sigmaLongM);
            const Vec2 hard{box.half.x + std::min(cfg.hardUncMaxLatM, m.sigma * p.sigmaLatM),
                            box.half.y + std::min(cfg.hardUncMaxLongM, m.sigma * p.sigmaLongM)};
            const Vec2 soft{box.half.x + (lat + cfg.softDynamicBufferM), box.half.y + (along + cfg.softDynamicBufferM)};
            const float reach = car.half.x + car.half.y +
                                std::max({soft.x + soft.y, hard.x + hard.y + m.margin,
                                          box.half.x + box.half.y + lat + along + cfg.softDynamicBufferM + 1.f});
            float motion = 0.f;
            if (k) {
                const auto& prev = slices[k - 1].boxes[slice.boxes.size()];
                motion = std::max(Length(box.center - prev.body.center), std::abs(p.speedMps) * (time - prior));
            }
            slice.boxes.push_back({{box.center, box.right, box.half}, p.position.z, m.ped, hard, soft, reach, motion});
            slice.poses.push_back({p, box.forward, std::max(.5f, cfg.softDynamicBufferM + .5f * (lat + along))});
        }
    }

    float Check(size_t k, const Step& s, float vehicleZ, FeasibilityReport& f, Scratch& scratch) const;
};

float Traffic::Check(size_t k, const Step& s, float vehicleZ, FeasibilityReport& f, Scratch& scratch) const {
    const auto& slice = slices[k];
    const blood::Body ego{s.ego.center, s.ego.right, s.ego.half};
    blood::sd_clearances(&ego, s.now.position.z, vehicleZ, s.travel, slice.boxes.data(), slice.boxes.size(),
                         scratch.gaps.data(), scratch.gaps.size());
    float risk = 0.f;
    for (size_t i = 0; i < modes.size(); ++i) {
        const auto& m = modes[i];
        auto& start = scratch.allowed[i];
        if (!k) start = {m.margin, 0.f};
        auto gap = scratch.gaps[i];
        if (gap.skip) {
            if (gap.skip == 1) start.gap = m.margin;
            continue;
        }
        const auto& a = slice.poses[i];
        const float travel = s.travel + slice.boxes[i].motion;
        if (k && gap.nominal > 0.f && gap.nominal < travel) {
            // Clip corners between forecasts. For coarse, fast crossings also
            // test closest approach; five uniform interior probes can miss it.
            const auto& prev = slices[k - 1].poses[i];
            const Vec2 before = XY(prev.pose.position) - XY(origin) - s.from;
            const Vec2 change = XY(a.pose.position) - XY(origin) - s.pos - before;
            const float turn = WrapAngle(s.now.headingRad - s.prior.headingRad);
            auto probe = [&](float t) {
                const auto then = InterpolateMode(*m.mode, s.prior.tSec + t * (s.now.tSec - s.prior.tSec));
                const auto us = MakeFootprint(car, s.from + (s.pos - s.from) * t, s.prior.headingRad + t * turn, s.z);
                const auto them = MakeFootprint(m.part, XY(then.position) - XY(origin), then.headingRad, 0.f);
                gap.nominal = std::min(gap.nominal, us.Gap(them));
            };
            for (int j = 1; j < 6; ++j) probe(float(j) / 6.f);
            if (Dot(change, change) > 36.f) {
                const float t = -Dot(before, change) / Dot(change, change);
                if (t > 0.f && t < 1.f) probe(t);
            }
        }
        if (!k) {
            start = {AllowedGap(gap.nominal, m.margin), std::min(0.f, gap.nominal)};
        } else {
            f.minDynamicClearanceM = std::min(f.minDynamicClearanceM, gap.nominal);
            f.minUncClearanceM = std::min(f.minUncClearanceM, gap.hard);
            const bool moving = std::abs(s.now.speedMps) > .35f || std::abs(a.pose.speedMps) > .35f;
            const bool uncertainty =
                start.gap >= m.margin && !m.parked && m.margin >= 0.f && moving && gap.hard < m.margin * .5f;
            if (gap.nominal < start.gap || uncertainty) {
                if (m.hard) f.violations |= kInfeasibleDynamic;
                if (f.firstDynamicCollisionS < 0.f) {
                    f.firstDynamicCollisionS = s.now.tSec;
                    f.conflictActorHandle = m.actor->handle;
                    f.conflictActorKind = m.actor->kind;
                }
            }
            if (gap.nominal >= m.margin) start.gap = m.margin;
        }
        if (gap.soft < 0.f) {
            const float penalty = std::min(3.f, -gap.soft / a.scale);
            risk = std::max(risk, m.mode->probability * penalty * penalty * m.risk);
        }
        if (k && gap.nominal < start.initial - (start.initial < 0.f ? .02f : 0.f)) {
            const Vec2 closing = s.ego.forward * s.now.speedMps - a.forward * a.pose.speedMps;
            auto& hit = scratch.hits[m.index];
            hit.cost = std::max(hit.cost, m.mode->probability * slice.discount * m.risk *
                                              (1.f + std::min(1.f, -gap.nominal)) * (.5f + Length(closing) / 15.f));
            hit.probability = std::max(hit.probability, m.mode->probability);
        }
    }
    return slice.discount * risk;
}

blood::Choice Evaluate(EvaluatedTrajectory& result, const Traffic& traffic, const WorldPrediction& prediction,
                       const RoadElevation& elevation, RoadElevation::Track height, Scratch& scratch,
                       const std::vector<blood::Leg>& legs, const blood::Weights& weights) {
    const auto& c = result.trajectory;
    const auto& samples = c.samples;
    auto& f = result.feasibility;
    auto& score = result.score;
    const auto& cfg = traffic.cfg;
    const auto origin = traffic.origin;
    const auto& car = traffic.car;
    float risk = 0.f;
    auto& nearby = scratch.nearby;
    scratch.hits.assign(prediction.actors.size(), Hit{});
    scratch.gaps.resize(traffic.modes.size());
    scratch.allowed.resize(traffic.modes.size());
    if (!nearby.empty() || !traffic.modes.empty()) {
        for (size_t k = 0; k < samples.size(); ++k) {
            const auto& now = samples[k];
            const auto& prev = samples[k ? k - 1 : 0];
            const Vec2 pos = XY(now.position) - XY(origin), from = XY(prev.position) - XY(origin);
            const float z = now.position.z - origin.z;
            const Step step{now,
                            prev,
                            pos,
                            from,
                            z,
                            prev.position.z - origin.z,
                            Length(pos - from),
                            MakeFootprint(car, pos, now.headingRad, z)};
            if (k) CheckScenery(nearby, step, car, cfg, f);
            if (!traffic.modes.empty()) {
                const float vehicleZ = height.trusted ? elevation.Advance(height, now.position) : now.position.z;
                risk += traffic.Check(k, step, vehicleZ, f, scratch);
            }
        }
    }
    if (f.minStaticClearanceM < cfg.softStaticBufferM) {
        const float pen =
            (cfg.softStaticBufferM - std::max(0.f, f.minStaticClearanceM)) / std::max(.1f, cfg.softStaticBufferM);
        score.staticBufferCost = cfg.wStaticBuffer * (pen * pen);
    }
    float contact = 0.f;
    for (size_t i = 0; i < scratch.hits.size(); ++i) {
        const auto& hit = scratch.hits[i];
        contact += hit.cost;
        if (hit.probability < .5f) continue;
        const auto& actor = prediction.actors[i];
        if (actor.kind == ActorKind::Pedestrian && !actor.player)
            ++f.pedestrianHits;
        else
            f.blockedByActor = true;
    }
    score.dynamicRiskCost = cfg.wDynamicRisk * (risk * (1.f / samples.size()) + cfg.dynamicContactPenalty * contact);
    const float steps = float(samples.size() - 1) * AxleSubsteps(samples[1].tSec - samples.front().tSec);
    const blood::Trial trial{c.lateralOffsetM,          c.maxTrackingErrorM, std::max(0, c.skiddingSteps) / steps,
                             c.remainingPathClearM,     uint32_t(c.profile), f.blockedByActor,
                             uint32_t(f.pedestrianHits)};
    blood::Verdict verdict{};
    blood::sd_score(samples.data(), samples.size(), legs.data(), legs.size(), &weights, &trial, &score, &verdict);
    f.terminalBrakeMarginM = verdict.margin;
    f.laneDriftM = verdict.drift;
    f.violations |= verdict.violations;
    if (!std::isfinite(score.totalCost)) f.violations |= kInfeasibleEmpty;
    float time = samples.back().tSec;
    if (f.firstStaticCollisionS >= 0.f) time = std::min(time, f.firstStaticCollisionS);
    if (f.firstDynamicCollisionS >= 0.f) time = std::min(time, f.firstDynamicCollisionS);
    const bool brake = c.profile == SpeedProfileKind::EmergencyStop;
    return {verdict.rank,
            f.violations,
            score.totalCost,
            std::min(f.minStaticClearanceM, f.minDynamicClearanceM),
            time,
            brake,
            brake && samples.front().speedMps == 0.f};
}
} // namespace

DrivingPlan EvaluateTrajectories(const WorldSnapshot& world, const WorldPrediction& prediction,
                                 std::vector<CandidateTrajectory> candidates, const TrajectoryConfig& cfg) {
    DrivingPlan plan;
    plan.frame = world.frame;
    plan.gameMs = world.gameMs;
    if (candidates.empty()) return plan;
    const auto origin = world.ego.motion.pose.position;
    const auto car = BoundsToPart(world.ego.profile.bounds.value_or(DefaultEgoBounds()));
    const float range = std::max(55.f, cfg.desiredSpeedMps * cfg.horizonSec + 20.f);
    blood::Weights weights{XY(origin),
                           -2.7f,
                           cfg.huberLaneDeltaM,
                           cfg.desiredSpeedMps,
                           cfg.horizonSec,
                           cfg.wProgress,
                           cfg.wSpeed,
                           cfg.wStuck,
                           cfg.wLane,
                           cfg.wOpposingLane,
                           cfg.wComfort,
                           cfg.wTracking,
                           cfg.wSkid,
                           cfg.maxTrackingErrorM,
                           cfg.hardTrackingCutoff,
                           cfg.emergencyBrakeMps2,
                           cfg.checkTerminalStop,
                           cfg.previousTailPenalty};
    std::vector<blood::Leg> legs;
    if (cfg.wProgress || cfg.wLane || cfg.wOpposingLane ||
        std::any_of(candidates.begin(), candidates.end(),
                    [](const auto& c) { return c.profile == SpeedProfileKind::PreviousTail; }))
        legs = BuildGuide(world.road, origin, range + 30.f, weights.left);
    Traffic traffic(prediction, origin, car, cfg);
    const RoadElevation elevation(world.road);
    const auto height = traffic.modes.empty() ? RoadElevation::Track{} : elevation.Ego(origin);
    for (auto& c : candidates)
        if (!Valid(c)) c.samples.clear();
    const auto boxes = ExtractStaticBoxes(world, range, candidates, car,
                                          std::max(cfg.softStaticBufferM, cfg.hardStaticMarginM), cfg.stepM);
    std::array<Scratch, batch::kLanes> scratch;
    std::vector<blood::Choice> choices(candidates.size());
    plan.candidates.resize(candidates.size());
    // Tails and crawl trials can have different clocks. Group only exact matches;
    // committing slots in input order preserves stable selection even on ties.
    for (size_t first = 0; first < candidates.size();) {
        const auto& times = candidates[first].samples;
        if (times.empty()) {
            plan.candidates[first].trajectory = std::move(candidates[first]);
            plan.candidates[first].feasibility.violations = kInfeasibleEmpty;
            choices[first++] = {3, kInfeasibleEmpty, 0, 0, 0, 0, 0};
            continue;
        }
        size_t end = first + 1;
        while (end < candidates.size()) {
            const auto& other = candidates[end].samples;
            if (other.empty() || (!traffic.modes.empty() && !std::equal(times.begin(), times.end(),
                other.begin(), other.end(), [](const auto& a, const auto& b) { return a.tSec == b.tSec; }))) break;
            ++end;
        }
        traffic.Prepare(times);
        const size_t grain = traffic.modes.empty() && boxes.empty() ? 32 : 6;
        batch::Run(end - first, grain, [&](size_t offset, size_t lane) {
            const size_t i = first + offset;
            auto& result = plan.candidates[i];
            result.trajectory = std::move(candidates[i]);
            Nearby(scratch[lane].nearby, boxes, car, origin, result.trajectory, cfg);
            choices[i] = Evaluate(result, traffic, prediction, elevation, height, scratch[lane], legs, weights);
        });
        first = end;
    }
    plan.selectedIndex = blood::sd_select(choices.data(), choices.size());
    if (const auto* selected = plan.Selected())
        plan.status =
            selected->feasibility.Feasible() ? PlanStatus::FeasibleOptimal : PlanStatus::FallbackMinimumViolation;
    return plan;
}

DrivingPlan PlanDriving(const WorldSnapshot& world, const WorldPrediction& prediction,
                        const GenerationConfig& pathConfig, const TrajectoryConfig& trajConfig,
                        const AxlePhysics& physics, const DrivingPlan* previousPlan) {
    auto paths = GenerateLocalPaths(world, pathConfig);
    auto trials = GenerateTrajectories(world, prediction, paths, trajConfig, physics, previousPlan);
    return EvaluateTrajectories(world, prediction, std::move(trials), trajConfig);
}
} // namespace selfdrive::planning
