#include "world_prediction.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace selfdrive::planning {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTau = 6.28318530717958647692f;
constexpr float kLaneWidthM = 5.4f;
constexpr float kHistoryWindowSec = 0.45f;
constexpr float kMaxFrameGapSec = 0.30f;
constexpr size_t kLinksPerGroup = 4;

inline Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
inline Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
inline Vec2 operator*(Vec2 a, float s) { return {a.x * s, a.y * s}; }
inline Vec2 XY(Vec3 v) { return {v.x, v.y}; }
inline float Dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
inline float Cross(Vec2 a, Vec2 b) { return a.x * b.y - a.y * b.x; }
inline float Length(Vec2 a) { return std::hypot(a.x, a.y); }
inline Vec2 RightOf(Vec2 fwd) { return {fwd.y, -fwd.x}; }
inline Vec2 HeadingDir(float h) { return {-std::sin(h), std::cos(h)}; }
inline float DirHeading(Vec2 d) { return std::atan2(-d.x, d.y); }

inline float WrapAngle(float a) {
    float r = std::remainder(a, kTau);
    return std::isfinite(r) ? r : 0.f;
}

inline Vec2 Unit(Vec2 v, Vec2 fallback) {
    float len = Length(v);
    return len > 1e-4f ? v * (1.f / len) : fallback;
}

inline Bounds DefaultVehicleBounds() {
    return {{-1.0f, -2.4f, -0.8f}, {1.0f, 2.4f, 0.9f}};
}

inline Bounds DefaultPedBounds() {
    return {{-0.35f, -0.35f, -0.9f}, {0.35f, 0.35f, 0.9f}};
}

inline float HalfWidth(const Bounds& b) {
    return std::max(0.25f, 0.5f * (b.max.x - b.min.x));
}

inline float FrontExtent(const Bounds& b) {
    return std::max(0.3f, b.max.y);
}

inline float RearExtent(const Bounds& b) {
    return std::max(0.3f, -b.min.y);
}

// --- Pure causal history extraction ---

struct TrackPoint {
    float tauSec{}; // <= 0 relative to current snapshot
    Vec2 pos;
    float headingRad{};
    Vec2 rawVel;
    int status{};
};

std::vector<TrackPoint> ExtractVehicleTrack(const Vehicle& cur, const WorldSnapshot& current,
                                            std::span<const WorldSnapshot* const> history) {
    std::vector<TrackPoint> pts;
    pts.reserve(16);
    pts.push_back({0.f, XY(cur.motion.pose.position), cur.motion.pose.headingRad,
                   XY(cur.motion.velocityMps), cur.status});

    uint32_t nextMs = current.elapsedMs;
    Vec2 nextPos = XY(cur.motion.pose.position);
    for (int i = static_cast<int>(history.size()) - 1; i >= 0; --i) {
        const WorldSnapshot* snap = history[static_cast<size_t>(i)];
        if (!snap || snap->elapsedMs >= nextMs) continue;
        float dtGap = static_cast<float>(nextMs - snap->elapsedMs) * 1e-3f;
        float age = static_cast<float>(current.elapsedMs - snap->elapsedMs) * 1e-3f;
        if (dtGap > kMaxFrameGapSec || age > kHistoryWindowSec) break;

        const Vehicle* match = nullptr;
        for (const auto& v : snap->vehicles) {
            if (v.handle == cur.handle) {
                match = &v;
                break;
            }
        }
        if (!match || match->profile.modelId != cur.profile.modelId) break;
        Vec2 p = XY(match->motion.pose.position);
        if (Length(nextPos - p) > std::max(5.0f, 45.0f * dtGap)) break;

        pts.push_back({-age, p, match->motion.pose.headingRad, XY(match->motion.velocityMps), match->status});
        nextMs = snap->elapsedMs;
        nextPos = p;
    }
    std::reverse(pts.begin(), pts.end());
    return pts;
}

std::vector<TrackPoint> ExtractPedTrack(const Pedestrian& cur, const WorldSnapshot& current,
                                        std::span<const WorldSnapshot* const> history) {
    std::vector<TrackPoint> pts;
    pts.reserve(16);
    pts.push_back({0.f, XY(cur.motion.pose.position), cur.motion.pose.headingRad,
                   XY(cur.motion.velocityMps), 0});

    uint32_t nextMs = current.elapsedMs;
    Vec2 nextPos = XY(cur.motion.pose.position);
    for (int i = static_cast<int>(history.size()) - 1; i >= 0; --i) {
        const WorldSnapshot* snap = history[static_cast<size_t>(i)];
        if (!snap || snap->elapsedMs >= nextMs) continue;
        float dtGap = static_cast<float>(nextMs - snap->elapsedMs) * 1e-3f;
        float age = static_cast<float>(current.elapsedMs - snap->elapsedMs) * 1e-3f;
        if (dtGap > kMaxFrameGapSec || age > kHistoryWindowSec) break;

        const Pedestrian* match = nullptr;
        for (const auto& p : snap->pedestrians) {
            if (p.handle == cur.handle) {
                match = &p;
                break;
            }
        }
        if (!match || match->model.modelId != cur.model.modelId) break;
        Vec2 pos = XY(match->motion.pose.position);
        if (Length(nextPos - pos) > std::max(2.0f, 15.0f * dtGap)) break;

        pts.push_back({-age, pos, match->motion.pose.headingRad, XY(match->motion.velocityMps), 0});
        nextMs = snap->elapsedMs;
        nextPos = pos;
    }
    std::reverse(pts.begin(), pts.end());
    return pts;
}

// Weighted linear slope dy/dtau over points within maxWindowSec of tau=0.
std::optional<float> WeightedSlope(const std::vector<float>& tau, const std::vector<float>& y,
                                   float maxWindowSec, float decaySec) {
    double sw = 0, st = 0, sy = 0;
    float minTau = 0.f;
    int count = 0;
    for (size_t i = 0; i < tau.size(); ++i) {
        if (-tau[i] > maxWindowSec) continue;
        double w = std::exp(static_cast<double>(tau[i]) / static_cast<double>(decaySec));
        sw += w;
        st += w * tau[i];
        sy += w * y[i];
        minTau = std::min(minTau, tau[i]);
        ++count;
    }
    if (count < 2 || -minTau < 0.06f || sw <= 0.0) return std::nullopt;
    double mt = st / sw;
    double my = sy / sw;
    double num = 0, den = 0;
    for (size_t i = 0; i < tau.size(); ++i) {
        if (-tau[i] > maxWindowSec) continue;
        double w = std::exp(static_cast<double>(tau[i]) / static_cast<double>(decaySec));
        double dt = tau[i] - mt;
        num += w * dt * (y[i] - my);
        den += w * dt * dt;
    }
    if (den < 1e-6) return std::nullopt;
    return static_cast<float>(num / den);
}

struct VehicleEstimate {
    Vec2 pos;
    float z{};
    float heading{};
    Vec2 vel;          // selected world XY velocity
    float speed{};
    float fwdSpeed{};  // signed forward speed
    float accel{};     // estimated longitudinal acceleration
    float yawRate{};   // estimated yaw rate rad/s
    bool parked{};
    bool queued{};
    bool historyUsed{};
};

float EffectiveSpeedScale(int status, const PredictionConfig& cfg) {
    return (status == 2) ? cfg.statusSimpleSpeedScale : 1.0f;
}

