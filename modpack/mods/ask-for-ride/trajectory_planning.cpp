#include "trajectory_planning.h"

#include "longitudinal_control.h"
#include "path_geometry.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>

namespace askride::planning {
namespace {

constexpr float kTau = 6.28318530717958647692f;

inline Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
inline Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
inline Vec2 operator*(Vec2 a, float s) { return {a.x * s, a.y * s}; }
inline Vec2 XY(Vec3 p) { return {p.x, p.y}; }
inline float Dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
inline float Length(Vec2 v) { return std::hypot(v.x, v.y); }
inline Vec2 HeadingDir(float h) { return {-std::sin(h), std::cos(h)}; }
inline Vec2 RightOf(Vec2 fwd) { return {fwd.y, -fwd.x}; }
inline float WrapAngle(float a) {
    float r = std::remainder(a, kTau);
    return std::isfinite(r) ? r : 0.f;
}

inline Bounds DefaultEgoBounds() {
    return {{-1.15f, -2.93f, -0.99f}, {1.15f, 2.61f, 0.87f}};
}

inline SolidPart BoundsToPart(const Bounds& b) {
    return {{0.5f * (b.min.x + b.max.x), 0.5f * (b.min.y + b.max.y), 0.5f * (b.min.z + b.max.z)},
            {0.5f * (b.max.x - b.min.x), 0.5f * (b.max.y - b.min.y), 0.5f * (b.max.z - b.min.z)},
            0.f};
}

// Oriented 2D box with vertical interval (matching local_paths.cpp SAT exactness).
struct Box2D {
    Vec2 center, right, forward, half;
    float bottom{}, top{};

    float Radius(Vec2 axis) const {
        return std::abs(Dot(right, axis)) * half.x + std::abs(Dot(forward, axis)) * half.y;
    }

