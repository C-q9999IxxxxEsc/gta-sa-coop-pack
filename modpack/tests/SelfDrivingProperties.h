#pragma once
// Generated roads, traffic and scenery for the self-driving planner. Contacts are judged with separate
// geometry in double precision, so a mistake in the planner's own collision code cannot hide itself.
#include "Property.h"
#include "planner_runtime.h"
#include "route_projection.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

namespace planner_properties {

namespace p = selfdrive::planning;
using drive::RoadPoint;
constexpr double kPi = 3.14159265358979323846;
constexpr float kLaneM = 5.4f, kRideHeightM = 1.f;

inline float Real(Property& r, float lo, float hi) { return lo + (hi - lo) * r.Pick(0, 10000) * 1e-4f; }
inline double AngleBetween(double a, double b) { return std::abs(std::remainder(a - b, 2 * kPi)); }

// --- Independent geometry ---

struct Rect { double x, y, rightX, rightY, halfX, halfY, bottom, top; };

inline Rect Place(double x, double y, double z, double heading, p::Vec3 lo, p::Vec3 hi) {
    const double rx = std::cos(heading), ry = std::sin(heading), cx = (lo.x + hi.x) / 2, cy = (lo.y + hi.y) / 2;
    return {x + rx * cx - ry * cy, y + ry * cx + rx * cy, rx, ry, (hi.x - lo.x) / 2, (hi.y - lo.y) / 2, z + lo.z, z + hi.z};
}
inline Rect Place(const p::Pose& at, const p::Bounds& b) {
    return Place(at.position.x, at.position.y, at.position.z, at.headingRad, b.min, b.max);
}
inline Rect Place(const p::WorldObject& o) {
    const auto h = o.solids->front().half;
    return Place(o.pose, {{-h.x, -h.y, -h.z}, h});
}
// Negative is the penetration depth.
inline double Gap(const Rect& a, const Rect& b) {
    double best = -1e9;
    for (auto [ux, uy] : {std::pair{a.rightX, a.rightY}, {-a.rightY, a.rightX}, {b.rightX, b.rightY}, {-b.rightY, b.rightX}}) {
        auto reach = [&](const Rect& q) {
            return std::abs(q.rightX * ux + q.rightY * uy) * q.halfX + std::abs(q.rightX * uy - q.rightY * ux) * q.halfY;
        };
        best = std::max(best, std::abs((b.x - a.x) * ux + (b.y - a.y) * uy) - reach(a) - reach(b));
    }
    return best;
}
// Anything lower than this passes under the car.
inline bool Level(const Rect& car, const Rect& solid) { return solid.top > car.bottom + .5 && solid.bottom < car.top - .01; }

// --- Worlds ---

inline void Put(p::Motion& m, float x, float y, float z, float heading, float speed, float slide = 0) {
    const float s = std::sin(heading), c = std::cos(heading);
    m.pose = {{x, y, z}, heading, {c, s, 0}, {-s, c, 0}, {0, 0, 1}};
    m.velocityMps = {-s * speed + c * slide, c * speed + s * slide, 0};
}

inline p::Vehicle Car(int handle, float x, float y, float z, float heading, float speed, bool driver = true) {
    p::Vehicle v;
    v.handle = handle;
    v.profile.modelId = 445;
    v.profile.bounds = p::Bounds{{-1.14f, -2.93f, -.99f}, {1.15f, 2.61f, .87f}};
    v.profile.wheelbaseM = 3.47896f;
    v.profile.steeringLockRad = .523599f;
    v.profile.rearAxleYM = -1.74265f;
    v.hasDriver = driver;
    v.status = 3;
    Put(v.motion, x, y, z, heading, speed);
    return v;
}

inline p::WorldObject Solid(float x, float y, float z, float heading, p::Vec3 half) {
    p::WorldObject o;
    p::Motion m;
    Put(m, x, y, z, heading, 0);
    o.pose = m.pose;
    o.entityType = 4;
    o.collisionEnabled = true;
    o.velocityMps = p::Vec3{};
    o.solids = std::vector<p::SolidPart>{{{}, half, 0}};
    return o;
}

struct Spot { float x, y, z, heading; };

struct World {
    std::vector<RoadPoint> route;
    p::Vehicle ego;
    std::vector<p::Vehicle> cars;
    std::vector<p::Pedestrian> people;
    std::vector<p::WorldObject> solids;
    std::function<void(World&, float dt)> move;
    int lane{};

