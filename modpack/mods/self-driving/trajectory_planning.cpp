#include "trajectory_planning.h"

#include "trajectory_geometry.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <limits>
#include <tuple>

namespace selfdrive::planning {
using namespace collision;

namespace {

float PseudoHuber(float x, float delta) {
    float r = x / std::max(0.1f, delta);
    return delta * (std::sqrt(1.f + r * r) - 1.f);
}

// The preferred lane as a polyline, for route progress and lateral deviation. Rounds corners like
// GenerateLocalPaths, so following a generated path counts as staying in the lane.
struct RouteGuide {
    struct Point {
        Vec2 p;
        float s{};
    };
    struct Leg {
        size_t from{};
        Vec2 axis;
        float length{};
    };
    std::vector<Point> points;
    std::vector<Leg> legs;            // between points, without degenerate ones
    size_t lastLeg{};                 // index into points; a tiny tail must not defeat the overshoot check
    float leftForwardLimitM = -2.7f;  // further left is the opposing side

    bool Project(Vec2 posRel, float& outS, float& outLat) const;
};

RouteGuide BuildRouteGuide(const RoadAhead& road, Vec3 origin, float rangeM) {
    RouteGuide out;
    const auto routeSegs = geometry::Corridor(road, origin, rangeM);
    if (routeSegs.empty()) return out;
    geometry::Guide guide{routeSegs, geometry::HomeLane(routeSegs), 0.f};
    const auto& first = routeSegs.front();
    for (const auto& lane : first.lanes) {
        Vec2 offset = lane.anchor - first.lanes[guide.lane].anchor;
        out.leftForwardLimitM = std::min(out.leftForwardLimitM, Dot(offset, RightOf(first.axis)) - 2.7f);
    }
    float sMin = std::max(-10.f, routeSegs.front().start);
    float sMax = routeSegs.back().end;
    float stepM = 2.0f;
    int nPts = std::max(2, static_cast<int>(std::ceil((sMax - sMin) / stepM)) + 1);
    out.points.reserve(static_cast<size_t>(nPts));
    for (int i = 0; i < nPts; ++i) {
        float sVal = std::min(sMax, sMin + i * stepM);
        out.points.push_back({guide.At(sVal), sVal});
    }
    out.lastLeg = out.points.size() - 2;
    while (out.lastLeg > 0 && Length(out.points[out.lastLeg + 1].p - out.points[out.lastLeg].p) < 0.05f) --out.lastLeg;
    for (size_t i = 0; i <= out.lastLeg; ++i) {
        const Vec2 delta = out.points[i + 1].p - out.points[i].p;
        const float length = Length(delta);
        if (length >= 0.05f) out.legs.push_back({i, delta * (1.f / length), length});
    }
    return out;
}

bool RouteGuide::Project(Vec2 posRel, float& outS, float& outLat) const {
    if (points.size() < 2) return false;
    float bestD = 1e9f;
    bool found = false;
    for (const auto& [i, axis, segLen] : legs) {
        Vec2 a = points[i].p;
        Vec2 rel = posRel - a;
        float alongRaw = Dot(rel, axis);
        float along = std::clamp(alongRaw, 0.f, segLen);
        Vec2 q = a + axis * along;
        if (Dot(posRel - q, posRel - q) > bestD * bestD * 1.0001f) continue; // skip the square root
        float d = Length(posRel - q);
        if (d < bestD) {
            bestD = d;
            float signedLat = Dot(rel, RightOf(axis));
            if (i == lastLeg && alongRaw > segLen) {
                // Forward overshoot past the end: extrapolate s, keep pure signed lateral.
                outS = points[i + 1].s + (alongRaw - segLen);
                outLat = signedLat;
            } else {
                float u = along / segLen;
                outS = points[i].s + u * (points[i + 1].s - points[i].s);
                outLat = (std::abs(signedLat) > 0.05f)
                    ? std::copysign(std::max(std::abs(signedLat), d), signedLat)
                    : d;
            }
            found = true;
        }
    }
    return found;
}

// Rank 0 is best: clear and moving; 1 hits a person in our lane; 2 ends stopped; 3 hits a vehicle or player.
void SelectCandidate(DrivingPlan& plan, std::vector<int> ranks) {
    // Stopping for anything else, such as a queue, still competes with driving round it on cost.
    bool personInWay = false;
    for (size_t i = 0; i < ranks.size(); ++i)
        personInWay |= ranks[i] == 1 && plan.candidates[i].feasibility.Feasible();
    if (!personInWay) std::replace(ranks.begin(), ranks.end(), 2, 0);

    // Selection: best rank, then lowest cost, among hard-feasible candidates; else minimum-violation fallback.
    int bestFeasible = -1;
    std::pair<int, float> best{INT_MAX, 0.f};
    for (int i = 0; i < static_cast<int>(plan.candidates.size()); ++i) {
        const auto& c = plan.candidates[static_cast<size_t>(i)];
        const std::pair key{ranks[static_cast<size_t>(i)], c.score.totalCost};
        if (c.feasibility.Feasible() && key < best) {
            best = key;
            bestFeasible = i;
        }
    }

    if (bestFeasible >= 0) {
        plan.status = PlanStatus::FeasibleOptimal;
        plan.selectedIndex = bestFeasible;
    } else {
        // A violated uncertainty buffer is distinct from a predicted physical
        // overlap. A stopped car must not launch into a predicted conflict
        // just to delay the violation of a buffer. While moving, buy time
        // for replanning and prefer larger separation and emergency braking.
        int bestFallback = 0;
        std::optional<std::tuple<bool, bool, float>> bestKey;
        for (int i = 0; i < static_cast<int>(plan.candidates.size()); ++i) {
            const auto& c = plan.candidates[static_cast<size_t>(i)];
            const auto& f = c.feasibility;
            if (f.violations & kInfeasibleEmpty) continue;
            const auto& samples = c.trajectory.samples;
            float ttc = samples.back().tSec;
            if (f.firstStaticCollisionS >= 0.f) ttc = std::min(ttc, f.firstStaticCollisionS);
            if (f.firstDynamicCollisionS >= 0.f) ttc = std::min(ttc, f.firstDynamicCollisionS);
            float minGap = std::min(f.minStaticClearanceM, f.minDynamicClearanceM);
            bool clear = minGap >= 0.f && !(f.violations & kInfeasibleStatic);
            bool braking = c.trajectory.profile == SpeedProfileKind::EmergencyStop;
            bool hold = braking && samples.front().speedMps == 0.f;
            float merit = 10.f * ttc + 2.f * std::clamp(minGap, -5.f, 5.f) +
                          (braking ? .5f : 0.f) - .05f * c.score.totalCost;
            auto key = std::tuple{hold, clear, merit};
            if (!bestKey || key > *bestKey) {
                bestKey = key;
                bestFallback = i;
            }
        }
        plan.status = PlanStatus::FallbackMinimumViolation;
        plan.selectedIndex = bestFallback;
    }
}

} // namespace

DrivingPlan EvaluateTrajectories(const WorldSnapshot& world, const WorldPrediction& prediction,
                                 std::vector<CandidateTrajectory> candidates, const TrajectoryConfig& config) {
    DrivingPlan plan;
    plan.frame = world.frame;
    plan.gameMs = world.gameMs;
    if (candidates.empty()) return plan;

    Vec3 origin = world.ego.motion.pose.position;
    SolidPart egoPart = BoundsToPart(world.ego.profile.bounds.value_or(DefaultEgoBounds()));
    float maxSearch = std::max(55.f, config.desiredSpeedMps * config.horizonSec + 20.f);

    const bool scoreRoute = config.wProgress || config.wLane || config.wOpposingLane ||
        std::any_of(candidates.begin(), candidates.end(), [](const auto& c) {
            return c.profile == SpeedProfileKind::PreviousTail;
        });
    RouteGuide guide;
    if (scoreRoute && world.road.match && !world.road.waypoints.empty())
        guide = BuildRouteGuide(world.road, origin, maxSearch + 30.f);

    struct CachedActor {
        const PredictedActor* actor{};
        SolidPart part;
        float hardMargin{};
        bool isPed{};
    };
    std::vector<CachedActor> dynActors;
    dynActors.reserve(prediction.actors.size());
    for (const auto& a : prediction.actors) {
        if (a.modes.empty() || a.modes[0].samples.empty()) continue;
        bool isPed = (a.kind == ActorKind::Pedestrian);
        dynActors.push_back({&a, BoundsToPart(a.bounds),
                             isPed ? config.hardPedMarginM : config.hardVehicleMarginM, isPed});
    }

    const auto staticBoxes = ExtractStaticBoxes(world, maxSearch, candidates, egoPart,
                                                std::max(config.softStaticBufferM, config.hardStaticMarginM), config.stepM);
    // Clearance each box is owed. Shared by all candidates because they start at the same pose.
    std::vector<float> startAllowed;
    startAllowed.reserve(staticBoxes.size());
    const auto startBox = MakeFootprint(egoPart, {}, world.ego.motion.pose.headingRad, 0.f);
    for (const auto& b : staticBoxes) {
        const bool level = b.bottom <= startBox.top && startBox.bottom <= b.pass;
        startAllowed.push_back(level ? AllowedGap(startBox.Gap(b), config.hardStaticMarginM) : config.hardStaticMarginM);
    }

    // Rollouts share their sample times, so each forecast is placed once per time, not once per candidate.
    struct ActorBoxes {
        PredictedPose pose;
        Box2D nominal, hard, soft;
        float softPadLat{}, softPadLong{};
    };
    struct TimeSlice {
        float tSec = -1.f;
        std::vector<ActorBoxes> boxes; // every mode of every actor, in order
    };
    std::vector<TimeSlice> slices;
    auto actorsAt = [&](size_t k, float tSec) -> const std::vector<ActorBoxes>& {
        if (k >= slices.size()) slices.resize(k + 1);
        auto& slice = slices[k];
        if (slice.tSec == tSec) return slice.boxes;
        slice.tSec = tSec;
        slice.boxes.clear();
        for (const auto& da : dynActors) {
            const float hardScale = config.hardUncSigmaScale * (da.isPed ? config.hardPedUncertaintyScale : 1.f);
            for (const auto& mode : da.actor->modes) {
                const auto p = InterpolateMode(mode, tSec);
                const float softLat = std::min(config.softUncMaxLatM, config.softUncSigmaScale * p.sigmaLatM);
                const float softLong = std::min(config.softUncMaxLongM, config.softUncSigmaScale * p.sigmaLongM);
                const auto nominal = MakeFootprint(da.part, XY(p.position) - XY(origin), p.headingRad,
                                                   p.position.z - origin.z);
                auto padded = [&](float lat, float along) {
                    auto box = nominal;
                    box.half = {da.part.half.x + lat, da.part.half.y + along};
                    return box;
                };
                slice.boxes.push_back({p, nominal,
                    padded(std::min(config.hardUncMaxLatM, hardScale * p.sigmaLatM),
                           std::min(config.hardUncMaxLongM, hardScale * p.sigmaLongM)),
                    padded(softLat + config.softDynamicBufferM, softLong + config.softDynamicBufferM),
                    softLat, softLong});
            }
        }
        return slice.boxes;
    };

    std::vector<size_t> nearBoxes;
    std::vector<int> ranks;
    ranks.reserve(candidates.size());
    plan.candidates.reserve(candidates.size());
    const RoadElevation elevation(world.road);
    const auto startHeight = dynActors.empty() ? RoadElevation::Track{} : elevation.Ego(origin);
    for (auto& cand : candidates) {
        FeasibilityReport feas;
        DesirabilityScore score;

        const auto& samples = cand.samples;
        if (samples.size() < 2) {
            feas.violations |= kInfeasibleEmpty;
            ranks.push_back(3);
            plan.candidates.push_back({std::move(cand), feas, score});
            continue;
        }

        // Rank feasible rollouts by tracking quality even with hard rejection enabled.
        const float error = std::min(cand.maxTrackingErrorM, config.maxTrackingErrorM);
        score.trackingCost = config.wTracking * error * error;
        if (cand.maxTrackingErrorM > config.maxTrackingErrorM) {
            if (config.hardTrackingCutoff)
                feas.violations |= kInfeasibleTracking;
            else
                score.trackingCost += 0.10f * (cand.maxTrackingErrorM - config.maxTrackingErrorM);
        }
        if (cand.skiddingSteps > 0) {
            // The first sample is the initial pose. Each later sample spans equal substeps.
            const int subSteps = AxleSubsteps(samples[1].tSec - samples.front().tSec);
            const float steps = static_cast<float>(samples.size() - 1) * subSteps;
            score.trackingCost += config.wSkid * std::min(1.f, cand.skiddingSteps / steps);
        }

        // Accumulators for smooth, normalized desirability terms
        double speedErrSum = 0.0, accelSum = 0.0, jerkSum = 0.0, latAccelSum = 0.0, steerRateSum = 0.0;
        float staticBufPenalty = 0.f;
        float dynRiskSum = 0.f;
        const float vDes = std::max(1.f, config.desiredSpeedMps);
        auto staticAllowed = startAllowed;
        std::vector<float> actorAllowed(dynActors.size(), 1e6f);
        // Each actor is charged once, for its worst moment, whatever the rollout length.
        struct Hit { float cost{}, probability{}, startGap{}, nearMiss{}; };
        std::vector<Hit> hits(dynActors.size());

        // Leave out scenery that the per-sample range check below would skip at every sample.
        Vec2 lo{1e9f, 1e9f}, hi{-1e9f, -1e9f};
        float longestStep = 0.f;
        for (size_t k = 0; k < samples.size(); ++k) {
            const Vec2 p = XY(samples[k].position) - XY(origin);
            lo = {std::min(lo.x, p.x), std::min(lo.y, p.y)};
            hi = {std::max(hi.x, p.x), std::max(hi.y, p.y)};
            if (k) longestStep = std::max(longestStep, Length(p - (XY(samples[k-1].position) - XY(origin))));
        }
        const float nearRange = std::abs(egoPart.center.x) + std::abs(egoPart.center.y) + egoPart.half.x + egoPart.half.y +
                                std::max(config.softStaticBufferM, config.hardStaticMarginM) + 0.51f + longestStep;
        nearBoxes.clear();
        for (size_t i = 0; i < staticBoxes.size(); ++i) {
            const auto& b = staticBoxes[i];
            const float r = nearRange + b.half.x + b.half.y + Length(b.velocity);
            if (b.center.x >= lo.x - r && b.center.x <= hi.x + r && b.center.y >= lo.y - r && b.center.y <= hi.y + r)
                nearBoxes.push_back(i);
        }

        auto height = startHeight;
        for (size_t k = 0; k < samples.size(); ++k) {
            const auto& sk = samples[k];
            Vec2 posRel = XY(sk.position) - XY(origin);
            float zRel = sk.position.z - origin.z;
            Box2D egoBox = MakeFootprint(egoPart, posRel, sk.headingRad, zRel);

            // 1. Sample clearances for scoring; also check the swept volume
            // between samples for hard feasibility (including the first tick).
            float stepStaticGap = 1e6f;
            const auto& prior = samples[k ? k-1 : 0];
            Vec2 from = XY(prior.position) - XY(origin);
            float fromZ = prior.position.z - origin.z;
            float travel = Length(posRel - from);
            bool sweptHit = false;
            for (size_t boxIndex : nearBoxes) {
                auto sb = staticBoxes[boxIndex];
                // Move the car's previous pose instead of sweeping both.
                const Vec2 drift = sb.Drift(sk.tSec), before = from + drift - sb.Drift(prior.tSec);
                sb.center = sb.center + drift;
                auto& allowed = staticAllowed[boxIndex];
                if (sb.bottom > egoBox.top + std::max(0.f, fromZ - zRel) ||
                    egoBox.bottom + std::min(0.f, fromZ - zRel) > sb.pass) continue;
                Vec2 d = sb.center - egoBox.center;
                float r = sb.half.x + sb.half.y + egoBox.half.x + egoBox.half.y +
                          std::max(config.softStaticBufferM, config.hardStaticMarginM) + 0.5f + travel;
                if (std::abs(d.x) > r || std::abs(d.y) > r) continue;
                float gap = egoBox.Gap(sb);
                if (sb.bottom <= egoBox.top && egoBox.bottom <= sb.pass) {
                    stepStaticGap = std::min(stepStaticGap, gap);
                    sweptHit |= k && gap < allowed;
                }
                if (k && !sweptHit)
                    sweptHit = SweptConflict(egoPart, sb, allowed, before, prior.headingRad, fromZ,
                                             posRel, sk.headingRad, zRel);
                if (gap >= config.hardStaticMarginM) allowed = config.hardStaticMarginM;
            }
            if (k >= 1) {
                feas.minStaticClearanceM = std::min(feas.minStaticClearanceM, stepStaticGap);
                if (sweptHit) {
                    if (config.hardStaticObstacles) feas.violations |= kInfeasibleStatic;
                    if (feas.firstStaticCollisionS < 0.f) feas.firstStaticCollisionS = sk.tSec;
                }
                if (stepStaticGap < config.softStaticBufferM) {
                    float pen = (config.softStaticBufferM - std::max(0.f, stepStaticGap)) /
                                std::max(0.1f, config.softStaticBufferM);
                    staticBufPenalty = std::max(staticBufPenalty, pen * pen);
                }
            }

            // 2. Dynamic spatiotemporal OBB SAT clearance at MATCHING timestamp sk.tSec
            float stepSoftRisk = 0.f;
            const float timeDiscount = std::exp(-sk.tSec / std::max(0.2f, config.riskTimeDecaySec));
            const auto& actorBoxes = actorsAt(k, sk.tSec);
            const float vehicleZ = height.trusted ? elevation.Advance(height, sk.position) : sk.position.z;
            size_t slot = 0;
            for (size_t actorIndex = 0; actorIndex < dynActors.size(); ++actorIndex) {
                const auto& da = dynActors[actorIndex];
                for (const auto& mode : da.actor->modes) {
                    const auto& [p, nomBox, hardBox, softBox, softPadLat, softPadLong] = actorBoxes[slot++];
                    float dz = da.isPed ? (p.position.z - origin.z) - zRel : p.position.z - vehicleZ;
                    if (std::abs(dz) > 3.0f) continue;
                    Vec2 actRel = XY(p.position) - XY(origin);

                    // Broad-phase AABB reject (includes soft uncertainty)
                    float reach = egoPart.half.x + egoPart.half.y + da.part.half.x + da.part.half.y +
                                  softPadLat + softPadLong + config.softDynamicBufferM + 1.0f;
                    if (std::abs(actRel.x - posRel.x) > reach || std::abs(actRel.y - posRel.y) > reach) continue;

                    float dNom = egoBox.Gap(nomBox);
                    // Two crossing cars can clip corners between samples, 0.1 s and up to 3 m apart.
                    const float stepSec = sk.tSec - prior.tSec;
                    if (k && dNom > 0.f && dNom < travel + std::abs(p.speedMps) * stepSec) {
                        constexpr int kParts = 6;
                        for (int part = 1; part < kParts; ++part) {
                            const float f = float(part) / kParts;
                            const auto then = InterpolateMode(mode, prior.tSec + f * stepSec);
                            const auto us = MakeFootprint(egoPart, from + (posRel - from) * f,
                                prior.headingRad + f * WrapAngle(sk.headingRad - prior.headingRad), zRel);
                            dNom = std::min(dNom, us.Gap(MakeFootprint(da.part, XY(then.position) - XY(origin), then.headingRad, 0.f)));
                        }
                    }
                    auto& allowed = actorAllowed[actorIndex];
                    if (k == 0) allowed = std::min(allowed, AllowedGap(dNom, da.hardMargin));
                    allowed = std::min(allowed, da.hardMargin);
                    const bool startedClose = allowed < da.hardMargin;
                    const bool parked = mode.flags & kPredParked;

                    float dUnc = egoBox.Gap(hardBox);

                    if (k >= 1) {
                        if (dNom < feas.minDynamicClearanceM) feas.minDynamicClearanceM = dNom;
                        if (dUnc < feas.minUncClearanceM) feas.minUncClearanceM = dUnc;
                        // Hard dynamic check: nominal margin always applies; uncertainty-inflated margin applies
                        // when at least one party is moving (avoid false collisions between two stopped queued cars).
                        bool eitherMoving = (std::abs(sk.speedMps) > 0.35f || std::abs(p.speedMps) > 0.35f);
                        // A negative pedestrian margin is an explicit opt-in to
                        // tolerate nominal box overlap. Do not let the usual
                        // positive uncertainty margin silently cancel it.
                        bool uncertaintyViolation = !startedClose && !(parked && config.hardParkedVehicles) && da.hardMargin >= 0.f &&
                            eitherMoving && dUnc < da.hardMargin * 0.5f;
                        bool tooClose = dNom < allowed || uncertaintyViolation;
                        if (dNom >= da.hardMargin) allowed = da.hardMargin;
                        if (tooClose) {
                            // Keep conflict telemetry and the dynamic risk cost in both modes.
                            if (config.hardPredictedCollisions ||
                                (config.hardPeople && (da.isPed || da.actor->player)) ||
                                (config.hardParkedVehicles && parked))
                                feas.violations |= kInfeasibleDynamic;
                            if (feas.firstDynamicCollisionS < 0.f || sk.tSec < feas.firstDynamicCollisionS) {
                                feas.firstDynamicCollisionS = sk.tSec;
                                feas.conflictActorHandle = da.actor->handle;
                                feas.conflictActorKind = da.actor->kind;
                            }
                        }
                    }

                    // Soft risk inside calibrated uncertainty envelope (time-discounted)
                    float dSoft = egoBox.Gap(softBox);
                    float actorRiskScale = da.isPed ? config.pedestrianRiskScale : 1.f;
                    if (dSoft < 0.f) {
                        float scale = std::max(0.5f, config.softDynamicBufferM + 0.5f * (softPadLat + softPadLong));
                        float pen = std::min(3.f, -dSoft / scale);
                        stepSoftRisk = std::max(stepSoftRisk, mode.probability * pen * pen * actorRiskScale);
                    }
                    if (k >= 1 && config.nearMiss > 0.f) {
                        // 0 at the edge of the uncertainty margin, 1 when touching.
                        float close = std::clamp(1.f - dNom / std::max(.1f, config.softDynamicBufferM), 0.f, 1.f);
                        if (dSoft < 0.f) close = std::max(close, -dSoft / (-dSoft + std::max(0.f, dNom)));
                        float w = config.nearMiss * (da.isPed ? config.nearPed : 1.f) * mode.probability * timeDiscount * std::pow(close, config.nearPower);
                        if (config.nearClosing > 0.f)
                            w *= std::min(1.f, Length(HeadingDir(sk.headingRad) * sk.speedMps - HeadingDir(p.headingRad) * p.speedMps) / config.nearClosing);
                        hits[actorIndex].nearMiss = std::max(hits[actorIndex].nearMiss, w);
                    }
                    // An overlap already present at the start is only a hit if the car pushes deeper.
                    if (k == 0) hits[actorIndex].startGap = std::min(0.f, dNom);
                    if (k >= 1 && dNom < 0.f && dNom < hits[actorIndex].startGap - (hits[actorIndex].startGap < 0.f ? .02f : 0.f)) {
                        const Vec2 closing = HeadingDir(sk.headingRad) * sk.speedMps - HeadingDir(p.headingRad) * p.speedMps;
                        auto& hit = hits[actorIndex];
                        hit.cost = std::max(hit.cost, (config.hitRampM > 0.f ? std::min(1.f, -dNom / config.hitRampM) : 1.f) * mode.probability * timeDiscount * actorRiskScale *
                            (1.f + std::min(1.f, -dNom)) * (.5f + Length(closing) / 15.f));
                        hit.probability = std::max(hit.probability, mode.probability);
                    }
                }
            }
            dynRiskSum += timeDiscount * stepSoftRisk;

            // 3. Comfort & speed metrics
            float spErr = std::max(0.f, vDes - sk.speedMps) / vDes;
            speedErrSum += spErr * spErr;
            accelSum += static_cast<double>(sk.accelMps2 * sk.accelMps2);
            float aLat = sk.speedMps * sk.speedMps * std::abs(sk.curvaturePerM);
            latAccelSum += static_cast<double>(aLat * aLat);
            if (k >= 1) {
                float dtk = std::max(0.01f, sk.tSec - samples[k - 1].tSec);
                float jerk = (sk.accelMps2 - samples[k - 1].accelMps2) / dtk;
                float sr = (sk.steerRad - samples[k - 1].steerRad) / dtk;
                jerkSum += static_cast<double>(jerk * jerk);
                steerRateSum += static_cast<double>(sr * sr);
            }
        }

        // 4. Terminal braking safety (ICS check): can ego stop from v_end before end of static-clear preview?
        float vEnd = std::max(0.f, samples.back().speedMps);
        float stopDistNeeded = (vEnd * vEnd) / (2.f * std::max(2.f, config.emergencyBrakeMps2 * 0.75f));
        feas.terminalBrakeMarginM = cand.remainingPathClearM - stopDistNeeded;
        if (config.checkTerminalStop && cand.remainingPathClearM < 1e5f &&
            feas.terminalBrakeMarginM < -1.0f && cand.profile != SpeedProfileKind::EmergencyStop &&
            cand.profile != SpeedProfileKind::ComfortStop) {
            feas.violations |= kInfeasibleTerminalStop;
        }

        // 5. Decomposed Desirability Score (independent of feasibility mask)
        float invN = 1.f / static_cast<float>(samples.size());
        float invNm1 = 1.f / static_cast<float>(samples.size() - 1);
        float normHorizonDist = std::max(5.f, vDes * config.horizonSec);
        float travelM = samples.back().distanceM;

        // Compute true GPS route progress and lateral deviation along actual trajectory samples
        float routeStartS = 0.f, routeStartLat = 0.f;
        bool hasRoute = guide.Project(XY(samples.front().position) - XY(origin), routeStartS, routeStartLat);
        float routeProgressM = travelM;
        float effLatOffset = cand.lateralOffsetM;
        float maxRouteDevM = std::abs(cand.lateralOffsetM);
        float lanePenSum = 0.f;
        int lanePenCount = 0;
        if (hasRoute) {
            float endS = routeStartS, endLat = 0.f;
            guide.Project(XY(samples.back().position) - XY(origin), endS, endLat);
            routeProgressM = std::max(0.f, endS - routeStartS);
            float peakAbs = 0.f, signedPeak = 0.f;
            for (size_t k = 1; k < samples.size(); k += 2) {
                float sk = 0.f, lk = 0.f;
                if (guide.Project(XY(samples[k].position) - XY(origin), sk, lk)) {
                    float pen = PseudoHuber(std::abs(lk), config.huberLaneDeltaM) /
                                std::max(0.1f, config.huberLaneDeltaM);
                    float sampleCost = config.wLane * pen;
                    if (lk < guide.leftForwardLimitM) {
                        sampleCost += config.wOpposingLane * ((guide.leftForwardLimitM - lk) / 2.7f);
                    }
                    lanePenSum += sampleCost;
                    ++lanePenCount;
                    if (std::abs(lk) > peakAbs) {
                        peakAbs = std::abs(lk);
                        signedPeak = lk;
                    }
                }
            }
            maxRouteDevM = std::max(peakAbs, std::abs(endLat));
            effLatOffset = (std::abs(endLat) > peakAbs) ? endLat : signedPeak;
            // Reject trajectories that wander wildly off-corridor (e.g. extrapolated PreviousTail overshooting a turn)
            if (cand.profile == SpeedProfileKind::PreviousTail && maxRouteDevM > 6.5f) {
                feas.violations |= kInfeasibleTracking;
            }
        }

        score.progressCost = -config.wProgress * (routeProgressM / normHorizonDist);
        // The braking distance counts as progress above, so charge for being stuck at its end.
        const float slowEnd = std::max(0.f, 1.f - std::max(0.f, samples.back().speedMps) / std::min(vDes, 8.f));
        score.speedCost = config.wSpeed * static_cast<float>(speedErrSum * invN) + config.wStuck * slowEnd;
        if (lanePenCount > 0) {
            score.laneCost = lanePenSum / static_cast<float>(lanePenCount);
        } else {
            float lanePen = PseudoHuber(std::abs(effLatOffset), config.huberLaneDeltaM) /
                            std::max(0.1f, config.huberLaneDeltaM);
            score.laneCost = config.wLane * lanePen;
            if (effLatOffset < guide.leftForwardLimitM) {
                score.laneCost += config.wOpposingLane * ((guide.leftForwardLimitM - effLatOffset) / 2.7f);
            }
        }

        float rmsAccel = std::sqrt(static_cast<float>(accelSum * invN)) / 5.0f;
        float rmsJerk = std::sqrt(static_cast<float>(jerkSum * invNm1)) / 8.0f;
        float rmsLat = std::sqrt(static_cast<float>(latAccelSum * invN)) / 6.5f;
        float rmsSteer = std::sqrt(static_cast<float>(steerRateSum * invNm1)) / 3.0f;
        score.comfortCost = config.wComfort * (rmsAccel * rmsAccel + 0.5f * rmsJerk * rmsJerk +
                                               rmsLat * rmsLat + 0.5f * rmsSteer * rmsSteer);
        score.staticBufferCost = config.wStaticBuffer * staticBufPenalty;
        float hitCost = 0.f, nearCost = 0.f;
        for (size_t i = 0; i < hits.size(); ++i) {
            hitCost += hits[i].cost;
            nearCost += hits[i].nearMiss;
            if (hits[i].probability < .5f) continue;
            if (dynActors[i].isPed && !dynActors[i].actor->player) ++feas.pedestrianHits;
            else feas.blockedByActor = true;
        }
        score.dynamicRiskCost = config.wDynamicRisk * (config.avgRisk * dynRiskSum * invN + config.dynamicContactPenalty * hitCost) + nearCost;
        if (cand.profile == SpeedProfileKind::PreviousTail)
            score.previousTailCost = config.previousTailPenalty;
        score.totalCost = score.progressCost + score.speedCost + score.laneCost +
                          score.comfortCost + score.staticBufferCost + score.dynamicRiskCost +
                          score.trackingCost + score.previousTailCost;

        // A clear path comes first. If only people in our own lane are in the way, drive on;
        // a path that ends stopped for them ranks below that. Hit a vehicle or player only
        // if every option does, including stopping.
        feas.laneDriftM = maxRouteDevM - std::abs(routeStartLat);
        const bool inLane = maxRouteDevM <= std::max(2.7f, std::abs(routeStartLat) + .5f);
        ranks.push_back(feas.blockedByActor ? 3 : feas.pedestrianHits ? (inLane ? 1 : 3) : samples.back().speedMps > .5f ? 0 : 2);
        plan.candidates.push_back({std::move(cand), feas, score});
    }

    SelectCandidate(plan, std::move(ranks));
    return plan;
}

DrivingPlan PlanDriving(const WorldSnapshot& world, const WorldPrediction& prediction,
                        const GenerationConfig& pathConfig, const TrajectoryConfig& trajConfig,
                        const AxlePhysics& physics, const DrivingPlan* previousPlan) {
    auto paths = GenerateLocalPaths(world, pathConfig);
    auto trajs = GenerateTrajectories(world, prediction, paths, trajConfig, physics, previousPlan);
    return EvaluateTrajectories(world, prediction, std::move(trajs), trajConfig);
}

} // namespace selfdrive::planning