VehicleEstimate EstimateVehicle(const Vehicle& v, const std::vector<TrackPoint>& track,
                                const PredictionConfig& cfg) {
    VehicleEstimate e;
    e.pos = XY(v.motion.pose.position);
    e.z = v.motion.pose.position.z;
    e.heading = WrapAngle(v.motion.pose.headingRad);
    Vec2 fwd = HeadingDir(e.heading);
    Vec2 rawVel = XY(v.motion.velocityMps);
    e.parked = v.IsParked();

    std::vector<float> tau, xs, ys, headings, speeds;
    tau.reserve(track.size());
    xs.reserve(track.size());
    ys.reserve(track.size());
    headings.reserve(track.size());
    speeds.reserve(track.size());
    float prevUnwrapped = track.empty() ? e.heading : track.front().headingRad;
    for (size_t i = 0; i < track.size(); ++i) {
        tau.push_back(track[i].tauSec);
        xs.push_back(track[i].pos.x);
        ys.push_back(track[i].pos.y);
        if (i == 0) {
            prevUnwrapped = track[i].headingRad;
        } else {
            prevUnwrapped += WrapAngle(track[i].headingRad - track[i - 1].headingRad);
        }
        headings.push_back(prevUnwrapped);
        float sc = EffectiveSpeedScale(track[i].status, cfg);
        Vec2 tv = track[i].rawVel * sc;
        speeds.push_back(Dot(tv, HeadingDir(track[i].headingRad)));
    }

    // Velocity selection per model
    if (cfg.model == PredictionModel::ConstantPosition || e.parked) {
        e.vel = {0.f, 0.f};
    } else if (cfg.model == PredictionModel::ConstantVelocityRaw) {
        e.vel = rawVel;
    } else if (cfg.model == PredictionModel::ConstantVelocityHistory) {
        auto vx = WeightedSlope(tau, xs, 0.18f, 0.10f);
        auto vy = WeightedSlope(tau, ys, 0.18f, 0.10f);
        if (vx && vy) {
            e.vel = {*vx, *vy};
            e.historyUsed = true;
        } else {
            e.vel = rawVel;
        }
    } else {
        // Calibrated STATUS_SIMPLE scaling (zero braking lag)
        e.vel = rawVel * EffectiveSpeedScale(v.status, cfg);
    }

    e.speed = Length(e.vel);
    e.fwdSpeed = Dot(e.vel, fwd);
    e.queued = (!e.parked && e.speed < 0.25f);

    // Acceleration estimation from calibrated speed history
    if (!e.parked && track.size() >= 3) {
        if (auto a = WeightedSlope(tau, speeds, 0.32f, 0.18f)) {
            e.historyUsed = true;
            float val = *a;
            if (std::abs(val) < 0.35f) val = 0.f;
            e.accel = std::clamp(val, -cfg.maxBrakeMps2, cfg.maxAccelMps2);
        }
    }

    // Yaw rate estimation
    if (!e.parked) {
        if (v.status == 3 && std::abs(v.motion.angularVelocityRadS.z) > 1e-4f) {
            e.yawRate = v.motion.angularVelocityRadS.z;
        } else if (auto w = WeightedSlope(tau, headings, 0.20f, 0.10f)) {
            e.yawRate = *w;
            e.historyUsed = true;
        } else if (e.speed > 0.5f && std::abs(v.steerRad) > 1e-3f) {
            float wb = v.profile.wheelbaseM.value_or(2.8f);
            if (wb > 0.5f) e.yawRate = (e.fwdSpeed / wb) * std::tan(v.steerRad);
        }
        if (std::abs(e.yawRate) < 0.03f) e.yawRate = 0.f;
        e.yawRate = std::clamp(e.yawRate, -1.8f, 1.8f);
    }
    return e;
}

// --- Navigation hint geometry & smooth road-aligned curve (P3) ---

struct OrientedLane {
    Vec2 center;
    Vec2 dir; // unit travel direction
    int laneIndex{};
    bool valid{};
};

OrientedLane ComputeLane(const NavigationHint& h, int sign) {
    OrientedLane out;
    if (!h.anchor || !h.direction) return out;
    float dlen = Length(*h.direction);
    if (dlen < 0.1f) return out;
    Vec2 dir = (*h.direction) * (static_cast<float>(sign) / dlen);
    int fwd = (sign > 0) ? h.forwardLanes : h.oppositeLanes;
    int opp = (sign > 0) ? h.oppositeLanes : h.forwardLanes;
    if (fwd == 0 && opp > 0) return out; // against one-way flow

    Vec2 center = *h.anchor;
    if (fwd > 0) {
        float base = (opp > 0)
            ? (0.5f + h.medianHalfWidthM / kLaneWidthM)
            : (0.5f - 0.5f * static_cast<float>(fwd));
        int idx = std::clamp(h.lane, 0, fwd - 1);
        float offset = (base + static_cast<float>(idx)) * kLaneWidthM;
        center = center + RightOf(dir) * offset;
        out.laneIndex = idx;
    } else {
        out.laneIndex = h.lane;
    }
    out.center = center;
    out.dir = dir;
    out.valid = true;
    return out;
}

struct CurveSample {
    Vec2 pos;
    float heading{};
    float curvature{};
    float s{};
};

struct SpatialCurve {
    std::vector<CurveSample> pts;
    bool usedCurrentHint{};
    bool usedNextHint{};
    bool isTurn{};
    bool isLaneChange{};

    CurveSample At(float s) const {
        if (pts.empty()) return {};
        if (s <= 0.f || pts.size() == 1) return pts.front();
        if (s >= pts.back().s) {
            const auto& last = pts.back();
            float extra = s - last.s;
            Vec2 d = HeadingDir(last.heading);
            return {last.pos + d * extra, last.heading, 0.f, s};
        }
        auto it = std::lower_bound(pts.begin(), pts.end(), s,
                                   [](const CurveSample& a, float val) { return a.s < val; });
        if (it == pts.begin()) return *it;
        const auto& b = *it;
        const auto& a = *(it - 1);
        float ds = b.s - a.s;
        float f = ds > 1e-5f ? (s - a.s) / ds : 0.f;
        return {a.pos + (b.pos - a.pos) * f,
                WrapAngle(a.heading + f * WrapAngle(b.heading - a.heading)),
                a.curvature + f * (b.curvature - a.curvature),
                s};
    }

    float PeakAbsCurvature(float s0, float s1) const {
        if (pts.empty()) return 0.f;
        float peak = 0.f;
        for (const auto& p : pts) {
            if (p.s < s0) continue;
            if (p.s > s1) break;
            peak = std::max(peak, std::abs(p.curvature));
        }
        return peak;
    }
};

void AppendHermite(std::vector<CurveSample>& out, Vec2 p0, Vec2 m0, Vec2 p1, Vec2 m1, float stepM) {
    float chord = Length(p1 - p0);
    if (chord < 0.05f) return;
    int steps = std::clamp(static_cast<int>(std::ceil(chord * 1.5f / stepM)), 6, 80);
    float sAcc = out.empty() ? 0.f : out.back().s;
    Vec2 prev = p0;
    for (int i = (out.empty() ? 0 : 1); i <= steps; ++i) {
        float u = static_cast<float>(i) / static_cast<float>(steps);
        float u2 = u * u, u3 = u2 * u;
        float h00 = 2 * u3 - 3 * u2 + 1;
        float h10 = u3 - 2 * u2 + u;
        float h01 = -2 * u3 + 3 * u2;
        float h11 = u3 - u2;
        Vec2 pos = p0 * h00 + m0 * h10 + p1 * h01 + m1 * h11;

        float dh00 = 6 * u2 - 6 * u;
        float dh10 = 3 * u2 - 4 * u + 1;
        float dh01 = -6 * u2 + 6 * u;
        float dh11 = 3 * u2 - 2 * u;
        Vec2 dp = p0 * dh00 + m0 * dh10 + p1 * dh01 + m1 * dh11;

        float d2h00 = 12 * u - 6;
        float d2h10 = 6 * u - 4;
        float d2h01 = -12 * u + 6;
        float d2h11 = 6 * u - 2;
        Vec2 d2p = p0 * d2h00 + m0 * d2h10 + p1 * d2h01 + m1 * d2h11;

        if (i > 0) sAcc += Length(pos - prev);
        prev = pos;
        float spd = Length(dp);
        float hdg = spd > 1e-4f ? DirHeading(dp) : (out.empty() ? 0.f : out.back().heading);
        float curv = (spd > 1e-3f) ? (Cross(dp, d2p) / (spd * spd * spd)) : 0.f;
        curv = std::clamp(curv, -0.35f, 0.35f);
        out.push_back({pos, hdg, curv, sAcc});
    }
}

void AppendLine(std::vector<CurveSample>& out, Vec2 p0, Vec2 dir, float lengthM, float stepM) {
    if (lengthM < 0.05f) return;
    int steps = std::max(1, static_cast<int>(std::ceil(lengthM / stepM)));
    float hdg = DirHeading(dir);
    float sBase = out.empty() ? 0.f : out.back().s;
    for (int i = (out.empty() ? 0 : 1); i <= steps; ++i) {
        float d = lengthM * static_cast<float>(i) / static_cast<float>(steps);
        out.push_back({p0 + dir * d, hdg, 0.f, sBase + d});
    }
}