    float Gap(const Box2D& other) const {
        Vec2 d = other.center - center;
        float gap = -1e6f;
        for (Vec2 axis : {right, forward, other.right, other.forward}) {
            gap = std::max(gap, std::abs(Dot(d, axis)) - Radius(axis) - other.Radius(axis));
        }
        return gap;
    }
};

Box2D MakeFootprint(const SolidPart& part, Vec2 posRel, float headingRad, float zRel,
                    float padLat = 0.f, float padLong = 0.f) {
    Vec2 fwd = HeadingDir(headingRad);
    Vec2 right = RightOf(fwd);
    Vec2 center = posRel + right * part.center.x + fwd * part.center.y;
    return {center, right, fwd, {part.half.x + padLat, part.half.y + padLong},
            zRel + part.center.z - part.half.z, zRel + part.center.z + part.half.z};
}

// Bound every footprint on the interpolated pose interval. In the midpoint
// frame each corner moves by at most R * |delta heading| / 2 from rotation.
// Only subdivide if the enclosing rectangle can touch the hard margin.
bool SweptConflict(const SolidPart& part, const Box2D& obstacle, float margin,
                   Vec2 a, float ha, float za, Vec2 b, float hb, float zb, int depth = 0) {
    float turn = WrapAngle(hb - ha);
    Vec2 mid = (a + b) * .5f;
    float h = ha + turn * .5f, z = (za + zb) * .5f;
    Box2D box = MakeFootprint(part, mid, h, z);
    float dz = std::abs(za - zb) * .5f;
    if (obstacle.bottom > box.top + dz || obstacle.top < box.bottom + .30f - dz) return false;
    float rotation = .5f * std::abs(turn) * std::hypot(std::abs(part.center.x) + part.half.x,
                                                       std::abs(part.center.y) + part.half.y);
    box.half.x += .5f * std::abs(Dot(b - a, box.right)) + rotation;
    box.half.y += .5f * std::abs(Dot(b - a, box.forward)) + rotation;
    if (box.Gap(obstacle) >= margin) return false;
    if (depth == 6) return true;
    return SweptConflict(part, obstacle, margin, a, ha, za, mid, h, z, depth + 1) ||
           SweptConflict(part, obstacle, margin, mid, h, z, b, hb, zb, depth + 1);
}

std::vector<Box2D> ExtractStaticBoxes(const WorldSnapshot& w, float maxDistM,
                                      const std::vector<CandidateTrajectory>& candidates,
                                      const SolidPart& ego, float buffer) {
    Vec3 origin = w.ego.motion.pose.position;
    // Cull distant terrain slices once for the whole batch. Enclose the
    // per-sample search below, including off-centre cars and swept motion.
    Vec3 lo{}, hi{};
    float step = 0.f;
    for (const auto& candidate : candidates) {
        for (size_t i = 0; i < candidate.samples.size(); ++i) {
            Vec3 p = candidate.samples[i].position;
            if (i) {
                Vec3 prev = candidate.samples[i-1].position;
                step = std::max(step, std::abs(p.x-prev.x) + std::abs(p.y-prev.y));
            }
            lo.x = std::min(lo.x, p.x-origin.x); hi.x = std::max(hi.x, p.x-origin.x);
            lo.y = std::min(lo.y, p.y-origin.y); hi.y = std::max(hi.y, p.y-origin.y);
            lo.z = std::min(lo.z, p.z-origin.z); hi.z = std::max(hi.z, p.z-origin.z);
        }
    }
    float reach = ego.half.x + ego.half.y + std::abs(ego.center.x) + std::abs(ego.center.y)
                + buffer + step + 1.f;
    lo.z += ego.center.z - ego.half.z;
    hi.z += ego.center.z + ego.half.z + .01f;
    std::vector<Box2D> boxes;
    auto addPart = [&](const Pose& pose, const SolidPart& part) {
        auto [p,right,fwd,half,bot,top] = geometry::Upright(pose,part,origin);
        Vec3 h = part.half;
        float pad = h.x + h.y + h.z;
        if (std::abs(p.x) > maxDistM + pad || std::abs(p.y) > maxDistM + pad) return;
        float r = reach + half.x + half.y;
        if (top < lo.z || bot > hi.z || p.x < lo.x-r || p.x > hi.x+r ||
            p.y < lo.y-r || p.y > hi.y+r) return;
        boxes.push_back({p, right, fwd, half, bot, top});
    };

    for (const auto& o : w.objects) {
        if (!o.collisionEnabled) continue;
        if (o.velocityMps && Length(XY(*o.velocityMps)) > 0.25f) continue;
        if (o.solids) {
            for (const auto& part : *o.solids) addPart(o.pose, part);
        } else if (o.model.bounds) {
            addPart(o.pose, BoundsToPart(*o.model.bounds));
        }
    }
    return boxes;
}

// --- Path sampling & projection helpers ---

struct PathSampleResult {
    Vec3 pos;
    float heading{};
    float curvature{};
    float grade{};
    float s{};
};

PathSampleResult SamplePathAt(const CandidatePath& path, float s, size_t* cursor = nullptr) {
    const auto& pts = path.points;
    if (pts.empty()) return {};
    if (pts.size() == 1 || s <= pts.front().distanceM) {
        if (cursor) *cursor = 0;
        float grade = 0.f;
        if (pts.size() >= 2) {
            float ds = std::max(0.1f, Length(XY(pts[1].position) - XY(pts[0].position)));
            grade = std::clamp((pts[1].position.z - pts[0].position.z) / ds, -0.35f, 0.35f);
        }
        return {pts.front().position, pts.front().headingRad, pts.front().curvaturePerM, grade, pts.front().distanceM};
    }
    if (s >= pts.back().distanceM) {
        if (cursor) *cursor = pts.size() - 2;
        const auto& last = pts.back();
        const auto& prev = pts[pts.size() - 2];
        float ds = std::max(0.1f, Length(XY(last.position) - XY(prev.position)));
        float grade = std::clamp((last.position.z - prev.position.z) / ds, -0.35f, 0.35f);
        float extra = s - last.distanceM;
        Vec2 d = HeadingDir(last.headingRad);
        return {{last.position.x + d.x * extra, last.position.y + d.y * extra, last.position.z + grade * extra},
                last.headingRad, 0.f, grade, s};
    }
    size_t idx = 1;
    if (cursor && *cursor < pts.size() - 1 && pts[*cursor].distanceM <= s) {
        idx = *cursor + 1;
        while (idx < pts.size() - 1 && pts[idx].distanceM < s) ++idx;
    } else {
        auto it = std::lower_bound(pts.begin(), pts.end(), s,
                                   [](const PathPoint& a, float val) { return a.distanceM < val; });
        idx = std::max<size_t>(1, static_cast<size_t>(it - pts.begin()));
    }
    if (cursor) *cursor = idx - 1;
    const auto& b = pts[idx];
    const auto& a = pts[idx - 1];
    float ds = b.distanceM - a.distanceM;
    float f = ds > 1e-5f ? (s - a.distanceM) / ds : 0.f;
    float dxy = std::max(0.1f, Length(XY(b.position) - XY(a.position)));
    float grade = std::clamp((b.position.z - a.position.z) / dxy, -0.35f, 0.35f);
    return {
        {a.position.x + f * (b.position.x - a.position.x),
         a.position.y + f * (b.position.y - a.position.y),
         a.position.z + f * (b.position.z - a.position.z)},
        WrapAngle(a.headingRad + f * WrapAngle(b.headingRad - a.headingRad)),
        a.curvaturePerM + f * (b.curvaturePerM - a.curvaturePerM),
        grade,
        s,
    };
}

struct PathProjection {
    float s{};
    float signedLat{};
    float absLat{1e9f};
    float cosAlign{-1.f};
    size_t segIdx{};
    bool valid{};
};

PathProjection ProjectOntoPath(const CandidatePath& path, Vec2 p, Vec2 pDir,
                               size_t startSeg = 0, size_t endSeg = std::numeric_limits<size_t>::max()) {
    PathProjection best;
    const auto& pts = path.points;
    if (pts.size() < 2) return best;
    size_t lo = std::min(startSeg, pts.size() - 2);
    size_t hi = std::min(endSeg, pts.size() - 2);
    for (size_t i = lo; i <= hi; ++i) {
        Vec2 a = XY(pts[i].position);
        Vec2 b = XY(pts[i + 1].position);
        Vec2 ab = b - a;
        float len2 = Dot(ab, ab);
        if (len2 < 1e-6f) continue;
        float frac = std::clamp(Dot(p - a, ab) / len2, 0.f, 1.f);
        Vec2 q = a + ab * frac;
        float dist = Length(p - q);
        if (dist < best.absLat) {
            float len = std::sqrt(len2);
            Vec2 tang = ab * (1.f / len);
            best.absLat = dist;
            best.signedLat = Dot(p - q, RightOf(tang));
            best.s = pts[i].distanceM + frac * (pts[i + 1].distanceM - pts[i].distanceM);
            best.cosAlign = Dot(pDir, tang);
            best.segIdx = i;
            best.valid = true;
        }
    }
    return best;
}

struct SpeedCeiling {
    float speed{};        // includes cruise, follow and stop targets
    float corner = 1e6f;  // independent of target speed, so a Slow profile sees the same bend
};

float LongitudinalFraction(float lateral, float limit) {
    const float ratio = lateral / std::max(.01f, limit);
    return std::sqrt(std::max(0.f, 1.f - ratio * ratio));
}

float TyreBrakeLimit(float lateral, const AxlePhysics& physics) {
    const float grip = float(physics.gripMps2);
    return std::min({float(physics.vehicle.brakeGainMps2), float(physics.vehicle.brakeLimitMps2),
                     grip * LongitudinalFraction(lateral, grip)});
}

// Plan the approach using normal braking. A stronger corrective brake must never
// move the planned braking point closer to the turn.
std::vector<SpeedCeiling> ComputeSpeedCeiling(const CandidatePath& path, float targetSpeedMps,
                                              float brakeLimitMps2, float stopDistanceM,
                                              const TrajectoryConfig& cfg, const AxlePhysics& physics) {
    const auto& pts = path.points;
    std::vector<SpeedCeiling> env(pts.size());
    const float latLimit = std::min(cfg.maxLatAccelMps2, float(physics.gripMps2));
    const float latTarget = std::max(0.f, std::min(cfg.comfortLatAccelMps2, latLimit));
    const float brake = std::min(brakeLimitMps2, TyreBrakeLimit(0.f, physics));
    for (size_t i = pts.size(); i-- > 0;) {
        const auto& p = pts[i];
        if (stopDistanceM >= 0.f && p.distanceM >= stopDistanceM) continue;
        const float k = std::abs(p.curvaturePerM);
        auto& cap = env[i];
        if (k > 1e-4f) cap.corner = std::sqrt(latTarget / k);
        cap.speed = std::clamp(targetSpeedMps, 0.f, cap.corner);
        if (i + 1 == pts.size()) continue;

        const auto& next = pts[i + 1];
        const float ds = std::max(.01f, next.distanceM - p.distanceM);
        const float dxy = std::max(.1f, Length(XY(next.position) - XY(p.position)));
        const float grade = std::clamp((next.position.z - p.position.z) / dxy, -.35f, .35f);
        const float gravity = float(GradeResistance(grade, physics.vehicle.gravityMps2));
        auto approach = [&](float limit, float exitSpeed) {
            const float exit2 = exitSpeed * exitSpeed;
            // Bound lateral demand at both ends using the full-braking entry speed
            // as an upper bound. Only the tyre force shares the friction ellipse.
            const float entry2 = std::min(limit * limit, exit2 + 2.f * ds * (brake + gravity));
            const float lateral = std::max(k * entry2, std::abs(next.curvaturePerM) * exit2);
            const float available = brake * LongitudinalFraction(lateral, latLimit) + gravity;
            return std::min(limit, std::sqrt(std::max(0.f, exit2 + 2.f * ds * available)));
        };
        cap.speed = approach(cap.speed, env[i+1].speed);
        cap.corner = approach(cap.corner, env[i+1].corner);
    }
    return env;
}

SpeedCeiling SampleEnvelopeSpeed(const CandidatePath& path, const std::vector<SpeedCeiling>& env, float s) {
    const auto& pts = path.points;
    if (pts.empty() || env.empty()) return {};
    if (s <= pts.front().distanceM) return env.front();
    if (s >= pts.back().distanceM) return env.back();
    auto it = std::lower_bound(pts.begin(), pts.end(), s,
                               [](const PathPoint& a, float val) { return a.distanceM < val; });
    if (it == pts.begin()) return env.front();
    size_t idx = static_cast<size_t>(it - pts.begin());
    float ds = pts[idx].distanceM - pts[idx - 1].distanceM;
    float f = ds > 1e-5f ? (s - pts[idx - 1].distanceM) / ds : 0.f;
    const auto& a = env[idx - 1];
    const auto& b = env[idx];
    return {a.speed + f * (b.speed - a.speed), a.corner + f * (b.corner - a.corner)};
}

constexpr float kSpeedResponseSec = .25f;

float ProfileBrakeLimit(SpeedProfileKind kind, float normalBrake, float speed,
                        float cornerSpeed, const TrajectoryConfig& cfg) {
    if (kind != SpeedProfileKind::Cruise && kind != SpeedProfileKind::Moderate &&
        kind != SpeedProfileKind::Slow) return normalBrake;
    // Match the axle controller's 0.25 s speed response. A low requested cruise
    // speed on a straight road is not a reason to brake harder.
    const float correction = (speed - cornerSpeed) / kSpeedResponseSec;
    return std::max(normalBrake, std::min(cfg.cornerBrakeMps2, correction));
}

// --- T1: Kinematic Envelope Trajectory ---

CandidateTrajectory RolloutKinematic(const CandidatePath& path, SpeedProfileKind kind,
                                     const WorldSnapshot& world, float targetSpeedMps,
                                     float brakeLimitMps2, float stopDistanceM,
                                     const TrajectoryConfig& cfg, const AxlePhysics& physics) {
    CandidateTrajectory cand;
    cand.pathId = path.id;
    cand.profile = kind;
    cand.lateralOffsetM = path.lateralOffsetM;
    cand.targetSpeedMps = targetSpeedMps;

    float dt = std::clamp(cfg.dtSec, 0.02f, 0.5f);
    int numSteps = std::max(1, static_cast<int>(std::round(cfg.horizonSec / dt)));
    cand.samples.reserve(static_cast<size_t>(numSteps + 1));

    Vec2 egoVel = XY(world.ego.motion.velocityMps);
    float v0 = std::max(0.f, Dot(egoVel, HeadingDir(world.ego.motion.pose.headingRad)));
    auto env = ComputeSpeedCeiling(path, targetSpeedMps, brakeLimitMps2, stopDistanceM, cfg, physics);

    float wb = world.ego.profile.wheelbaseM.value_or(static_cast<float>(physics.vehicle.wheelbaseM));
    float lock = world.ego.profile.steeringLockRad.value_or(static_cast<float>(physics.vehicle.steeringLockRad));

    float s = 0.f;
    float v = v0;
    auto pt0 = SamplePathAt(path, 0.f);
    float steer0 = std::clamp(std::atan(wb * pt0.curvature), -lock, lock);
    cand.samples.push_back({0.f, pt0.pos, pt0.heading, v, 0.f, pt0.curvature, steer0, 0.f, 0.f, 0.f});

    constexpr int kSub = 4;
    float h = dt / static_cast<float>(kSub);
    float pathLen = path.LengthM();
    for (int k = 1; k <= numSteps; ++k) {
        float vPrev = v;
        for (int sub = 0; sub < kSub; ++sub) {
            if (stopDistanceM >= 0.f && s >= stopDistanceM - 0.05f && v < 0.25f) {
                v = 0.f;
                break;
            }
            const auto ref = SampleEnvelopeSpeed(path, env, std::min(pathLen, s + 0.15f * v));
            float vDes = (stopDistanceM >= 0.f && s >= stopDistanceM - 0.05f) ? 0.f : ref.speed;
            float aDes = (vDes - v) / std::max(0.10f, h * 2.f);
            auto ptNow = SamplePathAt(path, s);
            float aLat = v * v * std::abs(ptNow.curvature);
            float gripFrac = std::sqrt(std::max(0.10f, 1.f - std::pow(aLat / std::max(2.f, cfg.maxLatAccelMps2), 2.f)));
            float thrust = float(MaxForwardAccelerationMps2(v, physics)) * gripFrac;
            float drag = static_cast<float>(physics.vehicle.dragPerM) * v * v;
            float grav = float(GradeResistance(ptNow.grade, physics.poweredGradeMps2));
            float aMax = std::min(cfg.maxAccelMps2, std::max(0.2f, thrust - drag - grav));
            const float brakingGrade = float(GradeResistance(ptNow.grade, physics.vehicle.gravityMps2));
            const float available = TyreBrakeLimit(aLat, physics) + brakingGrade + drag;
            const float limit = ProfileBrakeLimit(kind, brakeLimitMps2, v, ref.corner, cfg);
            float a = std::clamp(aDes, -std::min(limit, std::max(0.f, available)), aMax);
            float vNext = std::max(0.f, v + a * h);
            float ds = 0.5f * (v + vNext) * h;
            s += ds;
            v = vNext;
        }
        auto pt = SamplePathAt(path, s);
        float steer = std::clamp(std::atan(wb * pt.curvature), -lock, lock);
        float accel = (v - vPrev) / dt;
        cand.samples.push_back({k * dt, pt.pos, pt.heading, v, accel, pt.curvature, steer, 0.f, 0.f, s});
    }
    // Only treat the path endpoint as a hard stop boundary for Stop paths or an untruncated GPS end;
    // open-road preview horizons continue smoothly past the lattice sample window.
    bool hasHardEnd = (kind == SpeedProfileKind::ComfortStop || kind == SpeedProfileKind::EmergencyStop ||
                       path.id.family == PathFamily::Stop ||
                       (!world.road.truncated && world.road.availableM && *world.road.availableM < pathLen + 4.f));
    cand.remainingPathClearM = hasHardEnd ? std::max(0.f, pathLen - s) : 1e6f;
    return cand;
}

// --- T2: Closed-Loop V2 SimulateAxles() Rollout ---

int AxleSubsteps(float dt) {
    return std::max(1, static_cast<int>(std::ceil(dt / .05f)));
}

bool IsSkidding(const AxleState& a) {
    // Locked wheels during a stopped hold are not a moving skid.
    return std::abs(a.speedMps) > .5 && (a.front >= Grip::Skidding || a.rear >= Grip::Skidding);
}

CandidateTrajectory RolloutAxles(const CandidatePath& path, SpeedProfileKind kind,
                                 const WorldSnapshot& world, float targetSpeedMps,
                                 float brakeLimitMps2, float stopDistanceM,
                                 const TrajectoryConfig& cfg, const AxlePhysics& physics) {
    CandidateTrajectory cand;
    cand.pathId = path.id;
    cand.profile = kind;
    cand.lateralOffsetM = path.lateralOffsetM;
    cand.targetSpeedMps = targetSpeedMps;

    float dt = std::clamp(cfg.dtSec, 0.02f, 0.5f);
    int numSteps = std::max(1, static_cast<int>(std::round(cfg.horizonSec / dt)));
    cand.samples.reserve(static_cast<size_t>(numSteps + 1));

    const auto& ego = world.ego;
    Vec2 fwd0 = HeadingDir(ego.motion.pose.headingRad);
    Vec2 right0 = RightOf(fwd0);
    Vec2 vel0 = XY(ego.motion.velocityMps);

    AxleState a;
    a.x = ego.motion.pose.position.x;
    a.y = ego.motion.pose.position.y;
    a.headingRad = WrapAngle(ego.motion.pose.headingRad);
    a.speedMps = Dot(vel0, fwd0);
    a.rightMps = Dot(vel0, right0);
    a.yawRateRadS = ego.motion.angularVelocityRadS.z;
    a.gear = ego.gear;
    a.inertiaRatio = ego.transmissionInertiaRatio;
    a.inertiaSmooth = ego.transmissionAccelSmooth;
    a.front = Grip::Rolling;
    a.rear = Grip::Rolling;

    auto env = ComputeSpeedCeiling(path, targetSpeedMps, brakeLimitMps2, stopDistanceM, cfg, physics);

    float wb = static_cast<float>(physics.vehicle.wheelbaseM);
    float rearY = static_cast<float>(physics.vehicle.rearAxleYM);
    float lock = static_cast<float>(physics.vehicle.steeringLockRad);
    float steer = std::clamp(ego.steerRad, -lock, lock);
    float pathLen = path.LengthM();

    float distTraveled = 0.f;
    size_t segCursor = 0;
    float curZ = ego.motion.pose.position.z;
    float curCurv = path.points.empty() ? 0.f : path.points.front().curvaturePerM;
    cand.samples.push_back({0.f, {static_cast<float>(a.x), static_cast<float>(a.y), curZ},
                            static_cast<float>(a.headingRad), static_cast<float>(a.speedMps),
                            0.f, curCurv, steer, ego.gas, ego.brake, 0.f});

    // Substep at <= 0.05 s matching GTA SA physics ticks
    const int subSteps = AxleSubsteps(dt);
    float h = dt / static_cast<float>(subSteps);

    for (int k = 1; k <= numSteps; ++k) {
        float vPrev = static_cast<float>(a.speedMps);
        float lastGas = 0.f, lastBrake = 0.f, lastCurv = 0.f;
        for (int sub = 0; sub < subSteps; ++sub) {
            Vec2 pos{static_cast<float>(a.x), static_cast<float>(a.y)};
            Vec2 fwd = HeadingDir(static_cast<float>(a.headingRad));
            Vec2 right = RightOf(fwd);

            size_t lo = (segCursor >= 2) ? (segCursor - 2) : 0;
            size_t hi = segCursor + 24;
            auto proj = ProjectOntoPath(path, pos, fwd, lo, hi);
            if (!proj.valid) proj = ProjectOntoPath(path, pos, fwd);
            if (proj.valid) {
                segCursor = proj.segIdx;
                if (proj.s < pathLen - 0.5f) {
                    cand.maxTrackingErrorM = std::max(cand.maxTrackingErrorM, proj.absLat);
                }
            }
            float sCur = (proj.valid && proj.s < pathLen - 0.1f) ? proj.s : distTraveled;
            size_t tmpCur = segCursor;
            auto ptCur = SamplePathAt(path, sCur, &tmpCur);

            // Speed-adaptive Pure Pursuit at rear axle + lookahead curvature feedforward
            float spd = std::max(0.f, static_cast<float>(a.speedMps));
            float lookDist = std::clamp(3.6f + 0.38f * spd, 3.6f, 13.5f);
            size_t aimCur = tmpCur;
            auto ptAim = SamplePathAt(path, sCur + lookDist, &aimCur);
            Vec2 rearPos = pos + fwd * rearY;
            Vec2 toAim = XY(ptAim.pos) - rearPos;
            float localLeft = -Dot(toAim, right);
            float aimLen2 = std::max(1.0f, Dot(toAim, toAim));
            float kappaPP = 2.0f * localLeft / aimLen2;
            float kappaFF = 0.35f * ptCur.curvature + 0.65f * kappaPP;
            float steerDes = std::clamp(std::atan(wb * kappaFF), -lock, lock);
            float maxD = cfg.steerRateRadS * h;
            steer += std::clamp(steerDes - steer, -maxD, maxD);
            steer = std::clamp(steer, -lock, lock);

            // Longitudinal tracking against V2-feasible speed envelope
            bool pastStop = (stopDistanceM >= 0.f && sCur >= stopDistanceM - 0.5f);
            const auto ref = SampleEnvelopeSpeed(path, env, std::min(pathLen, sCur + 0.20f * spd));
            float vRef = pastStop ? 0.f : ref.speed;
            bool holdStop = pastStop || (stopDistanceM >= 0.f && sCur >= stopDistanceM - 1.0f && vRef < 0.3f);
            const float limit = ProfileBrakeLimit(kind, brakeLimitMps2, spd, ref.corner, cfg);
            float aDes = std::clamp((vRef - static_cast<float>(a.speedMps)) / kSpeedResponseSec,
                                    -limit, cfg.maxAccelMps2);
            float grade = ptCur.grade;
            float grav = float(GradeResistance(grade, physics.poweredGradeMps2));
            float drag = static_cast<float>(physics.vehicle.dragPerM) * spd * spd;
            float aNet = aDes + grav + drag;
            const float brakingGrade = float(GradeResistance(grade, physics.vehicle.gravityMps2));
            if (aNet < 0.f) aNet = std::min(0.f, aDes + brakingGrade + drag);

            float gas = 0.f, brake = 0.f;
            bool handbrake = false;
            if (holdStop && spd < 0.45f) {
                brake = 1.f;
                handbrake = true;
            } else if (aNet > 0.12f && !holdStop) {
                float fullThrust = std::max(1.5f, float(FullThrottleMps2(a, physics)));
                float steerRatio = std::abs(steer) / std::max(0.1f, lock);
                float steerScale = 1.f - 0.35f * steerRatio * steerRatio;
                gas = std::clamp((aNet / fullThrust) * steerScale, 0.f, 1.f);
            } else if (aNet < -0.15f || holdStop) {
                // SimulateAxles limits combined force at each contact. A second
                // grip cap based on yaw alone could release the brakes in a skid.
                const float gain = float(physics.vehicle.brakeGainMps2);
                brake = gain > 0.f ? std::clamp(-aNet / gain, 0.f, 1.f) : 0.f;
                if (holdStop) brake = std::max(brake, 0.35f);
            }

            double prevX = a.x, prevY = a.y;
            a = SimulateAxles(a, {steer, gas, brake, handbrake, grade}, physics, h);
            // Sample Z at the same instant as XY, including the last substep.
            if (sub+1 == subSteps) {
                Vec2 tangent = HeadingDir(ptCur.heading);
                float along = float((a.x-prevX)*tangent.x + (a.y-prevY)*tangent.y);
                curZ = SamplePathAt(path, sCur + along, &tmpCur).pos.z;
            }
            distTraveled += static_cast<float>(std::hypot(a.x - prevX, a.y - prevY));
            if (IsSkidding(a)) ++cand.skiddingSteps;
            lastGas = gas;
            lastBrake = brake;
            lastCurv = (spd > 0.5f) ? static_cast<float>(a.yawRateRadS / spd) : ptCur.curvature;
        }
        float accel = (static_cast<float>(a.speedMps) - vPrev) / dt;
        cand.samples.push_back({k * dt, {static_cast<float>(a.x), static_cast<float>(a.y), curZ},
                                static_cast<float>(a.headingRad), static_cast<float>(a.speedMps),
                                accel, lastCurv, steer, lastGas, lastBrake, distTraveled});
    }
    // Remaining clear path length from final projected station
    Vec2 endPos{static_cast<float>(a.x), static_cast<float>(a.y)};
    auto endProj = ProjectOntoPath(path, endPos, HeadingDir(static_cast<float>(a.headingRad)),
                                   segCursor >= 2 ? segCursor - 2 : 0, segCursor + 24);
    float endS = endProj.valid ? endProj.s : distTraveled;
    bool hasHardEnd = (kind == SpeedProfileKind::ComfortStop || kind == SpeedProfileKind::EmergencyStop ||
                       path.id.family == PathFamily::Stop ||
                       (!world.road.truncated && world.road.availableM && *world.road.availableM < pathLen + 4.f));
    cand.remainingPathClearM = hasHardEnd ? std::max(0.f, pathLen - endS) : 1e6f;
    return cand;
}

// Find earliest leader along path for a prediction-coupled Follow profile.
struct LeaderInfo {
    bool found{};
    float stopDistM = -1.f;
    float matchSpeedMps{};
};

LeaderInfo FindPathLeader(const CandidatePath& path, const WorldSnapshot& world,
                          const WorldPrediction& prediction, const TrajectoryConfig& cfg) {
    LeaderInfo best;
    float bestS = 1e9f;
    SolidPart egoPart = BoundsToPart(world.ego.profile.bounds.value_or(DefaultEgoBounds()));
    float egoFront = std::max(0.5f, egoPart.center.y + egoPart.half.y);

    // Fast path AABB for broad-phase actor culling
    float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
    for (const auto& pt : path.points) {
        minX = std::min(minX, pt.position.x);
        maxX = std::max(maxX, pt.position.x);
        minY = std::min(minY, pt.position.y);
        maxY = std::max(maxY, pt.position.y);
    }

    for (const auto& actor : prediction.actors) {
        if (actor.modes.empty() || actor.modes[0].samples.empty()) continue;
        SolidPart actPart = BoundsToPart(actor.bounds);
        float latLimit = egoPart.half.x + actPart.half.x + 0.35f;

        for (float tCheck : {0.f, 1.5f}) {
            auto p = InterpolateMode(actor.modes[0], tCheck);
            float pad = latLimit + 2.0f;
            if (p.position.x < minX - pad || p.position.x > maxX + pad ||
                p.position.y < minY - pad || p.position.y > maxY + pad) continue;
            auto proj = ProjectOntoPath(path, XY(p.position), HeadingDir(p.headingRad));
            if (!proj.valid || proj.s < 1.5f || proj.absLat > latLimit) continue;
            // Compare against the road at the leader, including on steep approaches.
            if (std::abs(p.position.z - SamplePathAt(path, proj.s, &proj.segIdx).pos.z) > 3.f) continue;
            // Same-direction or stationary actor
            if (p.speedMps > 1.0f && proj.cosAlign < 0.35f) continue;
            // Adjust leader station back to t=0 reference if found at future tCheck
            float sEff = std::max(1.0f, proj.s - p.speedMps * tCheck);
            if (sEff < bestS) {
                bestS = sEff;
                best.found = true;
                float actRear = std::max(0.3f, actPart.half.y - actPart.center.y);
                float gap = egoFront + actRear + cfg.followStandstillGapM;
                if (p.speedMps < 0.4f) {
                    best.matchSpeedMps = 0.f;
                    best.stopDistM = std::max(0.5f, proj.s - gap);
                } else {
                    best.matchSpeedMps = std::min(cfg.desiredSpeedMps, p.speedMps);
                    best.stopDistM = -1.f;
                }
            }
            break;
        }
    }
    return best;
}

// Revalidate remaining tail of previous selected trajectory (explicit input, zero hidden state).
std::optional<CandidateTrajectory> BuildPreviousTail(const WorldSnapshot& world,
                                                     const DrivingPlan* prev,
                                                     const TrajectoryConfig& cfg,
                                                     const AxlePhysics& physics) {
    if (!prev || prev->status != PlanStatus::FeasibleOptimal || prev->recovery) return std::nullopt;
    const auto* sel = prev->Selected();
    if (!sel || sel->trajectory.samples.size() < 2) return std::nullopt;
    // A PreviousTail would run the forward controller. Reverse candidates carry
    // their own start time and are simulated again from the measured pose.
    if (sel->trajectory.profile == SpeedProfileKind::ReverseEscape) return std::nullopt;
    if (world.gameMs < prev->gameMs) return std::nullopt;

    float shiftSec = static_cast<float>(world.gameMs - prev->gameMs) * 1e-3f;
    const auto& oldSamples = sel->trajectory.samples;
    float oldEnd = oldSamples.back().tSec;
    if (shiftSec < 0.f || shiftSec > oldEnd - 0.5f) return std::nullopt;

    auto sampleOld = [&](float t) {
        if (t <= oldSamples.front().tSec) return oldSamples.front();
        if (t >= oldSamples.back().tSec) {
            auto last = oldSamples.back();
            float extra = t - last.tSec;
            Vec2 d = HeadingDir(last.headingRad);
            last.tSec = t;
            last.position.x += d.x * last.speedMps * extra;
            last.position.y += d.y * last.speedMps * extra;
            last.distanceM += std::max(0.f, last.speedMps) * extra;
            last.accelMps2 = 0.f;
            last.curvaturePerM = 0.f;
            last.steerRad = 0.f;
            last.gas = 0.f;
            last.brake = last.speedMps > 0.f ? 0.f : 1.f;
            return last;
        }
        auto it = std::lower_bound(oldSamples.begin(), oldSamples.end(), t,
                                   [](const TrajectorySample& s, float val) { return s.tSec < val; });
        if (it == oldSamples.begin()) return *it;
        const auto& b = *it;
        const auto& a = *(it - 1);
        float f = (b.tSec > a.tSec) ? (t - a.tSec) / (b.tSec - a.tSec) : 0.f;
        return TrajectorySample{
            t,
            {a.position.x + f * (b.position.x - a.position.x),
             a.position.y + f * (b.position.y - a.position.y),
             a.position.z + f * (b.position.z - a.position.z)},
            WrapAngle(a.headingRad + f * WrapAngle(b.headingRad - a.headingRad)),
            a.speedMps + f * (b.speedMps - a.speedMps),
            a.accelMps2 + f * (b.accelMps2 - a.accelMps2),
            a.curvaturePerM + f * (b.curvaturePerM - a.curvaturePerM),
            a.steerRad + f * (b.steerRad - a.steerRad),
            a.gas + f * (b.gas - a.gas),
            a.brake + f * (b.brake - a.brake),
            a.distanceM + f * (b.distanceM - a.distanceM),
        };
    };

    auto startOld = sampleOld(shiftSec);
    Vec2 egoPos = XY(world.ego.motion.pose.position);
    float posErr = Length(XY(startOld.position) - egoPos);
    float hdgErr = std::abs(WrapAngle(startOld.headingRad - world.ego.motion.pose.headingRad));
    if (posErr > 1.5f || hdgErr > 0.45f) return std::nullopt; // diverged from previous plan

    CandidateTrajectory cand;
    cand.pathId = sel->trajectory.pathId;
    cand.profile = SpeedProfileKind::PreviousTail;
    cand.lateralOffsetM = sel->trajectory.lateralOffsetM;
    cand.targetSpeedMps = sel->trajectory.targetSpeedMps;
    cand.maxTrackingErrorM = posErr;
    cand.remainingPathClearM = sel->trajectory.remainingPathClearM;

    float dt = std::clamp(cfg.dtSec, 0.02f, 0.5f);
    int numSteps = std::max(1, static_cast<int>(std::round(cfg.horizonSec / dt)));
    cand.samples.reserve(static_cast<size_t>(numSteps + 1));
    // The old poses alone are not reachable after tracking error. Replay the
    // remaining inputs from the measured state and audit the resulting poses.
    const auto& ego = world.ego;
    Vec2 fwd = HeadingDir(ego.motion.pose.headingRad);
    AxleState a;
    a.x = egoPos.x;
    a.y = egoPos.y;
    a.headingRad = ego.motion.pose.headingRad;
    a.speedMps = Dot(XY(ego.motion.velocityMps), fwd);
    a.rightMps = Dot(XY(ego.motion.velocityMps), RightOf(fwd));
    a.yawRateRadS = ego.motion.angularVelocityRadS.z;
    a.gear = ego.gear;
    a.inertiaRatio = ego.transmissionInertiaRatio;
    a.inertiaSmooth = ego.transmissionAccelSmooth;
    float steer = ego.steerRad, distance = 0.f;
    auto last = startOld;
    cand.samples.push_back({0.f, ego.motion.pose.position, ego.motion.pose.headingRad,
                            static_cast<float>(a.speedMps), startOld.accelMps2,
                            startOld.curvaturePerM, steer, ego.gas, ego.brake, 0.f});
    const int subSteps = AxleSubsteps(dt);
    const float h = dt / subSteps;
    for (int k = 1; k <= numSteps; ++k) {
        auto ref = sampleOld(shiftSec + k * dt);
        float grade = std::clamp((ref.position.z - last.position.z) /
                                 std::max(.1f, ref.distanceM - last.distanceM), -.35f, .35f);
        auto s = ref;
        s.tSec = k * dt;
        if (cfg.model == TrajectoryModel::AxlesRollout) {
            double v0 = a.speedMps;
            for (int j = 0; j < subSteps; ++j) {
                double x = a.x, y = a.y;
                float limit = cfg.steerRateRadS * h;
                steer += std::clamp(ref.steerRad - steer, -limit, limit);
                a = SimulateAxles(a, {steer, ref.gas, ref.brake, ref.brake >= 1.f && ref.speedMps == 0.f, grade},
                                  physics, h);
                distance += static_cast<float>(std::hypot(a.x - x, a.y - y));
                if (IsSkidding(a)) ++cand.skiddingSteps;
            }
            s.position.x = static_cast<float>(a.x);
            s.position.y = static_cast<float>(a.y);
            s.speedMps = static_cast<float>(a.speedMps);
            s.accelMps2 = static_cast<float>((a.speedMps - v0) / dt);
            s.headingRad = static_cast<float>(a.headingRad);
            s.steerRad = steer;
            s.distanceM = distance;
            s.curvaturePerM = std::abs(a.speedMps) > .5 ? static_cast<float>(a.yawRateRadS / a.speedMps) : 0.f;
        } else {
            Vec2 delta = XY(ref.position) - XY(startOld.position);
            Vec2 right = RightOf(fwd);
            Vec2 old = HeadingDir(startOld.headingRad);
            Vec2 p = egoPos + right * Dot(delta, RightOf(old)) + fwd * Dot(delta, old);
            s.position.x = p.x;
            s.position.y = p.y;
            s.headingRad = WrapAngle(ref.headingRad - startOld.headingRad + ego.motion.pose.headingRad);
            s.distanceM = ref.distanceM - startOld.distanceM;
        }
        s.position.z += ego.motion.pose.position.z - startOld.position.z;
        cand.maxTrackingErrorM = std::max(cand.maxTrackingErrorM, Length(XY(s.position) - XY(ref.position)));
        cand.samples.push_back(s);
        last = ref;
    }
    cand.remainingPathClearM -= std::max(0.f, cand.samples.back().distanceM + startOld.distanceM -
                                              oldSamples.back().distanceM);
    return cand;
}

float PseudoHuber(float x, float delta) {
    float r = x / std::max(0.1f, delta);
    return delta * (std::sqrt(1.f + r * r) - 1.f);
}

constexpr uint32_t kReverseBrakeMs = 1350;
constexpr uint32_t kReverseStopMs = 2350;

} // namespace

std::vector<CandidateTrajectory> GenerateTrajectories(const WorldSnapshot& world,
                                                      const WorldPrediction& prediction,
                                                      const CandidatePaths& paths,
                                                      const TrajectoryConfig& config,
                                                      const AxlePhysics& physics,
                                                      const DrivingPlan* previousPlan) {
    std::vector<CandidateTrajectory> out;

    auto rollout = [&](const CandidatePath& path, SpeedProfileKind kind,
                       float targetSpeed, float brakeLim, float stopDist) {
        if (config.model == TrajectoryModel::KinematicEnvelope) {
            return RolloutKinematic(path, kind, world, targetSpeed, brakeLim, stopDist, config, physics);
        }
        return RolloutAxles(path, kind, world, targetSpeed, brakeLim, stopDist, config, physics);
    };

    const float vCruise = std::max(1.0f, config.desiredSpeedMps);
    const float vCur = std::max(0.f, Dot(XY(world.ego.motion.velocityMps),
                                         HeadingDir(world.ego.motion.pose.headingRad)));

    bool addedStop = false;
    for (const auto& path : paths) {
        if (path.points.size() < 2) continue;

        if (path.id.family == PathFamily::Stop) {
            float stopD = path.LengthM();
            out.push_back(rollout(path, SpeedProfileKind::ComfortStop, std::min(vCur, vCruise),
                                  config.comfortBrakeMps2, stopD));
            // A stop point on the lattice can be metres ahead of a stationary
            // car. Emergency braking must never accelerate to reach it.
            float brakeD = vCur*vCur / (2.f * config.emergencyBrakeMps2);
            out.push_back(rollout(path, SpeedProfileKind::EmergencyStop, vCur, config.emergencyBrakeMps2,
                                  std::min(stopD, brakeD)));
            addedStop = true;
            continue;
        }

        // Core speed family: Cruise, Moderate (yield), Slow (cautious slip-behind).
        // When approaching the untruncated end of the GPS route (true destination), brake smoothly to stop at path end.
        float routeStopDist = (!world.road.truncated && world.road.availableM &&
                               *world.road.availableM < path.LengthM() + 4.f)
                                  ? std::max(0.f, path.LengthM() - 1.0f)
                                  : -1.f;
        out.push_back(rollout(path, SpeedProfileKind::Cruise, vCruise, config.comfortBrakeMps2, routeStopDist));
        out.push_back(rollout(path, SpeedProfileKind::Moderate, 0.65f * vCruise, config.comfortBrakeMps2, routeStopDist));
        const float vSlow = 0.35f * vCruise;
        out.push_back(rollout(path, SpeedProfileKind::Slow, vSlow, config.comfortBrakeMps2, routeStopDist));
        // Roll-through candidate: at high desired speeds 0.35 * vCruise is still too fast for
        // tight weaves, leaving a dead zone between Slow and stopping.
        if (vSlow > 10.0f) {
            const float vRollThrough = std::min(0.18f * vCruise, 8.0f);
            out.push_back(rollout(path, SpeedProfileKind::Slow, vRollThrough, config.comfortBrakeMps2, routeStopDist));
        }

        // Prediction-coupled Follow profile when a slower/stopped leader shares this path
        auto leader = FindPathLeader(path, world, prediction, config);
        if (leader.found) {
            if (leader.stopDistM >= 0.f) {
                out.push_back(rollout(path, SpeedProfileKind::Follow, vCruise, config.comfortBrakeMps2,
                                      leader.stopDistM));
            } else if (leader.matchSpeedMps < 0.90f * vCruise) {
                out.push_back(rollout(path, SpeedProfileKind::Follow, leader.matchSpeedMps,
                                      config.comfortBrakeMps2, -1.f));
            }
        }

        // Always provide brake-to-stop (or true HoldStopped when vCur < 0.8 m/s) along primary Follow lane.
        // Cap targetSpeed to vCur so braking begins immediately on tick 0 without accelerating into a buffer.
        if (path.id.family == PathFamily::Follow) {
            if (vCur < 0.8f) {
                out.push_back(rollout(path, SpeedProfileKind::ComfortStop, 0.f, config.comfortBrakeMps2, 0.f));
                out.push_back(rollout(path, SpeedProfileKind::EmergencyStop, 0.f, config.emergencyBrakeMps2, 0.f));
            } else {
                float comfStop = std::min(path.LengthM(), (vCur * vCur) / (2.f * config.comfortBrakeMps2));
                float emergStop = std::min(path.LengthM(), (vCur * vCur) / (2.f * config.emergencyBrakeMps2));
                out.push_back(rollout(path, SpeedProfileKind::ComfortStop, vCur, config.comfortBrakeMps2, comfStop));
                out.push_back(rollout(path, SpeedProfileKind::EmergencyStop, vCur, config.emergencyBrakeMps2, emergStop));
            }
            addedStop = true;
        }
    }

    // If no Follow or Stop path existed (e.g. steering-fan fallback or empty path), guarantee a brake/hold candidate
    if (!addedStop) {
        if (!paths.empty() && paths.front().points.size() >= 2) {
            float emergStop = (vCur < 0.8f) ? 0.f :
                std::min(paths.front().LengthM(), (vCur * vCur) / (2.f * config.emergencyBrakeMps2));
            out.push_back(rollout(paths.front(), SpeedProfileKind::EmergencyStop, vCur < 0.8f ? 0.f : vCur,
                                  config.emergencyBrakeMps2, emergStop));
        } else {
            // Build minimal straight-ahead braking path from ego pose so NoCandidates never happens
            CandidatePath straight;
            straight.id.family = PathFamily::Stop;
            Vec3 p0 = world.ego.motion.pose.position;
            float h0 = world.ego.motion.pose.headingRad;
            Vec2 dir = HeadingDir(h0);
            float stopLen = std::max(2.f, (vCur * vCur) / (2.f * config.emergencyBrakeMps2) + 1.f);
            for (int i = 0; i <= 10; ++i) {
                float d = stopLen * static_cast<float>(i) / 10.f;
                straight.points.push_back({{p0.x + dir.x * d, p0.y + dir.y * d, p0.z}, h0, 0.f, d});
            }
            float emergStop = (vCur < 0.8f) ? 0.f : (vCur * vCur) / (2.f * config.emergencyBrakeMps2);
            out.push_back(rollout(straight, SpeedProfileKind::EmergencyStop, vCur < 0.8f ? 0.f : vCur,
                                  config.emergencyBrakeMps2, emergStop));
        }
    }

    // Independently revalidate remaining tail of previous plan (if consistent)
    if (auto tail = BuildPreviousTail(world, previousPlan, config, physics)) {
        out.push_back(std::move(*tail));
    }

    // Reverse-escape recovery trajectories simulated directly through V2 SimulateAxles (gas < 0)
    // when explicitly requested at low speed (e.g., wedged nose-to-corner behind a stopped blocker).
    if (config.allowReverseEscape && vCur < 1.2f) {
        constexpr float kReverseSpeed = -3.2f;
        constexpr float kBrakeSec = kReverseBrakeMs / 1000.f;
        constexpr float kStopSec = kReverseStopMs / 1000.f;
        uint32_t startMs = world.gameMs;
        if (previousPlan && previousPlan->status == PlanStatus::FeasibleOptimal &&
            previousPlan->gameMs <= world.gameMs) {
            const auto* selected = previousPlan->Selected();
            if (selected && selected->trajectory.profile == SpeedProfileKind::ReverseEscape) {
                startMs = selected->trajectory.reverseStartMs.value_or(previousPlan->gameMs);
            }
        }
        const float elapsed = float(world.gameMs - startMs) * .001f;
        const auto& ego = world.ego;
        Vec2 fwd0 = HeadingDir(ego.motion.pose.headingRad);
        Vec2 right0 = RightOf(fwd0);
        Vec2 vel0 = XY(ego.motion.velocityMps);
        float lock = static_cast<float>(physics.vehicle.steeringLockRad);
        float dt = std::clamp(config.dtSec, 0.02f, 0.5f);
        int numSteps = std::max(1, static_cast<int>(std::round(config.horizonSec / dt)));
        const int subSteps = AxleSubsteps(dt);
        float h = dt / static_cast<float>(subSteps);
        float grade0 = 0.f;
        if (std::abs(ego.motion.pose.forward.z) < 0.9f) {
            float fz = ego.motion.pose.forward.z;
            grade0 = std::clamp(fz / std::sqrt(std::max(0.1f, 1.f - fz * fz)), -0.35f, 0.35f);
        }

        // Five reverse steering variants: straight, moderate L/R, full lock L/R
        const std::array<std::pair<int, float>, 5> revSteers{{
            {0, 0.f}, {1, 0.55f * lock}, {-1, -0.55f * lock}, {2, lock}, {-2, -lock},
        }};
        for (auto [variant, targetSteer] : revSteers) {
            CandidateTrajectory rev;
            rev.pathId = {.family = PathFamily::Avoid, .maneuver = variant};
            rev.profile = SpeedProfileKind::ReverseEscape;
            rev.reverseStartMs = startMs;
            rev.lateralOffsetM = static_cast<float>(variant) * 0.6f;
            rev.targetSpeedMps = elapsed < kBrakeSec ? kReverseSpeed : 0.f;
            rev.remainingPathClearM = 1e6f;
            rev.samples.reserve(static_cast<size_t>(numSteps + 1));

            AxleState a;
            a.x = ego.motion.pose.position.x;
            a.y = ego.motion.pose.position.y;
            a.headingRad = WrapAngle(ego.motion.pose.headingRad);
            a.speedMps = Dot(vel0, fwd0);
            a.rightMps = Dot(vel0, right0);
            a.yawRateRadS = ego.motion.angularVelocityRadS.z;
            a.gear = ego.gear;
            a.inertiaRatio = ego.transmissionInertiaRatio;
            a.inertiaSmooth = ego.transmissionAccelSmooth;
            a.front = Grip::Rolling;
            a.rear = Grip::Rolling;

            float steer = std::clamp(ego.steerRad, -lock, lock);
            float distAcc = 0.f;
            float z0 = ego.motion.pose.position.z;
            rev.samples.push_back({0.f, {static_cast<float>(a.x), static_cast<float>(a.y), z0},
                                   static_cast<float>(a.headingRad), static_cast<float>(a.speedMps),
                                   0.f, 0.f, steer, 0.f, 0.f, 0.f});

            for (int k = 1; k <= numSteps; ++k) {
                float tStart = elapsed + (k - 1) * dt;
                float vPrev = static_cast<float>(a.speedMps);
                // Keep the shift brake visible even when the car stops mid-sample.
                const bool shifting = vPrev > kDirectionChangeSpeedMps;
                float lastGas = 0.f, lastBrake = 0.f;
                for (int sub = 0; sub < subSteps; ++sub) {
                    const float tNow = tStart + sub * h;
                    float maxD = config.steerRateRadS * h;
                    steer += std::clamp(targetSteer - steer, -maxD, maxD);
                    steer = std::clamp(steer, -lock, lock);

                    // Decelerate from the measured speed over the remaining time.
                    const float speed = static_cast<float>(a.speedMps);
                    const bool stopping = shifting || tNow >= kBrakeSec;
                    const float aNeed = stopping ? -speed / std::max(h, kStopSec - tNow)
                        : std::clamp((kReverseSpeed - speed) * 2.2f, -3.f, 3.f);
                    // Approximate the short arc by the local slope along the initial heading.
                    const float grade = grade0 * Dot(HeadingDir(float(a.headingRad)), fwd0);
                    const auto pedals = ComputePedals(a, physics, grade, h, {
                        .reverse = true, .stopTarget = stopping, .accelMps2 = aNeed,
                        .throttleScale = tNow >= kStopSec ? 0.f : 1.f,
                    });
                    double px = a.x, py = a.y;
                    a = SimulateAxles(a, {steer, pedals.gas, pedals.brake, pedals.handbrake, grade}, physics, h);
                    distAcc += static_cast<float>(std::hypot(a.x - px, a.y - py));
                    if (IsSkidding(a)) ++rev.skiddingSteps;
                    lastGas = pedals.gas;
                    lastBrake = pedals.brake;
                }
                float accel = (static_cast<float>(a.speedMps) - vPrev) / dt;
                float curv = (std::abs(a.speedMps) > 0.4) ? static_cast<float>(a.yawRateRadS / a.speedMps) : 0.f;
                const Vec2 pos{float(a.x), float(a.y)};
                const float z = z0 + grade0 * Dot(pos - XY(ego.motion.pose.position), fwd0);
                rev.samples.push_back({k * dt, {pos.x, pos.y, z},
                                       static_cast<float>(a.headingRad), static_cast<float>(a.speedMps),
                                       accel, curv, steer, lastGas, lastBrake, distAcc});
            }
            out.push_back(std::move(rev));
        }
    }

    return out;
}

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

DrivingPlan EvaluateBatch(const WorldSnapshot& world, const WorldPrediction& prediction,
                          std::vector<CandidateTrajectory> candidates, const TrajectoryConfig& config,
                          ClearanceRecovery* recovery) {
    DrivingPlan plan;
    plan.frame = world.frame;
    plan.gameMs = world.gameMs;
    if (candidates.empty()) return plan;

    Vec3 origin = world.ego.motion.pose.position;
    SolidPart egoPart = BoundsToPart(world.ego.profile.bounds.value_or(DefaultEgoBounds()));
    float maxSearch = std::max(55.f, config.desiredSpeedMps * config.horizonSec + 20.f);
    auto staticBoxes = ExtractStaticBoxes(world, maxSearch, candidates, egoPart,
                                         std::max(config.softStaticBufferM, config.hardStaticMarginM));
    std::vector<ClosePart> close;
    if (recovery) {
        const auto car = MakeFootprint(egoPart, {}, world.ego.motion.pose.headingRad, 0.f);
        std::vector<ClearanceRecovery::Part> current;
        std::erase_if(staticBoxes, [&](const Box2D& b) {
            if (b.bottom > car.top || b.top < car.bottom+.30f) return false;
            float gap = car.Gap(b);
            if (!(gap > 0.f && gap < config.hardStaticMarginM)) return false;
            Vec3 center{origin.x+b.center.x, origin.y+b.center.y, origin.z+(b.bottom+b.top)*.5f};
            if (!recovery->closeParts.empty()) {
                const auto& old = recovery->closeParts;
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
        if (close.empty()) return plan;
        recovery->closeParts = std::move(current);
    }

    // Build preferred-lane guide polyline for true route progress & lateral-deviation scoring
    // (consistent with GenerateLocalPaths corner rounding, while penalizing/rejecting off-corridor drift).
    struct GuidePt {
        Vec2 p;
        float s{};
    };
    std::vector<GuidePt> guideLine;
    std::vector<geometry::Segment> routeSegs;
    float leftForwardLimitM = -2.7f;
    if (world.road.match && !world.road.waypoints.empty()) {
        routeSegs = geometry::Corridor(world.road, origin, maxSearch + 30.f);
        if (!routeSegs.empty()) {
            geometry::Guide guide{routeSegs, geometry::HomeLane(routeSegs), 0.f};
            const auto& first = routeSegs.front();
            for (const auto& lane : first.lanes) {
                Vec2 offset = lane.anchor - first.lanes[guide.lane].anchor;
                leftForwardLimitM = std::min(leftForwardLimitM, Dot(offset, RightOf(first.axis)) - 2.7f);
            }
            float sMin = std::max(-10.f, routeSegs.front().start);
            float sMax = routeSegs.back().end;
            float stepM = 2.0f;
            int nPts = std::max(2, static_cast<int>(std::ceil((sMax - sMin) / stepM)) + 1);
            guideLine.reserve(static_cast<size_t>(nPts));
            for (int i = 0; i < nPts; ++i) {
                float sVal = std::min(sMax, sMin + i * stepM);
                guideLine.push_back({guide.At(sVal), sVal});
            }
        }
    }
    auto projectRoute = [&](Vec2 posRel, float& outS, float& outLat) -> bool {
        if (guideLine.size() < 2) return false;
        // Last non-degenerate segment, so a tiny tail doesn't defeat the overshoot check.
        size_t lastSeg = guideLine.size() - 2;
        while (lastSeg > 0 && Length(guideLine[lastSeg + 1].p - guideLine[lastSeg].p) < 0.05f) --lastSeg;

        float bestD = 1e9f;
        bool found = false;
        for (size_t i = 0; i <= lastSeg; ++i) {
            Vec2 a = guideLine[i].p, b = guideLine[i + 1].p;
            Vec2 delta = b - a;
            float segLen = Length(delta);
            if (segLen < 0.05f) continue;
            Vec2 axis = delta * (1.f / segLen);
            Vec2 rel = posRel - a;
            float alongRaw = Dot(rel, axis);
            float along = std::clamp(alongRaw, 0.f, segLen);
            Vec2 q = a + axis * along;
            float d = Length(posRel - q);
            if (d < bestD) {
                bestD = d;
                float signedLat = Dot(rel, RightOf(axis));
                if (i == lastSeg && alongRaw > segLen) {
                    // Forward overshoot past the end: extrapolate s, keep pure signed lateral.
                    outS = guideLine[i + 1].s + (alongRaw - segLen);
                    outLat = signedLat;
                } else {
                    float u = along / segLen;
                    outS = guideLine[i].s + u * (guideLine[i + 1].s - guideLine[i].s);
                    outLat = (std::abs(signedLat) > 0.05f)
                        ? std::copysign(std::max(std::abs(signedLat), d), signedLat)
                        : d;
                }
                found = true;
            }
        }
        return found;
    };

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

    plan.candidates.reserve(candidates.size());
    for (auto& cand : candidates) {
        FeasibilityReport feas;
        DesirabilityScore score;

        const auto& samples = cand.samples;
        if (samples.size() < 2) {
            feas.violations |= kInfeasibleEmpty;
            plan.candidates.push_back({std::move(cand), feas, score});
            continue;
        }
        if (recovery) {
            const float remaining = config.clearanceRecoveryM - recovery->travelledM;
            for (const auto& part : close) {
                if (!ClearsPart(cand, egoPart, origin, part, remaining, config.hardStaticMarginM,
                                feas.minStaticClearanceM)) {
                    feas.violations |= kInfeasibleStatic;
                    break;
                }
            }
        }

        // Rank feasible rollouts by tracking quality even with hard rejection enabled.
        if (config.model == TrajectoryModel::AxlesRollout) {
            const float error = std::min(cand.maxTrackingErrorM, config.maxTrackingErrorM);
            score.trackingCost = config.wTracking * error * error;
            if (cand.maxTrackingErrorM > config.maxTrackingErrorM) {
                if (config.hardTrackingCutoff)
                    feas.violations |= kInfeasibleTracking;
                else
                    score.trackingCost += 0.10f * (cand.maxTrackingErrorM - config.maxTrackingErrorM);
            }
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
            for (const auto& sb : staticBoxes) {
                if (sb.bottom > egoBox.top + std::max(0.f, fromZ - zRel) ||
                    sb.top < egoBox.bottom + 0.30f + std::min(0.f, fromZ - zRel)) continue;
                Vec2 d = sb.center - egoBox.center;
                float r = sb.half.x + sb.half.y + egoBox.half.x + egoBox.half.y +
                          std::max(config.softStaticBufferM, config.hardStaticMarginM) + 0.5f + travel;
                if (std::abs(d.x) > r || std::abs(d.y) > r) continue;
                float gap = egoBox.Gap(sb);
                if (sb.bottom <= egoBox.top && sb.top >= egoBox.bottom + .30f)
                    stepStaticGap = std::min(stepStaticGap, gap);
                if (k && !sweptHit && stepStaticGap >= config.hardStaticMarginM)
                    sweptHit = SweptConflict(egoPart, sb, config.hardStaticMarginM,
                                             from, prior.headingRad, fromZ, posRel, sk.headingRad, zRel);
            }
            if (k >= 1) {
                feas.minStaticClearanceM = std::min(feas.minStaticClearanceM, stepStaticGap);
                if (sweptHit || stepStaticGap < config.hardStaticMarginM) {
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
            float stepImpactRisk = 0.f;
            for (const auto& da : dynActors) {
                for (const auto& mode : da.actor->modes) {
                    auto p = InterpolateMode(mode, sk.tSec);
                    float dz = (p.position.z - origin.z) - zRel;
                    if (std::abs(dz) > 3.0f) continue;
                    Vec2 actRel = XY(p.position) - XY(origin);

                    // Broad-phase AABB reject (includes soft uncertainty)
                    float softPadLat = std::min(config.softUncMaxLatM, config.softUncSigmaScale * p.sigmaLatM);
                    float softPadLong = std::min(config.softUncMaxLongM, config.softUncSigmaScale * p.sigmaLongM);
                    float reach = egoPart.half.x + egoPart.half.y + da.part.half.x + da.part.half.y +
                                  softPadLat + softPadLong + config.softDynamicBufferM + 1.0f;
                    if (std::abs(actRel.x - posRel.x) > reach || std::abs(actRel.y - posRel.y) > reach) continue;

                    Box2D nomBox = MakeFootprint(da.part, actRel, p.headingRad, p.position.z - origin.z);
                    float dNom = egoBox.Gap(nomBox);

                    float hardUncertaintyScale = config.hardUncSigmaScale *
                        (da.isPed ? config.hardPedUncertaintyScale : 1.f);
                    float hardPadLat = std::min(config.hardUncMaxLatM, hardUncertaintyScale * p.sigmaLatM);
                    float hardPadLong = std::min(config.hardUncMaxLongM, hardUncertaintyScale * p.sigmaLongM);
                    Box2D hardBox = MakeFootprint(da.part, actRel, p.headingRad, p.position.z - origin.z,
                                                  hardPadLat, hardPadLong);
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
                        bool uncertaintyViolation = da.hardMargin >= 0.f &&
                            eitherMoving && dUnc < da.hardMargin * 0.5f;
                        if (dNom < da.hardMargin || uncertaintyViolation) {
                            // Keep conflict telemetry and the dynamic risk cost in both modes.
                            if (config.hardPredictedCollisions) feas.violations |= kInfeasibleDynamic;
                            if (feas.firstDynamicCollisionS < 0.f || sk.tSec < feas.firstDynamicCollisionS) {
                                feas.firstDynamicCollisionS = sk.tSec;
                                feas.conflictActorHandle = da.actor->handle;
                                feas.conflictActorKind = da.actor->kind;
                            }
                        }
                    }

                    // Soft risk inside calibrated uncertainty envelope (time-discounted)
                    Box2D softBox = MakeFootprint(da.part, actRel, p.headingRad, p.position.z - origin.z,
                                                  softPadLat + config.softDynamicBufferM,
                                                  softPadLong + config.softDynamicBufferM);
                    float dSoft = egoBox.Gap(softBox);
                    float actorRiskScale = da.isPed ? config.pedestrianRiskScale : 1.f;
                    if (dSoft < 0.f) {
                        float scale = std::max(0.5f, config.softDynamicBufferM + 0.5f * (softPadLat + softPadLong));
                        float pen = std::min(3.f, -dSoft / scale);
                        stepSoftRisk = std::max(stepSoftRisk, mode.probability * pen * pen * actorRiskScale);
                    }
                    if (k >= 1 && dNom < 0.f && config.dynamicContactPenalty > 0.f) {
                        float impactPen = 1.f + std::min(3.f, -dNom / 0.5f);
                        float speedFactor = std::clamp(std::abs(sk.speedMps) / 15.f, 0.3f, 2.0f);
                        stepImpactRisk += mode.probability * config.dynamicContactPenalty *
                                          impactPen * speedFactor * actorRiskScale;
                    }
                }
            }
            float timeDiscount = std::exp(-sk.tSec / std::max(0.2f, config.riskTimeDecaySec));
            dynRiskSum += timeDiscount * (stepSoftRisk + stepImpactRisk);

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
        bool hasRoute = projectRoute(XY(samples.front().position) - XY(origin), routeStartS, routeStartLat);
        float routeProgressM = travelM;
        float effLatOffset = cand.lateralOffsetM;
        float maxRouteDevM = std::abs(cand.lateralOffsetM);
        float lanePenSum = 0.f;
        int lanePenCount = 0;
        if (hasRoute) {
            float endS = routeStartS, endLat = 0.f;
            projectRoute(XY(samples.back().position) - XY(origin), endS, endLat);
            routeProgressM = std::max(0.f, endS - routeStartS);
            float peakAbs = 0.f, signedPeak = 0.f;
            for (size_t k = 1; k < samples.size(); k += 2) {
                float sk = 0.f, lk = 0.f;
                if (projectRoute(XY(samples[k].position) - XY(origin), sk, lk)) {
                    float pen = PseudoHuber(std::abs(lk), config.huberLaneDeltaM) /
                                std::max(0.1f, config.huberLaneDeltaM);
                    float sampleCost = config.wLane * pen;
                    if (lk < leftForwardLimitM) {
                        sampleCost += config.wOpposingLane * ((leftForwardLimitM - lk) / 2.7f);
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

        if (cand.profile == SpeedProfileKind::ReverseEscape) {
            // Reverse escape is only generated when explicitly requested at low speed (stuck/wedged).
            // Score it to beat HoldStopped (~+0.70) while remaining more expensive than any clear
            // forward bypass or cruise trajectory (typically < -0.80).
            float backM = std::min(6.0f, travelM);
            score.progressCost = -0.95f * (backM / 6.0f);
            score.speedCost = 0.45f;
            score.laneCost = 0.15f * std::abs(cand.lateralOffsetM);
        } else {
            score.progressCost = -config.wProgress * (routeProgressM / normHorizonDist);
            score.speedCost = config.wSpeed * static_cast<float>(speedErrSum * invN);

            if (lanePenCount > 0) {
                score.laneCost = lanePenSum / static_cast<float>(lanePenCount);
            } else {
                float lanePen = PseudoHuber(std::abs(effLatOffset), config.huberLaneDeltaM) /
                                std::max(0.1f, config.huberLaneDeltaM);
                score.laneCost = config.wLane * lanePen;
                if (effLatOffset < leftForwardLimitM) {
                    score.laneCost += config.wOpposingLane * ((leftForwardLimitM - effLatOffset) / 2.7f);
                }
            }
        }

        float rmsAccel = std::sqrt(static_cast<float>(accelSum * invN)) / 5.0f;
        float rmsJerk = std::sqrt(static_cast<float>(jerkSum * invNm1)) / 8.0f;
        float rmsLat = std::sqrt(static_cast<float>(latAccelSum * invN)) / 6.5f;
        float rmsSteer = std::sqrt(static_cast<float>(steerRateSum * invNm1)) / 3.0f;
        score.comfortCost = config.wComfort * (rmsAccel * rmsAccel + 0.5f * rmsJerk * rmsJerk +
                                               rmsLat * rmsLat + 0.5f * rmsSteer * rmsSteer);
        score.staticBufferCost = config.wStaticBuffer * staticBufPenalty;
        score.dynamicRiskCost = config.wDynamicRisk * (dynRiskSum * invN);
        if (cand.profile == SpeedProfileKind::PreviousTail)
            score.previousTailCost = config.previousTailPenalty;
        score.totalCost = score.progressCost + score.speedCost + score.laneCost +
                          score.comfortCost + score.staticBufferCost + score.dynamicRiskCost +
                          score.trackingCost + score.previousTailCost;

        plan.candidates.push_back({std::move(cand), feas, score});
    }

    // Selection: lowest totalCost among hard-feasible candidates; else minimum-violation fallback.
    int bestFeasible = -1;
    float bestCost = std::numeric_limits<float>::infinity();
    for (int i = 0; i < static_cast<int>(plan.candidates.size()); ++i) {
        const auto& c = plan.candidates[static_cast<size_t>(i)];
        if (c.feasibility.Feasible() && c.score.totalCost < bestCost) {
            bestCost = c.score.totalCost;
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
    return plan;
}

} // namespace

DrivingPlan EvaluateTrajectories(const WorldSnapshot& world, const WorldPrediction& prediction,
                                 std::vector<CandidateTrajectory> candidates, const TrajectoryConfig& config) {
    return EvaluateBatch(world, prediction, std::move(candidates), config, nullptr);
}

namespace {

bool HasStaticClearDeparture(const DrivingPlan& plan) {
    return std::any_of(plan.candidates.begin(), plan.candidates.end(), [](const auto& c) {
        return !(c.feasibility.violations & kInfeasibleStatic) && !c.trajectory.samples.empty() &&
               c.trajectory.samples.back().distanceM > .1f;
    });
}

DrivingPlan PlanForward(const WorldSnapshot& world, const WorldPrediction& prediction,
                        const GenerationConfig& pathConfig, TrajectoryConfig trajConfig,
                        const AxlePhysics& physics, const DrivingPlan* previousPlan,
                        bool& clearanceBlockedByTraffic) {
    if (trajConfig.reverseOnStaticStall) trajConfig.allowReverseEscape = false;
    GenerationConfig pCfg = pathConfig;
    pCfg.allowOccupiedBypass = true;
    pCfg.localPreviewM = std::max(pCfg.localPreviewM, 56.f);
    pCfg.minPreviewM = std::max(pCfg.minPreviewM, 42.f);
    auto paths = GenerateLocalPaths(world, pCfg);
    if (paths.empty()) {
        auto fan = GeneratePaths(world, pCfg);
        for (auto& fp : fan) {
            if (fp.id.family == PathFamily::Straighten ||
                (fp.id.family == PathFamily::Turn && std::abs(fp.id.maneuver) <= 4)) {
                paths.push_back(std::move(fp));
            }
        }
    }
    auto trajs = GenerateTrajectories(world, prediction, paths, trajConfig, physics, previousPlan);
    auto plan = EvaluateTrajectories(world, prediction, std::move(trajs), trajConfig);
    if (plan.status == PlanStatus::FeasibleOptimal || !trajConfig.hardStaticObstacles ||
        !(trajConfig.clearanceRecoveryM > 0.f)) return plan;

    // Retry only after a sustained stall. Continue the same distance budget
    // across replans until the ordinary planner can take over.
    const auto& ego = world.ego;
    const Vec3 origin = ego.motion.pose.position;
    ClearanceRecovery state{world.gameMs, origin};
    if (previousPlan && previousPlan->recovery && previousPlan->gameMs <= world.gameMs &&
        world.gameMs - previousPlan->gameMs <= 1000)
        state = *previousPlan->recovery;
    const bool active = !state.closeParts.empty();
    if (ego.motion.SpeedMps() > (active ? 4.f : .5f)) return plan;
    if (active) state.travelledM += Length(XY(origin)-XY(state.lastPosition));
    state.lastPosition = origin;
    if (state.travelledM >= trajConfig.clearanceRecoveryM) return plan;
    if (world.gameMs - state.stalledSinceMs < 500) {
        plan.recovery = state;
        return plan;
    }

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
        if (c.samples.back().distanceM > .1f && std::all_of(c.samples.begin(),c.samples.end(),
                [](const auto& s){ return s.speedMps >= -.01f && s.speedMps <= 4.f; }))
            retry.push_back(std::move(c));
    }
    auto escape = EvaluateBatch(world, prediction, std::move(retry), slow, &state);
    if (escape.status == PlanStatus::FeasibleOptimal) {
        escape.recovery = std::move(state);
        return escape;
    }
    clearanceBlockedByTraffic = HasStaticClearDeparture(escape);
    if (!active) state.closeParts.clear();
    plan.recovery = std::move(state);
    return plan;
}

// A stationary lead car, a red light or a missing route is not a static block.
// Check the actual collision parts along a short straight departure, including
// the current footprint when we are already inside the normal static margin.
bool StaticDepartureBlocked(const WorldSnapshot& world, float margin, bool clearance) {
    const auto& ego = world.ego;
    const auto part = BoundsToPart(ego.profile.bounds.value_or(DefaultEgoBounds()));
    const float h = ego.motion.pose.headingRad;
    constexpr float reach = 2.5f;
    const auto car = MakeFootprint(part, {}, h, 0.f);
    const auto departure = MakeFootprint(part, car.forward*(reach*.5f), h, 0.f, 0.f, reach*.5f);
    bool blocked = false;
    for (const auto& box : ExtractStaticBoxes(world, 55.f, {}, part, reach+margin)) {
        if (box.bottom > car.top || box.top < car.bottom+.30f) continue;
        const float gap = car.Gap(box);
        if (gap <= 0.f) return false;
        if (clearance ? gap < margin : departure.Gap(box) < margin) blocked = true;
    }
    return blocked;
}

} // namespace

DrivingPlan PlanDriving(const WorldSnapshot& world, const WorldPrediction& prediction,
                        const GenerationConfig& pathConfig, const TrajectoryConfig& trajConfig,
                        const AxlePhysics& physics, const DrivingPlan* previousPlan) {
    bool clearanceBlockedByTraffic = false;
    auto plan = PlanForward(world, prediction, pathConfig, trajConfig, physics, previousPlan,
                            clearanceBlockedByTraffic);
    const bool clearance = plan.recovery.has_value();
    if (!(trajConfig.reverseOnStaticStall || (clearance && trajConfig.allowReverseEscape)) ||
        !trajConfig.hardStaticObstacles || !(trajConfig.clearanceRecoveryM > 0.f) ||
        world.coverage.objectsAtCapacity || clearanceBlockedByTraffic) return plan;

    // A previous reverse can continue moving, but only a stationary car can
    // start one. Keep the timer and one-attempt latch across fresh replans.
    const bool recent = previousPlan && previousPlan->gameMs <= world.gameMs &&
                        world.gameMs - previousPlan->gameMs <= 1000;
    StaticStall stall{world.gameMs};
    if (recent && previousPlan->staticStall) stall = *previousPlan->staticStall;
    const auto* prior = recent ? previousPlan->Selected() : nullptr;
    const bool reversing = stall.attemptedReverse && prior &&
        previousPlan->status == PlanStatus::FeasibleOptimal &&
        prior->trajectory.profile == SpeedProfileKind::ReverseEscape && prior->trajectory.reverseStartMs;
    const float speed = world.ego.motion.SpeedMps();
    if (speed > (reversing ? 4.f : kDirectionChangeSpeedMps)) return plan;
    if (clearance && plan.status == PlanStatus::FeasibleOptimal) return plan; // forward escape wins
    if (!clearance && !reversing &&
        (plan.status != PlanStatus::FeasibleOptimal || HasStaticClearDeparture(plan))) return plan;
    if (!StaticDepartureBlocked(world, trajConfig.hardStaticMarginM, clearance)) return plan;
    plan.staticStall = stall;
    if (reversing) {
        const uint32_t elapsed = world.gameMs - *prior->trajectory.reverseStartMs;
        if (elapsed >= kReverseStopMs || (elapsed >= kReverseBrakeMs && speed <= kDirectionChangeSpeedMps))
            return plan;
        // Never grant a new clearance exemption midway through a retreat.
        if (clearance && !previousPlan->recovery) return plan;
    } else if (stall.attemptedReverse || world.gameMs - stall.sinceMs < (clearance ? 500u : 1500u) ||
               (clearance && world.gameMs - plan.recovery->stalledSinceMs < 500)) {
        return plan;
    }

    // Keep the entire braking phase in view, even with a short live horizon.
    // Evaluate only the reverse arcs with hard traffic and swept static checks.
    auto slow = trajConfig;
    slow.allowReverseEscape = true;
    slow.dtSec = std::min(slow.dtSec, 1.f/30.f);
    slow.horizonSec = std::max(slow.horizonSec, 2.5f);
    slow.hardPredictedCollisions = true;
    slow.hardPedMarginM = std::max(0.f, slow.hardPedMarginM);
    slow.hardVehicleMarginM = std::max(0.f, slow.hardVehicleMarginM);
    auto arcs = GenerateTrajectories(world, prediction, {}, slow, physics, reversing ? previousPlan : nullptr);
    std::erase_if(arcs, [](const auto& c) {
        return c.profile != SpeedProfileKind::ReverseEscape || c.samples.back().distanceM < .1f ||
               std::abs(c.samples.back().speedMps) > .1f ||
               std::any_of(c.samples.begin(),c.samples.end(),[](const auto& s) {
                   return s.speedMps < -4.f || s.speedMps > kDirectionChangeSpeedMps;
               });
    });
    auto state = plan.recovery;
    auto escape = EvaluateBatch(world, prediction, std::move(arcs), slow, state ? &*state : nullptr);
    if (escape.status != PlanStatus::FeasibleOptimal) return plan;
    escape.recovery = std::move(state);
    escape.staticStall = StaticStall{stall.sinceMs,true};
    return escape;
}

} // namespace askride::planning
