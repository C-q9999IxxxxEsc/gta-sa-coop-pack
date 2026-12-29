#include "vehicle_physics.h"
#include "world_snapshot.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace selfdrive::planning {

AxlePhysics AdmiralAxlePhysics() {
    // Approximate response, not handling.dat units.
    const VehiclePhysics car{3.47896, -1.74265, .523599,
                             {8.5, 18.18, 26.35}, {10.12, 7.64, 5.23, 3.78}, {5.4, 3.86, 2.58, 1.86},
                             3.95, 2.25, .109, .001, 34, 26.33, 20};
    // First downshift extrapolates the measured spacing of the higher gears.
    // Reverse thrust measured at 100% and 60%, before the speed cutoff.
    return {car, {6.4, 16.15, 24.3}, 11.8, 7.86, 11.354,
            29.25, .90, .51, .52, .163, 15.71};
}

AxlePhysics WithVehicleProfile(AxlePhysics physics, const VehicleProfile& profile) {
    auto& car = physics.vehicle;
    if (profile.wheelbaseM && *profile.wheelbaseM > 0.f)
        car.wheelbaseM = *profile.wheelbaseM;
    if (profile.rearAxleYM)
        car.rearAxleYM = *profile.rearAxleYM;
    if (profile.steeringLockRad && *profile.steeringLockRad > 0.f)
        car.steeringLockRad = *profile.steeringLockRad;

    // cHandlingDataMgr::ConvertDataToGameUnits (1.0 US 0x6F5080) converts
    // brake deceleration to handling units by dividing by 2500. Automobile
    // applies it to four wheel contacts, so the SI pedal gain is 4 * 2500 * c.
    if (profile.brakeCoefficient && *profile.brakeCoefficient > 0.f) {
        car.brakeGainMps2 = *profile.brakeCoefficient * 10000.;
        car.brakeLimitMps2 = car.brakeGainMps2;
    }
    if (profile.brakeBias && *profile.brakeBias >= 0.f && *profile.brakeBias <= 1.f)
        physics.frontBrakeShare = *profile.brakeBias;

    // Preserve the measured two-axle abstraction. This scales the existing
    // total grip budget by GTA's traction multiplier and redistributes it by
    // traction bias; it does not add suspension or individual wheel states.
    if (profile.tractionMultiplier && *profile.tractionMultiplier > 0.f)
        physics.gripMps2 = 29.25 * (*profile.tractionMultiplier / .65);
    if (profile.tractionBias && *profile.tractionBias > 0.f && *profile.tractionBias < 1.f)
        physics.frontGripShare = *profile.tractionBias;
    if (profile.tractionLoss && *profile.tractionLoss > 0.f && *profile.tractionLoss <= 1.f)
        physics.slidingFraction = *profile.tractionLoss;
    if (profile.driveType) {
        switch (*profile.driveType) {
        case 'F': physics.driveType = DriveType::Front; break;
        case 'R': physics.driveType = DriveType::Rear; break;
        case '4': physics.driveType = DriveType::All; break;
        default: break;
        }
    }

    if (profile.dragMultiplier && *profile.dragMultiplier >= 0.f)
        car.dragPerM = *profile.dragMultiplier / 2000.;

    if (profile.engineAcceleration && *profile.engineAcceleration > 0.f &&
        profile.engineInertia && *profile.engineInertia >= 0.f &&
        profile.maxVelocityMps && *profile.maxVelocityMps > 0.f &&
        profile.maxReverseVelocityMps && *profile.maxReverseVelocityMps < 0.f &&
        profile.gearCount && *profile.gearCount >= 1 && *profile.gearCount < int(car.gears.size()) &&
        (profile.driveType == '4' || profile.driveType == 'F' || profile.driveType == 'R') &&
        profile.boostMultiplier) {
        for (int i = 0; i <= *profile.gearCount; ++i) {
            const auto& g = profile.transmissionGears[i];
            if (!std::isfinite(g.maxVelocityMps) || !std::isfinite(g.changeUpMps) ||
                !std::isfinite(g.changeDownMps) || g.changeUpMps <= g.changeDownMps ||
                (i && g.maxVelocityMps <= 0.f)) return physics;
        }
        car.gtaHandling = true;
        // CalculateDriveAcceleration multiplies the per-wheel coefficient by
        // 0.4 per physics step; 0.4 * 50 * 50 = 1000 in SI units.
        // The runtime transmission coefficient is per driven wheel: GTA
        // divides the handling value by 2 for F/R and 4 for AWD, then applies
        // that same acceleration independently at each driven wheel. Collapse
        // those wheel contributions into the existing axle-level model.
        const double drivenWheels = *profile.driveType == '4' ? 4. : 2.;
        car.engineAccelerationMps2 = *profile.engineAcceleration * 1000. * drivenWheels;
        car.engineInertia = *profile.engineInertia;
        car.gearCount = *profile.gearCount;
        car.gearboxBoostMultiplier = *profile.boostMultiplier;
        car.maxVelocityMps = *profile.maxVelocityMps;
        car.maxReverseVelocityMps = *profile.maxReverseVelocityMps;
        physics.reverseFullMps2 = car.engineAccelerationMps2 * (car.gearCount == 1 ? 1. : 4.5);
        physics.reverseCutoffMps = -car.maxReverseVelocityMps;
        for (size_t i = 0; i < car.gears.size(); ++i) {
            const auto& gear = profile.transmissionGears[i];
            car.gears[i] = {gear.maxVelocityMps, gear.changeUpMps, gear.changeDownMps};
        }
    }
    return physics;
}