SpatialCurve BuildRoadCurve(const Vehicle& v, const VehicleEstimate& est, const PredictionConfig& cfg) {
    SpatialCurve curve;
    if (v.autopilotHints.empty() || est.parked) return curve;

    const auto& h0 = v.autopilotHints[0];
    if (!h0.anchor || !h0.direction) return curve;

    Vec2 actorDir = (est.speed > 0.5f) ? Unit(est.vel, HeadingDir(est.heading)) : HeadingDir(est.heading);
    Vec2 rawDir0 = Unit(*h0.direction, actorDir);
    int sign0 = (Dot(actorDir, rawDir0) >= 0.f) ? 1 : -1;
    OrientedLane lane0 = ComputeLane(h0, sign0);
    if (!lane0.valid) return curve;

    // Optional next hint
    OrientedLane lane1;
    bool hasNext = false;
    bool sameLinkNext = false;
    if (v.autopilotHints.size() >= 2) {
        const auto& h1 = v.autopilotHints[1];
        if (h1.anchor && h1.direction) {
            Vec2 rawDir1 = Unit(*h1.direction, lane0.dir);
            int sign1 = 1;
            if (h1.link == h0.link) {
                sign1 = sign0;
                sameLinkNext = true;
            } else if ((h1.forwardLanes > 0) != (h1.oppositeLanes > 0)) {
                sign1 = (h1.forwardLanes > 0) ? 1 : -1;
            } else {
                Vec2 delta = *h1.anchor - *h0.anchor;
                float dlen = Length(delta);
                sign1 = (dlen > 1.0f ? Dot(delta, rawDir1) : Dot(lane0.dir, rawDir1)) >= 0.f ? 1 : -1;
            }
            lane1 = ComputeLane(h1, sign1);
            if (lane1.valid) {
                // Verify next hint is not wildly behind or far away
                Vec2 toNext = lane1.center - est.pos;
                float distNext = Length(toNext);
                if (distNext < 110.f && (sameLinkNext || Dot(toNext, lane0.dir) > -8.0f ||
                                         Dot(toNext, lane1.dir) > 0.f)) {
                    hasNext = true;
                }
            }
        }
    }

    // Stale-hint validation gate
    Vec2 rel0 = est.pos - lane0.center;
    float along0 = Dot(rel0, lane0.dir);
    float lat0 = Dot(rel0, RightOf(lane0.dir));
    float cos0 = Dot(actorDir, lane0.dir);
    float cosGate = std::cos(cfg.hintMaxAngleRad);

    bool midTurnValid = false;
    if (hasNext) {
        float cos1 = Dot(actorDir, lane1.dir);
        float lat1 = Dot(est.pos - lane1.center, RightOf(lane1.dir));
        // Allow mid-intersection vehicles aligned between link0 and link1
        if ((cos0 >= 0.45f || cos1 >= 0.45f) &&
            (std::abs(lat0) <= cfg.hintMaxLateralM + 4.0f || std::abs(lat1) <= cfg.hintMaxLateralM + 4.0f) &&
            std::abs(along0) <= 55.f) {
            midTurnValid = true;
        }
    }

    bool curValid = (std::abs(lat0) <= cfg.hintMaxLateralM && std::abs(along0) <= 55.f && cos0 >= cosGate);
    if (!curValid && !midTurnValid) return curve;

    curve.usedCurrentHint = true;
    constexpr float kStepM = 0.75f;
    float maxDist = std::max(60.f, (est.speed + 8.f) * cfg.horizonSec + 20.f);

    if (hasNext) {
        float turnAngle = std::acos(std::clamp(Dot(lane0.dir, lane1.dir), -1.f, 1.f));
        if (turnAngle > 0.24f && turnAngle < 2.55f) {
            // Intersection turn: solve line-line intersection of lane0 and lane1
            float det = Cross(lane0.dir, lane1.dir);
            if (std::abs(det) > 0.15f) {
                Vec2 diff = lane1.center - lane0.center;
                float alpha = Cross(diff, lane1.dir) / det;
                Vec2 corner = lane0.center + lane0.dir * alpha;
                float distToCorner = Dot(corner - est.pos, lane0.dir);
                if (distToCorner > -10.f && distToCorner < 95.f) {
                    curve.usedNextHint = true;
                    curve.isTurn = true;
                    // Circular-arc fillet distance along each tangent
                    float halfTan = std::tan(0.5f * turnAngle);
                    float fillet = std::clamp(8.5f * halfTan, 4.5f, 13.0f);
                    Vec2 pOut = corner + lane1.dir * fillet;
                    if (distToCorner > fillet + 2.0f) {
                        // Approach along lane0 to pIn, then turn to pOut
                        Vec2 pIn = corner - lane0.dir * fillet;
                        float approachDist = Length(pIn - est.pos);
                        if (std::abs(lat0) > 0.35f || cos0 < 0.99f) {
                            float mergeL = std::min(approachDist, std::clamp(8.f + 0.6f * est.speed, 6.f, 18.f));
                            Vec2 pMerge = lane0.center + lane0.dir * (along0 + mergeL);
                            float chord = Length(pMerge - est.pos);
                            AppendHermite(curve.pts, est.pos, actorDir * chord, pMerge, lane0.dir * chord, kStepM);
                            float rem = Dot(pIn - pMerge, lane0.dir);
                            if (rem > 0.2f) AppendLine(curve.pts, pMerge, lane0.dir, rem, kStepM);
                        } else {
                            AppendLine(curve.pts, est.pos, lane0.dir, approachDist, kStepM);
                        }
                        Vec2 arcStart = curve.pts.empty() ? pIn : curve.pts.back().pos;
                        float radius = fillet / std::max(0.15f, halfTan);
                        float mScale = 4.0f * std::tan(0.25f * turnAngle) * radius;
                        AppendHermite(curve.pts, arcStart, lane0.dir * mScale, pOut, lane1.dir * mScale, kStepM);
                    } else {
                        // Already inside the turn: blend directly from current pose onto pOut
                        float distOut = Length(pOut - est.pos);
                        if (distOut < 3.0f) pOut = corner + lane1.dir * (fillet + 6.0f);
                        float chord = Length(pOut - est.pos);
                        AppendHermite(curve.pts, est.pos, actorDir * (1.1f * chord),
                                      pOut, lane1.dir * (1.1f * chord), kStepM);
                    }
                    Vec2 exitStart = curve.pts.empty() ? pOut : curve.pts.back().pos;
                    float remLen = std::max(20.f, maxDist - (curve.pts.empty() ? 0.f : curve.pts.back().s));
                    AppendLine(curve.pts, exitStart, lane1.dir, remLen, kStepM);
                    return curve;
                }
            }
        } else if (turnAngle <= 0.24f) {
            // Continuing road (straight or lane change)
            Vec2 rel1 = lane1.center - est.pos;
            float along1 = Dot(rel1, lane1.dir);
            float latShift = std::abs(Dot(est.pos - lane1.center, RightOf(lane1.dir)));
            if (latShift > 0.9f || v.autopilotHints[0].lane != v.autopilotHints[1].lane) {
                curve.usedNextHint = true;
                curve.isLaneChange = true;
                float mergeL = std::max(along1, std::clamp(11.f + 0.65f * est.speed, 10.f, 26.f));
                Vec2 pTarget = lane1.center + lane1.dir * std::max(0.f, mergeL - along1);
                float chord = Length(pTarget - est.pos);
                AppendHermite(curve.pts, est.pos, actorDir * chord, pTarget, lane1.dir * chord, kStepM);
                float remLen = std::max(20.f, maxDist - (curve.pts.empty() ? 0.f : curve.pts.back().s));
                AppendLine(curve.pts, pTarget, lane1.dir, remLen, kStepM);
                return curve;
            }
            curve.usedNextHint = true;
        }
    }

    // Default validated straight lane return
    float mergeL = std::clamp(8.f + 0.7f * est.speed, 8.f, 22.f);
    Vec2 pMerge = lane0.center + lane0.dir * (along0 + mergeL);
    float chord = Length(pMerge - est.pos);
    AppendHermite(curve.pts, est.pos, actorDir * chord, pMerge, lane0.dir * chord, kStepM);
    float remLen = std::max(20.f, maxDist - (curve.pts.empty() ? 0.f : curve.pts.back().s));
    AppendLine(curve.pts, pMerge, lane0.dir, remLen, kStepM);
    return curve;
}

