// C ABI to the actual in-game planner. No property decisions here. Never
// retain a Blood slice: each worker owns one session for the duration of a seed.
#include "blood_driver.h"
#include "planner_runtime.h"
#include "route_projection.h"
#include <cmath>
#include <span>

namespace {
namespace p = selfdrive::planning;
struct Body {
    float x, y, z, heading, vx, vy, spin, hx, hy, hz;
    int handle, disabled;
};
struct Tick { double steer, gas, brake, speed; };
static_assert(sizeof(Body) == 48 && offsetof(Body, handle) == 40 && sizeof(Tick) == 32 && sizeof(p::Vec3) == 12);

p::Motion Motion(const Body& q) {
    const float s = std::sin(q.heading), c = std::cos(q.heading);
    return {{{q.x, q.y, q.z}, q.heading, {c, s, 0}, {-s, c, 0}, {0, 0, 1}}, {q.vx, q.vy, 0}, {0, 0, q.spin}};
}

p::Vehicle Car(const Body& q) {
    p::Vehicle v;
    v.handle = q.handle;
    v.profile.modelId = 445;
    v.profile.bounds = p::Bounds{{-1.14f, -2.93f, -.99f}, {1.15f, 2.61f, .87f}};
    v.profile.wheelbaseM = 3.47896f;
    v.profile.steeringLockRad = .523599f;
    v.profile.rearAxleYM = -1.74265f;
    v.hasDriver = !q.disabled;
    v.status = 3;
    v.motion = Motion(q);
    return v;
}

struct Session {
    std::vector<drive::RoadPoint> route;
    p::WorldSnapshot world;
    selfdrive::PlannerRuntimeState state;
    selfdrive::PlannerConfig config;
    p::AxlePhysics physics;
    p::AxleState car;
    Body initial{};
    std::vector<p::CandidateTrajectory> motions;
    bool hurry{};

    p::WorldSnapshot Sample(unsigned ms = 1000) const {
        auto w = world;
        w.gameMs = w.elapsedMs = ms;
        selfdrive::BuildLiveRoadAhead(w, route, 1, 1, route.back().x, route.back().y);
        return w;
    }
    auto Plan(unsigned ms) {
        return selfdrive::StepPlanner(world.ego, [&] { return Sample(ms); }, 1, hurry, config, state, ms, false, false);
    }
};
thread_local Session* active;
}

void RunTrial(void (*test)(unsigned), unsigned seed) {
    Session s;
    active = &s;
    test(seed);
    active = nullptr;
}

extern "C" void lab_open(const p::Vec3* nodes, size_t count, int lanes, int opposite, const Body* ego, int hurry) {
    auto& s = *active;
    s.route.clear();
    for (auto v : std::span(nodes, count)) {
        s.route.push_back({v.x, v.y, v.z, opposite || lanes % 2 == 0 ? 2.7f : 0.f, uint8_t(lanes), uint8_t(opposite)});
    }
    s.hurry = hurry;
    s.world.coverage = {100, 60, 60, false};
    s.initial = *ego;
    s.state = {}; // a second drive of the same world starts afresh
    s.car = {};
    s.world.ego = Car(*ego);
    s.config = selfdrive::MakePlannerConfig({}, hurry);
    s.physics = p::WithVehicleProfile(p::AdmiralAxlePhysics(), s.world.ego.profile);
    s.car.x = ego->x;
    s.car.y = ego->y;
    s.car.headingRad = ego->heading;
    s.car.speedMps = s.world.ego.motion.SpeedMps();
}

extern "C" void lab_scene(const Body* cars, size_t nc, const Body* people, size_t np, const Body* solids, size_t ns) {
    auto& w = active->world;
    w.vehicles.clear();
    for (auto& q : std::span(cars, nc)) w.vehicles.push_back(Car(q));
    w.pedestrians.resize(np);
    for (size_t i = 0; i < np; ++i) {
        w.pedestrians[i].handle = people[i].handle;
        w.pedestrians[i].motion = Motion(people[i]);
    }
    w.objects.resize(ns);
    for (size_t i = 0; i < ns; ++i) {
        auto& o = w.objects[i];
        const auto& q = solids[i];
        o.pose = Motion(q).pose;
        o.entityType = 4;
        o.collisionEnabled = !q.disabled;
        o.velocityMps = p::Vec3{q.vx, q.vy, 0};
        if (!o.solids) o.solids.emplace(1);
        o.solids->front() = {{}, {q.hx, q.hy, q.hz}, 0};
    }
}

