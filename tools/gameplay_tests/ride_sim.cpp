// Offline native 32-bit closed-loop driving simulator on recorded GTA SA runs.
// Runs PredictWorld -> DrivingSupervisor -> FollowPlan -> V2 SimulateAxles against
// global deduplicated static solids and either raw or yielding log-replay traffic.
#include "path_geometry.h"
#include "ride_planner.h"
#include "route_projection.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
using namespace selfdrive::planning;

constexpr float kPi = 3.14159265358979323846f;

float WrapAngle(float a) {
    while (a > kPi) a -= 2.f * kPi;
    while (a < -kPi) a += 2.f * kPi;
    return a;
}

Vec2 XY(Vec3 p) { return {p.x, p.y}; }
float Dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
float Length(Vec2 v) { return std::hypot(v.x, v.y); }
Vec2 HeadingDir(float h) { return {-std::sin(h), std::cos(h)}; }
Vec2 RightOf(Vec2 f) { return {f.y, -f.x}; }

struct Box2D {
    Vec2 center, right, forward, half;
    float bottom{}, top{};
    float pass{}; // a car whose bottom is higher drives over it
};

// Flat views of the recorded schedule for simulator/clock.blood. The native
// side keeps ownership of the full routes, handling data and planner state.
struct RouteEvent { uint32_t index, revision; Vec2 target; };
struct Options { float fixed, radius; uint32_t live, incident, last; };
struct Cursor {
    uint32_t next{}, route{}, settings{}, interval{}, elapsed{};
    float time{}, dt{};
    uint32_t hi{}, lo{};
    float fraction{};
    uint32_t arrived{};
    float arrival{-1.f};
    uint32_t done{};
};
static_assert(sizeof(Box2D) == 44 && sizeof(RouteEvent) == 16 && sizeof(Options) == 20 && sizeof(Cursor) == 52);
extern "C" {
void ride_tick(const Options*, const uint32_t*, size_t, const float*, size_t, const RouteEvent*, size_t,
               const uint32_t*, size_t, uint32_t, float, float, double, Cursor*);
float ride_gap(const Box2D*, const Box2D*);
float ride_static(const Box2D*, const Box2D*, size_t, float);
uint32_t ride_queued(const Box2D*, const Box2D*);
float ride_yield(const Box2D*, const Box2D*, double, float, float, uint32_t, float, float);
}

Bounds DefaultEgoBounds() { return {{-1.14f, -2.93f, -0.99f}, {1.15f, 2.61f, 0.87f}}; }

SolidPart BoundsToPart(const Bounds& b) {
    return {{0.5f * (b.min.x + b.max.x), 0.5f * (b.min.y + b.max.y),
             0.5f * (b.min.z + b.max.z)},
            {0.5f * (b.max.x - b.min.x), 0.5f * (b.max.y - b.min.y),
             0.5f * (b.max.z - b.min.z)},
            0.f};
}

Box2D MakeFootprint(const SolidPart& part, Vec2 pos, float headingRad, float z) {
    float c = std::cos(headingRad), s = std::sin(headingRad);
    Vec2 right{c, s}, forward{-s, c};
    Vec2 center{pos.x + right.x * part.center.x + forward.x * part.center.y,
                pos.y + right.y * part.center.x + forward.y * part.center.y};
    return {center, right, forward, {part.half.x, part.half.y},
            z + part.center.z - part.half.z, z + part.center.z + part.half.z,
            z + part.center.z + part.half.z - kStepHeightM};
}

template<class T> void Write(const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    std::fwrite(&v, sizeof(T), 1, stdout);
}

struct RecordedFrame {
    uint32_t frame{};
    uint32_t gameMs{};
    uint32_t elapsedMs{};
    Coverage coverage;
    std::vector<Vehicle> vehicles;
    std::vector<Pedestrian> pedestrians;
};

struct PrebuiltStatic {
    WorldObject obj;
    std::vector<Box2D> worldBoxes;
    float boundR{};
};