// --- Uncertainty model ---

void ApplyVehicleUncertainty(PredictedMode& mode, const UncertaintyParams& u) {
    const bool parked = (mode.flags & kPredParked) != 0;
    const bool queued = (mode.flags & kPredQueued) != 0;
    const bool aligned = (mode.flags & kPredHintCurrent) != 0 &&
                         (mode.flags & (kPredTurning | kPredLaneChange)) == 0;
    const bool turning = (mode.flags & (kPredTurning | kPredLaneChange)) != 0;

    for (auto& s : mode.samples) {
        float t = s.tSec;
        if (t <= 1e-5f) {
            s.sigmaLongM = 0.f;
            s.sigmaLatM = 0.f;
            s.sigmaHeadingRad = 0.f;
            continue;
        }
        float ramp = std::min(1.f, t / 0.25f);
        if (parked) {
            s.sigmaLongM = u.vehParkedSigma * ramp;
            s.sigmaLatM = u.vehParkedSigma * ramp;
            s.sigmaHeadingRad = 0.02f * ramp;
        } else if (queued) {
            s.sigmaLongM = std::min(u.vehQueuedLongMax,
                                    u.vehQueuedLong0 * ramp + u.vehQueuedLong1 * t + 0.5f * u.vehQueuedLong2 * t * t);
            s.sigmaLatM = std::min(u.vehQueuedLatMax, 0.12f * ramp + 0.15f * std::sqrt(t));
            s.sigmaHeadingRad = std::min(0.35f, 0.06f * t);
        } else if (aligned) {
            s.sigmaLongM = std::min(u.vehLaneLongMax,
                                    u.vehLaneLong0 * ramp + u.vehLaneLong1 * t + 0.5f * u.vehLaneLong2 * t * t);
            s.sigmaLatM = std::min(u.vehLaneLatMax, u.vehLaneLat0 * ramp + u.vehLaneLat1 * t);
            s.sigmaHeadingRad = std::min(u.headingMaxRad, u.headingRateRadS * t);
        } else {
            float lScale = turning ? u.vehTurnLongScale : 1.10f;
            s.sigmaLongM = std::min(u.vehLaneLongMax * lScale,
                                    lScale * (u.vehLaneLong0 * ramp + u.vehLaneLong1 * t + 0.5f * u.vehLaneLong2 * t * t));
            s.sigmaLatM = std::min(u.vehTurnLatMax, u.vehTurnLat0 * ramp + u.vehTurnLat1 * t);
            s.sigmaHeadingRad = std::min(u.headingMaxRad, u.headingTurnRateRadS * t);
        }
    }
}

void ApplyPedUncertainty(PredictedMode& mode, bool stationary, const UncertaintyParams& u) {
    for (auto& s : mode.samples) {
        float t = s.tSec;
        if (t <= 1e-5f) {
            s.sigmaLongM = 0.f;
            s.sigmaLatM = 0.f;
            s.sigmaHeadingRad = 0.f;
            continue;
        }
        float ramp = std::min(1.f, t / 0.25f);
        if (stationary) {
            float r = std::min(u.pedStatMax, u.pedStat0 * ramp + u.pedStat1 * t);
            s.sigmaLongM = r;
            s.sigmaLatM = r;
            s.sigmaHeadingRad = std::min(kPi, 0.5f * t);
        } else {
            s.sigmaLongM = std::min(u.pedWalkLongMax, u.pedWalkLong0 * ramp + u.pedWalkLong1 * t);
            s.sigmaLatM = std::min(u.pedWalkLatMax, u.pedWalkLat0 * ramp + u.pedWalkLat1 * t);
            s.sigmaHeadingRad = std::min(1.2f, 0.25f * t);
        }
    }
}

// --- Rollout kernels ---

PredictedMode RolloutKinematicVehicle(const VehicleEstimate& est, int numSteps, float dt,
                                      const PredictionConfig& cfg, bool useTurnAndAccel) {
    PredictedMode mode;
    if (est.parked) mode.flags |= kPredParked;
    if (est.queued) mode.flags |= kPredQueued;
    if (est.historyUsed) mode.flags |= kPredHistoryUsed;
    if (useTurnAndAccel && std::abs(est.yawRate) > 0.12f) mode.flags |= kPredTurning;
    mode.samples.reserve(static_cast<size_t>(numSteps + 1));

    Vec2 pos = est.pos;
    float hdg = est.heading;
    Vec2 vel = est.vel;
    float spd = est.speed;
    Vec2 dir = (spd > 0.15f) ? Unit(vel, HeadingDir(hdg)) : HeadingDir(hdg);
    float signedDir = (Dot(vel, HeadingDir(hdg)) < -0.25f) ? -1.f : 1.f;
    float turnedAbs = 0.f;

    mode.samples.push_back({0.f, {pos.x, pos.y, est.z}, hdg, spd, 0.f, 0.f, 0.f});
    if (est.parked || cfg.model == PredictionModel::ConstantPosition) {
        for (int k = 1; k <= numSteps; ++k) {
            mode.samples.push_back({k * dt, {pos.x, pos.y, est.z}, hdg, 0.f, 0.f, 0.f, 0.f});
        }
        return mode;
    }

    constexpr int kSub = 4;
    float hstep = dt / static_cast<float>(kSub);
    for (int k = 1; k <= numSteps; ++k) {
        float tStart = (k - 1) * dt;
        if (!useTurnAndAccel) {
            pos = est.pos + est.vel * (k * dt);
            mode.samples.push_back({k * dt, {pos.x, pos.y, est.z}, hdg, spd, 0.f, 0.f, 0.f});
            continue;
        }
        for (int sub = 0; sub < kSub; ++sub) {
            float tm = tStart + (sub + 0.5f) * hstep;
            float w = est.yawRate * std::exp(-tm / std::max(0.1f, cfg.yawDecaySec));
            if (turnedAbs >= cfg.maxKinematicTurnRad) w = 0.f;
            float dAng = w * hstep;
            if (turnedAbs + std::abs(dAng) > cfg.maxKinematicTurnRad) {
                dAng = std::copysign(std::max(0.f, cfg.maxKinematicTurnRad - turnedAbs), dAng);
            }
            turnedAbs += std::abs(dAng);

            float a = est.accel * std::exp(-tm / std::max(0.1f, cfg.accelDecaySec));
            float nextSpd = std::clamp(spd + a * hstep, 0.f, cfg.maxVehicleSpeedMps);
            float avgSpd = 0.5f * (spd + nextSpd);
            float midH = hdg + 0.5f * dAng;
            // Rotate travel direction by dAng
            float c = std::cos(0.5f * dAng), s = std::sin(0.5f * dAng);
            Vec2 midDir{dir.x * c - dir.y * s, dir.x * s + dir.y * c};
            pos = pos + midDir * (avgSpd * hstep);
            float cf = std::cos(dAng), sf = std::sin(dAng);
            dir = Unit({dir.x * cf - dir.y * sf, dir.x * sf + dir.y * cf}, HeadingDir(midH) * signedDir);
            hdg = WrapAngle(hdg + dAng);
            spd = nextSpd;
        }
        mode.samples.push_back({k * dt, {pos.x, pos.y, est.z}, hdg, spd, 0.f, 0.f, 0.f});
    }
    return mode;
}

