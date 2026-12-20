// Offline native 32-bit closed-loop driving simulator on recorded GTA SA runs.
// Runs PredictWorld -> PlanDriving -> FollowPlan -> V2 SimulateAxles at 25 Hz against
// global deduplicated static solids and either raw or yielding log-replay traffic.
#include "plan_follower.h"
#include "path_geometry.h"
#include "trajectory_planning.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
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
using namespace askride::planning;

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

    float Radius(Vec2 axis) const {
        return std::abs(Dot(right, axis)) * half.x + std::abs(Dot(forward, axis)) * half.y;
    }

    float Gap(const Box2D& other) const {
        float worst = -1e6f;
        Vec2 d{other.center.x - center.x, other.center.y - center.y};
        for (Vec2 axis : {right, forward, other.right, other.forward}) {
            worst = std::max(worst, std::abs(Dot(d, axis)) - Radius(axis) - other.Radius(axis));
        }
        return worst;
    }
};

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
            z + part.center.z - part.half.z, z + part.center.z + part.half.z};
}

struct Reader {
    const char* data;
    size_t left;

    template<class T> T Get() {
        static_assert(std::is_trivially_copyable_v<T>);
        if (left < sizeof(T)) throw std::runtime_error("short sim packet");
        T value;
        std::memcpy(&value, data, sizeof(T));
        data += sizeof(T);
        left -= sizeof(T);
        return value;
    }

    template<class T> std::optional<T> Optional() {
        if (Get<uint8_t>()) return Get<T>();
        return {};
    }

    std::string Text() {
        auto n = Get<uint32_t>();
        if (n > left) throw std::runtime_error("short string");
        std::string s(data, n);
        data += n;
        left -= n;
        return s;
    }

    template<class T, class F> std::vector<T> List(F read) {
        auto n = Get<uint32_t>();
        if (n > 200000 || n > left) throw std::runtime_error("bad list length");
        std::vector<T> result;
        result.reserve(n);
        while (n--) result.push_back(read());
        return result;
    }

    Model Shape() { return {Get<int32_t>(), Text(), Optional<Bounds>()}; }

    Vehicle Car() {
        Vehicle v;
        v.handle = Get<int32_t>();
        auto& p = v.profile;
        static_cast<Model&>(p) = Shape();
        p.subclass = Get<int32_t>();
        p.massKg = Get<float>();
        for (auto* field : {&p.wheelbaseM, &p.steeringLockRad, &p.estimatedRadiusM, &p.maxBrakingMps2,
                            &p.maxLateralMps2, &p.tractionMultiplier, &p.tractionLoss, &p.tractionBias,
                            &p.brakeCoefficient, &p.brakeBias, &p.rearAxleYM}) *field = Optional<float>();
        p.dragMultiplier = Optional<float>();
        p.engineAcceleration = Optional<float>();
        p.engineInertia = Optional<float>();
        p.maxVelocityMps = Optional<float>();
        p.maxReverseVelocityMps = Optional<float>();
        p.driveType = Optional<int32_t>();
        p.gearCount = Optional<int32_t>();
        p.boostMultiplier = Optional<int32_t>();
        for (auto& gear : p.transmissionGears) gear = Get<TransmissionGear>();
        v.motion = Get<Motion>();
        v.steerRad = Get<float>();
        v.gas = Get<float>();
        v.brake = Get<float>();
        v.health = Get<float>();
        v.hasDriver = Get<uint8_t>() != 0;
        v.siren = Get<uint8_t>() != 0;
        v.status = Get<int32_t>();
        v.gear = Get<int32_t>();
        v.transmissionInertiaRatio = Get<float>();
        v.transmissionAccelSmooth = Get<float>();
        v.autopilotHints = List<NavigationHint>([&] {
            return NavigationHint{Get<int32_t>(), Get<int32_t>(), Optional<Vec2>(), Optional<Vec2>(),
                                  Get<int32_t>(), Get<int32_t>(), Get<float>()};
        });
        return v;
    }

    RoadLink Link() {
        RoadLink link{Get<uint32_t>(), Get<Vec3>(), Get<int32_t>(), Get<float>(), Optional<Vec2>(), {}};
        if (Get<uint8_t>()) link.lanes = List<Lane>([&] { return Get<Lane>(); });
        return link;
    }

