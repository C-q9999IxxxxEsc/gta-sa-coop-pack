#pragma once
// Pure, deterministic trajectory-tracking controller (FollowPlan).
// Explicit inputs, outputs, config and state. No hidden persistence, clocks or game I/O.
#include "trajectory_planning.h"
#include "vehicle_physics.h"

#include <cstdint>

namespace selfdrive::planning {

struct FollowConfig {
    bool operator==(const FollowConfig&) const = default;
    float crossTrackGain = 0.80f;       // Stanley cross-track feedback gain (1/s)
    float headingGain = 1.05f;          // heading alignment feedback gain
    float steerRateRadS = 7.5f;         // smooth steering rate limit
    float speedKp = 3.8f;               // longitudinal velocity feedback gain (1/s)
    float disturbanceKi = 0.45f;        // bounded integral disturbance observer gain (1/s)
    float maxDisturbanceMps2 = 3.5f;    // cap integral observer to prevent windup
    float maxBrakeMps2 = 18.0f;
    float stopSpeedEpsMps = 0.25f;
    float steerThrottleAtten = 0.10f;   // gentle gas reduction at heavy steering lock
    float expiredGraceSec = 0.35f;      // grace period past trajectory end before braking
};

struct FollowState {
    float prevSteerRad{};
    float prevSpeedMps{};
    float prevAccelCmdMps2{};
    float disturbanceEstMps2{};
    uint32_t lastGameMs{};
    bool initialized{};
    bool prevReverse{};
    bool prevDriveUnsaturated{}; // previous interval can inform the disturbance estimate
};

struct FollowOutput {
    ControlInput control;               // steerRad, gas, brake, handbrake, grade
    FollowState nextState;
    float lateralErrorM{};              // signed (+ ego is right of trajectory)
    float headingErrorRad{};            // signed (+ trajectory points left of ego)
    float speedErrorMps{};              // targetSpeed - actualSpeed
    float targetSpeedMps{};
    bool planExpired{};
    bool reversing{};
};

// Pure: maps ego state + active plan at timestamp nowGameMs into calibrated ControlInput.
[[nodiscard]] FollowOutput FollowPlan(
    const Vehicle& ego,
    PlanOutput plan,
    uint32_t nowGameMs,
    float roadGrade,
    const FollowState& prevState,
    const AxlePhysics& physics = AdmiralAxlePhysics(),
    const FollowConfig& config = {});

} // namespace selfdrive::planning