PredictedMode RolloutCurveVehicle(const VehicleEstimate& est, const SpatialCurve& curve,
                                  int numSteps, float dt, const PredictionConfig& cfg,
                                  const std::vector<float>* maxSPerStep) {
    PredictedMode mode;
    if (est.parked) mode.flags |= kPredParked;
    if (est.queued) mode.flags |= kPredQueued;
    if (est.historyUsed) mode.flags |= kPredHistoryUsed;
    if (curve.usedCurrentHint) mode.flags |= kPredHintCurrent;
    if (curve.usedNextHint) mode.flags |= kPredHintNext;
    if (curve.isTurn) mode.flags |= kPredTurning;
    if (curve.isLaneChange) mode.flags |= kPredLaneChange;
    mode.samples.reserve(static_cast<size_t>(numSteps + 1));

    float s = 0.f;
    float v = est.speed;
    mode.samples.push_back({0.f, {est.pos.x, est.pos.y, est.z}, est.heading, v, 0.f, 0.f, 0.f});
    if (est.parked || est.queued) {
        for (int k = 1; k <= numSteps; ++k) {
            mode.samples.push_back({k * dt, {est.pos.x, est.pos.y, est.z}, est.heading, 0.f, 0.f, 0.f, 0.f});
        }
        return mode;
    }

    constexpr int kSub = 4;
    float hstep = dt / static_cast<float>(kSub);
    bool capped = false;
    for (int k = 1; k <= numSteps; ++k) {
        float tStart = (k - 1) * dt;
        float sCeilPrev = (maxSPerStep && k - 1 < static_cast<int>(maxSPerStep->size()))
            ? (*maxSPerStep)[static_cast<size_t>(k - 1)] : std::numeric_limits<float>::infinity();
        float sCeilCur = (maxSPerStep && k < static_cast<int>(maxSPerStep->size()))
            ? (*maxSPerStep)[static_cast<size_t>(k)] : std::numeric_limits<float>::infinity();

        for (int sub = 0; sub < kSub; ++sub) {
            float frac = (static_cast<float>(sub) + 1.f) / static_cast<float>(kSub);
            float tm = tStart + (sub + 0.5f) * hstep;
            float a = est.accel * std::exp(-tm / std::max(0.1f, cfg.accelDecaySec));

            // Curvature speed cap ahead on the curve
            float lookAhead = std::max(4.f, (v * v) / 10.f + 3.f);
            float peakCurv = curve.PeakAbsCurvature(s, s + lookAhead);
            if (peakCurv > 0.015f) {
                float vCurve = std::sqrt(cfg.cornerLatAccelMps2 / peakCurv);
                if (v > vCurve) {
                    float aNeed = (vCurve - v) / std::max(0.35f, hstep * 4.f);
                    a = std::min(a, std::max(-cfg.maxBrakeMps2, aNeed));
                }
            }

            float vNext = std::clamp(v + a * hstep, 0.f, cfg.maxVehicleSpeedMps);
            // Physically bounded braking toward lead-vehicle arc-length ceiling
            if (std::isfinite(sCeilCur)) {
                float sCeil = std::isfinite(sCeilPrev) ? (sCeilPrev + frac * (sCeilCur - sCeilPrev)) : sCeilCur;
                float gap = sCeil - s;
                if (gap <= 0.f) {
                    vNext = std::max(0.f, v - cfg.maxBrakeMps2 * hstep);
                    capped = true;
                } else {
                    // Maximum speed that can stop within remaining gap at comfortable/hard braking
                    float vAllow = std::sqrt(2.0f * cfg.maxBrakeMps2 * gap);
                    if (vNext > vAllow) {
                        vNext = std::max(vAllow, v - cfg.maxBrakeMps2 * hstep);
                        capped = true;
                    }
                }
            }
            float sNext = s + 0.5f * (v + vNext) * hstep;
            if (std::isfinite(sCeilCur)) {
                float sCeil = std::isfinite(sCeilPrev) ? (sCeilPrev + frac * (sCeilCur - sCeilPrev)) : sCeilCur;
                if (sNext > sCeil && s <= sCeil) {
                    sNext = sCeil;
                    vNext = std::min(vNext, std::max(0.f, (sNext - s) / hstep));
                    capped = true;
                }
            }
            s = sNext;
            v = vNext;
        }
        auto pt = curve.At(s);
        mode.samples.push_back({k * dt, {pt.pos.x, pt.pos.y, est.z}, pt.heading, v, 0.f, 0.f, 0.f});
    }
    if (capped) mode.flags |= kPredLeadCapped;
    return mode;
}

// Bends a forecast towards the car's lane at its next road point, at the same speed. Co-op mirrors (never status 2) have no
// route of their own here.
void FollowRoute(PredictedMode& mode, const Vehicle& v) {
    if (v.status != 2 || v.autopilotHints.size() < 2) return;
    const auto &from = v.autopilotHints[0], &next = v.autopilotHints[1];
    if (!from.anchor || !next.anchor || !next.direction) return;
    const Vec2 link = *next.anchor - *from.anchor;
    if (Length(link) < 1.f) return;
    int sign = Dot(link, *next.direction) >= 0.f ? 1 : -1;
    const int with = sign > 0 ? next.forwardLanes : next.oppositeLanes;
    if (!with && next.forwardLanes + next.oppositeLanes > 0) sign = -sign; // a one-way road
    const auto lane = ComputeLane(next, sign);
    if (!lane.valid) return;

    const Vec2 pos = XY(mode.samples.front().position), forward = HeadingDir(mode.samples.front().headingRad);
    const Vec2 to = lane.center - pos;
    const float away = Length(to);
    // Already past the point, or not on its way there.
    if (away < 2.f || away > 90.f || Dot(to, forward) < -.2f * away || Dot(to, lane.dir) < 0.f) return;
    SpatialCurve curve;
    AppendHermite(curve.pts, pos, forward * away, lane.center, lane.dir * away, 1.f);
    if (Dot(lane.dir, forward) < .97f) mode.flags |= kPredTurning;
    float travelled = 0.f;
    Vec2 last = pos;
    for (auto& sample : mode.samples) {
        const Vec2 old = XY(sample.position);
        travelled += Length(old - last);
        last = old;
        const auto at = curve.At(travelled);
        sample.position.x = at.pos.x;
        sample.position.y = at.pos.y;
        if (travelled > 0.f) sample.headingRad = at.heading;
    }
}

// --- Stops at lights and behind the car in front ---

constexpr float kStopZoneM = 12.f;        // a red light holds cars this close before the link's point (0x49D610)
constexpr float kTrafficStopMps2 = 20.f;  // GTA slows its simple cars far harder than physics would (0x434790)
constexpr float kStopStepSec = .05f;

// The path of a forecast by distance, going straight on after its end.
struct ForecastPath {
    std::vector<PredictedPose> samples;
    std::vector<float> at;

    explicit ForecastPath(const PredictedMode& mode) : samples(mode.samples) {
        for (size_t i = 0; i < samples.size(); ++i)
            at.push_back(i ? at.back() + Length(XY(samples[i].position) - XY(samples[i-1].position)) : 0.f);
    }

    void Place(PredictedPose& pose, float s) const {
        size_t i = 1;
        while (i + 1 < at.size() && at[i] < s) ++i;
        const auto &a = samples[i-1], &b = samples[i];
        if (s >= at[i]) {
            const Vec2 end = XY(b.position) + HeadingDir(b.headingRad) * (s - at[i]);
            pose.position = {end.x, end.y, b.position.z};
            pose.headingRad = b.headingRad;
            return;
        }
        const float f = (s - at[i-1]) / std::max(1e-5f, at[i] - at[i-1]);
        const Vec2 p = XY(a.position) + (XY(b.position) - XY(a.position)) * f;
        pose.position = {p.x, p.y, a.position.z + f * (b.position.z - a.position.z)};
        pose.headingRad = WrapAngle(a.headingRad + f * WrapAngle(b.headingRad - a.headingRad));
    }

    float Speed(float t) const {
        const float dt = samples[1].tSec;
        const size_t i = std::min(samples.size() - 2, static_cast<size_t>(t / dt));
        return samples[i].speedMps + (samples[i+1].speedMps - samples[i].speedMps) * std::min(1.f, t / dt - static_cast<float>(i));
    }
};

struct StopForecast {
    PredictedActor* actor{};
    ForecastPath path;
    std::optional<StopLine> line;
    float lineM{};
    int leader{-1};
    float gapM{};
    std::vector<float> travelled;
    bool held{};
};

// The nearest stop line for this car's direction. The link's point is on the road's centre line, left of the car.
void FindStopLine(StopForecast& car, std::span<const StopLine> lines) {
    if (car.actor->status != 2) return; // co-op mirrors never have status 2, and their light can differ
    const auto& now = car.path.samples.front();
    const Vec2 forward = HeadingDir(now.headingRad);
    float best = 40.f;
    for (const auto& line : lines) {
        if (Dot(line.direction, forward) < .94f || std::abs(line.position.z - now.position.z) > 6.f) continue;
        const Vec2 rel = XY(line.position) - XY(now.position);
        const float ahead = Dot(rel, line.direction), right = Dot(rel, RightOf(line.direction));
        if (ahead <= 0.f || ahead >= best || right <= -14.f || right >= 8.f) continue;
        best = car.lineM = ahead;
        car.line = line;
    }
}