    Waypoint Node() {
        return Waypoint{Get<uint32_t>(), Get<Vec3>(), Get<uint32_t>(), Text(), Get<int32_t>(),
                        Optional<float>(), Optional<float>(), List<RoadLink>([&] { return Link(); })};
    }

    WorldObject Object() {
        WorldObject o{Shape(), Get<Pose>(), Get<int32_t>(), Get<uint8_t>() != 0, Optional<Vec3>()};
        if (Get<uint8_t>()) o.solids = List<SolidPart>([&] { return Get<SolidPart>(); });
        return o;
    }
};

using ConfigOverride = std::pair<std::string, float>;

std::vector<ConfigOverride> ReadConfigOverrides(Reader& in) {
    uint32_t count = in.Get<uint32_t>();
    if (count > 256) throw std::runtime_error("too many simulation config overrides");
    std::vector<ConfigOverride> values;
    values.reserve(count);
    while (count--) {
        std::string key = in.Text();
        float value = in.Get<float>();
        values.emplace_back(std::move(key), value);
    }
    return values;
}

void ApplyConfigOverrides(const std::vector<ConfigOverride>& values,
                          GenerationConfig& path, PredictionConfig& prediction,
                          TrajectoryConfig& trajectory, FollowConfig& follow) {
    std::unordered_map<std::string, float*> numbers;
    std::unordered_map<std::string, bool*> booleans;
    auto add = [&](const char* key, float& field) { numbers.emplace(key, &field); };
    auto addBool = [&](const char* key, bool& field) { booleans.emplace(key, &field); };

    add("path.previewSeconds", path.previewSeconds);
    add("path.minPreviewM", path.minPreviewM);
    add("path.maxPreviewM", path.maxPreviewM);
    add("path.spacingM", path.spacingM);
    add("path.clearanceM", path.clearanceM);
    add("path.roadsideM", path.roadsideM);
    add("path.roadsideCandidateOffsetM", path.roadsideCandidateOffsetM);
    add("path.localPreviewM", path.localPreviewM);
    addBool("path.allowOccupiedBypass", path.allowOccupiedBypass);

    add("prediction.horizonSec", prediction.horizonSec);
    add("prediction.dtSec", prediction.dtSec);
    add("prediction.maxRangeM", prediction.maxRangeM);
    add("prediction.statusSimpleSpeedScale", prediction.statusSimpleSpeedScale);
    add("prediction.yawDecaySec", prediction.yawDecaySec);
    add("prediction.maxKinematicTurnRad", prediction.maxKinematicTurnRad);
    add("prediction.accelDecaySec", prediction.accelDecaySec);
    add("prediction.maxAccelMps2", prediction.maxAccelMps2);
    add("prediction.maxBrakeMps2", prediction.maxBrakeMps2);
    add("prediction.maxVehicleSpeedMps", prediction.maxVehicleSpeedMps);
    add("prediction.cornerLatAccelMps2", prediction.cornerLatAccelMps2);
    add("prediction.hintMaxLateralM", prediction.hintMaxLateralM);
    add("prediction.hintMaxAngleRad", prediction.hintMaxAngleRad);
    add("prediction.leadStandstillGapM", prediction.leadStandstillGapM);
    add("prediction.leadTimeHeadwaySec", prediction.leadTimeHeadwaySec);
    addBool("prediction.includeVehicles", prediction.includeVehicles);
    addBool("prediction.includePedestrians", prediction.includePedestrians);
    addBool("prediction.includeEgoAsLeader", prediction.includeEgoAsLeader);

    auto& u = prediction.uncertainty;
    add("prediction.uncertainty.vehLaneLong0", u.vehLaneLong0);
    add("prediction.uncertainty.vehLaneLong1", u.vehLaneLong1);
    add("prediction.uncertainty.vehLaneLong2", u.vehLaneLong2);
    add("prediction.uncertainty.vehLaneLongMax", u.vehLaneLongMax);
    add("prediction.uncertainty.vehLaneLat0", u.vehLaneLat0);
    add("prediction.uncertainty.vehLaneLat1", u.vehLaneLat1);
    add("prediction.uncertainty.vehLaneLatMax", u.vehLaneLatMax);
    add("prediction.uncertainty.vehTurnLongScale", u.vehTurnLongScale);
    add("prediction.uncertainty.vehTurnLat0", u.vehTurnLat0);
    add("prediction.uncertainty.vehTurnLat1", u.vehTurnLat1);
    add("prediction.uncertainty.vehTurnLatMax", u.vehTurnLatMax);
    add("prediction.uncertainty.vehQueuedLong0", u.vehQueuedLong0);
    add("prediction.uncertainty.vehQueuedLong1", u.vehQueuedLong1);
    add("prediction.uncertainty.vehQueuedLong2", u.vehQueuedLong2);
    add("prediction.uncertainty.vehQueuedLongMax", u.vehQueuedLongMax);
    add("prediction.uncertainty.vehQueuedLatMax", u.vehQueuedLatMax);
    add("prediction.uncertainty.vehParkedSigma", u.vehParkedSigma);
    add("prediction.uncertainty.pedWalkLong0", u.pedWalkLong0);
    add("prediction.uncertainty.pedWalkLong1", u.pedWalkLong1);
    add("prediction.uncertainty.pedWalkLongMax", u.pedWalkLongMax);
    add("prediction.uncertainty.pedWalkLat0", u.pedWalkLat0);
    add("prediction.uncertainty.pedWalkLat1", u.pedWalkLat1);
    add("prediction.uncertainty.pedWalkLatMax", u.pedWalkLatMax);
    add("prediction.uncertainty.pedStat0", u.pedStat0);
    add("prediction.uncertainty.pedStat1", u.pedStat1);
    add("prediction.uncertainty.pedStatMax", u.pedStatMax);
    add("prediction.uncertainty.headingRateRadS", u.headingRateRadS);
    add("prediction.uncertainty.headingTurnRateRadS", u.headingTurnRateRadS);
    add("prediction.uncertainty.headingMaxRad", u.headingMaxRad);

    add("trajectory.horizonSec", trajectory.horizonSec);
    add("trajectory.dtSec", trajectory.dtSec);
    add("trajectory.desiredSpeedMps", trajectory.desiredSpeedMps);
    add("trajectory.comfortLatAccelMps2", trajectory.comfortLatAccelMps2);
    add("trajectory.maxLatAccelMps2", trajectory.maxLatAccelMps2);
    add("trajectory.comfortBrakeMps2", trajectory.comfortBrakeMps2);
    add("trajectory.cornerBrakeMps2", trajectory.cornerBrakeMps2);
    add("trajectory.emergencyBrakeMps2", trajectory.emergencyBrakeMps2);
    add("trajectory.maxAccelMps2", trajectory.maxAccelMps2);
    add("trajectory.steerRateRadS", trajectory.steerRateRadS);
    add("trajectory.followStandstillGapM", trajectory.followStandstillGapM);
    add("trajectory.followTimeHeadwaySec", trajectory.followTimeHeadwaySec);
    add("trajectory.hardStaticMarginM", trajectory.hardStaticMarginM);
    add("trajectory.clearanceRecoveryM", trajectory.clearanceRecoveryM);
    add("trajectory.hardVehicleMarginM", trajectory.hardVehicleMarginM);
    add("trajectory.hardPedMarginM", trajectory.hardPedMarginM);
    add("trajectory.hardUncSigmaScale", trajectory.hardUncSigmaScale);
    add("trajectory.hardPedUncertaintyScale", trajectory.hardPedUncertaintyScale);
    add("trajectory.hardUncMaxLongM", trajectory.hardUncMaxLongM);
    add("trajectory.hardUncMaxLatM", trajectory.hardUncMaxLatM);
    add("trajectory.maxTrackingErrorM", trajectory.maxTrackingErrorM);
    addBool("trajectory.checkTerminalStop", trajectory.checkTerminalStop);
    addBool("trajectory.hardPredictedCollisions", trajectory.hardPredictedCollisions);
    addBool("trajectory.hardStaticObstacles", trajectory.hardStaticObstacles);
    addBool("trajectory.hardTrackingCutoff", trajectory.hardTrackingCutoff);
    addBool("trajectory.allowReverseEscape", trajectory.allowReverseEscape);
    addBool("trajectory.reverseOnStaticStall", trajectory.reverseOnStaticStall);
    add("trajectory.softStaticBufferM", trajectory.softStaticBufferM);
    add("trajectory.softDynamicBufferM", trajectory.softDynamicBufferM);
    add("trajectory.softUncSigmaScale", trajectory.softUncSigmaScale);
    add("trajectory.softUncMaxLongM", trajectory.softUncMaxLongM);
    add("trajectory.softUncMaxLatM", trajectory.softUncMaxLatM);
    add("trajectory.riskTimeDecaySec", trajectory.riskTimeDecaySec);
    add("trajectory.huberLaneDeltaM", trajectory.huberLaneDeltaM);
    add("trajectory.wProgress", trajectory.wProgress);
    add("trajectory.wSpeed", trajectory.wSpeed);
    add("trajectory.wLane", trajectory.wLane);
    add("trajectory.wOpposingLane", trajectory.wOpposingLane);
    add("trajectory.wComfort", trajectory.wComfort);
    add("trajectory.wTracking", trajectory.wTracking);
    add("trajectory.wSkid", trajectory.wSkid);
    add("trajectory.wStaticBuffer", trajectory.wStaticBuffer);
    add("trajectory.wDynamicRisk", trajectory.wDynamicRisk);
    add("trajectory.previousTailPenalty", trajectory.previousTailPenalty);
    add("trajectory.pedestrianRiskScale", trajectory.pedestrianRiskScale);

    add("follow.crossTrackGain", follow.crossTrackGain);
    add("follow.headingGain", follow.headingGain);
    add("follow.steerRateRadS", follow.steerRateRadS);
    add("follow.speedKp", follow.speedKp);
    add("follow.disturbanceKi", follow.disturbanceKi);
    add("follow.maxDisturbanceMps2", follow.maxDisturbanceMps2);
    add("follow.maxBrakeMps2", follow.maxBrakeMps2);
    add("follow.stopSpeedEpsMps", follow.stopSpeedEpsMps);
    add("follow.steerThrottleAtten", follow.steerThrottleAtten);
    add("follow.expiredGraceSec", follow.expiredGraceSec);

    for (const auto& [key, value] : values) {
        if (!std::isfinite(value)) throw std::runtime_error("non-finite config override: " + key);
        if (auto it = numbers.find(key); it != numbers.end()) {
            *it->second = value;
        } else if (auto bit = booleans.find(key); bit != booleans.end()) {
            if (value != 0.f && value != 1.f) throw std::runtime_error("boolean config override must be 0 or 1: " + key);
            *bit->second = value != 0.f;
        } else {
            throw std::runtime_error("unknown simulation config override: " + key);
        }
    }
}