static void Move(const p::ControlInput& c, float dt, Body* q, Tick* out) {
    auto& s = *active;
    auto& ego = s.world.ego;
    auto& car = s.car;
    car = p::SimulateAxles(car, c, s.physics, dt);
    *out = {c.steerRad, c.gas, c.brake, car.speedMps};
    q->x = float(car.x);
    q->y = float(car.y);
    const auto road = p::ProjectRoute({q->x, q->y, q->z}, s.route.size(), [&](size_t i) { return s.route[i]; });
    if (road) q->z = road->projected.z + 1.f;
    q->heading = float(car.headingRad);
    q->spin = float(car.yawRateRadS);
    const float sn = std::sin(q->heading), cs = std::cos(q->heading);
    q->vx = -sn * float(car.speedMps) + cs * float(car.rightMps);
    q->vy = cs * float(car.speedMps) + sn * float(car.rightMps);
    ego.motion = Motion(*q);
    ego.steerRad = float(c.steerRad);
    ego.gas = float(c.gas);
    ego.brake = float(c.brake);
    ego.gear = car.gear;
}

extern "C" void lab_step(unsigned ms, float dt, Body* q, Tick* out) { Move(active->Plan(ms).control, dt, q, out); }

extern "C" void lab_steer(float dt, double wheel, double gas, double brake, Body* q, Tick* out) {
    p::ControlInput c;
    c.steerRad = wheel;
    c.gas = gas;
    c.brake = brake;
    Move(c, dt, q, out);
}

struct Decision { int mode, chosen; float cost; };
struct Command { double steer, gas, brake; int expired, forward; };
static_assert(sizeof(Decision) == 12 && sizeof(Command) == 32);
extern "C" {
void lab_clear(const p::TrajectorySample*, size_t, const Body*, size_t);
void lab_trajectory(const Body*, int, int, const p::TrajectorySample*, size_t);
void lab_path(const Body*, int, const p::PathPoint*, size_t);
void lab_forecast(int, const p::PredictedPose*, size_t);
void lab_scores(int, int, unsigned, unsigned, float, float, float, float);

void lab_decide(unsigned ms, Decision* result) {
    auto& s = *active;
    // These are independent observations, not ticks of the same drive.
    selfdrive::PlannerRuntimeState fresh;
    (void)selfdrive::StepPlanner(s.world.ego, [&] { return s.Sample(ms); }, 1, false, s.config, fresh, ms, false, false);
    auto& plan = s.state.plan = std::move(fresh.plan);
    const auto* chosen = plan.Output().valid ? plan.Selected() : nullptr;
    *result = {int(fresh.supervisor.Mode()), chosen != nullptr, chosen ? chosen->score.totalCost : 0.f};
}

void lab_chosen(const Body* solids, size_t count) {
    const auto& xs = active->state.plan.Selected()->trajectory.samples;
    lab_clear(xs.data(), xs.size(), solids, count);
}

void lab_rollouts() {
    const auto& plan = active->state.plan;
    const auto* chosen = plan.Output().valid ? plan.Selected() : nullptr;
    for (const auto& c : plan.candidates) {
        const auto& xs = c.trajectory.samples;
        lab_trajectory(&active->initial, int(c.trajectory.profile), &c == chosen, xs.data(), xs.size());
    }
}

void lab_paths() {
    for (const auto& path : p::GenerateLocalPaths(active->Sample(), {}))
        lab_path(&active->initial, int(path.id.family), path.points.data(), path.points.size());
}

void lab_forecasts() {
    for (const auto& actor : p::PredictWorld(active->Sample(), {}, {}).actors) {
        const auto& mode = actor.modes.at(0);
        lab_forecast(mode.flags, mode.samples.data(), mode.samples.size());
    }
}

void lab_baseline() {
    auto& s = *active;
    const auto w = s.Sample();
    const auto forecast = p::PredictWorld(w, {}, s.config.prediction);
    s.motions = p::GenerateTrajectories(w, forecast, p::GenerateLocalPaths(w, s.config.path), s.config.trajectory, s.physics);
    s.state.plan = p::EvaluateTrajectories(w, forecast, s.motions, s.config.trajectory);
}

void lab_compare(int scenery) {
    auto& s = *active;
    const auto w = s.Sample();
    const auto after = p::EvaluateTrajectories(w, p::PredictWorld(w, {}, s.config.prediction), std::move(s.motions), s.config.trajectory);
    for (size_t i = 0; i < s.state.plan.candidates.size(); ++i) {
        const auto& a = s.state.plan.candidates[i];
        const auto& b = after.candidates.at(i);
        lab_scores(int(i), scenery, a.feasibility.violations, b.feasibility.violations, a.score.staticBufferCost,
                   b.score.staticBufferCost, a.score.dynamicRiskCost, b.score.dynamicRiskCost);
    }
}

void lab_follow(const Body* ego, float previous, int wait, float bias, Command* result) {
    p::FollowState before;
    before.initialized = true;
    before.lastGameMs = 1000;
    before.prevSteerRad = previous;
    const auto plan = active->state.plan.Output();
    const auto f = p::FollowPlan(Car(*ego), plan, 1000 + wait, bias, before);
    *result = {f.control.steerRad, f.control.gas, f.control.brake, f.planExpired, plan.gear == p::Gear::Forward};
}
}