void FindCarInFront(StopForecast& car, const std::vector<StopForecast>& all) {
    const auto& now = car.path.samples.front();
    float best = 1e9f;
    for (size_t o = 0; o < all.size(); ++o) {
        const auto& other = all[o].path.samples.front();
        const Vec2 at = XY(other.position);
        if (&all[o] == &car || std::abs(other.position.z - now.position.z) > 3.f || Length(at - XY(now.position)) > 45.f) continue;
        for (size_t i = 0; i < car.path.at.size(); ++i) {
            const auto& a = car.path.samples[i];
            const bool last = i + 1 == car.path.at.size();
            const Vec2 step = last ? HeadingDir(a.headingRad) * 15.f : XY(car.path.samples[i+1].position) - XY(a.position);
            const float length = Length(step);
            if (length < .02f) continue;
            const Vec2 along = step * (1.f / length), rel = at - XY(a.position);
            const float s = Dot(rel, along);
            if (s < 0.f || s > length || std::abs(Cross(rel, along)) >= 1.8f || car.path.at[i] + s <= 1.f ||
                std::abs(WrapAngle(other.headingRad - a.headingRad)) >= .8f) continue;
            const float gap = car.path.at[i] + s - FrontExtent(car.actor->bounds) - RearExtent(all[o].actor->bounds);
            if (gap < best) {
                best = car.gapM = gap;
                car.leader = static_cast<int>(o);
            }
            break;
        }
    }
}

// Rewrites the only future of each held car, so everything that reads forecasts sees the stop.
void ForecastStops(std::vector<PredictedActor>& actors, const WorldSnapshot& world) {
    std::vector<StopForecast> cars;
    cars.reserve(actors.size());
    for (auto& actor : actors)
        if (actor.kind == ActorKind::Vehicle && actor.modes[0].samples.size() > 1) cars.push_back({&actor, ForecastPath(actor.modes[0])});
    if (cars.empty()) return;
    const float horizon = cars[0].path.samples.back().tSec;
    const size_t steps = static_cast<size_t>(std::lround(horizon / kStopStepSec));
    for (auto& car : cars) {
        if (car.path.samples.front().speedMps < .25f) continue;
        FindStopLine(car, world.stopLines);
        FindCarInFront(car, cars);
    }
    // Each pass lets a stop travel one car further back in a queue.
    for (int pass = 0; pass < 3; ++pass) {
        std::vector<std::vector<float>> next(cars.size());
        for (size_t c = 0; c < cars.size(); ++c) {
            auto& car = cars[c];
            auto& out = next[c];
            out.assign(1, 0.f);
            const auto* lead = pass && car.leader >= 0 ? &cars[static_cast<size_t>(car.leader)].travelled : nullptr;
            float v = car.path.samples.front().speedMps, s = 0.f;
            car.held = false;
            for (size_t i = 1; i <= steps; ++i) {
                const float t = static_cast<float>(i) * kStopStepSec;
                float want = car.path.Speed(t);
                if (car.line && car.lineM > s && car.lineM - s <= kStopZoneM &&
                    LightStopsCars(car.line->light, world.gameMs + static_cast<uint32_t>(t * 1000.f))) {
                    want = 0.f;
                    car.held = true;
                }
                if (lead) {
                    const float gap = car.gapM + (*lead)[i] - s, vLead = ((*lead)[i] - (*lead)[i-1]) / kStopStepSec;
                    if (gap < 2.f + .5f * std::max(0.f, v - vLead) + (v*v - vLead*vLead) / (2.f * kTrafficStopMps2)) {
                        const float limit = gap > 1.5f ? vLead : 0.f;
                        if (limit < want) {
                            want = limit;
                            car.held = true;
                        }
                    }
                }
                v = want < v ? std::max(want, v - kTrafficStopMps2 * kStopStepSec) : std::min(want, v + 3.f * kStopStepSec);
                s += v * kStopStepSec;
                out.push_back(s);
            }
        }
        for (size_t c = 0; c < cars.size(); ++c) cars[c].travelled = std::move(next[c]);
    }
    for (auto& car : cars) {
        if (!car.held) continue;
        auto& mode = car.actor->modes[0];
        mode.flags |= kPredLeadCapped;
        for (size_t k = 1; k < mode.samples.size(); ++k) {
            auto& sample = mode.samples[k];
            const float at = std::min(static_cast<float>(steps), sample.tSec / kStopStepSec);
            const size_t i = std::max<size_t>(1, static_cast<size_t>(std::lround(at)));
            car.path.Place(sample, car.travelled[i]);
            sample.speedMps = (car.travelled[i] - car.travelled[i-1]) / kStopStepSec;
        }
    }
}

// Project world point p onto curve; returns (station s, |lateral dist|, tangent alignment).
struct CurveProjection {
    Vec2 position;
    float s{};
    float absLat{1e9f};
    float cosAlign{-1.f};
    size_t segIdx{};
    bool valid{};
};

CurveProjection ProjectOntoCurve(const SpatialCurve& curve, Vec2 p, Vec2 pDir,
                                 size_t startSeg = 0, size_t endSeg = std::numeric_limits<size_t>::max()) {
    CurveProjection best;
    if (curve.pts.size() < 2) return best;
    size_t lo = std::min(startSeg, curve.pts.size() - 2);
    size_t hi = std::min(endSeg, curve.pts.size() - 2);
    for (size_t i = lo; i <= hi; ++i) {
        Vec2 a = curve.pts[i].pos;
        Vec2 b = curve.pts[i + 1].pos;
        Vec2 ab = b - a;
        float len2 = Dot(ab, ab);
        if (len2 < 1e-6f) continue;
        float frac = std::clamp(Dot(p - a, ab) / len2, 0.f, 1.f);
        Vec2 q = a + ab * frac;
        float dist = Length(p - q);
        if (dist < best.absLat) {
            float len = std::sqrt(len2);
            Vec2 tang = ab * (1.f / len);
            best.position = q;
            best.absLat = dist;
            best.s = curve.pts[i].s + frac * len;
            best.cosAlign = Dot(pDir, tang);
            best.segIdx = i;
            best.valid = true;
        }
    }
    return best;
}

void SetVehicleHeights(PredictedMode& mode, const RoadElevation& road, RoadElevation::Track track) {
    // Sample zero is the measured pose, even for an unmatched vehicle.
    for (size_t i = 1; i < mode.samples.size(); ++i) {
        auto& pos = mode.samples[i].position;
        pos.z = road.Advance(track, pos);
    }
}

} // namespace

RoadElevation::RoadElevation(const RoadAhead& road) {
    if (!road.match || road.waypoints.size() < 2) return;
    matchedZ = road.match->projected.z;
    elevationError = road.match->elevationErrorM;
    links.reserve(road.waypoints.size() - 1);
    groups.reserve((road.waypoints.size() - 2) / kLinksPerGroup + 1);
    float station = 0.f;
    for (size_t i = 1; i < road.waypoints.size(); ++i) {
        const auto a = road.waypoints[i-1].position, b = road.waypoints[i].position;
        const Vec2 delta = XY(b) - XY(a);
        const float length = Length(delta);
        if (!(length >= .1f)) continue;
        if (links.size() % kLinksPerGroup == 0) groups.push_back({XY(a), XY(a)});
        auto& box = groups.back();
        box.lo = {std::min({box.lo.x, a.x, b.x}), std::min({box.lo.y, a.y, b.y})};
        box.hi = {std::max({box.hi.x, a.x, b.x}), std::max({box.hi.y, a.y, b.y})};
        links.push_back({XY(a), delta * (1.f / length), length, station, a.z, (b.z - a.z) / length});
        station += length;
    }
    // Most queries are near the start. Bound the entire remaining preview
    // so distant links can be skipped without losing a returning ramp.
    for (size_t i = groups.size(); i > 1; --i) {
        const auto& tail = groups[i-1];
        auto& box = groups[i-2];
        box.lo = {std::min(box.lo.x, tail.lo.x), std::min(box.lo.y, tail.lo.y)};
        box.hi = {std::max(box.hi.x, tail.hi.x), std::max(box.hi.y, tail.hi.y)};
    }
}