template<class T> void Write(const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    std::fwrite(&v, sizeof(T), 1, stdout);
}

struct RecordedFrame {
    uint32_t frame{};
    uint32_t gameMs{};
    uint32_t elapsedMs{};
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
        ps.worldBoxes.push_back({c, pr, pf, half, bottom, top});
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

struct RouteProjection {
    RoadAhead road;
    size_t segIndex{};
    float groundZ{};
    float segSlope{};
    Vec2 segDir{0.f, 1.f};
    bool matched{};
};

RouteProjection ProjectFullRoute(const std::vector<Waypoint>& fullNodes, Vec2 target, float reach,
                                 size_t cursor, Vec3 egoPos, size_t maxWaypoints = 20) {
    RouteProjection out;
    out.road.routeVersion = 1;
    out.road.revision = 1;
    out.road.target = target;
    out.road.reach = reach;
    if (fullNodes.size() < 2) {
        out.road.waypoints = fullNodes;
        return out;
    }

    size_t nSeg = fullNodes.size() - 1;
    size_t lo = (cursor >= 2) ? cursor - 2 : 0;
    size_t hi = std::min(nSeg, cursor + 18);

    auto searchRange = [&](size_t startIdx, size_t endIdx, float maxDz, float maxDist) {
        std::optional<RoadMatch> best;
        float bestD = 1e9f;
        float bestAbsDz = 1e9f;
        for (size_t i = startIdx; i < endIdx; ++i) {
            Vec3 a = fullNodes[i].position;
            Vec3 b = fullNodes[i + 1].position;
            float dx = b.x - a.x, dy = b.y - a.y, dzSeg = b.z - a.z;
            float len = std::hypot(dx, dy);
            if (len < 1e-3f) continue;
            float rx = egoPos.x - a.x, ry = egoPos.y - a.y;
            float frac = std::clamp((rx * dx + ry * dy) / (len * len), 0.f, 1.f);
            Vec3 q{a.x + frac * dx, a.y + frac * dy, a.z + frac * dzSeg};
            float dz = egoPos.z - q.z;
            float dxy = std::hypot(egoPos.x - q.x, egoPos.y - q.y);
            if (std::abs(dz) > maxDz || dxy > maxDist) continue;
            if (best && (dxy > bestD + 1e-4f || (std::abs(dxy - bestD) <= 1e-4f && std::abs(dz) >= bestAbsDz))) {
                continue;
            }
            bestD = dxy;
            bestAbsDz = std::abs(dz);
            float lat = (rx * dy - ry * dx) / len;
            best = RoadMatch{static_cast<uint32_t>(i), q, frac, dxy, lat, dz};
        }
        return best;
    };

    auto best = searchRange(lo, hi, 4.0f, 36.f);
    if (!best) best = searchRange(lo, std::min(nSeg, cursor + 32), 12.f, 80.f);
    if (!best) best = searchRange(0, nSeg, 1e6f, 1e6f);

    if (best) {
        size_t sIdx = best->segmentIndex;
        out.segIndex = sIdx;
        out.matched = true;
        out.groundZ = best->projected.z;
        Vec3 a = fullNodes[sIdx].position;
        Vec3 b = fullNodes[sIdx + 1].position;
        float len = std::max(0.01f, std::hypot(b.x - a.x, b.y - a.y));
        out.segDir = {(b.x - a.x) / len, (b.y - a.y) / len};
        out.segSlope = std::clamp((b.z - a.z) / len, -0.35f, 0.35f);

        size_t endWp = std::min(fullNodes.size(), sIdx + maxWaypoints + 1);
        out.road.waypoints.assign(fullNodes.begin() + static_cast<ptrdiff_t>(sIdx),
                                  fullNodes.begin() + static_cast<ptrdiff_t>(endWp));
        out.road.truncated = (endWp < fullNodes.size());
        RoadMatch localMatch = *best;
        localMatch.segmentIndex = 0;
        out.road.match = localMatch;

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
    uint32_t segment{}, violations{};
};

void RunSimulation(Reader in) {
    const auto version = in.Get<uint32_t>();
    if (version != 2 && version != 3) throw std::runtime_error("unsupported sim packet version");
    const bool incident = version == 3;
    uint8_t predModelRaw = in.Get<uint8_t>();
    uint8_t trafficMode = in.Get<uint8_t>(); // 0 = raw, 1 = yielding
    float horizonSec = in.Get<float>();
    float planDtSec = in.Get<float>();
    float desiredSpeedMps = in.Get<float>();
    float simDtSec = std::clamp(in.Get<float>(), 0.01f, 0.10f);
    uint32_t replanEvery = std::max<uint32_t>(1, in.Get<uint32_t>());
    float maxSimSec = in.Get<float>();
    float arrivalRadiusM = in.Get<float>();
    float gripScale = in.Get<float>();
    float thrustScale = in.Get<float>();
    float brakeScale = in.Get<float>();
    auto configOverrides = ReadConfigOverrides(in);

    Vehicle egoTemplate = in.Car();
    Vec2 target = in.Get<Vec2>();
    float reach = in.Get<float>();
    std::vector<Waypoint> fullRoute = in.List<Waypoint>([&] { return in.Node(); });

    std::vector<PrebuiltStatic> staticIndex;
    {
        auto rawObjs = in.List<WorldObject>([&] { return in.Object(); });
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
        rf.frame = in.Get<uint32_t>();
        rf.gameMs = in.Get<uint32_t>();
        rf.elapsedMs = in.Get<uint32_t>();
        rf.vehicles = in.List<Vehicle>([&] { return in.Car(); });
        rf.pedestrians = in.List<Pedestrian>([&] {
            return Pedestrian{in.Get<int32_t>(), in.Shape(), in.Get<Motion>(), in.Get<uint8_t>() != 0};
        });
        timeline.push_back(std::move(rf));
    }
    if (in.left != 0) throw std::runtime_error("trailing bytes in sim packet");
    if (timeline.empty() || fullRoute.size() < 2) throw std::runtime_error("empty timeline or route");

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
    float totalRouteDistM = 0.f;
    for (size_t i = 0; i + 1 < fullRoute.size(); ++i) {
        totalRouteDistM += std::hypot(fullRoute[i + 1].position.x - fullRoute[i].position.x,
                                      fullRoute[i + 1].position.y - fullRoute[i].position.y);
    }
    Vec2 goalPt = target;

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

    PredictionConfig predCfg;
    predCfg.model = static_cast<PredictionModel>(predModelRaw);
    predCfg.horizonSec = std::max(4.0f, horizonSec + 0.5f);
    predCfg.dtSec = 0.20f;
    predCfg.maxRangeM = 85.0f;

    GenerationConfig pathCfg;
    pathCfg.allowOccupiedBypass = true;
    pathCfg.localPreviewM = 56.f;
    pathCfg.minPreviewM = 42.f;

    TrajectoryConfig trajCfg;
    trajCfg.model = TrajectoryModel::AxlesRollout;
    trajCfg.horizonSec = horizonSec;
    trajCfg.dtSec = planDtSec;
    trajCfg.desiredSpeedMps = desiredSpeedMps;
    trajCfg.checkTerminalStop = true;
    trajCfg.reverseOnStaticStall = incident;
    FollowConfig followCfg;
    ApplyConfigOverrides(configOverrides, pathCfg, predCfg, trajCfg, followCfg);

    // Initialize V2 ego AxleState from frame 0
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

    FollowState followState{};
    std::optional<DrivingPlan> activePlan;
    constexpr size_t kMaxHistory = 20;
    std::deque<WorldSnapshot> historyStorage;
    std::vector<const WorldSnapshot*> historyPtrs;
    historyPtrs.reserve(kMaxHistory);

    size_t routeCursor = 0;
    Vec2 stuckAnchor{static_cast<float>(st.x), static_cast<float>(st.y)};
    float stuckTimer = 0.f;
    float reverseUntil = -1.f;
    bool arrived = false;
    float arrivalSec = -1.f;

    int maxSteps = std::max(1, static_cast<int>(incident ? std::floor(maxSimSec / simDtSec + .0001f)
                                                        : std::ceil(maxSimSec / simDtSec)));
    std::vector<StepOutput> outputs;
    uint32_t deferredSpawns = 0;
    size_t nextRecordedPlan = 0;
    outputs.reserve(static_cast<size_t>(maxSteps + 1));

    for (int step = 0; step <= maxSteps; ++step) {
        float tSec = step * simDtSec;
        uint32_t elapsedMs = static_cast<uint32_t>(std::round(tSec * 1000.f));
        uint32_t gameMs = baseGameMs + elapsedMs;

        // Project onto full GPS route
        auto rp = ProjectFullRoute(fullRoute, target, reach, routeCursor,
                                   {static_cast<float>(st.x), static_cast<float>(st.y), curZ}, incident ? 95 : 20);
        if (rp.matched) {
            routeCursor = rp.segIndex;
            // GPS nodes describe the deck; the V2 state is at the model origin.
            curZ = rp.groundZ - egoTemplate.profile.bounds.value_or(DefaultEgoBounds()).min.z;
            Vec2 egoFwd = HeadingDir(static_cast<float>(st.headingRad));
            float rawGrade = std::clamp(Dot(egoFwd, rp.segDir) * rp.segSlope, -0.30f, 0.30f);
            smoothGrade = smoothGrade + 0.25f * (rawGrade - smoothGrade);
        }

        // Gather traffic & pedestrians at simulation time tSec
        std::vector<Vehicle> curTraffic;
        std::vector<Pedestrian> curPeds;

        // Bracket recorded frame for pedestrians (and raw traffic)
        auto itRec = std::lower_bound(recTimes.begin(), recTimes.end(), tSec);
        size_t rHi = (itRec == recTimes.end()) ? recTimes.size() - 1 : static_cast<size_t>(itRec - recTimes.begin());
        size_t rLo = (rHi > 0) ? rHi - 1 : 0;
        float recF = (rHi > rLo && recTimes[rHi] > recTimes[rLo])
                         ? std::clamp((tSec - recTimes[rLo]) / (recTimes[rHi] - recTimes[rLo]), 0.f, 1.f)
                         : 0.f;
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
                        if (step && box.bottom <= egoBox.top && box.top >= egoBox.bottom &&
                            egoBox.Gap(box) < trajCfg.hardVehicleMarginM) {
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
                    Vec2 cFwd = HeadingDir(v.motion.pose.headingRad);
                    Vec2 cRight = RightOf(cFwd);
                    float cSpd = Length(XY(v.motion.velocityMps));
                    auto carBox = MakeFootprint(BoundsToPart(v.profile.bounds.value_or(DefaultEgoBounds())),
                                                cPos, v.motion.pose.headingRad, v.motion.pose.position.z);
                    if (rs.queued &&
                        carBox.bottom <= egoBox.top && carBox.top >= egoBox.bottom &&
                        egoBox.Gap(carBox) < trajCfg.hardVehicleMarginM) continue;
                    rs.queued = false;
                    Vec2 rel{egoBox.center.x - carBox.center.x, egoBox.center.y - carBox.center.y};
                    float fwdD = Dot(rel, cFwd);
                    float latD = std::abs(Dot(rel, cRight));
                    float dz = std::abs(curZ - v.motion.pose.position.z);

                    float wantScale = 1.f;
                    // This is a following model. Cross traffic and oncoming
                    // cars retain their recorded timing and right of way.
                    float alignment = Dot(egoBox.forward,cFwd);
                    if (v.hasDriver && cSpd > 0.f && dz < 3.f && fwdD > 0.f &&
                        alignment > std::abs(Dot(egoBox.forward,cRight)) &&
                        latD < carBox.half.x + egoBox.Radius(cRight) + trajCfg.hardVehicleMarginM) {
                        // v*T + v²/(2b) <= usable gap + lead stopping distance.
                        float gap = fwdD - carBox.half.y - egoBox.Radius(cFwd);
                        float b = trajCfg.comfortBrakeMps2, bt = b * trajCfg.followTimeHeadwaySec;
                        float lead = std::max(0.f, static_cast<float>(st.speedMps) * alignment);
                        float usable = std::max(0.f, gap - trajCfg.followStandstillGapM);
                        float cap = std::sqrt(bt*bt + 2*b*usable + lead*lead) - bt;
                        wantScale = std::clamp(cap / cSpd, 0.f, 1.f);
                    }
                    float maxUp = trajCfg.maxAccelMps2 * simDtSec / std::max(cSpd, .1f);
                    rs.speedScale = std::min(wantScale, rs.speedScale + maxUp);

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
        w.deltaMs = static_cast<uint32_t>(std::round(simDtSec * 1000.f));
        w.ego = egoTemplate;
        w.ego.gear = st.gear;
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
        w.ego.steerRad = followState.initialized ? followState.prevSteerRad : egoTemplate.steerRad;
        w.road = std::move(rp.road);
        w.vehicles = std::move(curTraffic);
        w.pedestrians = std::move(curPeds);

        // Query nearby static objects from global index (75 m radius around simulated ego)
        for (const auto& ps : staticIndex) {
            float dx = ps.obj.pose.position.x - static_cast<float>(st.x);
            float dy = ps.obj.pose.position.y - static_cast<float>(st.y);
            float r = 75.f + ps.boundR;
            if (dx * dx + dy * dy <= r * r) {
                w.objects.push_back(ps.obj);
            }
        }

        // Check arrival
        float distGoal = std::hypot(static_cast<float>(st.x) - goalPt.x, static_cast<float>(st.y) - goalPt.y);
        if (!arrived && distGoal <= arrivalRadiusM) {
            arrived = true;
            arrivalSec = tSec;
        }

        // Ground-truth OBB SAT collision & clearance audit
        float minStaticGap = 999.f;
        for (const auto& ps : staticIndex) {
            float dx = ps.obj.pose.position.x - static_cast<float>(st.x);
            float dy = ps.obj.pose.position.y - static_cast<float>(st.y);
            float r = 12.f + ps.boundR;
            if (dx * dx + dy * dy > r * r) continue;
            for (const auto& sb : ps.worldBoxes) {
                if (sb.bottom > egoBox.top || sb.top < egoBox.bottom + 0.30f) continue;
                minStaticGap = std::min(minStaticGap, egoBox.Gap(sb));
            }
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
            float g = egoBox.Gap(vb);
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
            float g = egoBox.Gap(pb);
            minDynGap = std::min(minDynGap, g);
            if (g < -0.05f) colFlags |= 2u;
        }

        // Stuck detection for reverse-escape recovery (only before arrival)
        if (!arrived) {
            if (std::hypot(static_cast<float>(st.x) - stuckAnchor.x, static_cast<float>(st.y) - stuckAnchor.y) > 1.2f) {
                stuckAnchor = {static_cast<float>(st.x), static_cast<float>(st.y)};
                stuckTimer = 0.f;
            } else {
                stuckTimer += simDtSec;
            }
            if (stuckTimer > 2.2f && reverseUntil < tSec) {
                reverseUntil = tSec + 2.5f;
                stuckTimer = 0.f;
            }
        }

        // Plan & Follow
        // Live timers can overshoot the configured interval by a game tick.
        // Match captured decisions to the nearest plant step, including early
        // replans on route changes. Ordinary benchmark runs keep fixed cadence.
        bool replan = step % static_cast<int>(replanEvery) == 0;
        if (incident && tSec <= recTimes.back() + .5f * simDtSec) {
            replan = false;
            while (nextRecordedPlan < recTimes.size() && recTimes[nextRecordedPlan] <= tSec + .5f * simDtSec) {
                ++nextRecordedPlan;
                replan = true;
            }
        }
        float planUs = 0.f, followUs = 0.f;
        FollowOutput fol{};
        if (arrived) {
            fol.control = {0.f, 0.f, 1.f, true, smoothGrade};
        } else {
            if (replan || !activePlan) {
                historyPtrs.clear();
                for (const auto& h : historyStorage) historyPtrs.push_back(&h);
                TrajectoryConfig stepCfg = trajCfg;
                if (!incident) stepCfg.allowReverseEscape = (tSec < reverseUntil);
                const DrivingPlan* prevPtr = activePlan ? &*activePlan : nullptr;

                auto t0 = std::chrono::steady_clock::now();
                auto pred = PredictWorld(w, historyPtrs, predCfg);
                activePlan = PlanDriving(w, pred, pathCfg, stepCfg, nominalPhys, prevPtr);
                auto t1 = std::chrono::steady_clock::now();
                planUs = std::chrono::duration<float, std::micro>(t1 - t0).count();
            }

            auto tf0 = std::chrono::steady_clock::now();
            if (incident && activePlan->status != PlanStatus::FeasibleOptimal) {
                fol.control = {w.ego.steerRad, 0.f, 1.f, w.ego.motion.SpeedMps() < .25f, smoothGrade};
            } else {
                fol = FollowPlan(w.ego, *activePlan, gameMs, smoothGrade, followState, nominalPhys, followCfg);
            }
            auto tf1 = std::chrono::steady_clock::now();
            followUs = std::chrono::duration<float, std::micro>(tf1 - tf0).count();
            followState = fol.nextState;
        }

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
        so.segment = static_cast<uint32_t>(routeCursor);
        auto display = [](int model, int handle, const Motion& m) -> DisplayActor {
            return {model, handle, m.pose.position, m.pose.headingRad, XY(m.velocityMps)};
        };
        for (const auto& v : w.vehicles) so.vehicles.push_back(display(v.profile.modelId,v.handle,v.motion));
        for (const auto& p : w.pedestrians) so.pedestrians.push_back(display(p.model.modelId,p.handle,p.motion));
        so.planStatus = !arrived && activePlan ? static_cast<uint8_t>(activePlan->status) : 2;
        if (!arrived && activePlan && activePlan->Selected()) {
            so.violations = activePlan->Selected()->feasibility.violations;
            const auto& sel = activePlan->Selected()->trajectory;
            so.selectedProfile = static_cast<uint8_t>(sel.profile);
            so.selectedFamily = static_cast<uint8_t>(sel.pathId.family);
            for (const auto& s : sel.samples)
                so.planPts.push_back({s.position.x, s.position.y, s.headingRad});
        }
        so.collisionFlags = colFlags;
        so.trackingErrM = std::abs(fol.lateralErrorM);
        so.disturbanceEstMps2 = followState.disturbanceEstMps2;
        so.minStaticGapM = minStaticGap;
        so.minDynGapM = minDynGap;
        so.planUs = planUs;
        so.followUs = followUs;
        outputs.push_back(std::move(so));

        // Save lightweight world snapshot in history for PredictWorld
        w.objects.clear();
        w.objects.shrink_to_fit();
        w.road.waypoints.clear();
        if (!incident || replan) {
            historyStorage.push_back(std::move(w));
            while (historyStorage.size() > (incident ? 5 : kMaxHistory)) historyStorage.pop_front();
        }

        // The last reported pose and distance must be for the same tick.
        if (step == maxSteps || (arrived && std::abs(st.speedMps) < 0.2)) break;
        st = SimulateAxles(st, fol.control, plantPhys, simDtSec);
    }

    float finalDistGoal = std::hypot(static_cast<float>(st.x) - goalPt.x, static_cast<float>(st.y) - goalPt.y);

    // Emit binary output
    Write(static_cast<uint32_t>(outputs.size()));
    Write(static_cast<uint8_t>(arrived ? 1 : 0));
    Write(arrivalSec);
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