PrebuiltStatic BuildStatic(WorldObject obj) {
    PrebuiltStatic ps;
    ps.obj = std::move(obj);
    const auto& pose = ps.obj.pose;
    auto addPart = [&](const SolidPart& part) {
        auto [c,pr,pf,half,bottom,top] = geometry::Upright(pose,part,{});
        ps.worldBoxes.push_back({c, pr, pf, half, bottom, top, PassHeight(part,top,kClimbM)});
        float d = std::hypot(c.x - pose.position.x, c.y - pose.position.y) + half.x + half.y;
        ps.boundR = std::max(ps.boundR, d);
    };

    // An extracted model with no upright parts is usually a road surface.
    // Only missing collision data warrants a model-wide box.
    if (ps.obj.solids) {
        for (const auto& sp : *ps.obj.solids) addPart(sp);
    } else if (ps.obj.model.bounds) {
        addPart(BoundsToPart(*ps.obj.model.bounds));
    }
    return ps;
}

struct RecordedRoute {
    uint32_t index, revision;
    Vec2 target;
    float reach;
    std::vector<Waypoint> nodes;
};

struct RouteProjection {
    RoadAhead road;
    float segSlope{};
    Vec2 segDir{0.f, 1.f};
};

RouteProjection ProjectFullRoute(const RecordedRoute& route, Vec3 egoPos, size_t maxWaypoints) {
    RouteProjection out;
    const auto& fullNodes = route.nodes;
    out.road.routeVersion = out.road.revision = route.revision;
    out.road.target = route.target;
    out.road.reach = route.reach;
    auto best = ProjectRoute(egoPos, fullNodes.size(), [&](size_t i) { return fullNodes[i].position; });
    if (best) {
        size_t sIdx = best->segmentIndex;
        Vec3 a = fullNodes[sIdx].position;
        Vec3 b = fullNodes[sIdx + 1].position;
        float len = std::max(0.01f, std::hypot(b.x - a.x, b.y - a.y));
        out.segDir = {(b.x - a.x) / len, (b.y - a.y) / len};
        out.segSlope = std::clamp((b.z - a.z) / len, -0.35f, 0.35f);

        size_t endWp = std::min(fullNodes.size(), sIdx + maxWaypoints + 1);
        out.road.waypoints.assign(fullNodes.begin() + static_cast<ptrdiff_t>(sIdx),
                                  fullNodes.begin() + static_cast<ptrdiff_t>(endWp));
        out.road.truncated = endWp < fullNodes.size() || route.reach < .999f;
        out.road.match = best;

        float rem = std::hypot(fullNodes[sIdx + 1].position.x - best->projected.x,
                               fullNodes[sIdx + 1].position.y - best->projected.y);
        for (size_t j = sIdx + 1; j + 1 < endWp; ++j) {
            rem += std::hypot(fullNodes[j + 1].position.x - fullNodes[j].position.x,
                              fullNodes[j + 1].position.y - fullNodes[j].position.y);
        }
        out.road.availableM = rem;
    }
    return out;
}

Vehicle InterpVehicle(const Vehicle& a, const Vehicle& b, float f) {
    Vehicle out = (f < 0.5f) ? a : b;
    out.motion.pose.position = {
        a.motion.pose.position.x + f * (b.motion.pose.position.x - a.motion.pose.position.x),
        a.motion.pose.position.y + f * (b.motion.pose.position.y - a.motion.pose.position.y),
        a.motion.pose.position.z + f * (b.motion.pose.position.z - a.motion.pose.position.z),
    };
    float h = WrapAngle(a.motion.pose.headingRad + f * WrapAngle(b.motion.pose.headingRad - a.motion.pose.headingRad));
    out.motion.pose.headingRad = h;
    float c = std::cos(h), s = std::sin(h);
    out.motion.pose.right = {c, s, 0.f};
    out.motion.pose.forward = {-s, c, 0.f};
    out.motion.pose.up = {0.f, 0.f, 1.f};
    out.motion.velocityMps = {
        a.motion.velocityMps.x + f * (b.motion.velocityMps.x - a.motion.velocityMps.x),
        a.motion.velocityMps.y + f * (b.motion.velocityMps.y - a.motion.velocityMps.y),
        a.motion.velocityMps.z + f * (b.motion.velocityMps.z - a.motion.velocityMps.z),
    };
    out.steerRad = a.steerRad + f * (b.steerRad - a.steerRad);
    return out;
}