namespace {
struct Impulse {
    double forward, right; // change in velocity in the body's initial basis
    Grip grip;
};

Impulse Contact(double velocity, double right, double angle, double drive, double brake,
                double capacity) {
    // A locked wheel slides along its contact velocity regardless of steering.
    if (brake > capacity) {
        const double speed = std::sqrt(velocity*velocity + right*right);
        const double fraction = speed > 0 ? std::min(.5, capacity/speed) : 0.;
        return {-fraction*velocity, -fraction*right, speed > 0 ? Grip::Locked : Grip::Rolling};
    }
    const double c = std::cos(angle), s = std::sin(angle);
    const double along = velocity*c - right*s;
    const double slip = right*c + velocity*s;
    // Each axle tries to cancel half the lateral slip per game tick. Braking
    // and slip share the friction circle; front drive uses grip before steering.
    const double demand = drive - std::clamp(.5*along, -brake, brake);
    const double demand2 = demand*demand + .25*slip*slip;
    if (brake > 0 && demand2 > capacity*capacity) {
        const double scale = capacity/std::sqrt(demand2);
        return {scale*(demand*c-.5*slip*s), scale*(-.5*slip*c-demand*s), Grip::Skidding};
    }
    const double x = std::clamp(demand, -capacity, capacity);
    const double limit = std::sqrt(std::max(0., capacity*capacity-x*x));
    const double y = std::clamp(-.5*slip, -limit, limit);
    const auto grip = x != demand ? Grip::Spinning : std::abs(.5*slip) > limit ? Grip::Skidding : Grip::Rolling;
    return {x*c+y*s, y*c-x*s, grip};
}

double GtaThrust(AxleState& state, double gas, const VehiclePhysics& car) {
    const double velocity = state.speedMps;
    if (velocity < car.maxReverseVelocityMps || velocity > car.maxVelocityMps ||
        car.gearCount < 1 || car.gearCount >= int(car.gears.size())) return 0.;
    const bool inferGear = state.gear < 0 || state.gear > car.gearCount;
    if (inferGear)
        state.gear = velocity < 0. || (velocity == 0. && gas < 0.) ? 0 : 1;

    for (int attempt = 0; attempt <= car.gearCount; ++attempt) {
        const int gearIndex = std::clamp(state.gear, 0, car.gearCount);
        const auto& gear = car.gears[static_cast<size_t>(gearIndex)];
        if (velocity > gear.changeUpMps && gearIndex < car.gearCount && (gearIndex || gas > 0.)) {
            ++state.gear;
            continue;
        }
        if (velocity < gear.changeDownMps && gearIndex > 0 && (gearIndex > 1 || gas < 0.)) {
            --state.gear;
            continue;
        }

        double speedMultiplier;
        if (car.gearCount == 1) {
            speedMultiplier = 1.;
        } else if (gearIndex >= 1) {
            double gearNumber = 1. - (gearIndex - 1.) / (car.gearCount - 1.);
            gearNumber *= gearNumber;
            speedMultiplier = 1. + gearNumber * car.gearboxBoostMultiplier;
        } else {
            speedMultiplier = 4.5;
        }

        double drive = speedMultiplier * car.engineAccelerationMps2 * gas;
        // On a shift GTA clears both inertia pointers (0x6D069B..0x6D06A4)
        // for the rest of the call. Inferring an unknown gear isn't a shift.
        if (attempt == 0 || inferGear) {
            double currentDownVelocityDiff, upDownVelocityDiff;
            const double maxVelocityChange = car.maxVelocityMps / car.gearCount * (1. - .6667);
            if (gearIndex) {
                if (gearIndex == 1) {
                    currentDownVelocityDiff = maxVelocityChange + velocity;
                    upDownVelocityDiff = maxVelocityChange + car.gears[1].changeUpMps;
                } else {
                    currentDownVelocityDiff = velocity - gear.changeDownMps;
                    upDownVelocityDiff = gear.changeUpMps - gear.changeDownMps;
                }
            } else {
                currentDownVelocityDiff = maxVelocityChange - velocity;
                upDownVelocityDiff = maxVelocityChange - car.gears[0].changeDownMps;
            }
            const double ratio = upDownVelocityDiff != 0.
                ? currentDownVelocityDiff / upDownVelocityDiff : 0.;
            const double inertiaMultiplier = inferGear ? 0. : ratio - state.inertiaRatio;
            const double response = std::clamp(1. - inertiaMultiplier * car.engineInertia, .1, 1.);
            state.inertiaRatio = ratio;
            state.inertiaSmooth = response * .15 + .85 * state.inertiaSmooth;
            drive *= state.inertiaSmooth;
        }

        const double gearMax = gear.maxVelocityMps;
        double changeInVelocity = 0.;
        if (gearMax >= 0. || velocity >= gearMax) {
            if (gearMax <= 0. || velocity <= gearMax) return drive;
            changeInVelocity = velocity - gearMax;
        } else {
            changeInVelocity = gearMax - velocity;
        }
        return drive * (1. - std::min(changeInVelocity / 2.5, 1.));
    }
    return 0.;
}

double Thrust(AxleState& state, double gas, const AxlePhysics& p) {
    const auto& car = p.vehicle;
    if (car.gtaHandling) return GtaThrust(state, gas, car);
    const double speed = state.speedMps, pedal = std::abs(gas);
    int& gear = state.gear;
    if (speed < 0 || (speed == 0 && gas < 0)) gear = 0;
    else if (gear < 1 || gear > 4)
        gear = 1 + int(std::upper_bound(car.upshiftMps.begin(), car.upshiftMps.end(), speed)-car.upshiftMps.begin());
    else if (gear < 4 && speed >= car.upshiftMps[gear-1]) ++gear;
    else if (gear > 1 && speed < p.downshiftMps[gear-2]) --gear;

    const double boost = car.launchBoostMps2*gas*gas*std::exp(-std::abs(speed)/car.launchDecayMps);
    if (gas < 0) {
        if (-speed >= p.reverseCutoffMps) return 0;
        const double drive = pedal <= .6 ? p.reversePartialMps2*pedal/.6 :
            std::lerp(p.reversePartialMps2, p.reverseFullMps2, (pedal-.6)/.4);
        return -(drive + boost);
    }
    const int band = std::max(1, gear)-1;
    return boost + (pedal <= .45 ? car.partialGasMps2[band]*pedal/.45 :
        std::lerp(car.partialGasMps2[band], car.fullGasMps2[band], (pedal-.45)/.55));
}
} // namespace

