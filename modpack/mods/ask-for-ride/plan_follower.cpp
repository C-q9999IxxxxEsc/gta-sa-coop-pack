#include "plan_follower.h"

#include <algorithm>
#include <cmath>

namespace askride::planning {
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

// Project ego position onto trajectory segment window near elapsed tau to separate spatial from temporal lag.
TrajectorySample NearestOnTrajectory(const std::vector<TrajectorySample>& samples, Vec2 egoPos, float tau) {
    if (samples.size() < 2) return InterpolateSample(samples, tau);
    float tLo = std::max(samples.front().tSec, tau - 0.5f);
    float tHi = std::min(samples.back().tSec, tau + 0.8f);
    float bestDist2 = 1e18f;
    float bestT = std::clamp(tau, samples.front().tSec, samples.back().tSec);

    for (size_t i = 0; i + 1 < samples.size(); ++i) {
        const auto& a = samples[i];
        const auto& b = samples[i + 1];
        if (b.tSec < tLo || a.tSec > tHi) continue;
        Vec2 pa = XY(a.position), pb = XY(b.position);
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
                        const DrivingPlan& plan,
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
    const Vec2 egoPos = XY(ego.motion.pose.position);
    const Vec2 egoFwd = HeadingDir(egoHdg);
    const float vCur = Dot(XY(ego.motion.velocityMps), egoFwd);

    // Step dt from explicit previous state (fallback 0.05 s on first tick)
    float dt = 0.05f;
    if (prevState.initialized && nowGameMs > prevState.lastGameMs) {
        dt = std::clamp(static_cast<float>(nowGameMs - prevState.lastGameMs) * 1e-3f, 0.005f, 0.25f);
    }

    const auto* sel = plan.Selected();
    if (!sel || sel->trajectory.samples.size() < 2) {
        out.planExpired = true;
        out.control.steerRad = std::clamp(ego.steerRad, -lock, lock);
        out.control.gas = 0.0;
        out.control.brake = 1.0;
        out.control.handbrake = std::abs(vCur) < config.stopSpeedEpsMps;
        out.nextState = {static_cast<float>(out.control.steerRad), vCur, 0.f,
                         prevState.disturbanceEstMps2, nowGameMs, true};
        return out;
    }

    const auto& samples = sel->trajectory.samples;
    const float endT = samples.back().tSec;
    const float elapsedSec = (nowGameMs >= plan.gameMs)
        ? static_cast<float>(nowGameMs - plan.gameMs) * 1e-3f : 0.f;
    out.planExpired = (elapsedSec > endT + config.expiredGraceSec);

    const bool isReverse = (sel->trajectory.profile == SpeedProfileKind::ReverseEscape);
    out.reversing = isReverse;

    // Update bounded longitudinal disturbance observer (only while actively driving, not holding stopped)
    float dEst = prevState.disturbanceEstMps2;
    if (prevState.initialized && dt >= 0.01f && dt <= 0.20f && !out.planExpired &&
        std::abs(vCur) > 0.5f && std::abs(prevState.prevAccelCmdMps2) < 10.f) {
        float aObs = (vCur - prevState.prevSpeedMps) / dt;
        float errA = std::clamp(prevState.prevAccelCmdMps2 - aObs, -6.f, 6.f);
        dEst = std::clamp(dEst + config.disturbanceKi * errA * dt,
                          -config.maxDisturbanceMps2, config.maxDisturbanceMps2);
    } else if (!prevState.initialized) {
        dEst = 0.f;
    }

    if (out.planExpired) {
        // Safely decelerate to rest if replanner hasn't refreshed the trajectory
        out.control.steerRad = std::clamp(prevState.initialized ? prevState.prevSteerRad : ego.steerRad, -lock, lock);
        out.control.gas = 0.0;
        out.control.brake = 0.5;
        out.control.handbrake = std::abs(vCur) < config.stopSpeedEpsMps;
        out.nextState = {static_cast<float>(out.control.steerRad), vCur, -8.f, dEst, nowGameMs, true};
        return out;
    }

    // Time-indexed reference for speed/accel + spatially nearest reference for cross-track/heading
    const float tau = std::clamp(elapsedSec, 0.f, endT);
    const auto timeRef = InterpolateSample(samples, std::min(endT, tau + 0.08f));
    const auto geomRef = NearestOnTrajectory(samples, egoPos, tau);

    const Vec2 refFwd = HeadingDir(geomRef.headingRad);
    const Vec2 refRight = RightOf(refFwd);
    const float latErr = Dot(egoPos - XY(geomRef.position), refRight); // + ego is right of path
    const float hdgErr = WrapAngle(geomRef.headingRad - egoHdg);       // + ref points left of ego

    out.lateralErrorM = latErr;
    out.headingErrorRad = hdgErr;
    out.targetSpeedMps = timeRef.speedMps;
    out.speedErrorMps = timeRef.speedMps - vCur;

    // --- Lateral control (feedforward + Stanley feedback, forward & reverse sign-consistent) ---
    // Forward (v >= 0): +latErr (too right) -> +steer (left); +hdgErr (ref left) -> +steer (left).
    // Reverse (v < 0):  +latErr (too right) -> +steer (swings rear left); +hdgErr (ref left) -> -steer (rotates nose left).
    float vDen = std::max(2.0f, std::abs(vCur) + 0.5f);
    float ctTerm = std::atan(config.crossTrackGain * latErr / vDen);
    float steerDes = isReverse
        ? (timeRef.steerRad - config.headingGain * hdgErr + ctTerm)
        : (timeRef.steerRad + config.headingGain * hdgErr + ctTerm);
    // At rest the first sample still carries the old wheel angle. For a
    // straight pull-away, centre the wheels before creeping past the pole.
    if (plan.recovery && sel->trajectory.pathId.family == PathFamily::Straighten &&
        std::abs(vCur) < config.stopSpeedEpsMps)
        steerDes = 0.f;
    steerDes = std::clamp(steerDes, -lock, lock);

    float prevSteer = prevState.initialized ? prevState.prevSteerRad : std::clamp(ego.steerRad, -lock, lock);
    float maxDelta = config.steerRateRadS * dt;
    float steerCmd = std::clamp(prevSteer + std::clamp(steerDes - prevSteer, -maxDelta, maxDelta), -lock, lock);

    // --- Longitudinal control (feedforward + speed feedback + grade/drag/disturbance compensation) ---
    const bool holdStopped = (!isReverse && timeRef.speedMps < 0.12f && vCur < config.stopSpeedEpsMps &&
                              (sel->trajectory.profile == SpeedProfileKind::ComfortStop ||
                               sel->trajectory.profile == SpeedProfileKind::EmergencyStop ||
                               sel->trajectory.samples.back().distanceM < 0.3f));

    float g = std::clamp(roadGrade, -0.35f, 0.35f);
    float grav = float(GradeResistance(g, physics.poweredGradeMps2));
    float drag = static_cast<float>(physics.vehicle.dragPerM) * vCur * std::abs(vCur);
    float aCmd = std::clamp(timeRef.accelMps2 + config.speedKp * (timeRef.speedMps - vCur),
                            -config.maxBrakeMps2, 8.0f);
    float aNet = aCmd + grav + drag + dEst;
    if (!isReverse && aNet < 0.f) {
        // Braking has zero throttle, just like SimulateAxles' unpowered branch.
        aNet = std::min(0.f, aCmd + float(GradeResistance(g, physics.vehicle.gravityMps2)) + drag + dEst);
    }

    float gas = 0.f, brake = 0.f;
    bool handbrake = false;
    AxleState drivetrain;
    drivetrain.speedMps = vCur;
    drivetrain.gear = ego.gear;
    drivetrain.inertiaRatio = ego.transmissionInertiaRatio;
    drivetrain.inertiaSmooth = ego.transmissionAccelSmooth;

    if (holdStopped) {
        gas = 0.f;
        brake = 1.f;
        handbrake = true;
        aCmd = 0.f;
    } else if (isReverse) {
        if (timeRef.speedMps < -0.15f && vCur > timeRef.speedMps + 0.10f) {
            float revThrust = std::max(2.f, float(FullThrottleMps2(drivetrain, physics, true)));
            gas = -std::clamp((-aNet) / revThrust, 0.15f, 0.85f);
        } else if (std::abs(timeRef.speedMps) < 0.15f && std::abs(vCur) < config.stopSpeedEpsMps) {
            brake = 1.f;
            handbrake = true;
        } else if (vCur < timeRef.speedMps - 0.15f) {
            // Braking while reversing to slow down or stop at end of reverse arc
            brake = std::clamp(aNet / static_cast<float>(physics.vehicle.brakeGainMps2), 0.1f, 0.85f);
        }
    } else {
        // Forward tracking
        if (aNet > 0.10f) {
            float fullThrust = std::max(1.5f, float(FullThrottleMps2(drivetrain, physics)));
            float steerRatio = std::abs(steerCmd) / std::max(0.1f, lock);
            float atten = 1.f - config.steerThrottleAtten * steerRatio * steerRatio;
            gas = std::clamp((aNet / fullThrust) * atten, 0.f, 1.f);
        } else if (aNet < -0.12f) {
            const float downhill = std::max(0.f, -float(GradeResistance(g, physics.vehicle.gravityMps2)));
            float brakeCap = std::min(1.f, (config.maxBrakeMps2 + downhill) / static_cast<float>(physics.vehicle.brakeGainMps2));
            brake = std::clamp(-aNet / static_cast<float>(physics.vehicle.brakeGainMps2), 0.f, brakeCap);
        }
        if (timeRef.speedMps < 0.12f && vCur < config.stopSpeedEpsMps) {
            gas = 0.f;
            brake = 1.f;
            handbrake = true;
        }
    }

    out.control.steerRad = steerCmd;
    out.control.gas = gas;
    out.control.brake = brake;
    out.control.handbrake = handbrake;
    out.nextState = {steerCmd, vCur, aCmd, dEst, nowGameMs, true};
    return out;
}

} // namespace askride::planning