Pedestrian InterpPed(const Pedestrian& a, const Pedestrian& b, float f) {
    Pedestrian out = (f < 0.5f) ? a : b;
    out.motion.pose.position = {
        a.motion.pose.position.x + f * (b.motion.pose.position.x - a.motion.pose.position.x),
        a.motion.pose.position.y + f * (b.motion.pose.position.y - a.motion.pose.position.y),
        a.motion.pose.position.z + f * (b.motion.pose.position.z - a.motion.pose.position.z),
    };
    float h = WrapAngle(a.motion.pose.headingRad + f * WrapAngle(b.motion.pose.headingRad - a.motion.pose.headingRad));
    out.motion.pose.headingRad = h;
    out.motion.velocityMps = {
        a.motion.velocityMps.x + f * (b.motion.velocityMps.x - a.motion.velocityMps.x),
        a.motion.velocityMps.y + f * (b.motion.velocityMps.y - a.motion.velocityMps.y),
        a.motion.velocityMps.z + f * (b.motion.velocityMps.z - a.motion.velocityMps.z),
    };
    return out;
}

// Use the nearest observation for unmatched handles. Iterating only the
// earlier frame used to drop births even at the exact recorded timestamp.
template<class T, class Interpolate>
std::vector<T> ActorsAt(const std::vector<T>& lo, const std::vector<T>& hi,
                        float fraction, float span, Interpolate interpolate) {
    bool later = fraction >= .5f;
    std::vector<T> result = later ? hi : lo;
    if (span <= 0.f || span > .30f) return result;
    std::unordered_map<int32_t, const T*> other;
    for (const auto& actor : later ? lo : hi) other[actor.handle] = &actor;
    for (auto& actor : result) {
        auto it = other.find(actor.handle);
        if (it == other.end()) continue;
        actor = later ? interpolate(*it->second, actor, fraction) : interpolate(actor, *it->second, fraction);
    }
    return result;
}

struct VehicleTrack {
    std::vector<float> times;
    std::vector<const Vehicle*> samples;

    std::optional<Vehicle> At(float tSec) const {
        if (times.empty() || tSec < times.front() - 0.05f || tSec > times.back() + 0.05f) return {};
        if (tSec <= times.front()) return *samples.front();
        if (tSec >= times.back()) return *samples.back();
        auto it = std::lower_bound(times.begin(), times.end(), tSec);
        size_t idx = static_cast<size_t>(it - times.begin());
        if (idx == 0) return *samples[0];
        float t0 = times[idx - 1], t1 = times[idx];
        if (t1 - t0 > 0.35f) return {}; // actor left & re-entered recording range
        float f = (t1 > t0) ? (tSec - t0) / (t1 - t0) : 0.f;
        return InterpVehicle(*samples[idx - 1], *samples[idx], f);
    }
};

struct ReactiveState {
    float trackTimeSec{};
    float speedScale = 1.f;
    bool initialized{};
    bool queued{};
};

struct DisplayActor {
    int32_t model, handle;
    Vec3 position;
    float heading;
    Vec2 velocity;
};

struct StepOutput {
    float tSec{}, x{}, y{}, z{}, headingRad{}, speedMps{}, steerRad{}, gas{}, brake{};
    uint8_t handbrake{}, planStatus{}, selectedProfile{}, selectedFamily{}, collisionFlags{};
    float trackingErrM{}, disturbanceEstMps2{}, minStaticGapM{}, minDynGapM{}, planUs{}, followUs{};
    std::vector<Vec3> planPts; // x, y, heading
    std::vector<DisplayActor> vehicles, pedestrians;
    uint32_t segment{}, violations{}, routeIndex{};
    bool roadMatched{};
    float laneOffsetM{}; // from the nearest forward lane centre, + right
};