    // Metres along the route, then metres right of our lane's centre. The model origin rides 1 m up.
    Spot At(float along, float right = 0) const {
        for (size_t i = 0;; ++i) {
            const auto &a = route[i], &b = route[i + 1];
            const float dx = b.x - a.x, dy = b.y - a.y, length = std::hypot(dx, dy);
            if (along > length && i + 2 < route.size()) { along -= length; continue; }
            const float lane0 = a.laneOffset - (a.oppositeLanes ? 0 : a.forwardLanes / 2 * kLaneM);
            const float t = along / length, side = (lane0 + lane * kLaneM + right) / length;
            return {a.x + dx * t + dy * side, a.y + dy * t - dx * side, a.z + (b.z - a.z) * t, std::atan2(-dx, dy)};
        }
    }
    void Start(float right, float turn, float speed) {
        const auto q = At(12, right);
        ego = Car(1, q.x, q.y, q.z + kRideHeightM, q.heading + turn, speed);
    }
    void AddCar(float along, float right, float turn, float speed, bool driver = true) {
        const auto q = At(along, right);
        cars.push_back(Car(10 + int(cars.size()), q.x, q.y, q.z + kRideHeightM, q.heading + turn, speed, driver));
    }
    void AddSolid(float along, float right, float turn, p::Vec3 half) {
        const auto q = At(along, right);
        solids.push_back(Solid(q.x, q.y, q.z + half.z, q.heading + turn, half));
    }
    p::WorldSnapshot Sample(uint32_t ms) const {
        p::WorldSnapshot w;
        w.gameMs = w.elapsedMs = ms;
        w.ego = ego;
        w.vehicles = cars;
        w.pedestrians = people;
        w.objects = solids;
        w.coverage = {100, 60, 60, false};
        selfdrive::BuildLiveRoadAhead(w, route, 1, 1, route.back().x, route.back().y);
        return w;
    }
};

// Ordinary traffic at a constant velocity.
inline void Coast(World& w, float dt) {
    auto step = [dt](p::Motion& m) {
        m.pose.position.x += m.velocityMps.x * dt;
        m.pose.position.y += m.velocityMps.y * dt;
    };
    for (auto& c : w.cars) step(c.motion);
    for (auto& q : w.people) step(q.motion);
}

inline World Road(Property& r, float maxTurn, float maxGrade = 0, int nodes = 5, int minLength = 25, int maxLength = 55) {
    World w;
    RoadPoint at{Real(r, -2500, 2500), Real(r, -2500, 2500), Real(r, 0, 60)};
    at.forwardLanes = uint8_t(r.Input("lanes", r.Pick(1, 3)));
    at.oppositeLanes = uint8_t(r.Input("opposite", r.Pick(0, 2)));
    at.laneOffset = at.oppositeLanes || at.forwardLanes % 2 == 0 ? kLaneM / 2 : 0;
    float heading = Real(r, -3.1f, 3.1f);
    for (int i = 0; i < nodes; ++i) {
        w.route.push_back(at);
        const float length = float(r.Pick(minLength, maxLength));
        at.x -= std::sin(heading) * length;
        at.y += std::cos(heading) * length;
        at.z += Real(r, -maxGrade, maxGrade) * length;
        heading += Real(r, -maxTurn, maxTurn);
    }
    w.lane = r.Pick(0, at.forwardLanes - 1);
    w.Start(Real(r, -.8f, .8f), Real(r, -.15f, .15f), float(r.Input("speed", r.Pick(0, 18))));
    return w;
}

// Anything goes: bends, hills, parked and moving cars, people and scenery, but nothing touching the car.
inline World Mixed(Property& r) {
    World w = Road(r, .1f * r.Pick(0, 8), r.Pick(0, 2) ? 0 : .12f);
    for (int i = r.Input("solids", r.Pick(0, 5)); i--;)
        w.AddSolid(Real(r, 0, 70), Real(r, -7, 7), Real(r, -3, 3), {Real(r, .1f, 2), Real(r, .1f, 2), Real(r, .1f, 1.2f)});
    for (int i = r.Input("cars", r.Pick(0, 4)); i--;) {
        const bool driver = r.Pick(0, 2) > 0;
        w.AddCar(Real(r, 18, 70), Real(r, -6, 6), Real(r, -3, 3), driver ? float(r.Pick(0, 12)) : 0, driver);
    }
    for (int i = r.Input("people", r.Pick(0, 2)); i--;) {
        const auto q = w.At(Real(r, 20, 60), Real(r, -6, 6));
        auto& walker = w.people.emplace_back();
        walker.handle = 50 + i;
        Put(walker.motion, q.x, q.y, q.z + kRideHeightM, Real(r, -3, 3), .1f * r.Pick(0, 20));
    }
    const auto me = Place(w.ego.motion.pose, *w.ego.profile.bounds);
    std::erase_if(w.solids, [&](auto& o) { return Gap(me, Place(o)) < .3; });
    std::erase_if(w.cars, [&](auto& c) { return Gap(me, Place(c.motion.pose, *c.profile.bounds)) < .5; });
    return w;
}

// --- One decision ---

struct Decision {
    p::DrivingPlan plan;
    p::DrivingMode mode;
    const p::EvaluatedTrajectory* Chosen() const { return plan.Output().valid ? plan.Selected() : nullptr; }
};

inline Decision Decide(const World& w, uint32_t ms = 1000) {
    selfdrive::PlannerRuntimeState state;
    (void)selfdrive::StepPlanner(w.ego, [&] { return w.Sample(ms); }, 1, false, selfdrive::MakePlannerConfig(), state, ms, false, false);
    return {std::move(state.plan), state.supervisor.Mode()};
}

inline void SameDecision(Property& r, const char* what, const Decision& a, const Decision& b) {
    r.Check(what, int(a.mode), int(b.mode));
    const auto *x = a.Chosen(), *y = b.Chosen();
    r.Check(what, x != nullptr, y != nullptr);
    if (x) r.Check(what, 1, std::abs(x->score.totalCost - y->score.totalCost) <= .01f);
}

// The clock, the order of the lists and things that cannot be hit must not matter.
inline void Context(Property& r) {
    const World w = Mixed(r);
    const auto plain = Decide(w);
    SameDecision(r, "same-later", plain, Decide(w, 5000000));

    World shuffled = w;
    std::reverse(shuffled.cars.begin(), shuffled.cars.end());
    std::reverse(shuffled.people.begin(), shuffled.people.end());
    std::reverse(shuffled.solids.begin(), shuffled.solids.end());
    SameDecision(r, "same-in-any-order", plain, Decide(shuffled));

    World extra = w;
    const auto ahead = w.At(30), behind = w.At(-90);
    extra.solids.push_back(Solid(ahead.x, ahead.y, ahead.z + 1, ahead.heading, {1, 1, 1}));
    extra.solids.back().collisionEnabled = false;
    extra.solids.push_back(Solid(ahead.x, ahead.y, ahead.z + 9, ahead.heading, {15, 15, .5f}));
    extra.solids.push_back(Solid(behind.x, behind.y, behind.z + 1, 0, {1, 1, 1}));
    SameDecision(r, "same-with-irrelevant-solids", plain, Decide(extra));
}

// The chosen motion keeps clear of scenery everywhere along the way, not only at its samples.
inline void ClearOfScenery(Property& r) {
    const World w = Mixed(r);
    const auto decision = Decide(w);
    const auto* chosen = decision.Chosen();
    if (!chosen) return;
    const auto& samples = chosen->trajectory.samples;
    double worst = 99;
    for (size_t i = 1; i < samples.size(); ++i) {
        const auto &a = samples[i - 1], &b = samples[i];
        for (int k = 0; k <= 40; ++k) {
            const double f = k / 40.;
            const auto car = Place(std::lerp(double(a.position.x), b.position.x, f), std::lerp(double(a.position.y), b.position.y, f),
                                   std::lerp(double(a.position.z), b.position.z, f),
                                   a.headingRad + f * std::remainder(double(b.headingRad) - a.headingRad, 2 * kPi),
                                   w.ego.profile.bounds->min, w.ego.profile.bounds->max);
            for (const auto& o : w.solids)
                if (const auto solid = Place(o); Level(car, solid)) worst = std::min(worst, Gap(car, solid));
        }
    }
    r.Input("gap-mm", int(1000 * worst));
    r.Check("clear-of-scenery", 1, worst > .1); // THREAD keeps the least, 0.12 m
}

// Every candidate starts at the car, moves as fast as it says and respects the controls.
inline void Rollouts(Property& r) {
    const World w = Mixed(r);
    const auto decision = Decide(w);
    for (const auto& c : decision.plan.candidates) {
        const auto& s = c.trajectory.samples;
        r.Input("profile", int(c.trajectory.profile));
        const auto& at = w.ego.motion.pose;
        r.Check("starts-at-the-car", 1, std::hypot(s[0].position.x - at.position.x, s[0].position.y - at.position.y) < .001 &&
                                            AngleBetween(s[0].headingRad, at.headingRad) < 1e-4);
        double travelled = 0;
        for (size_t i = 1; i < s.size(); ++i) {
            const double dt = s[i].tSec - s[i - 1].tSec;
            const double step = std::hypot(s[i].position.x - s[i - 1].position.x, s[i].position.y - s[i - 1].position.y);
            travelled += step;
            r.Check("speed-matches-travel", 1, dt > 0 && std::abs(step / dt - std::abs(s[i].speedMps + s[i - 1].speedMps) / 2) < 1.5);
            r.Check("legal-controls", 1, std::abs(s[i].steerRad) < .5237 && std::abs(s[i].gas) <= 1 && s[i].brake >= 0 &&
                                             s[i].brake <= 1 && !(s[i].gas && s[i].brake > 0));
        }
        r.Check("distance-is-travel", 1, std::abs(travelled - s.back().distanceM) < .05 * (1 + travelled));
        if (c.trajectory.profile == p::SpeedProfileKind::EmergencyStop)
            r.Check("emergency-stop-slows", 1, s.back().speedMps <= std::max(0.f, s[0].speedMps) + .3f);
    }
    if (const auto* chosen = decision.Chosen(); chosen && w.ego.motion.SpeedMps() < .1f) {
        // Anything but a stop must get the car moving.
        const auto kind = chosen->trajectory.profile;
        if (kind != p::SpeedProfileKind::EmergencyStop && kind != p::SpeedProfileKind::ComfortStop)
            r.Check("driving-plan-moves", 1, chosen->trajectory.samples.back().distanceM > .1f);
    }
}

// One more obstacle cannot make a given motion more acceptable.
inline void MoreObstacles(Property& r) {
    World w = Mixed(r);
    const auto config = selfdrive::MakePlannerConfig();
    const auto physics = p::WithVehicleProfile(p::AdmiralAxlePhysics(), w.ego.profile);
    std::vector<p::CandidateTrajectory> motions;
    auto judge = [&] {
        const auto s = w.Sample(1000);
        const auto forecast = p::PredictWorld(s, {}, config.prediction);
        if (motions.empty()) motions = p::GenerateTrajectories(s, forecast, p::GenerateLocalPaths(s, config.path), config.trajectory, physics);
        return p::EvaluateTrajectories(s, forecast, motions, config.trajectory);
    };
    const auto before = judge();
    const bool scenery = r.Pick(0, 1);
    if (scenery) w.AddSolid(Real(r, 17, 60), Real(r, -4, 4), 0, {Real(r, .1f, 2), Real(r, .1f, 2), 1});
    else w.AddCar(Real(r, 17, 60), Real(r, -4, 4), Real(r, -2, 2), float(r.Pick(0, 9)));
    const auto after = judge();
    for (size_t i = 0; i < before.candidates.size(); ++i) {
        const auto &a = before.candidates[i], &b = after.candidates[i];
        r.Input("candidate", int(i));
        r.Check("still-rejected", 0, a.feasibility.violations & ~b.feasibility.violations);
        r.Check("scenery-cost-grows", 1, b.score.staticBufferCost >= a.score.staticBufferCost - 1e-4f);
        if (scenery) r.Check("traffic-cost-unchanged", 1, std::abs(b.score.dynamicRiskCost - a.score.dynamicRiskCost) < 1e-4f);
    }
}

// Paths leave from the car, and their stations, headings and curvature describe the same curve.
inline void Paths(Property& r) {
    const World w = Mixed(r);
    const auto& at = w.ego.motion.pose;
    for (const auto& path : p::GenerateLocalPaths(w.Sample(1000), {})) {
        const auto& q = path.points;
        r.Input("family", int(path.id.family));
        r.Check("path-from-the-car", 1, std::hypot(q[0].position.x - at.position.x, q[0].position.y - at.position.y) < .01 &&
                                            AngleBetween(q[0].headingRad, at.headingRad) < .001);
        if (path.LengthM() < .1f) continue; // a stop right here
        for (size_t i = 1; i < q.size(); ++i) {
            const double ds = q[i].distanceM - q[i - 1].distanceM;
            const double dx = q[i].position.x - q[i - 1].position.x, dy = q[i].position.y - q[i - 1].position.y;
            r.Check("stations-increase", 1, ds > 0);
            r.Check("within-steering-lock", 1, std::abs(q[i].curvaturePerM) < std::tan(.523599) / 3.47896 + .001);
            if (ds < .1) continue;
            const double turn = std::remainder(double(q[i].headingRad) - q[i - 1].headingRad, 2 * kPi);
            r.Check("station-length", 1, std::abs(std::hypot(dx, dy, q[i].position.z - q[i - 1].position.z) - ds) < .03);
            r.Check("heading-follows-path", 1, AngleBetween(std::atan2(-dx, dy), q[i - 1].headingRad + turn / 2) < .02);
            r.Check("curvature-is-turn-rate", 1, std::abs(turn / ds - (q[i].curvaturePerM + q[i - 1].curvaturePerM) / 2) < .02);
        }
    }
}

// Forecasts move at the speed they claim and never get more certain with time.
inline void Forecasts(Property& r) {
    const World w = Mixed(r);
    for (const auto& actor : p::PredictWorld(w.Sample(1000), {}, {}).actors) {
        const auto& s = actor.modes[0].samples;
        r.Input("flags", actor.modes[0].flags);
        for (size_t i = 1; i < s.size(); ++i) {
            const double v = std::hypot(s[i].position.x - s[i - 1].position.x, s[i].position.y - s[i - 1].position.y) / (s[i].tSec - s[i - 1].tSec);
            r.Check("forecast-speed", 1, v <= std::max(s[i].speedMps, s[i - 1].speedMps) + .1);
            r.Check("no-sudden-speed", 1, s[i].speedMps <= s[0].speedMps + .6f);
            r.Check("doubt-grows", 1, s[i].sigmaLongM >= s[i - 1].sigmaLongM && s[i].sigmaLatM >= s[i - 1].sigmaLatM);
        }
    }
}

// Knocked off the plan or left with an old one, the follower still gives legal, sensible pedals.
inline void Follower(Property& r) {
    const World w = Mixed(r);
    const auto decision = Decide(w);
    auto ego = w.ego;
    const auto at = ego.motion.pose;
    const float aside = Real(r, -1.5f, 1.5f);
    Put(ego.motion, at.position.x + aside * at.right.x, at.position.y + aside * at.right.y, at.position.z,
        at.headingRad + Real(r, -.4f, .4f), Real(r, -3, 25));
    p::FollowState before;
    before.initialized = true;
    before.lastGameMs = 1000;
    before.prevSteerRad = Real(r, -.5f, .5f);
    const int wait = r.Input("wait-ms", r.Pick(1, 3000));
    const auto plan = decision.plan.Output();
    const auto f = p::FollowPlan(ego, plan, 1000 + wait, Real(r, -.3f, .3f), before);
    const auto& c = f.control;
    r.Check("legal-command", 1, std::abs(c.steerRad) < .5237 && std::abs(c.gas) <= 1 && c.brake >= 0 && c.brake <= 1 && !(c.gas && c.brake > 0));
    if (f.planExpired) r.Check("old-plan-brakes", 1, c.gas == 0 && c.brake > 0);
    else {
        r.Check("right-gear", 1, plan.gear == p::Gear::Forward ? c.gas >= 0 : c.gas <= 0);
        r.Check("steering-rate", 1, std::abs(c.steerRad - before.prevSteerRad) <= 7.5 * std::clamp(wait * .001, .005, .25) + 1e-4);
    }
}

// --- Whole drives on the shipped StepPlanner ---

struct Trip {
    double gap = 99; // smallest to anything solid
    bool arrived{};
    bool frontal{}; // ran into scenery with the front, faster than it moved
};

inline Trip Drive(Property& r, World w, bool hurry, float seconds, bool stopOnContact = true) {
    constexpr float dt = .04f;
    Trip trip;
    const auto config = selfdrive::MakePlannerConfig({}, hurry);
    const auto physics = p::WithVehicleProfile(p::AdmiralAxlePhysics(), w.ego.profile);
    selfdrive::PlannerRuntimeState state;
    p::AxleState car;
    const auto start = w.ego.motion;
    car.x = start.pose.position.x;
    car.y = start.pose.position.y;
    car.headingRad = start.pose.headingRad;
    car.speedMps = start.SpeedMps();
    for (int i = 0; i * dt < seconds; ++i) {
        const uint32_t ms = 1000 + 40 * i;
        const auto c = selfdrive::StepPlanner(w.ego, [&] { return w.Sample(ms); }, 1, hurry, config, state, ms, false, false).control;
        r.Check("legal-command", 1, std::abs(c.steerRad) < .5237 && std::abs(c.gas) <= 1 && c.brake >= 0 && c.brake <= 1);
        car = p::SimulateAxles(car, c, physics, dt);
        if (w.move) w.move(w, dt);
        const float x = float(car.x), y = float(car.y);
        const auto road = p::ProjectRoute({x, y, w.ego.motion.pose.position.z}, w.route.size(), [&](size_t k) { return w.route[k]; });
        Put(w.ego.motion, x, y, road ? road->projected.z + kRideHeightM : w.ego.motion.pose.position.z, float(car.headingRad),
            float(car.speedMps), float(car.rightMps));
        w.ego.motion.angularVelocityRadS.z = float(car.yawRateRadS);
        w.ego.steerRad = float(c.steerRad);
        w.ego.gas = float(c.gas);
        w.ego.brake = float(c.brake);
        w.ego.gear = car.gear;
        const auto me = Place(w.ego.motion.pose, *w.ego.profile.bounds);
        for (const auto& o : w.solids)
            if (const auto solid = Place(o); Level(me, solid)) {
                const double gap = Gap(me, solid), dx = solid.x - me.x, dy = solid.y - me.y;
                trip.gap = std::min(trip.gap, gap);
                trip.frontal |= gap < -.05 && dy * me.rightX - dx * me.rightY > me.halfY / 2 &&
                                car.speedMps > std::hypot(o.velocityMps->x, o.velocityMps->y);
            }
        for (const auto& v : w.cars) trip.gap = std::min(trip.gap, Gap(me, Place(v.motion.pose, *v.profile.bounds)));
        r.Input("ms", int(ms) - 1000);
        r.Input("gap-mm", int(1000 * trip.gap));
        if (trip.gap < -.05 && stopOnContact) break;
        if (std::hypot(x - w.route.back().x, y - w.route.back().y) < 18.f) {
            trip.arrived = true;
            break;
        }
    }
    return trip;
}

// Ways that leave room to drive: arrive without touching anything.
inline void Journey(Property& r) {
    const bool hurry = r.Input("hurry", r.Pick(0, 1));
    const int kind = r.Input("kind", r.Pick(0, 6));
    World w = kind == 0 ? Road(r, 1.5f, 0, 4, 40, 60) : Road(r, .25f, kind == 1 ? .15f : 0, 4, 30, 50);
    const float at = Real(r, 45, 65);
    switch (kind) {
    case 2: // an obstacle in our lane
        w.AddSolid(at, Real(r, -1, 1), Real(r, -.6f, .6f), {Real(r, .2f, 1.3f), Real(r, .2f, 2.5f), .8f});
        break;
    case 3: { // a wall with one opening
        const float open = Real(r, 3.6f, 6), shift = Real(r, -2, 2);
        for (int side : {-1, 1}) w.AddSolid(at, shift + side * (open / 2 + 10), 0, {10, .2f, 1});
        break;
    }
    case 4: // badly parked cars
        for (int i = 0; i < 2; ++i) w.AddCar(at + 25 * i, Real(r, -2, 2), Real(r, -.5f, .5f), 0, false);
        break;
    case 5: // clutter
        for (int i = r.Pick(3, 9); i--;)
            w.AddSolid(Real(r, 32, 110), Real(r, -9, 9), Real(r, -1.5f, 1.5f), {Real(r, .1f, 1), Real(r, .1f, 1), .8f});
        break;
    case 6: { // a car ahead stops for a while
        auto along = std::make_shared<float>(at), clock = std::make_shared<float>();
        const float cruise = float(r.Pick(5, 12)), stop = Real(r, .5f, 2);
        w.AddCar(at, 0, 0, cruise);
        w.move = [=](World& s, float dt) {
            *clock += dt;
            const float now = *clock, v = now < stop ? cruise : std::max(now < stop + 5 ? cruise - 4 * (now - stop) : 3 * (now - stop - 5), 0.f);
            *along += std::min(v, cruise) * dt;
            // Average the lane centre, which jumps sideways where two links meet at an angle.
            const auto a = s.At(*along - 4), b = s.At(*along), c = s.At(*along + 4);
            Put(s.cars[0].motion, (a.x + b.x + c.x) / 3, (a.y + b.y + c.y) / 3, b.z + kRideHeightM, std::atan2(-(c.x - a.x), c.y - a.y), std::min(v, cruise));
        };
        break;
    }
    }
    const auto trip = Drive(r, w, hurry, 40);
    r.Check("no-contact", 1, trip.gap > -.05);
    r.Check("arrives", 1, trip.arrived);
}

// --- Worlds that broke the planner before. BoxedIn still runs as an expected failure in test_planner_properties.py ---

// Low solids on hilly streets. The height of a long path must follow the road, not cut across a crest or a dip.
inline void HillScenery(Property& r) {
    World w = Road(r, .25f, .22f, 6, 15, 60);
    for (float at : {45.f, 80.f, 115.f}) w.AddSolid(at + Real(r, 0, 15), Real(r, -1, 1), Real(r, -1, 1), {Real(r, .3f, 1.2f), Real(r, .3f, 1), Real(r, .3f, .5f)});
    r.Check("no-contact", 1, Drive(r, w, false, 30).gap > -.05);
}

// Loose things drift to and fro across the lane, or slide across it and slow down. They may run into us.
inline void MovingScenery(Property& r) {
    World w = Road(r, .2f);
    const bool slides = r.Input("slides", r.Pick(0, 1));
    w.AddSolid(Real(r, 45, 80), 0, 0, {Real(r, .3f, 1.3f), Real(r, .3f, 2), .8f});
    const auto home = w.solids[0].pose;
    const float speed = .1f * r.Input("dm-per-s", slides ? r.Pick(20, 80) : r.Pick(3, 12));
    const float side = r.Pick(0, 1) ? 1.f : -1.f, start = Real(r, 0, 1), out = Real(r, 3, 12), friction = Real(r, 1, 4);
    auto clock = std::make_shared<float>();
    w.move = [=](World& s, float dt) {
        *clock += dt;
        float at, v;
        if (slides) {
            const float t = std::clamp(*clock - start, 0.f, speed / friction);
            at = side * (speed * t - friction * t * t / 2 - out);
            v = t > 0 ? side * (speed - friction * t) : 0;
        } else {
            const float phase = std::fmod(*clock * speed, 4.f);
            at = phase < 2 ? phase - 1 : 3 - phase;
            v = phase < 2 ? speed : -speed;
        }
        auto& o = s.solids[0];
        o.pose.position.x = home.position.x + at * home.right.x;
        o.pose.position.y = home.position.y + at * home.right.y;
        o.velocityMps = p::Vec3{v * home.right.x, v * home.right.y, 0};
    };
    r.Check("no-frontal-contact", 1, !Drive(r, w, false, 30).frontal);
}

// Cars cross our road at a constant speed. Their boxes are only compared every 0.1 s of a rollout.
inline void CrossingTraffic(Property& r) {
    World w = Road(r, .3f, 0, 6);
    const auto q = w.At(Real(r, 40, 90));
    const float speed = float(r.Input("other", r.Pick(4, 14))), side = r.Pick(0, 1) ? 1.f : -1.f, first = Real(r, 5, 60);
    for (int i = 0; i < 3; ++i) {
        const float d = -side * (first + 4 * i * speed);
        w.cars.push_back(Car(10 + i, q.x + std::cos(q.heading) * d, q.y + std::sin(q.heading) * d, q.z + kRideHeightM,
                             q.heading - side * float(kPi) / 2, speed));
    }
    w.move = Coast;
    r.Check("no-contact", 1, Drive(r, w, false, 30).gap > -.05);
}

// Parked cars close in front and behind. Pushing one aside is allowed, waiting for ever is not.
inline void BoxedIn(Property& r) {
    World w = Road(r, .2f);
    w.Start(0, 0, 0);
    const float gap = .01f * r.Input("room-cm", r.Pick(10, 130));
    for (float along : {12 + 5.54f + gap, 12 - 5.54f - gap}) w.AddCar(along, 0, 0, 0, false);
    r.Check("gets-out", 1, Drive(r, w, false, 45, false).arrived);
}

// To the right of the road with a post in front, closer than the 40 m at which the GPS plans a new route.
inline void BesideTheRoute(Property& r) {
    World w = Road(r, .1f, 0, 7);
    w.Start(float(r.Input("right", r.Pick(32, 38))), 0, 0);
    const auto& at = w.ego.motion.pose;
    w.solids.push_back(Solid(at.position.x + 7 * at.forward.x, at.position.y + 7 * at.forward.y, at.position.z, at.headingRad, {.4f, .4f, .8f}));
    r.Check("arrives", 1, Drive(r, w, false, 70).arrived);
}

} // namespace planner_properties