double MaxForwardAccelerationMps2(double speedMps, const AxlePhysics& physics) {
    const auto& car = physics.vehicle;
    if (!car.gtaHandling) {
        const double speed = std::max(0., speedMps);
        const auto gear = std::min<size_t>(3, static_cast<size_t>(
            std::upper_bound(car.upshiftMps.begin(), car.upshiftMps.end(), speed) -
            car.upshiftMps.begin()));
        return car.fullGasMps2[gear] + car.launchBoostMps2 * std::exp(-speed / car.launchDecayMps);
    }

    AxleState state;
    state.speedMps = std::max(0., speedMps);
    return std::max(0., GtaThrust(state, 1., car));
}

double FullThrottleMps2(AxleState state, const AxlePhysics& physics, bool reverse) {
    if (!physics.vehicle.gtaHandling)
        return reverse ? physics.reverseFullMps2 : MaxForwardAccelerationMps2(state.speedMps, physics);
    return std::abs(GtaThrust(state, reverse ? -1. : 1., physics.vehicle));
}

double PlayerSteeringFactor(double steer, const AxleState& state, bool handbrake, const AxlePhysics& p) {
    // GTA units: speeds are m/s / 50, so its 0.01 and 0.05 are 0.5 and 2.5 m/s.
    const double v = state.speedMps, lock = p.vehicle.steeringLockRad;
    if (v <= .5 || lock <= 0 || handbrake || (steer < 0 && state.rightMps > 2.5) ||
        (steer > 0 && state.rightMps < -2.5)) return 1.;
    // 16 * adhesion * traction in GTA units is four times the grip of all wheels together.
    return std::min(1., std::asin(std::min(1., 4*p.gripMps2/(v*v)))/lock);
}