RoadElevation::Projection RoadElevation::Project(Vec2 xy, float reachM) const {
    Projection best;
    float limit = reachM * reachM;
    // Keep the first tie, including at a shared endpoint.
    for (size_t g = 0; g < groups.size(); ++g) {
        const auto& box = groups[g];
        const float dx = std::max({box.lo.x - xy.x, xy.x - box.hi.x, 0.f});
        const float dy = std::max({box.lo.y - xy.y, xy.y - box.hi.y, 0.f});
        if (dx*dx + dy*dy > limit) break;
        const size_t end = std::min(links.size(), (g + 1) * kLinksPerGroup);
        for (size_t i = g * kLinksPerGroup; i < end; ++i) {
            const auto& link = links[i];
            const Vec2 delta = xy - link.start;
            const float raw = Dot(delta, link.tangent);
            const float along = std::clamp(raw, 0.f, link.length);
            const Vec2 gap = delta - link.tangent * along;
            const float d2 = Dot(gap, gap);
            if (d2 < limit || (!best.valid && d2 == limit)) {
                limit = d2;
                best = {link.tangent, link.station + along, link.z + along * link.grade,
                        std::abs(raw - along), true};
            }
        }
    }
    best.valid = best.valid && best.overshoot <= 1.f;
    return best;
}

RoadElevation::Track RoadElevation::Ego(Vec3 position) const {
    const auto p = Project(XY(position), kEgoReachM);
    return {XY(position), {}, position.z, 0.f, p.station, p.z, position.z - p.z, true,
            p.valid && std::abs(p.z - matchedZ) <= .01f};
}

RoadElevation::Track RoadElevation::Traffic(const Pose& pose) const {
    const auto xy = XY(pose.position);
    const auto p = Project(xy);
    const float z = pose.position.z, pitch = pose.forward.z;
    const auto forward = Unit(XY(pose.forward), {});
    // Live XY is leveled, while forward.z is still the sine of the pitch.
    const float grade = std::isfinite(pitch)
        ? std::clamp(pitch / std::sqrt(std::max(.01f, 1.f - pitch*pitch)), -.35f, .35f) : 0.f;
    return {xy, forward, z, grade, p.station, p.z, z - p.z, false,
            p.valid && std::abs(z - p.z - elevationError) <= 3.f &&
            std::abs(Dot(forward, p.tangent)) >= .70f};
}

float RoadElevation::Advance(Track& track, Vec3 point) const {
    const Vec2 step = XY(point) - track.xy;
    if (track.trusted) {
        if (step.x == 0.f && step.y == 0.f) return track.z;
        const auto p = Project(XY(point), track.ego ? kEgoReachM : kReachM);
        const float distance = std::sqrt(Dot(step, step));
        const bool aligned = track.ego
            ? distance < .05f || std::abs(Dot(step, p.tangent)) >= .70f * distance
            : std::abs(Dot(track.forward, p.tangent)) >= .70f;
        if (p.valid && aligned && std::abs(p.station - track.station) <= 2.f * distance + 1.f &&
            std::abs(p.z - track.roadZ) <= .35f * distance + .25f) {
            track.xy = XY(point);
            track.station = p.station;
            track.roadZ = p.z;
            track.z = track.offset + p.z;
            return track.z;
        }
        track.trusted = false;
    }
    // Keep the last reliable anchor. The cap applies to total displacement
    // beyond it, including signed reverse travel, not to individual steps.
    if (track.ego) return point.z;
    return track.z + std::clamp(track.grade * Dot(step, track.forward), -3.f, 3.f);
}

// CTrafficLights::LightForCars1/2 (1.0 US 0x49D2D0, 0x49D310) without the riot and all-green cheat cases.
bool LightStopsCars(int light, uint32_t gameMs) {
    const uint32_t t = (gameMs / 2) & 16383;
    return light == 1 ? t >= 5000 : light == 2 && (t < 6000 || t >= 11000);
}

