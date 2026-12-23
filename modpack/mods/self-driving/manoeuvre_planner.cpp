#include "manoeuvre_planner.h"
#include "longitudinal_control.h"

namespace selfdrive::planning {
using namespace collision;
namespace {

constexpr float kForwardMps = 6.f, kReverseMps = 6.f, kBrakeMps2 = 6.f;
constexpr float kRolloutSec = 3.f, kStepSec = .05f;
constexpr float kLostM = 1.f, kLostRad = .5f;        // further off the path than this, search again
constexpr float kClearM = .5f;                       // kept to whatever blocks the path
constexpr uint32_t kReplaySearchMs = 100;            // most searches are done by the next replan
constexpr uint32_t kFixedBlockMs = 300, kTrafficBlockMs = 4000;
constexpr float kGoOnSec = 1.f;                      // GTA drivers stop for a car they would reach in about a second
constexpr int kMaxSearches = 4;
constexpr float kCreepMps = 3.f, kCreepBrakeMps2 = 2.f;
constexpr float kRouteMps = 12.f;                    // what a metre less of the route is worth

// Height of the ground, from where the car has been, the route and the car's own plane.
class Ground {
    const WorldSnapshot& world_;
    const SceneryMemory* scenery_;
    float below_; // the car's origin above the ground
public:
    Ground(const WorldSnapshot& world, const SceneryMemory* scenery, const SolidPart& car)
        : world_(world), scenery_(scenery), below_(car.half.z - car.center.z - kBoxBelowRoadM) {}
    float At(Vec2 p) const {
        const auto& pose = world_.ego.motion.pose;
        const Vec2 d = p - XY(pose.position);
        const float flat = std::sqrt(std::max(.01f, 1.f - pose.forward.z * pose.forward.z));
        float best = std::max(0.f, Length(d) - 10.f);
        float z = pose.position.z - below_ +
                  std::clamp(Dot(d, HeadingDir(pose.headingRad)), -15.f, 15.f) * pose.forward.z / flat;
        auto closer = [&](float away, float height) {
            if (away < best) best = away, z = height;
        };
        if (scenery_)
            for (const Vec3& at : scenery_->Trail()) closer(Length(p - XY(at)), at.z - below_);
        const auto& nodes = world_.road.waypoints;
        for (size_t i = 0; i + 1 < nodes.size(); ++i) {
            const Vec3 a = nodes[i].position, b = nodes[i + 1].position;
            const Vec2 along = XY(b) - XY(a);
            const float t = std::clamp(Dot(p - XY(a), along) / std::max(.01f, Dot(along, along)), 0.f, 1.f);
            closer(Length(p - XY(a) - along * t), a.z + t * (b.z - a.z));
        }
        return z;
    }
};

// Whether a car on the ground beside the part runs into it. A step counts from both sides: the car must not drop off it.
bool Blocks(const SolidPart& part, float bottom, float top, float ground) {
    if (part.lowSideM >= 0.f) {
        if (part.lowSideM <= kStepM) return false; // a curb
        if (part.highSideM >= 0.f)
            return std::min(std::abs(top - part.lowSideM - ground), std::abs(top - part.highSideM - ground)) < 2.5f;
    }
    return top > ground + kStepHeightM && bottom < ground + 1.7f;
}

} // namespace

ManoeuvreProblem BuildManoeuvre(const WorldSnapshot& world, const SceneryMemory* scenery, const AxlePhysics& physics,
                                int blockedGear) {
    const auto& pose = world.ego.motion.pose;
    const Vec2 origin = XY(pose.position);
    ManoeuvreProblem out;
    out.headingRad = pose.headingRad;
    out.car = BoundsToPart(world.ego.profile.bounds.value_or(DefaultEgoBounds()));
    out.rearAxleYM = float(physics.vehicle.rearAxleYM);
    // Keep some lock to correct with.
    out.maxCurvature = float(std::tan(.92 * physics.vehicle.steeringLockRad) / physics.vehicle.wheelbaseM);
    out.blockedGear = blockedGear;

    const Ground ground(world, scenery, out.car);
    const auto car = MakeFootprint(out.car, {}, pose.headingRad, 0.f);
    auto add = [&](const Pose& at, const SolidPart& part) {
        const auto box = geometry::Upright(at, part, {origin.x, origin.y, 0.f});
        const float size = Length(box.half);
        if (Length(box.center) > kManoeuvreReachM + 5.f + size) return;
        // A long wall can be at another height where it is nearest to the car.
        const Vec2 nearest = box.center + box.right * std::clamp(-Dot(box.center, box.right), -box.half.x, box.half.x) +
                             box.forward * std::clamp(-Dot(box.center, box.forward), -box.half.y, box.half.y);
        if (!Blocks(part, box.bottom, box.top, ground.At(origin + nearest)) &&
            (size < 3.f || !Blocks(part, box.bottom, box.top, ground.At(origin + box.center)))) return;
        const Box2D solid{box.center, box.right, box.forward, box.half, box.bottom, box.top, box.top};
        // Not known to be a step: solid.
        const bool step = part.lowSideM >= 0.f && part.highSideM >= 0.f && part.lowSideM <= kClimbM;
        if (car.Gap(solid) >= kFalseOverlapM) (step ? out.steps : out.boxes).push_back(solid);
    };
    auto object = [&](const WorldObject& o) {
        if (!o.collisionEnabled || (o.velocityMps && Length(XY(*o.velocityMps)) > .25f)) return;
        if (o.solids)
            for (const auto& part : *o.solids) add(o.pose, part);
        else if (o.model.bounds)
            add(o.pose, BoundsToPart(*o.model.bounds));
    };
    for (const auto& o : world.objects) object(o);
    if (scenery) {
        std::vector<const WorldObject*> remembered;
        scenery->ForEach([&](const SceneryMemory::Entry& e) { remembered.push_back(&e.object); });
        auto same = [](const WorldObject& a, const WorldObject& b) {
            return a.model.modelId == b.model.modelId && a.pose.position.x == b.pose.position.x &&
                   a.pose.position.y == b.pose.position.y && a.pose.position.z == b.pose.position.z;
        };
        for (const auto* o : remembered)
            if (std::none_of(world.objects.begin(), world.objects.end(), [&](const auto& seen) { return same(seen, *o); }))
                object(*o);
    }
    // Someone standing or creeping up now can still be there when the car comes by. Whoever drives is left to the checks
    // on the way.
    for (const auto& v : world.vehicles) {
        const auto& at = v.motion.pose;
        const float speed = v.motion.SpeedMps();
        if (speed > kCreepMps || std::abs(at.position.z - pose.position.z) > 3.f) continue;
        auto box = MakeFootprint(BoundsToPart(v.profile.bounds.value_or(DefaultEgoBounds())), XY(at.position) - origin,
                                 at.headingRad, 0.f);
        const float stopsIn = .5f * speed * speed / kCreepBrakeMps2;
        box.center = box.center + box.forward * (.5f * stopsIn);
        box.half.y += .5f * stopsIn;
        if (speed < .5f || car.Gap(box) > 0.f) out.boxes.push_back(box);
    }
    for (const auto& person : world.pedestrians) {
        const auto& at = person.motion.pose;
        if (person.motion.SpeedMps() > .3f || std::abs(at.position.z - pose.position.z) > 3.f) continue;
        const auto box = MakeFootprint({{}, {.6f, .6f, 1.f}}, XY(at.position) - origin, at.headingRad, 0.f);
        if (car.Gap(box) > 0.f) out.boxes.push_back(box);
    }

    float station = 0.f, end = 0.f; // along the route
    const auto& nodes = world.road.waypoints;
    for (size_t i = 0; i + 1 < nodes.size() && station < kManoeuvreReachM + 60.f; ++i) {
        const Vec3 a = nodes[i].position, b = nodes[i + 1].position;
        const float length = Length(XY(b) - XY(a));
        if (length < .1f) continue;
        const Vec2 axis = (XY(b) - XY(a)) * (1.f / length), start = XY(a) - origin;
        const auto* link = nodes[i].LinkTo(nodes[i + 1].nodeId);
        const float height = std::min(std::abs(a.z - pose.position.z), std::abs(b.z - pose.position.z));
        // The snapshot's route starts with the part beside the car. The way out may join it a little earlier.
        const float before = i ? 0.f : 15.f;
        // A link against a one-way road has no lanes, so nothing may end there.
        if (link && link->lanes && height < 8.f)
            for (const auto& lane : *link->lanes) {
                if (lane.direction != 1) continue;
                end = station + length;
                out.goals.push_back({start + RightOf(axis) * lane.offsetM - axis * before, axis, length + before,
                                     before - station, (length + before) / kRouteMps});
            }
        station += length;
    }
    for (auto& g : out.goals) g.costSec = (end + g.costSec) / kRouteMps;
    return out;
}

void Manoeuvre::Job::Run() {
    try {
        const size_t solid = problem.boxes.size();
        problem.boxes.insert(problem.boxes.end(), problem.steps.begin(), problem.steps.end());
        path = SearchManoeuvre(problem, &cancel);
        if (!path && climb && !problem.steps.empty() && !cancel) {
            problem.boxes.resize(solid);
            path = SearchManoeuvre(problem, &cancel);
            if (path) path->climbs = true;
        }
    } catch (const std::exception&) {
        path.reset(); // out of memory: the same as finding no way
    }
    done = true;
}

Manoeuvre::Job::~Job() {
    cancel = true;
    if (thread.joinable()) thread.join();
}

void Manoeuvre::Start(const WorldSnapshot& world) {
    state_ = State::Stopping;
    target_ = world.road.target;
    lastMs_ = world.gameMs;
    searches_ = 0;
    failed_ = snagged_ = false;
}

void Manoeuvre::Search(const WorldSnapshot& world, const AxlePhysics& physics, const ManoeuvreSource& source,
                       int blockedGear) {
    state_ = State::Searching;
    ++searches_;
    searchMs_ = world.gameMs;
    searchedAt_ = XY(world.ego.motion.pose.position);
    job_ = std::make_unique<Job>();
    job_->climb = !snagged_;
    job_->problem = BuildManoeuvre(world, source.scenery, physics, blockedGear);
    if (source.worker) {
        try {
            job_->thread = std::thread([job = job_.get()] { job->Run(); });
            return;
        } catch (const std::exception&) {
            job_->done = true; // no thread to be had: no way found
            return;
        }
    }
    job_->Run();
}

size_t Manoeuvre::LegEnd() const {
    size_t end = next_;
    while (end + 1 < path_.size() && path_[end + 1].reverse == path_[next_].reverse) ++end;
    return end;
}

namespace {

struct Tracking {
    float left{};  // to the point, along its heading in the driving direction
    float side{};  // off the arc, + right
    float turn{};  // car's heading minus the arc's
};

Vec2 RearAxle(Vec2 origin, float heading, float axleY) { return origin + HeadingDir(heading) * axleY; }

Tracking Track(const ManoeuvrePoint& to, Vec2 axle, float heading, float axleY) {
    const float gear = to.reverse ? -1.f : 1.f;
    const Vec2 forward = HeadingDir(to.headingRad), d = axle - RearAxle(to.position, to.headingRad, axleY);
    Tracking t;
    const float back = Dot(d, forward); // signed distance along the arc to where the car is
    t.left = -gear * back;
    const float k = to.curvature;
    const float bow = std::abs(k) > 1e-5f ? (1.f - std::cos(k * back)) / k : 0.f; // the arc bends left of its tangent
    t.side = Dot(d, RightOf(forward)) + bow;
    t.turn = WrapAngle(heading - to.headingRad - k * back);
    return t;
}

} // namespace

// Pass the points behind the car. False when it has left the path.
bool Manoeuvre::Advance(const Vehicle& ego, const AxlePhysics& physics) {
    const float axleY = float(physics.vehicle.rearAxleYM), heading = ego.motion.pose.headingRad;
    const Vec2 axle = RearAxle(XY(ego.motion.pose.position), heading, axleY);
    const float speed = Dot(XY(ego.motion.velocityMps), HeadingDir(heading));
    while (next_ < path_.size()) {
        const size_t end = LegEnd();
        const auto t = Track(path_[next_], axle, heading, axleY);
        const bool last = end + 1 == path_.size();
        if (next_ < end ? t.left <= 0.f : last ? t.left <= 1.f : t.left <= .3f && std::abs(speed) < .3f) {
            ++next_;
            continue;
        }
        return std::abs(t.side) < kLostM && std::abs(t.turn) < kLostRad;
    }
    return true;
}

// Drive on along this leg with the car model and stop at its end, or after `stopAfterM`.
CandidateTrajectory Manoeuvre::Rollout(const Vehicle& ego, const AxlePhysics& physics, float steerRate,
                                       float stopAfterM) const {
    const auto& pose = ego.motion.pose;
    const Vec2 fwd = HeadingDir(pose.headingRad), velocity = XY(ego.motion.velocityMps);
    const float lock = float(physics.vehicle.steeringLockRad), axleY = float(physics.vehicle.rearAxleYM);
    const float wheelbase = float(physics.vehicle.wheelbaseM);
    const float pitch = std::clamp(pose.forward.z, -.33f, .33f), grade0 = pitch / std::sqrt(1.f - pitch * pitch);
    const bool reverse = path_[next_].reverse;
    const float gear = reverse ? -1.f : 1.f, cruise = reverse ? kReverseMps : kForwardMps;
    const size_t end = LegEnd();
    const bool last = end + 1 == path_.size();
    AxleState a;
    a.x = pose.position.x;
    a.y = pose.position.y;
    a.headingRad = pose.headingRad;
    a.speedMps = Dot(velocity, fwd);
    a.rightMps = Dot(velocity, RightOf(fwd));
    a.yawRateRadS = ego.motion.angularVelocityRadS.z;
    a.gear = ego.gear;
    a.inertiaRatio = ego.transmissionInertiaRatio;
    a.inertiaSmooth = ego.transmissionAccelSmooth;

    CandidateTrajectory out;
    out.pathId = {.family = PathFamily::Avoid};
    out.profile = reverse ? SpeedProfileKind::ReverseEscape : SpeedProfileKind::Slow;
    out.targetSpeedMps = gear * cruise;
    float steer = std::clamp(ego.steerRad, -lock, lock), distance = 0.f;
    out.samples.push_back({0.f, pose.position, pose.headingRad, float(a.speedMps), 0.f, 0.f, steer});
    size_t next = next_;
    for (int i = 1; i * kStepSec <= kRolloutSec; ++i) {
        const float heading = float(a.headingRad), v = float(a.speedMps);
        const Vec2 axle = RearAxle({float(a.x), float(a.y)}, heading, axleY);
        auto t = Track(path_[next], axle, heading, axleY);
        while (next < end && t.left <= 0.f) t = Track(path_[++next], axle, heading, axleY);
        auto to = path_[next];
        if (last && next == end && t.left <= 0.f) {
            to.curvature = 0.f; // straight on beyond the path
            t = Track(to, axle, heading, axleY);
        }
        const float onLeg = std::max(0.f, t.left) + kManoeuvreStepM * float(end - next);
        // Behind the last point comes free road, so there is no need to stop on it.
        const float left = std::min(last ? 1e6f : onLeg, stopAfterM - distance);
        const float back = .35f * t.side, turn = 1.1f * t.turn;
        const float want = std::clamp(std::atan(to.curvature * wheelbase) + back - gear * turn, -lock, lock);
        steer += std::clamp(want - steer, -steerRate * kStepSec, steerRate * kStepSec);
        // Turn the wheels before moving off, or the car runs wide of the arc.
        const float top = std::abs(want - steer) > .1f && std::abs(v) < 1.f ? .2f : cruise;
        const bool stop = left <= .05f;
        const float wanted = stop ? 0.f : gear * std::min(top, std::sqrt(2.f * kBrakeMps2 * left));
        const float accel = stop ? -v / kStepSec : std::clamp((wanted - v) * 6.f, -8.f, 8.f);
        const float grade = grade0 * Dot(HeadingDir(heading), fwd);
        const auto pedals = ComputePedals(a, physics, grade, kStepSec, {
            .reverse = reverse, .stopTarget = stop, .accelMps2 = accel,
        });
        const Vec2 from{float(a.x), float(a.y)};
        a = SimulateAxles(a, {steer, pedals.gas, pedals.brake, pedals.handbrake, grade}, physics, kStepSec);
        const Vec2 p{float(a.x), float(a.y)};
        distance += std::max(0.f, gear * Dot(p - from, HeadingDir(float(a.headingRad))));
        if (IsSkidding(a)) ++out.skiddingSteps;
        out.samples.push_back({i * kStepSec, {p.x, p.y, pose.position.z + grade0 * Dot(p - XY(pose.position), fwd)},
                               float(a.headingRad), float(a.speedMps), (float(a.speedMps) - v) / kStepSec,
                               std::abs(a.speedMps) > .4 ? float(a.yawRateRadS / a.speedMps) : 0.f, steer, pedals.gas,
                               pedals.brake, distance});
        if (stop && std::abs(a.speedMps) < .05 && i >= 4) break;
    }
    return out;
}

std::optional<DrivingPlan> Manoeuvre::Plan(const WorldSnapshot& world, const WorldPrediction& prediction,
                                           TrajectoryConfig config, const AxlePhysics& physics,
                                           const ManoeuvreSource& source) {
    if (state_ == State::None) return {};
    const auto& ego = world.ego;
    const Vec2 at = XY(ego.motion.pose.position);
    const float speed = ego.motion.SpeedMps();
    const uint32_t since = world.gameMs - lastMs_;
    lastMs_ = world.gameMs;
    auto finish = [&](bool failed) {
        state_ = State::None;
        job_.reset();
        failed_ = failed;
    };
    // Without a selected trajectory the car brakes.
    DrivingPlan plan;
    plan.frame = world.frame;
    plan.gameMs = world.gameMs;
    if (Length(world.road.target - target_) > 15.f || since > 2000) {
        finish(false);
        return {};
    }
    if (state_ == State::Stopping) {
        if (speed > .3f) return plan;
        Search(world, physics, source, 0);
    }
    if (state_ == State::Searching) {
        if (!job_->done || (!source.worker && world.gameMs - searchMs_ < kReplaySearchMs)) return plan;
        if (Length(at - searchedAt_) > 1.f) { // pushed away meanwhile
            state_ = State::Stopping;
            return plan;
        }
        if (!job_->path || job_->path->points.size() < 2) {
            finish(true);
            return {};
        }
        climbs_ = job_->path->climbs;
        path_ = std::move(job_->path->points);
        for (auto& p : path_) p.position = p.position + searchedAt_;
        job_.reset();
        next_ = 1;
        missedM_ = 0.f;
        blockedMs_ = 0;
        state_ = State::Driving;
    }

    // Anything that spoils the path means one new search from here, not another way of driving.
    auto again = [&](int blockedGear) -> std::optional<DrivingPlan> {
        if (searches_ >= kMaxSearches) {
            finish(true);
            return {};
        }
        if (speed > .3f) state_ = State::Stopping;
        else Search(world, physics, source, blockedGear);
        return plan;
    };
    if (!Advance(ego, physics)) return again(0);
    if (next_ >= path_.size()) {
        finish(false);
        return {};
    }
    const bool reverse = path_[next_].reverse;
    const float gear = reverse ? -1.f : 1.f;
    // Something the boxes do not show holds the car.
    if (speed > 1.f || gear * ego.gas < .2f) missedM_ = 0.f;
    else missedM_ += std::max(0.f, 1.5f * std::abs(ego.gas) - speed) * std::min(.25f, since * .001f);
    if (missedM_ > 1.2f) {
        snagged_ |= climbs_;
        return again(int(gear));
    }

    config.hardPredictedCollisions = config.hardParkedVehicles = config.hardStaticObstacles = true;
    // Slow enough to stop for anyone who steps closer.
    config.hardPedMarginM = std::clamp(config.hardPedMarginM, 0.f, .2f);
    config.hardPedUncertaintyScale *= .25f;
    config.hardVehicleMarginM = std::min(config.hardVehicleMarginM, .1f);
    config.hardStaticMarginM = .05f; // the search kept more; the rest is for following the path
    config.stepM = climbs_ ? kClimbM : kStepM;
    config.wProgress = config.wLane = config.wOpposingLane = 0.f;
    config.desiredSpeedMps = kForwardMps;
    auto evaluate = [&](float stopAfterM, bool yield) {
        config.hardPredictedCollisions = yield;
        config.hardPeople = yield;
        std::vector<CandidateTrajectory> one;
        one.push_back(Rollout(ego, physics, config.steerRateRadS, stopAfterM));
        auto driven = EvaluateTrajectories(world, prediction, std::move(one), config);
        driven.gear = reverse ? Gear::Reverse : Gear::Forward;
        return driven;
    };
    auto driven = evaluate(1e6f, true);
    const auto way = driven.candidates.front().feasibility;
    if (way.Feasible()) {
        blockedMs_ = 0;
        return driven;
    }
    auto standing = [&](const auto& actors) {
        return std::any_of(actors.begin(), actors.end(), [&](const auto& a) {
            return a.handle == way.conflictActorHandle && a.motion.SpeedMps() < .3f;
        });
    };
    // Scenery, or someone who stands there and may be waiting for us in turn.
    const bool fixed = (way.violations & kInfeasibleStatic) != 0 ||
                       (way.conflictActorKind == ActorKind::Vehicle ? standing(world.vehicles)
                                                                     : standing(world.pedestrians));
    const auto staying = evaluate(0.f, true);
    const auto& stand = staying.candidates.front().feasibility;
    if (stand.Feasible()) {
        // Go as far as it stays safe to stand.
        auto collision = [](float at) { return at < 0.f ? 1e6f : at; };
        const float first = std::min(collision(way.firstStaticCollisionS), collision(way.firstDynamicCollisionS));
        float safe = 0.f, bad = 0.f;
        for (const auto& s : driven.candidates.front().trajectory.samples)
            if (s.tSec < first) bad = s.distanceM;
        std::optional<DrivingPlan> best;
        for (int tries = 0; tries < 4 && bad - safe > .3f; ++tries) {
            const float middle = .5f * (safe + bad);
            auto shorter = evaluate(middle, true);
            if (shorter.candidates.front().feasibility.Feasible()) safe = middle, best = std::move(shorter);
            else bad = middle;
        }
        if (safe > kClearM) {
            blockedMs_ = 0;
            return best;
        }
    } else if (!fixed && stand.firstDynamicCollisionS >= 0.f) {
        // Already in someone's way: unless they reach us sooner, clearing the road is no worse than standing in it.
        driven = evaluate(1e6f, false);
        const auto& go = driven.candidates.front().feasibility;
        if (go.Feasible() && !go.pedestrianHits && (go.firstDynamicCollisionS < 0.f ||
                              go.firstDynamicCollisionS >= std::min(kGoOnSec, stand.firstDynamicCollisionS))) {
            blockedMs_ = 0;
            return driven;
        }
    }
    if (!blockedMs_) blockedMs_ = std::max(1u, world.gameMs);
    if (world.gameMs - blockedMs_ > (fixed ? kFixedBlockMs : kTrafficBlockMs)) return again(0);
    return plan;
}

} // namespace selfdrive::planning