AxleState SimulateAxles(AxleState a, ControlInput u, const AxlePhysics& p, double dt) {
    const auto& car = p.vehicle;
    if (!(dt > 0 && dt <= 1 && car.wheelbaseM > 0 && car.launchDecayMps > 0 &&
          car.steeringLockRad >= 0 && car.coastLossMpsPerTick >= 0 && car.brakeGainMps2 >= 0 &&
          p.gripMps2 > 0 && p.slidingFraction > 0 && p.slidingFraction <= 1 &&
          p.frontGripShare > 0 && p.frontGripShare < 1 &&
          p.frontBrakeShare >= 0 && p.frontBrakeShare <= 1)) return a;
    const double command = std::clamp(u.steerRad, -car.steeringLockRad, car.steeringLockRad);
    const double gas = std::clamp(u.gas, -1., 1.);
    const double brake = std::clamp(u.brake, 0., 1.);
    const double grade = GradeResistance(u.grade, std::lerp(car.gravityMps2, p.poweredGradeMps2, std::abs(gas)));
    const double rearY = car.rearAxleYM, frontY = rearY+car.wheelbaseM;
    // GTA clamps the physics clock at 60 ms. Subdivide only longer gaps.
    const int steps = int(std::ceil(dt/.06));
    const double h = dt/steps;
    for (int step=0; step<steps; ++step) {
        const double steer = u.playerSteeringCut ? command*PlayerSteeringFactor(command, a, u.handbrake, p) : command;
        const double drive = Thrust(a, gas, p)*h;
        const double speed = std::sqrt(a.speedMps*a.speedMps + a.rightMps*a.rightMps);
        const double drag = std::max(0., 1-car.dragPerM*speed*h);
        double v = a.speedMps*drag-grade*h, right = a.rightMps*drag;
        const double coast = gas == 0 && brake == 0 && !u.handbrake ? car.coastLossMpsPerTick*std::min(1.,30*h) : 0.;
        const double stop = brake*car.brakeGainMps2*h;
        double frontDriveShare = 1.;
        if (car.gtaHandling && p.driveType == DriveType::Rear) frontDriveShare = 0.;
        else if (car.gtaHandling && p.driveType == DriveType::All) frontDriveShare = .5;
        auto capacity = [&](Grip prior, double share) {
            return p.gripMps2*h*share*(prior == Grip::Rolling ? 1. : p.slidingFraction);
        };
        // ProcessCarWheelPair locks only the rear pair on handbrake.
        // ProcessWheel (0x6D6C3B) gives service braking priority over thrust.
        const double frontBrake = stop*p.frontBrakeShare+.5*coast;
        const double rearBrake = u.handbrake ? std::numeric_limits<double>::infinity()
                                             : stop*(1-p.frontBrakeShare)+.5*coast;
        const auto f = Contact(v, right-frontY*a.yawRateRadS, steer, frontBrake ? 0. : drive*frontDriveShare,
                               frontBrake, capacity(a.front,p.frontGripShare));
        const auto r = Contact(v, right-rearY*a.yawRateRadS, 0, rearBrake ? 0. : drive*(1.-frontDriveShare),
                               rearBrake, capacity(a.rear,1-p.frontGripShare));
        a.front = f.grip;
        a.rear = r.grip;
        v += f.forward+r.forward;
        right += f.right+r.right;
        a.yawRateRadS -= p.yawGainPerM2*(frontY*f.right+rearY*r.right);
        // Translate at post-impulse velocity, then express it in the new body basis.
        const double angle = a.yawRateRadS*h;
        const double c = std::cos(a.headingRad), s = std::sin(a.headingRad);
        a.x += h*(right*c-v*s);
        a.y += h*(right*s+v*c);
        a.headingRad += angle;
        if (std::abs(a.headingRad) > std::acos(-1.))
            a.headingRad = std::remainder(a.headingRad, 2*std::acos(-1.));
        const double ca = std::cos(angle), sa = std::sin(angle);
        a.speedMps = v*ca-right*sa;
        a.rightMps = right*ca+v*sa;
    }
    return a;
}

} // namespace selfdrive::planning