WorldPrediction PredictWorld(const WorldSnapshot& current,
                             std::span<const WorldSnapshot* const> history,
                             const PredictionConfig& config) {
    WorldPrediction out;
    out.frame = current.frame;
    out.gameMs = current.gameMs;
    float dt = std::clamp(config.dtSec, 0.02f, 1.0f);
    float horizon = std::clamp(config.horizonSec, dt, 10.0f);
    int numSteps = std::max(1, static_cast<int>(std::round(horizon / dt)));
    out.dtSec = dt;
    out.horizonSec = dt * static_cast<float>(numSteps);

    Vec2 egoPos = XY(current.ego.motion.pose.position);
    float maxRange2 = config.maxRangeM * config.maxRangeM;

    // --- Vehicles ---
    if (config.includeVehicles) {
        const RoadElevation elevation(current.road);
        struct WorkVehicle {
            const Vehicle* src{};
            VehicleEstimate est;
            SpatialCurve curve;
            Bounds bounds;
            size_t actorIndex{};
        };
        std::vector<WorkVehicle> work;
        work.reserve(current.vehicles.size());

        const bool useRoad = (config.model == PredictionModel::RoadGuided ||
                              config.model == PredictionModel::RoadGuidedNoLeadCap);
        const bool useLeadCap = (config.model == PredictionModel::RoadGuided);
        const bool useKinematicTurn = (config.model == PredictionModel::DampedCtra || useRoad);

        for (const auto& v : current.vehicles) {
            Vec2 dp = XY(v.motion.pose.position) - egoPos;
            if (Dot(dp, dp) > maxRange2) continue;

            auto track = ExtractVehicleTrack(v, current, history);
            auto est = EstimateVehicle(v, track, config);
            Bounds bounds = v.profile.bounds.value_or(DefaultVehicleBounds());

            PredictedActor actor;
            actor.kind = ActorKind::Vehicle;
            actor.player = v.playerDriven;
            actor.handle = v.handle;
            actor.modelId = v.profile.modelId;
            actor.status = v.status;
            actor.hasDriver = v.hasDriver;
            actor.bounds = bounds;
            actor.initialSpeedMps = est.speed;

            SpatialCurve curve;
            PredictedMode mode;
            if (config.forecastTurns && useRoad) {
                mode = RolloutKinematicVehicle(est, numSteps, dt, config, true);
                FollowRoute(mode, v);
            } else if (useRoad && !est.parked && !est.queued) {
                curve = BuildRoadCurve(v, est, config);
                if (curve.pts.size() >= 2) {
                    mode = RolloutCurveVehicle(est, curve, numSteps, dt, config, nullptr);
                } else {
                    mode = RolloutKinematicVehicle(est, numSteps, dt, config, true);
                }
            } else {
                mode = RolloutKinematicVehicle(est, numSteps, dt, config, useKinematicTurn);
            }

            SetVehicleHeights(mode, elevation, elevation.Traffic(v.motion.pose));
            actor.modes.push_back(std::move(mode));
            size_t idx = out.actors.size();
            out.actors.push_back(std::move(actor));
            work.push_back({&v, est, std::move(curve), bounds, idx});
        }

        // Pass 2: causal lead-vehicle headway cap along validated curves (2 passes for queues)
        if (useLeadCap && !work.empty()) {
            // Optional ego trajectory proxy if includeEgoAsLeader is enabled
            VehicleEstimate egoEst;
            Bounds egoBounds = current.ego.profile.bounds.value_or(DefaultVehicleBounds());
            PredictedMode egoMode;
            if (config.includeEgoAsLeader) {
                egoEst.pos = egoPos;
                egoEst.z = current.ego.motion.pose.position.z;
                egoEst.heading = WrapAngle(current.ego.motion.pose.headingRad);
                egoEst.vel = XY(current.ego.motion.velocityMps);
                egoEst.speed = Length(egoEst.vel);
                egoMode = RolloutKinematicVehicle(egoEst, numSteps, dt, config, false);
                SetVehicleHeights(egoMode, elevation, elevation.Traffic(current.ego.motion.pose));
            }

            for (int iter = 0; iter < 2; ++iter) {
                std::vector<PredictedMode> nextModes(work.size());
                for (size_t i = 0; i < work.size(); ++i) {
                    auto& wi = work[i];
                    if (wi.curve.pts.size() < 2 || wi.est.parked || wi.est.queued) {
                        nextModes[i] = out.actors[wi.actorIndex].modes[0];
                        continue;
                    }
                    float hwI = HalfWidth(wi.bounds);
                    float frontI = FrontExtent(wi.bounds);
                    std::vector<float> sCeil(static_cast<size_t>(numSteps + 1),
                                             std::numeric_limits<float>::infinity());
                    bool hasLeader = false;

                    const auto start = elevation.Traffic(wi.src->motion.pose);
                    PathElevation follower(elevation, start);
                    auto considerLeader = [&](const PredictedMode& leadMode, const Bounds& leadBounds,
                                              Vec2 leadPos0, float leadHdg0) {
                        // Fast broad-phase reject: leader cannot be relevant if behind or beyond horizon reach
                        Vec2 rel0 = leadPos0 - wi.est.pos;
                        float maxReach = wi.est.speed * out.horizonSec + 25.0f;
                        if (Dot(rel0, rel0) > maxReach * maxReach) return;
                        if (!wi.curve.isTurn && Dot(rel0, HeadingDir(wi.est.heading)) < -4.0f) return;

                        // Check whether leader is initially ahead in the same lane on curve i
                        auto p0 = ProjectOntoCurve(wi.curve, leadPos0, HeadingDir(leadHdg0));
                        float latLimit = hwI + HalfWidth(leadBounds) - 0.10f;
                        if (!p0.valid || p0.s <= 1.0f || p0.absLat > latLimit) return;
                        float leadSpd0 = leadMode.samples.empty() ? 0.f : leadMode.samples[0].speedMps;
                        // Require same-direction alignment for moving cars; stationary blockers must sit cleanly in-lane
                        if (leadSpd0 > 0.5f ? (p0.cosAlign < 0.70f) : (p0.absLat > latLimit * 0.85f)) return;

                        float gapBase = frontI + RearExtent(leadBounds) + config.leadStandstillGapM;
                        size_t curSeg = p0.segIdx;
                        // Check every sample, including the last odd one. A
                        // ceiling interpolated across decks can stop a queue.
                        for (int k = 0; k <= numSteps && k < static_cast<int>(leadMode.samples.size()); ++k) {
                            const auto& ls = leadMode.samples[static_cast<size_t>(k)];
                            size_t lo = (curSeg >= 3) ? (curSeg - 3) : 0;
                            size_t hi = curSeg + 18;
                            auto pk = k ? ProjectOntoCurve(wi.curve, XY(ls.position), HeadingDir(ls.headingRad), lo, hi) : p0;
                            if (!pk.valid || pk.absLat > latLimit + 0.15f) break;
                            curSeg = pk.segIdx;
                            const float z = follower.At(curSeg, {pk.position.x, pk.position.y, 0}, [&](size_t i) {
                                const auto v = wi.curve.pts[i].pos;
                                return Vec3{v.x, v.y, 0};
                            });
                            if (std::abs(ls.position.z - z) > 3.f) break;
                            float safeS = std::max(0.f, pk.s - (gapBase + config.leadTimeHeadwaySec * ls.speedMps));
                            if (safeS < sCeil[static_cast<size_t>(k)]) {
                                sCeil[static_cast<size_t>(k)] = safeS;
                                hasLeader = true;
                            }
                        }
                    };

                    for (size_t j = 0; j < work.size(); ++j) {
                        if (i == j) continue;
                        const auto& wj = work[j];
                        considerLeader(out.actors[wj.actorIndex].modes[0], wj.bounds,
                                       wj.est.pos, wj.est.heading);
                    }
                    if (config.includeEgoAsLeader) {
                        considerLeader(egoMode, egoBounds, egoEst.pos, egoEst.heading);
                    }

                    if (hasLeader) {
                        nextModes[i] = RolloutCurveVehicle(wi.est, wi.curve, numSteps, dt, config, &sCeil);
                        SetVehicleHeights(nextModes[i], elevation, start);
                    } else {
                        nextModes[i] = out.actors[wi.actorIndex].modes[0];
                    }
                }
                for (size_t i = 0; i < work.size(); ++i) {
                    out.actors[work[i].actorIndex].modes[0] = std::move(nextModes[i]);
                }
            }
        }

        if (config.forecastStops) {
            ForecastStops(out.actors, current);
            for (const auto& w : work) {
                auto& mode = out.actors[w.actorIndex].modes[0];
                if (mode.flags & kPredLeadCapped) SetVehicleHeights(mode, elevation, elevation.Traffic(w.src->motion.pose));
            }
        }

        // Fill calibrated vehicle uncertainty envelopes
        for (const auto& w : work) {
            ApplyVehicleUncertainty(out.actors[w.actorIndex].modes[0], config.uncertainty);
        }
    }

    // --- Pedestrians ---
    if (config.includePedestrians) {
        for (const auto& p : current.pedestrians) {
            Vec2 pos = XY(p.motion.pose.position);
            Vec2 dp = pos - egoPos;
            if (Dot(dp, dp) > maxRange2) continue;

            float z = p.motion.pose.position.z;
            float hdg = WrapAngle(p.motion.pose.headingRad);
            Vec2 rawVel = XY(p.motion.velocityMps);
            Vec2 vel = rawVel;
            bool histUsed = false;

            if (config.model == PredictionModel::ConstantPosition) {
                vel = {0.f, 0.f};
            } else if (config.model == PredictionModel::ConstantVelocityHistory) {
                auto track = ExtractPedTrack(p, current, history);
                std::vector<float> tau, xs, ys;
                for (const auto& pt : track) {
                    tau.push_back(pt.tauSec);
                    xs.push_back(pt.pos.x);
                    ys.push_back(pt.pos.y);
                }
                auto vx = WeightedSlope(tau, xs, 0.18f, 0.10f);
                auto vy = WeightedSlope(tau, ys, 0.18f, 0.10f);
                if (vx && vy) {
                    vel = {*vx, *vy};
                    histUsed = true;
                }
            }

            float spd = Length(vel);
            bool stationary = (spd < 0.15f);
            float moveHdg = stationary ? hdg : DirHeading(vel);

            PredictedActor actor;
            actor.kind = ActorKind::Pedestrian;
            actor.player = p.player;
            actor.handle = p.handle;
            actor.modelId = p.model.modelId;
            actor.bounds = p.model.bounds.value_or(DefaultPedBounds());
            actor.initialSpeedMps = spd;

            PredictedMode mode;
            if (stationary) mode.flags |= kPredQueued;
            if (histUsed) mode.flags |= kPredHistoryUsed;
            mode.samples.reserve(static_cast<size_t>(numSteps + 1));

            for (int k = 0; k <= numSteps; ++k) {
                float t = k * dt;
                Vec2 pk = stationary ? pos : (pos + vel * t);
                mode.samples.push_back({t, {pk.x, pk.y, z}, moveHdg, stationary ? 0.f : spd, 0.f, 0.f, 0.f});
            }
            ApplyPedUncertainty(mode, stationary, config.uncertainty);
            actor.modes.push_back(std::move(mode));
            out.actors.push_back(std::move(actor));
        }
    }

    return out;
}

PredictedPose InterpolateMode(const PredictedMode& mode, float tSec) {
    if (mode.samples.empty()) return {};
    if (tSec <= mode.samples.front().tSec || mode.samples.size() == 1) return mode.samples.front();
    if (tSec >= mode.samples.back().tSec) return mode.samples.back();

    auto it = std::lower_bound(mode.samples.begin(), mode.samples.end(), tSec,
                               [](const PredictedPose& a, float val) { return a.tSec < val; });
    if (it == mode.samples.begin()) return *it;
    const auto& b = *it;
    const auto& a = *(it - 1);
    float dt = b.tSec - a.tSec;
    float f = dt > 1e-6f ? (tSec - a.tSec) / dt : 0.f;
    return {
        tSec,
        {a.position.x + f * (b.position.x - a.position.x),
         a.position.y + f * (b.position.y - a.position.y),
         a.position.z + f * (b.position.z - a.position.z)},
        WrapAngle(a.headingRad + f * WrapAngle(b.headingRad - a.headingRad)),
        a.speedMps + f * (b.speedMps - a.speedMps),
        a.sigmaLongM + f * (b.sigmaLongM - a.sigmaLongM),
        a.sigmaLatM + f * (b.sigmaLatM - a.sigmaLatM),
        a.sigmaHeadingRad + f * (b.sigmaHeadingRad - a.sigmaHeadingRad),
    };
}

} // namespace selfdrive::planning
