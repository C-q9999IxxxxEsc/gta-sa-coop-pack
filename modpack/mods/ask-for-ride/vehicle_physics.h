#pragma once

#include <array>

namespace askride::planning {

struct VehicleProfile;

// Planar state at the model origin. Zero heading is north, positive left.
struct VehicleState {
    double x{}, y{}, headingRad{}, speedMps{}, yawRateRadS{};
};

struct ControlInput {
    double steerRad{}, gas{}, brake{}; // applied wheel angle, signed gas, service brake
    bool handbrake{};
    double grade{}; // rise / horizontal distance, positive uphill in the body's forward direction
};

struct VehiclePhysics {
    double wheelbaseM, rearAxleYM, steeringLockRad;
    std::array<double, 3> upshiftMps;
    std::array<double, 4> fullGasMps2, partialGasMps2;
    double launchBoostMps2, launchDecayMps;
    double coastLossMpsPerTick, dragPerM, brakeGainMps2, brakeLimitMps2;
    double lateralMps2, yawResponseS, yawAccelRadS2, gravityMps2;
    struct Gear {
        double maxVelocityMps{}, changeUpMps{}, changeDownMps{};
    };
    bool gtaHandling{};
    double engineAccelerationMps2{}, engineInertia{}, maxVelocityMps{}, maxReverseVelocityMps{};
    double gearboxBoostMultiplier{3.};
    int gearCount{};
    std::array<Gear, 6> gears{};
};

[[nodiscard]] VehiclePhysics AdmiralPhysics();
// One applied game tick (seconds); larger intervals up to 1 s approximate
// multiple ticks at held inputs. Non-positive or unsupported dt leaves state unchanged.
[[nodiscard]] VehicleState SimulateVehicle(VehicleState state, ControlInput input,
                                           const VehiclePhysics& physics, double dtSeconds);

// Dynamic bicycle model. Left and right wheels share an axle contact.
enum class Grip { Rolling, Spinning, Skidding, Locked };
enum class DriveType { Front, Rear, All };

struct AxleState : VehicleState {
    double rightMps{}; // velocity of the model origin in the body frame
    int gear{-1}; // -1 unknown, 0 reverse, 1..5 forward (1..4 for calibrated fallback)
    Grip front{}, rear{};
    // GTA transmission's two per-vehicle smoothing values.
    double inertiaRatio{}, inertiaSmooth{1.};
};

struct AxlePhysics {
    VehiclePhysics vehicle;
    std::array<double, 3> downshiftMps;
    double reverseFullMps2, reversePartialMps2, reverseCutoffMps;
    double gripMps2, slidingFraction, frontGripShare, frontBrakeShare;
    double yawGainPerM2, poweredGradeMps2;
    DriveType driveType{DriveType::Front};
};

// Grade = tan(pitch). Speeds in both planners are horizontal, so project
// gravity along the road (g sin(pitch)) back onto XY (cos(pitch)).
inline double GradeResistance(double grade, double gravity) {
    return gravity * grade / (1. + grade * grade);
}

[[nodiscard]] AxlePhysics AdmiralAxlePhysics();
// Convert the live handling snapshot into the two-axle model. Missing optional
// values retain the calibrated fallback rather than inventing game parameters.
[[nodiscard]] AxlePhysics WithVehicleProfile(AxlePhysics physics, const VehicleProfile& profile);
// Conservative full-throttle envelope used by trajectory generation/following.
[[nodiscard]] double MaxForwardAccelerationMps2(double speedMps, const AxlePhysics& physics);
// Full pedal at this tick's gear and inertia. Leave the rollout state untouched.
[[nodiscard]] double FullThrottleMps2(AxleState state, const AxlePhysics& physics, bool reverse = false);
[[nodiscard]] AxleState SimulateAxles(AxleState state, ControlInput input,
                                      const AxlePhysics& physics, double dtSeconds);

} // namespace askride::planning
