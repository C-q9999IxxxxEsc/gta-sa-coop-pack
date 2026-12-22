#include "plan_follower.h"
#include "longitudinal_control.h"

#include <algorithm>
#include <cmath>

namespace selfdrive::planning {
namespace {

constexpr float kTau = 6.28318530717958647692f;

inline Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
inline Vec2 XY(Vec3 p) { return {p.x, p.y}; }
inline float Dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
inline float Length(Vec2 v) { return std::hypot(v.x, v.y); }
inline Vec2 HeadingDir(float h) { return {-std::sin(h), std::cos(h)}; }
inline Vec2 RightOf(Vec2 fwd) { return {fwd.y, -fwd.x}; }

inline float WrapAngle(float a) {
    float r = std::remainder(a, kTau);
    return std::isfinite(r) ? r : 0.f;
}

TrajectorySample InterpolateSample(const std::vector<TrajectorySample>& samples, float tSec) {
    if (samples.empty()) return {};
    if (tSec <= samples.front().tSec || samples.size() == 1) return samples.front();
    if (tSec >= samples.back().tSec) return samples.back();
    auto it = std::lower_bound(samples.begin(), samples.end(), tSec,
                               [](const TrajectorySample& s, float val) { return s.tSec < val; });
    if (it == samples.begin()) return *it;
    const auto& b = *it;
    const auto& a = *(it - 1);
    float dt = b.tSec - a.tSec;
    float f = dt > 1e-5f ? (tSec - a.tSec) / dt : 0.f;
    return {
        tSec,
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
}

Vec2 TrackingPoint(Vec3 pos, float heading, float axleY) {
    if (axleY == 0.f) return XY(pos);
    auto axis = HeadingDir(heading);
    return {pos.x + axleY * axis.x, pos.y + axleY * axis.y};
}

// Project in the same axle frame on both ends of every segment.
TrajectorySample NearestOnTrajectory(const std::vector<TrajectorySample>& samples, Vec2 egoPos, float tau,
                                     float axleY) {
    if (samples.size() < 2) return InterpolateSample(samples, tau);
    float tLo = std::max(samples.front().tSec, tau - 0.5f);
    float tHi = std::min(samples.back().tSec, tau + 0.8f);
    float bestDist2 = 1e18f;
    float bestT = std::clamp(tau, samples.front().tSec, samples.back().tSec);

    for (size_t i = 0; i + 1 < samples.size(); ++i) {
        const auto& a = samples[i];
        const auto& b = samples[i + 1];
        if (b.tSec < tLo || a.tSec > tHi) continue;
        Vec2 pa = TrackingPoint(a.position, a.headingRad, axleY);
        Vec2 pb = TrackingPoint(b.position, b.headingRad, axleY);
        Vec2 ab = pb - pa;
        float len2 = Dot(ab, ab);
        float frac = (len2 > 1e-6f) ? std::clamp(Dot(egoPos - pa, ab) / len2, 0.f, 1.f) : 0.f;
        Vec2 q{pa.x + frac * ab.x, pa.y + frac * ab.y};
        float d2 = Dot(egoPos - q, egoPos - q);
        if (d2 < bestDist2) {
            bestDist2 = d2;
            bestT = a.tSec + frac * (b.tSec - a.tSec);
        }
    }
    return InterpolateSample(samples, bestT);
}

} // namespace

FollowOutput FollowPlan(const Vehicle& ego,
                        PlanOutput plan,
                        uint32_t nowGameMs,
                        float roadGrade,
                        const FollowState& prevState,
                        const AxlePhysics& physics,
                        const FollowConfig& config) {
    FollowOutput out;
    out.nextState = prevState;
    out.control.grade = std::clamp(roadGrade, -0.35f, 0.35f);

    const float lock = ego.profile.steeringLockRad.value_or(static_cast<float>(physics.vehicle.steeringLockRad));
    const float egoHdg = WrapAngle(ego.motion.pose.headingRad);
    const float axleY = plan.useRearAxleTracking
        ? ego.profile.rearAxleYM.value_or(float(physics.vehicle.rearAxleYM)) : 0.f;
    const Vec2 egoPos = TrackingPoint(ego.motion.pose.position, egoHdg, axleY);
    const Vec2 egoFwd = HeadingDir(egoHdg);
    const float vCur = Dot(XY(ego.motion.velocityMps), egoFwd);

    // Step dt from explicit previous state (fallback 0.05 s on first tick)
    float dt = 0.05f;
    if (prevState.initialized && nowGameMs > prevState.lastGameMs) {
        dt = std::clamp(static_cast<float>(nowGameMs - prevState.lastGameMs) * 1e-3f, 0.005f, 0.25f);
    }

    if (!plan.valid || !plan.path || plan.path->samples.size() < 2) {
        out.planExpired = true;
        out.control.steerRad = std::clamp(ego.steerRad, -lock, lock);
        out.control.gas = 0.0;
        out.control.brake = 1.0;
        out.control.handbrake = std::abs(vCur) < config.stopSpeedEpsMps;
        out.nextState = {static_cast<float>(out.control.steerRad), vCur, 0.f, 0.f, nowGameMs, true};
        return out;
    }

    const auto& samples = plan.path->samples;
    const float endT = samples.back().tSec;
    const float elapsedSec = (nowGameMs >= plan.gameMs)
        ? static_cast<float>(nowGameMs - plan.gameMs) * 1e-3f : 0.f;
    out.planExpired = (elapsedSec > endT + config.expiredGraceSec);

    const bool isReverse = plan.gear == Gear::Reverse;
    const float dir = isReverse ? -1.f : 1.f;
    out.reversing = isReverse;

    if (out.planExpired) {
        // Safely decelerate to rest if replanner hasn't refreshed the trajectory
        out.control.steerRad = std::clamp(prevState.initialized ? prevState.prevSteerRad : ego.steerRad, -lock, lock);
        out.control.gas = 0.0;
        out.control.brake = 0.5;
        out.control.handbrake = std::abs(vCur) < config.stopSpeedEpsMps;
        out.nextState = {static_cast<float>(out.control.steerRad), vCur, 0.f, 0.f, nowGameMs, true, isReverse};
        return out;
    }

    // The measured speed change belongs to the previous command. Braking, coasting
    // and throttle saturation cannot tell us how much drive compensation to add.
    float dEst = prevState.disturbanceEstMps2;
    if (!prevState.initialized || prevState.prevReverse != isReverse) {
        dEst = 0.f;
    } else if (prevState.prevDriveUnsaturated && nowGameMs > prevState.lastGameMs &&
               dt >= 0.01f && dt <= 0.20f && dir * vCur > 0.5f) {
        float aObs = (vCur - prevState.prevSpeedMps) / dt;
        float errA = std::clamp(prevState.prevAccelCmdMps2 - aObs, -6.f, 6.f);
        dEst = std::clamp(dEst + config.disturbanceKi * errA * dt,
                          -config.maxDisturbanceMps2, config.maxDisturbanceMps2);
    }

    // Time-indexed reference for speed/accel + spatially nearest reference for cross-track/heading
    const float tau = std::clamp(elapsedSec, 0.f, endT);
    const auto timeRef = InterpolateSample(samples, std::min(endT, tau + 0.08f));
    const auto geomRef = NearestOnTrajectory(samples, egoPos, tau, axleY);

    const Vec2 refFwd = HeadingDir(geomRef.headingRad);
    const Vec2 refRight = RightOf(refFwd);
    const float latErr = Dot(egoPos - TrackingPoint(geomRef.position, geomRef.headingRad, axleY), refRight);
    const float hdgErr = WrapAngle(geomRef.headingRad - egoHdg);       // + ref points left of ego

    out.lateralErrorM = latErr;
    out.headingErrorRad = hdgErr;
    const bool capped = plan.speedCapMps > 0.f && dir * timeRef.speedMps >= plan.speedCapMps;
    out.targetSpeedMps = capped ? dir * plan.speedCapMps : timeRef.speedMps;
    out.speedErrorMps = out.targetSpeedMps - vCur;

    // --- Lateral control (feedforward + Stanley feedback, forward & reverse sign-consistent) ---
    // Forward (v >= 0): +latErr (too right) -> +steer (left); +hdgErr (ref left) -> +steer (left).
    // Reverse (v < 0):  +latErr (too right) -> +steer (swings rear left); +hdgErr (ref left) -> -steer (rotates nose left).
    float vDen = std::max(2.0f, std::abs(vCur) + 0.5f);
    float ctTerm = std::atan(config.crossTrackGain * latErr / vDen);
    float steerDes = timeRef.steerRad + dir * config.headingGain * hdgErr + ctTerm;
    steerDes = std::clamp(steerDes, -lock, lock);

    float prevSteer = prevState.initialized ? prevState.prevSteerRad : std::clamp(ego.steerRad, -lock, lock);
    float maxDelta = config.steerRateRadS * dt;
    float steerCmd = std::clamp(prevSteer + std::clamp(steerDes - prevSteer, -maxDelta, maxDelta), -lock, lock);

    // --- Longitudinal control (feedforward + speed feedback + grade/drag/disturbance compensation) ---
    const float feedforward = capped ? dir * std::min(0.f, dir * timeRef.accelMps2) : timeRef.accelMps2;
    const bool stopTarget = dir * out.targetSpeedMps < .12f && dir * feedforward <= .10f;
    AxleState drivetrain;
    drivetrain.speedMps = vCur;
    drivetrain.gear = ego.gear;
    drivetrain.inertiaRatio = ego.transmissionInertiaRatio;
    drivetrain.inertiaSmooth = ego.transmissionAccelSmooth;
    const float steerRatio = std::abs(steerCmd) / std::max(0.1f, lock);
    const auto pedals = ComputePedals(drivetrain, physics, float(out.control.grade), dt, {
        .reverse = isReverse,
        .stopTarget = stopTarget,
        .accelMps2 = feedforward + config.speedKp * out.speedErrorMps,
        .maxBrakeMps2 = config.maxBrakeMps2,
        .stopSpeedEpsMps = config.stopSpeedEpsMps,
        .disturbanceMps2 = dEst,
        .throttleScale = isReverse ? 1.f : 1.f - config.steerThrottleAtten * steerRatio * steerRatio,
    });
    if (pedals.handbrake || dir * vCur < -kDirectionChangeSpeedMps) dEst = 0.f;

    out.control.steerRad = steerCmd;
    out.control.gas = pedals.gas;
    out.control.brake = pedals.brake;
    out.control.handbrake = pedals.handbrake;
    if (plan.minThrottle > 0.f && dir * vCur < 1.f) {
        out.control.gas = dir * std::max(dir * float(pedals.gas), plan.minThrottle);
        out.control.brake = 0.0;
        out.control.handbrake = false;
    }
    out.nextState = {steerCmd, vCur, pedals.accelMps2, dEst, nowGameMs, true, isReverse, pedals.driveUnsaturated};
    return out;
}

} // namespace selfdrive::planning
