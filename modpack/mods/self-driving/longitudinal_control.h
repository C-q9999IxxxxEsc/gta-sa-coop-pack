#pragma once

#include "vehicle_physics.h"

#include <algorithm>
#include <cmath>

namespace selfdrive::planning {

inline constexpr float kDirectionChangeSpeedMps = .10f;

struct PedalRequest {
    bool reverse{};
    bool stopTarget{};
    float accelMps2{}; // signed along the vehicle's forward axis
    float maxBrakeMps2 = 18.f;
    float stopSpeedEpsMps = .25f;
    float disturbanceMps2{};
    float throttleScale = 1.f;
};

struct PedalCommand {
    float gas{}, brake{}, accelMps2{};
    bool handbrake{}, driveUnsaturated{};
};

// Use the same signed acceleration and pedal limits in the reverse rollout and follower.
inline PedalCommand ComputePedals(const AxleState& state, const AxlePhysics& physics,
                                  float grade, float dt, const PedalRequest& request) {
    PedalCommand out;
    const float dir = request.reverse ? -1.f : 1.f;
    const float speed = static_cast<float>(state.speedMps);
    const float brakeGain = static_cast<float>(physics.vehicle.brakeGainMps2);
    const float brakingGrade = float(GradeResistance(grade, physics.vehicle.gravityMps2));
    if (dir * speed < -kDirectionChangeSpeedMps) {
        // Brake against the current motion before changing direction.
        const float decel = std::min(request.maxBrakeMps2, std::abs(speed) / dt);
        out.accelMps2 = dir * decel;
        out.brake = std::min(1.f, (decel + std::max(0.f, dir * brakingGrade)) / brakeGain);
        return out;
    }
    if (request.stopTarget && std::abs(speed) < request.stopSpeedEpsMps) {
        out.brake = 1.f;
        out.handbrake = true;
        return out;
    }

    // Keep acceleration in body coordinates. Positive demand means propulsion
    // in the selected direction; negative demand means service braking.
    out.accelMps2 = dir * std::clamp(dir * request.accelMps2, -request.maxBrakeMps2, 8.f);
    const float drag = static_cast<float>(physics.vehicle.dragPerM) * speed * std::abs(speed);
    const float poweredGrade = float(GradeResistance(grade, physics.poweredGradeMps2));
    float demand = dir * (out.accelMps2 + poweredGrade + drag + request.disturbanceMps2);
    if (demand < 0.f) {
        // SimulateAxles uses unpowered gravity at zero throttle.
        demand = std::min(0.f, dir * (out.accelMps2 + brakingGrade + drag + request.disturbanceMps2));
    }
    if (demand > .10f) {
        const float thrust = std::max(request.reverse ? 2.f : 1.5f,
                                      float(FullThrottleMps2(state, physics, request.reverse)));
        const float gasCap = request.reverse ? .85f : 1.f;
        out.gas = dir * std::clamp((demand / thrust) * request.throttleScale, 0.f, gasCap);
        out.driveUnsaturated = dir * out.gas > 0.f && dir * out.gas < gasCap && out.accelMps2 == request.accelMps2;
    } else if (demand < -.12f) {
        const float downhill = std::max(0.f, -dir * brakingGrade);
        const float brakeCap = std::min(request.reverse ? .85f : 1.f, (request.maxBrakeMps2 + downhill) / brakeGain);
        out.brake = std::clamp(-demand / brakeGain, 0.f, brakeCap);
    }
    return out;
}

} // namespace selfdrive::planning