void RunSimulation(RideReader in) {
    if (in.Get<uint32_t>() != 5) throw std::runtime_error("unsupported sim packet version");
    const uint8_t flags = in.Get<uint8_t>(); // 1 = incident, 2 = GTA narrows the player's steering
    const bool incident = (flags & 1) != 0, steeringCut = (flags & 2) != 0;
    uint8_t predModelRaw = in.Get<uint8_t>();
    uint8_t trafficMode = in.Get<uint8_t>(); // 0 = raw, 1 = yielding
    const uint32_t replanMs = in.Get<uint32_t>(); // zero keeps the shipped interval
    const float fixedDt = std::clamp(in.Get<float>(), 0.01f, 0.10f);
    float maxSimSec = in.Get<float>();
    float arrivalRadiusM = in.Get<float>();
    float gripScale = in.Get<float>();
    float thrustScale = in.Get<float>();
    float brakeScale = in.Get<float>();
    const auto clockMs = in.List<uint32_t>([&] { return in.Get<uint32_t>(); }, 3600001);
    const auto schedule = selfdrive::ReadSchedule(in, static_cast<PredictionModel>(predModelRaw));
    const auto liveInterval = replanMs ? replanMs : schedule.front().config.replanIntervalMs;
    std::vector<uint32_t> changes;
    for (const auto& item : schedule) changes.push_back(item.index);

    Vehicle egoTemplate = in.Car();
    const auto routes = in.List<RecordedRoute>([&] {
        return RecordedRoute{in.Get<uint32_t>(), in.Get<uint32_t>(), in.Get<Vec2>(), in.Get<float>(), in.Nodes()};
    });
    if (routes.empty() || routes.front().index != 0 || routes.front().nodes.size() < 2)
        throw std::runtime_error("missing initial route");
    std::vector<RouteEvent> events;
    for (const auto& r : routes) events.push_back({r.index, r.revision, r.target});

    std::vector<PrebuiltStatic> staticIndex;
    {
        auto rawObjs = in.Objects();
        staticIndex.reserve(rawObjs.size());
        for (auto& o : rawObjs) {
            if (o.collisionEnabled && (!o.velocityMps || Length(XY(*o.velocityMps)) <= .25f))
                staticIndex.push_back(BuildStatic(std::move(o)));
        }
    }

    uint32_t recFrames = in.Get<uint32_t>();
    std::vector<RecordedFrame> timeline;
    timeline.reserve(recFrames);
    for (uint32_t i = 0; i < recFrames; ++i) {
        RecordedFrame rf;
        in.Traffic(rf);
        timeline.push_back(std::move(rf));
    }
    if (in.left != 0) throw std::runtime_error("trailing bytes in sim packet");
    if (timeline.empty() || routes.back().index >= timeline.size()) throw std::runtime_error("invalid route timeline");

    // Index per-vehicle tracks for yielding replay and smooth interpolation
    std::unordered_map<int32_t, VehicleTrack> vehTracks;
    std::vector<float> recTimes;
    recTimes.reserve(timeline.size());
    uint32_t baseElapsedMs = timeline.front().elapsedMs;
    uint32_t baseGameMs = timeline.front().gameMs;
    for (const auto& rf : timeline) {
        float ts = static_cast<float>(rf.elapsedMs - baseElapsedMs) * 1e-3f;
        recTimes.push_back(ts);
        for (const auto& v : rf.vehicles) {
            auto& tr = vehTracks[v.handle];
            tr.times.push_back(ts);
            tr.samples.push_back(&v);
        }
    }
    std::unordered_map<int32_t, ReactiveState> reactive;

    // Total route polyline distance
    const auto& fullRoute = routes.front().nodes;
    float totalRouteDistM = 0.f;
    for (size_t i = 0; i + 1 < fullRoute.size(); ++i) {
        totalRouteDistM += std::hypot(fullRoute[i + 1].position.x - fullRoute[i].position.x,
                                      fullRoute[i + 1].position.y - fullRoute[i].position.y);
    }

    AxlePhysics nominalPhys = WithVehicleProfile(AdmiralAxlePhysics(), egoTemplate.profile);
    AxlePhysics plantPhys = nominalPhys;
    plantPhys.gripMps2 *= gripScale;
    plantPhys.vehicle.brakeGainMps2 *= brakeScale;
    if (plantPhys.vehicle.gtaHandling) {
        plantPhys.vehicle.engineAccelerationMps2 *= thrustScale;
    } else {
        for (double& g : plantPhys.vehicle.fullGasMps2) g *= thrustScale;
        for (double& g : plantPhys.vehicle.partialGasMps2) g *= thrustScale;
    }

    // Initialize the ego AxleState from frame 0
    AxleState st;
    st.x = egoTemplate.motion.pose.position.x;
    st.y = egoTemplate.motion.pose.position.y;
    st.headingRad = WrapAngle(egoTemplate.motion.pose.headingRad);
    Vec2 fwd0 = HeadingDir(static_cast<float>(st.headingRad));
    Vec2 right0 = RightOf(fwd0);
    st.speedMps = Dot(XY(egoTemplate.motion.velocityMps), fwd0);
    st.rightMps = Dot(XY(egoTemplate.motion.velocityMps), right0);
    st.yawRateRadS = egoTemplate.motion.angularVelocityRadS.z;
    st.gear = egoTemplate.gear;
    st.inertiaRatio = egoTemplate.transmissionInertiaRatio;
    st.inertiaSmooth = egoTemplate.transmissionAccelSmooth;
    float curZ = egoTemplate.motion.pose.position.z;
    float smoothGrade = 0.f;

    SolidPart egoPart = BoundsToPart(egoTemplate.profile.bounds.value_or(DefaultEgoBounds()));

    selfdrive::PlannerRuntimeState planner;
    float lastSteer = egoTemplate.steerRad;
    float lastGas = egoTemplate.gas;
    Cursor cursor;

    const int maxSteps = clockMs.empty()
        ? std::max(1, static_cast<int>(incident ? std::floor(maxSimSec / fixedDt + .0001f)
                                               : std::ceil(maxSimSec / fixedDt)))
        : static_cast<int>(clockMs.size()) - 1;
    std::vector<StepOutput> outputs;
    uint32_t deferredSpawns = 0;
    outputs.reserve(static_cast<size_t>(maxSteps + 1));
    const Options options{fixedDt, arrivalRadiusM, liveInterval, incident, uint32_t(maxSteps)};
    for (int step = 0; step <= maxSteps; ++step) {
        ride_tick(&options, clockMs.data(), clockMs.size(), recTimes.data(), recTimes.size(), events.data(), events.size(),
                  changes.data(), changes.size(), step, float(st.x), float(st.y), st.speedMps, &cursor);
        const uint32_t elapsedMs = cursor.elapsed, gameMs = baseGameMs + elapsedMs;
        const float tSec = cursor.time, simDtSec = cursor.dt;
        const auto* settings = &schedule[cursor.settings];
        const bool arrived = cursor.arrived != 0;
        const auto& route = routes[cursor.route];
        auto rp = ProjectFullRoute(route, {static_cast<float>(st.x), static_cast<float>(st.y), curZ},
                                   incident ? 95 : 20);
        if (rp.road.match) {
            Vec2 egoFwd = HeadingDir(static_cast<float>(st.headingRad));
            float rawGrade = std::clamp(Dot(egoFwd, rp.segDir) * rp.segSlope, -0.30f, 0.30f);
            smoothGrade += (1.f - std::pow(.75f, simDtSec / .04f)) * (rawGrade - smoothGrade);
        } else {
            smoothGrade = 0.f;
        }

        // Gather traffic & pedestrians at simulation time tSec
        std::vector<Vehicle> curTraffic;
        std::vector<Pedestrian> curPeds;

        const auto rHi = cursor.hi, rLo = cursor.lo;
        const float recF = cursor.fraction;
        bool withinTimeline = (tSec <= recTimes.back());
        Box2D egoBox = MakeFootprint(egoPart, {static_cast<float>(st.x), static_cast<float>(st.y)},
                                     static_cast<float>(st.headingRad), curZ);

        if (withinTimeline) {
            float span = recTimes[rHi] - recTimes[rLo];
            curPeds = ActorsAt(timeline[rLo].pedestrians, timeline[rHi].pedestrians, recF, span, InterpPed);

            if (trafficMode == 0) {
                // Raw log-replay traffic
                curTraffic = ActorsAt(timeline[rLo].vehicles, timeline[rHi].vehicles, recF, span, InterpVehicle);
            } else {
                // Change only the rate at which another car advances along its recorded track.
                for (const auto& [handle, track] : vehTracks) {
                    if (tSec < track.times.front()) continue;
                    auto& rs = reactive[handle];
                    if (!rs.initialized) {
                        rs.trackTimeSec = tSec;
                        rs.speedScale = 1.f;
                        rs.initialized = true;
                        const auto& first = *track.samples.front();
                        const Pose& pose = first.motion.pose;
                        auto box = MakeFootprint(BoundsToPart(first.profile.bounds.value_or(DefaultEgoBounds())),
                                                 XY(pose.position), pose.headingRad, pose.position.z);
                        // GTA spawned this car relative to the original driver. If
                        // its spawn is occupied in this run, queue it at track t0.
                        if (step && ride_queued(&egoBox, &box)) {
                            rs.trackTimeSec = track.times.front();
                            rs.queued = true;
                            rs.speedScale = 0.f;
                            ++deferredSpawns;
                        }
                    }
                    if (rs.trackTimeSec > track.times.back() + 0.02f) continue;
                    auto optV = track.At(rs.trackTimeSec);
                    if (!optV) {
                        // Catch up across recording gap
                        if (rs.trackTimeSec < tSec) rs.trackTimeSec = tSec;
                        continue;
                    }
                    Vehicle v = *optV;
                    Vec2 cPos = XY(v.motion.pose.position);
                    float cSpd = Length(XY(v.motion.velocityMps));
                    auto carBox = MakeFootprint(BoundsToPart(v.profile.bounds.value_or(DefaultEgoBounds())),
                                                cPos, v.motion.pose.headingRad, v.motion.pose.position.z);
                    if (rs.queued && ride_queued(&egoBox, &carBox)) continue;
                    rs.queued = false;
                    rs.speedScale = ride_yield(&egoBox, &carBox, st.speedMps, cSpd, curZ - v.motion.pose.position.z,
                                               v.hasDriver, simDtSec, rs.speedScale);

                    v.motion.velocityMps.x *= rs.speedScale;
                    v.motion.velocityMps.y *= rs.speedScale;
                    v.motion.velocityMps.z *= rs.speedScale;
                    rs.trackTimeSec += simDtSec * rs.speedScale;
                    curTraffic.push_back(std::move(v));
                }
            }
        }

        // Build current simulated WorldSnapshot
        WorldSnapshot w;
        w.frame = static_cast<uint32_t>(step);
        w.gameMs = gameMs;
        w.elapsedMs = elapsedMs;
        if (step) w.deltaMs = elapsedMs - static_cast<uint32_t>(std::round(outputs.back().tSec * 1000.f));
        // A saturated object scan disables manoeuvres in the live supervisor.
        w.coverage = timeline[recF < .5f ? rLo : rHi].coverage;
        w.ego = egoTemplate;
        w.ego.gear = st.gear;
        w.ego.gas = lastGas;
        w.ego.transmissionInertiaRatio = static_cast<float>(st.inertiaRatio);
        w.ego.transmissionAccelSmooth = static_cast<float>(st.inertiaSmooth);
        w.ego.motion.pose.position = {static_cast<float>(st.x), static_cast<float>(st.y), curZ};
        w.ego.motion.pose.headingRad = static_cast<float>(st.headingRad);
        float cH = std::cos(static_cast<float>(st.headingRad));
        float sH = std::sin(static_cast<float>(st.headingRad));
        w.ego.motion.pose.right = {cH, sH, 0.f};
        w.ego.motion.pose.forward = {-sH, cH, std::sin(std::atan(smoothGrade))};
        w.ego.motion.pose.up = {0.f, 0.f, 1.f};
        w.ego.motion.velocityMps = {static_cast<float>(st.rightMps * cH - st.speedMps * sH),
                                    static_cast<float>(st.rightMps * sH + st.speedMps * cH), 0.f};
        w.ego.motion.angularVelocityRadS = {0.f, 0.f, static_cast<float>(st.yawRateRadS)};
        w.ego.steerRad = lastSteer;
        w.road = std::move(rp.road);
        w.vehicles = std::move(curTraffic);
        w.pedestrians = std::move(curPeds);

        // Only replans request a snapshot. Avoid building and then copying the
        // entire nearby solid set for follower-only ticks. The audit still runs.
        auto sample = [&] {
            auto snapshot = w;
            for (const auto& ps : staticIndex) {
                const float dx = ps.obj.pose.position.x - float(st.x);
                const float dy = ps.obj.pose.position.y - float(st.y);
                const float r = 75.f + ps.boundR;
                if (dx * dx + dy * dy <= r * r) snapshot.objects.push_back(ps.obj);
            }
            return snapshot;
        };

        // Ground-truth OBB SAT collision & clearance audit
        float minStaticGap = 999.f;
        for (const auto& ps : staticIndex) {
            float dx = ps.obj.pose.position.x - static_cast<float>(st.x);
            float dy = ps.obj.pose.position.y - static_cast<float>(st.y);
            float r = 12.f + ps.boundR;
            if (dx * dx + dy * dy > r * r) continue;
            minStaticGap = ride_static(&egoBox, ps.worldBoxes.data(), ps.worldBoxes.size(), minStaticGap);
        }

        float minDynGap = 999.f;
        uint8_t colFlags = 0;
        if (minStaticGap < -0.05f) colFlags |= 1u;

        Vec2 egoFwd = HeadingDir(static_cast<float>(st.headingRad));
        for (const auto& v : w.vehicles) {
            if (std::abs(v.motion.pose.position.z - curZ) > 3.0f) continue;
            float dx = v.motion.pose.position.x - static_cast<float>(st.x);
            float dy = v.motion.pose.position.y - static_cast<float>(st.y);
            if (dx * dx + dy * dy > 225.f) continue;
            SolidPart vp = BoundsToPart(v.profile.bounds.value_or(DefaultEgoBounds()));
            Box2D vb = MakeFootprint(vp, XY(v.motion.pose.position), v.motion.pose.headingRad, v.motion.pose.position.z);
            float g = ride_gap(&egoBox, &vb);
            minDynGap = std::min(minDynGap, g);
            if (g < -0.05f) {
                float along = Dot({dx, dy}, egoFwd);
                float vDot = Dot(XY(v.motion.velocityMps), egoFwd);
                // Rear-end log-replay hit if other car is behind ego and moving faster into ego's rear
                if (along < -1.2f && vDot > static_cast<float>(st.speedMps) + 1.0f) {
                    colFlags |= 4u;
                } else {
                    colFlags |= 2u;
                }
            }
        }
        for (const auto& p : w.pedestrians) {
            if (std::abs(p.motion.pose.position.z - curZ) > 3.0f) continue;
            float dx = p.motion.pose.position.x - static_cast<float>(st.x);
            float dy = p.motion.pose.position.y - static_cast<float>(st.y);
            if (dx * dx + dy * dy > 100.f) continue;
            SolidPart pp = BoundsToPart(p.model.bounds.value_or(Bounds{{-0.35f, -0.35f, -1.f}, {0.35f, 0.35f, 1.f}}));
            Box2D pb = MakeFootprint(pp, XY(p.motion.pose.position), p.motion.pose.headingRad, p.motion.pose.position.z);
            float g = ride_gap(&egoBox, &pb);
            minDynGap = std::min(minDynGap, g);
            if (g < -0.05f) colFlags |= 2u;
        }

        // Plan & Follow
        float planUs = 0.f, followUs = 0.f;
        selfdrive::PlannerRuntimeOutput fol{};
        if (arrived) {
            selfdrive::ResetLivePlanner(planner);
            fol.control = {0.f, 0.f, 1.f, std::abs(st.speedMps) < .25, smoothGrade};
        } else {
            auto config = settings->config;
            config.replanIntervalMs = cursor.interval;
            auto t0 = std::chrono::steady_clock::now();
            fol = selfdrive::StepPlanner(w.ego, sample, route.revision, settings->hurry,
                                         config, planner, gameMs, false, false);
            float us = std::chrono::duration<float, std::micro>(std::chrono::steady_clock::now() - t0).count();
            (fol.replanned ? planUs : followUs) = us;
        }
        lastGas = float(fol.control.gas);
        ControlInput applied = fol.control;
        applied.playerSteeringCut = steeringCut;
        lastSteer = float(applied.steerRad);
        if (steeringCut) lastSteer *= float(PlayerSteeringFactor(applied.steerRad, st, applied.handbrake, plantPhys));
        const auto* plan = !arrived && planner.hasPlan ? &planner.plan : nullptr;

        // Record step output
        StepOutput so;
        so.tSec = tSec;
        so.x = static_cast<float>(st.x);
        so.y = static_cast<float>(st.y);
        so.z = curZ;
        so.headingRad = static_cast<float>(st.headingRad);
        so.speedMps = static_cast<float>(st.speedMps);
        so.steerRad = fol.control.steerRad;
        so.gas = fol.control.gas;
        so.brake = fol.control.brake;
        so.handbrake = fol.control.handbrake ? 1 : 0;
        so.routeIndex = cursor.route;
        so.roadMatched = w.road.match.has_value();
        if (so.roadMatched) so.segment = w.road.match->segmentIndex;
        if (const auto lanes = geometry::Corridor(w.road, w.ego.motion.pose.position, 10.f); !lanes.empty()) {
            const Vec2 centre = geometry::Guide{lanes, geometry::HomeLane(lanes), 0.f}.At(0.f);
            so.laneOffsetM = -Dot(centre, RightOf(lanes.front().axis));
        }
        auto display = [](int model, int handle, const Motion& m) -> DisplayActor {
            return {model, handle, m.pose.position, m.pose.headingRad, XY(m.velocityMps)};
        };
        for (const auto& v : w.vehicles) so.vehicles.push_back(display(v.profile.modelId,v.handle,v.motion));
        for (const auto& p : w.pedestrians) so.pedestrians.push_back(display(p.model.modelId,p.handle,p.motion));
        so.planStatus = plan ? static_cast<uint8_t>(plan->status) : 2;
        if (plan && plan->Selected()) {
            so.violations = plan->Selected()->feasibility.violations;
            const auto& sel = plan->Selected()->trajectory;
            so.selectedProfile = static_cast<uint8_t>(sel.profile);
            so.selectedFamily = static_cast<uint8_t>(sel.pathId.family);
            for (const auto& s : sel.samples)
                so.planPts.push_back({s.position.x, s.position.y, s.headingRad});
        }
        so.collisionFlags = colFlags;
        so.trackingErrM = std::abs(fol.lateralErrorM);
        so.disturbanceEstMps2 = planner.follow.disturbanceEstMps2;
        so.minStaticGapM = minStaticGap;
        so.minDynGapM = minDynGap;
        so.planUs = planUs;
        so.followUs = followUs;
        outputs.push_back(std::move(so));

        // The last reported pose and distance must be for the same tick.
        if (cursor.done) break;
        const auto next = SimulateAxles(st, applied, plantPhys, simDtSec);
        // Integrate travel along the slope from the actual starting height. A
        // replacement route on another deck must never teleport the vehicle.
        curZ += static_cast<float>((next.x-st.x)*rp.segDir.x + (next.y-st.y)*rp.segDir.y) * rp.segSlope;
        st = next;
    }

    const auto goalPt = routes[cursor.route].target;
    float finalDistGoal = std::hypot(static_cast<float>(st.x) - goalPt.x, static_cast<float>(st.y) - goalPt.y);

    // Emit binary output
    Write(static_cast<uint32_t>(outputs.size()));
    Write(static_cast<uint8_t>(cursor.arrived));
    Write(cursor.arrival);
    Write(totalRouteDistM);
    Write(finalDistGoal);
    for (const auto& so : outputs) {
        Write(so.tSec);
        Write(so.x);
        Write(so.y);
        Write(so.z);
        Write(so.headingRad);
        Write(so.speedMps);
        Write(so.steerRad);
        Write(so.gas);
        Write(so.brake);
        Write(so.handbrake);
        Write(so.planStatus);
        Write(so.selectedProfile);
        Write(so.selectedFamily);
        Write(so.collisionFlags);
        Write(so.trackingErrM);
        Write(so.disturbanceEstMps2);
        Write(so.minStaticGapM);
        Write(so.minDynGapM);
        Write(so.planUs);
        Write(so.followUs);
        Write(static_cast<uint16_t>(so.planPts.size()));
        if (!so.planPts.empty()) {
            std::fwrite(so.planPts.data(), sizeof(Vec3), so.planPts.size(), stdout);
        }
    }
    Write(deferredSpawns);
    for (const auto& so : outputs) {
        Write(so.segment);
        Write(so.violations);
        Write(so.laneOffsetM);
        Write(so.routeIndex);
        Write(so.roadMatched);
        static_assert(sizeof(DisplayActor) == 32);
        for (const auto* actors : {&so.vehicles, &so.pedestrians}) {
            Write(static_cast<uint32_t>(actors->size()));
            std::fwrite(actors->data(), sizeof(DisplayActor), actors->size(), stdout);
        }
    }
    uint32_t nBoxes = 0;
    for (const auto& ps : staticIndex) nBoxes += static_cast<uint32_t>(ps.worldBoxes.size());
    Write(nBoxes);
    for (const auto& ps : staticIndex) for (const auto& box : ps.worldBoxes) {
        Write(box.center);
        Write(box.half);
        Write(std::atan2(box.right.y,box.right.x));
        Write(box.bottom);
        Write(box.top);
        Write(ps.obj.model.modelId);
    }
    std::fflush(stdout);
}

} // namespace

int main() {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    try {
        uint32_t size = 0;
        if (std::fread(&size, sizeof(size), 1, stdin) != 1 || size > 256u * 1024u * 1024u) {
            throw std::runtime_error("missing or oversized sim packet");
        }
        std::vector<char> body(size);
        if (size && std::fread(body.data(), 1, size, stdin) != size) {
            throw std::runtime_error("truncated sim packet");
        }
        RunSimulation({body.data(), body.size()});
        return 0;
    } catch (const std::exception& err) {
        std::fprintf(stderr, "ride_sim: %s\n", err.what());
        return 1;
    }
}
