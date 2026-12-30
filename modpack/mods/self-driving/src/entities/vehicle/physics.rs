//! A dynamic bicycle model of GTA's car: the left and right wheels of an axle share one contact. Measured with model
//! 445 at LS airport; docs/self-driving-physics.md of the co-op pack has the calibration.
use super::{Handling, Motion, Vehicle};
use crate::shared::math::Float;
use crate::shared::math::double::{asin, cos, exp, lerp, remainder, sin};
use core::f64::consts::PI;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord)]
pub enum Grip {
    #[default]
    Rolling,
    Spinning,
    Skidding,
    Locked,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Drive {
    Front,
    Rear,
    All,
}

impl Drive {
    /// From handling.cfg's letter.
    pub fn from_letter(letter: u8) -> Option<Drive> {
        match letter {
            b'F' => Some(Drive::Front),
            b'R' => Some(Drive::Rear),
            b'4' => Some(Drive::All),
            _ => None,
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Gear {
    pub max: f32,
    pub up: f32,
    pub down: f32,
}

/// cTransmission. The acceleration is in GTA's units, speeds in m/s.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Transmission {
    pub acceleration: f32,
    pub inertia: f32,
    pub max_speed: f32,
    pub max_reverse: f32,
    pub drive: Drive,
    pub boost: i32,
    /// Forward gears, 1 to 5. `gears[0]` is reverse.
    pub count: usize,
    pub gears: [Gear; 6],
}

impl Transmission {
    fn is_valid(&self) -> bool {
        let gear = |(i, g): (usize, &Gear)| {
            g.max.is_finite() && g.up.is_finite() && g.down.is_finite() && g.up > g.down && (i == 0 || g.max > 0.0)
        };
        self.acceleration > 0.0
            && self.inertia >= 0.0
            && self.max_speed > 0.0
            && self.max_reverse < 0.0
            && (1..self.gears.len()).contains(&self.count)
            && self.gears.iter().enumerate().take(self.count + 1).all(gear)
    }
}

/// How the engine answers the throttle.
#[derive(Clone, Copy, Debug)]
pub enum Engine {
    Measured(MeasuredEngine),
    Gta(GtaEngine),
}

/// The Admiral's thrust by speed band, without its handling data.
#[derive(Clone, Copy, Debug)]
pub struct MeasuredEngine {
    upshift: [f64; 3],
    /// The first extrapolates the measured spacing of the higher gears.
    downshift: [f64; 3],
    full_gas: [f64; 4],
    partial_gas: [f64; 4],
    launch_boost: f64,
    launch_decay: f64,
    /// At 100% and 60% gas, before the speed cutoff.
    reverse_full: f64,
    reverse_partial: f64,
    reverse_cutoff: f64,
}

#[derive(Clone, Copy, Debug)]
pub struct GtaEngine {
    acceleration: f64,
    transmission: Transmission,
}

#[derive(Clone, Copy, Debug)]
pub struct Physics {
    pub wheelbase: f64,
    pub rear_axle: f64,
    pub steering_lock: f64,
    pub coast_loss: f64,
    pub drag: f64,
    pub brake_gain: f64,
    pub brake_limit: f64,
    pub gravity: f64,
    /// Less of a slope is left at full throttle.
    pub powered_gravity: f64,
    pub grip: f64,
    pub sliding: f64,
    pub front_grip: f64,
    pub front_brake: f64,
    pub yaw_gain: f64,
    pub engine: Engine,
}

/// The car's planar state at its model origin.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct AxleState {
    pub x: f64,
    pub y: f64,
    pub heading: f64,
    pub speed: f64,
    /// Speed to the right.
    pub side: f64,
    pub yaw_rate: f64,
    /// -1 unknown, 0 reverse.
    pub gear: i32,
    pub front: Grip,
    pub rear: Grip,
    pub inertia_ratio: f64,
    pub inertia_smooth: f64,
}

impl Default for AxleState {
    fn default() -> Self {
        AxleState {
            x: 0.0,
            y: 0.0,
            heading: 0.0,
            speed: 0.0,
            side: 0.0,
            yaw_rate: 0.0,
            gear: -1,
            front: Grip::Rolling,
            rear: Grip::Rolling,
            inertia_ratio: 0.0,
            inertia_smooth: 1.0,
        }
    }
}

impl AxleState {
    pub fn of(car: &Vehicle) -> AxleState {
        let Motion { pose, spin, .. } = car.motion;
        let v = car.motion.body_velocity();
        AxleState {
            x: pose.position.x.into(),
            y: pose.position.y.into(),
            heading: pose.heading.into(),
            speed: v.y.into(),
            side: v.x.into(),
            yaw_rate: spin.z.into(),
            ..AxleState::drivetrain(car, v.y)
        }
    }

    /// Only what the pedals depend on.
    pub fn drivetrain(car: &Vehicle, speed: f32) -> AxleState {
        AxleState {
            speed: speed.into(),
            gear: car.gear,
            inertia_ratio: car.inertia_ratio.into(),
            inertia_smooth: car.inertia_smooth.into(),
            ..AxleState::default()
        }
    }

    /// Locked wheels during a stopped hold are not a moving skid.
    pub fn is_skidding(&self) -> bool {
        self.speed.abs() > 0.5 && self.front.max(self.rear) >= Grip::Skidding
    }

    pub fn curvature(&self, minimum_speed: f64) -> Option<f32> {
        (self.speed.abs() > minimum_speed).then_some((self.yaw_rate / self.speed) as f32)
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Controls {
    /// Applied wheel angle, positive left.
    pub steer: f64,
    /// Signed.
    pub gas: f64,
    pub brake: f64,
    /// Rise per horizontal metre, positive uphill in the forward direction.
    pub grade: f64,
    pub handbrake: bool,
    /// `steer` is a command that GTA still narrows for a player. For rides recorded before version 11.
    pub steering_cut: bool,
}

/// Speeds are horizontal, so project gravity along the road (g sin(pitch)) back onto XY (cos(pitch)).
pub fn grade_resistance(grade: f64, gravity: f64) -> f64 {
    gravity * grade / (1.0 + grade * grade)
}

impl Default for Physics {
    /// The measured Admiral. Its top speed was 31.3 m/s; the last thrust band extrapolates above it.
    fn default() -> Self {
        Physics {
            wheelbase: 3.47896,
            rear_axle: -1.74265,
            #[allow(clippy::approx_constant)] // measured
            steering_lock: 0.523599,
            coast_loss: 0.109,
            drag: 0.001,
            brake_gain: 34.0,
            brake_limit: 26.33,
            gravity: 20.0,
            powered_gravity: 15.71,
            grip: 29.25,
            sliding: 0.90,
            front_grip: 0.51,
            front_brake: 0.52,
            yaw_gain: 0.163,
            engine: Engine::Measured(MeasuredEngine {
                upshift: [8.5, 18.18, 26.35],
                downshift: [6.4, 16.15, 24.3],
                full_gas: [10.12, 7.64, 5.23, 3.78],
                partial_gas: [5.4, 3.86, 2.58, 1.86],
                launch_boost: 3.95,
                launch_decay: 2.25,
                reverse_full: 11.8,
                reverse_partial: 7.86,
                reverse_cutoff: 11.354,
            }),
        }
    }
}

impl From<&Handling> for Physics {
    fn from(h: &Handling) -> Physics {
        let mut p = Physics::default();
        let set = |to: &mut f64, value: Option<f32>, valid: fn(f32) -> bool| {
            if let Some(v) = value.filter(|&v| valid(v)) {
                *to = v.into();
            }
        };
        set(&mut p.wheelbase, h.wheelbase, |v| v > 0.0);
        set(&mut p.rear_axle, h.rear_axle, |_| true);
        set(&mut p.steering_lock, h.steering_lock, |v| v > 0.0);
        set(&mut p.front_brake, h.brake_bias, |v| (0.0..=1.0).contains(&v));
        set(&mut p.front_grip, h.traction_bias, |v| v > 0.0 && v < 1.0);
        set(&mut p.sliding, h.traction_loss, |v| v > 0.0 && v <= 1.0);
        // cHandlingDataMgr::ConvertDataToGameUnits (1.0 US 0x6F5080) divides brake deceleration by 2500. Automobile
        // applies it at four wheels, so the SI pedal gain is 4 * 2500 * c.
        if let Some(c) = h.brake_coefficient.filter(|&c| c > 0.0) {
            p.brake_gain = f64::from(c) * 10000.0;
            p.brake_limit = p.brake_gain;
        }
        // Scale the measured grip of all wheels by GTA's multiplier.
        if let Some(m) = h.traction_multiplier.filter(|&m| m > 0.0) {
            p.grip = 29.25 * (f64::from(m) / 0.65);
        }
        if let Some(d) = h.drag.filter(|&d| d >= 0.0) {
            p.drag = f64::from(d) / 2000.0;
        }
        if let Some(transmission) = h.transmission.filter(Transmission::is_valid) {
            // CalculateDriveAcceleration multiplies by 0.4 per physics step; 0.4 * 50 * 50 = 1000 in SI units. GTA
            // applies the result at each driven wheel.
            let driven = if transmission.drive == Drive::All { 4.0 } else { 2.0 };
            let acceleration = f64::from(transmission.acceleration) * 1000.0 * driven;
            p.engine = Engine::Gta(GtaEngine { acceleration, transmission });
        }
        p
    }
}

impl MeasuredEngine {
    fn band(&self, speed: f64) -> usize {
        self.upshift.partition_point(|&up| up <= speed)
    }

    fn thrust(&self, state: &mut AxleState, gas: f64) -> f64 {
        let speed = state.speed;
        let pedal = gas.abs();
        let gear = &mut state.gear;
        if speed < 0.0 || (speed == 0.0 && gas < 0.0) {
            *gear = 0;
        } else if !(1..=4).contains(gear) {
            *gear = 1 + self.band(speed) as i32;
        } else if *gear < 4 && speed >= self.upshift[*gear as usize - 1] {
            *gear += 1;
        } else if *gear > 1 && speed < self.downshift[*gear as usize - 2] {
            *gear -= 1;
        }
        let boost = self.launch_boost * gas * gas * exp(-speed.abs() / self.launch_decay);
        if gas < 0.0 {
            if -speed >= self.reverse_cutoff {
                return 0.0;
            }
            let drive = if pedal <= 0.6 {
                self.reverse_partial * pedal / 0.6
            } else {
                lerp(self.reverse_partial, self.reverse_full, (pedal - 0.6) / 0.4)
            };
            return -(drive + boost);
        }
        let band = (*gear).max(1) as usize - 1;
        boost
            + if pedal <= 0.45 {
                self.partial_gas[band] * pedal / 0.45
            } else {
                lerp(self.partial_gas[band], self.full_gas[band], (pedal - 0.45) / 0.55)
            }
    }
}

impl GtaEngine {
    /// cTransmission::CalculateDriveAcceleration, without cheats.
    fn thrust(&self, state: &mut AxleState, gas: f64) -> f64 {
        let t = &self.transmission;
        let velocity = state.speed;
        let (max_speed, count) = (f64::from(t.max_speed), t.count as i32);
        if velocity < t.max_reverse.into() || velocity > max_speed {
            return 0.0;
        }
        let unknown = !(0..=count).contains(&state.gear);
        if unknown {
            state.gear = if velocity < 0.0 || (velocity == 0.0 && gas < 0.0) { 0 } else { 1 };
        }
        for attempt in 0..=count {
            let index = state.gear.clamp(0, count);
            let gear = &t.gears[index as usize];
            let (up, down) = (f64::from(gear.up), f64::from(gear.down));
            if velocity > up && index < count && (index > 0 || gas > 0.0) {
                state.gear += 1;
                continue;
            }
            if velocity < down && index > 0 && (index > 1 || gas < 0.0) {
                state.gear -= 1;
                continue;
            }
            let multiplier = if count == 1 {
                1.0
            } else if index >= 1 {
                let left = 1.0 - (f64::from(index) - 1.0) / (f64::from(count) - 1.0);
                1.0 + left * left * f64::from(t.boost)
            } else {
                4.5
            };
            let mut drive = multiplier * self.acceleration * gas;
            // On a shift GTA clears both inertia pointers (0x6D069B..0x6D06A4) for the rest of the call. Inferring an
            // unknown gear isn't a shift.
            if attempt == 0 || unknown {
                let change = max_speed / f64::from(count) * (1.0 - 0.6667);
                let (current, span) = match index {
                    0 => (change - velocity, change - f64::from(t.gears[0].down)),
                    1 => (change + velocity, change + f64::from(t.gears[1].up)),
                    _ => (velocity - down, up - down),
                };
                let ratio = if span != 0.0 { current / span } else { 0.0 };
                let slip = if unknown { 0.0 } else { ratio - state.inertia_ratio };
                let response = (1.0 - slip * f64::from(t.inertia)).clamp(0.1, 1.0);
                state.inertia_ratio = ratio;
                state.inertia_smooth = response * 0.15 + 0.85 * state.inertia_smooth;
                drive *= state.inertia_smooth;
            }
            let max = f64::from(gear.max);
            let beyond = if max >= 0.0 || velocity >= max {
                if max <= 0.0 || velocity <= max {
                    return drive;
                }
                velocity - max
            } else {
                max - velocity
            };
            return drive * (1.0 - (beyond / 2.5).min(1.0));
        }
        0.0
    }
}

/// A change in velocity in the body's initial basis.
struct Impulse {
    forward: f64,
    right: f64,
    grip: Grip,
}

/// Each axle tries to cancel half the lateral slip per game tick. Braking and slip share the friction circle; front
/// drive uses grip before steering.
fn contact(velocity: f64, right: f64, angle: f64, drive: f64, brake: f64, capacity: f64) -> Impulse {
    // A locked wheel slides along its contact velocity regardless of steering.
    if brake > capacity {
        let speed = (velocity * velocity + right * right).sqrt();
        let fraction = if speed > 0.0 { (capacity / speed).min(0.5) } else { 0.0 };
        let grip = if speed > 0.0 { Grip::Locked } else { Grip::Rolling };
        return Impulse { forward: -fraction * velocity, right: -fraction * right, grip };
    }
    let (c, s) = (cos(angle), sin(angle));
    let along = velocity * c - right * s;
    let slip = right * c + velocity * s;
    let demand = drive - (0.5 * along).clamp(-brake, brake);
    let demand2 = demand * demand + 0.25 * slip * slip;
    if brake > 0.0 && demand2 > capacity * capacity {
        let scale = capacity / demand2.sqrt();
        return Impulse {
            forward: scale * (demand * c - 0.5 * slip * s),
            right: scale * (-0.5 * slip * c - demand * s),
            grip: Grip::Skidding,
        };
    }
    let x = demand.clamp(-capacity, capacity);
    let limit = (capacity * capacity - x * x).max(0.0).sqrt();
    let y = (-0.5 * slip).clamp(-limit, limit);
    let grip = if x != demand {
        Grip::Spinning
    } else if (0.5 * slip).abs() > limit {
        Grip::Skidding
    } else {
        Grip::Rolling
    };
    Impulse { forward: x * c + y * s, right: y * c - x * s, grip }
}

impl Physics {
    fn thrust(&self, state: &mut AxleState, gas: f64) -> f64 {
        match &self.engine {
            Engine::Measured(engine) => engine.thrust(state, gas),
            Engine::Gta(engine) => engine.thrust(state, gas),
        }
    }

    /// Full pedal at this tick's gear and inertia.
    pub fn full_throttle(&self, state: &AxleState, reverse: bool) -> f64 {
        match &self.engine {
            Engine::Measured(engine) if reverse => engine.reverse_full,
            Engine::Measured(engine) => {
                let speed = state.speed.max(0.0);
                engine.full_gas[engine.band(speed)] + engine.launch_boost * exp(-speed / engine.launch_decay)
            }
            Engine::Gta(engine) => engine.thrust(&mut state.clone(), if reverse { -1.0 } else { 1.0 }).abs(),
        }
    }

    /// For checking how much a plan depends on the engine.
    pub fn scale_thrust(&mut self, scale: f64) {
        match &mut self.engine {
            Engine::Measured(engine) => {
                engine.full_gas.iter_mut().chain(&mut engine.partial_gas).for_each(|thrust| *thrust *= scale);
            }
            Engine::Gta(engine) => engine.acceleration *= scale,
        }
    }

    /// Share of the commanded wheel angle that GTA 1.0 US leaves a player (0x6B2928-0x6B2A34). NPCs are exempt, and so
    /// is our override.
    pub fn player_steering(&self, steer: f64, state: &AxleState, handbrake: bool) -> f64 {
        // GTA units: speeds are m/s / 50, so its 0.01 and 0.05 are 0.5 and 2.5 m/s.
        let (v, lock) = (state.speed, self.steering_lock);
        let counter = (steer < 0.0 && state.side > 2.5) || (steer > 0.0 && state.side < -2.5);
        if v <= 0.5 || lock <= 0.0 || handbrake || counter {
            return 1.0;
        }
        // 16 * adhesion * traction in GTA units is four times the grip of all wheels together.
        (asin((4.0 * self.grip / (v * v)).min(1.0)) / lock).min(1.0)
    }

    fn drive_shares(&self) -> (f64, f64) {
        let front = match &self.engine {
            Engine::Measured(_) => 1.0,
            Engine::Gta(engine) => match engine.transmission.drive {
                Drive::Front => 1.0,
                Drive::Rear => 0.0,
                Drive::All => 0.5,
            },
        };
        (front, 1.0 - front)
    }

    /// One game tick with these controls. Longer gaps up to 1 s are divided; an unsupported `dt` changes nothing.
    pub fn simulate(&self, state: &AxleState, u: &Controls, dt: f64) -> AxleState {
        let mut a = *state;
        let valid = dt > 0.0
            && dt <= 1.0
            && self.wheelbase > 0.0
            && self.steering_lock >= 0.0
            && self.brake_gain >= 0.0
            && self.grip > 0.0
            && self.sliding > 0.0
            && self.sliding <= 1.0
            && self.front_grip > 0.0
            && self.front_grip < 1.0
            && (0.0..=1.0).contains(&self.front_brake);
        if !valid {
            return a;
        }
        let command = u.steer.clamp(-self.steering_lock, self.steering_lock);
        let gas = u.gas.clamp(-1.0, 1.0);
        let brake = u.brake.clamp(0.0, 1.0);
        let grade = grade_resistance(u.grade, lerp(self.gravity, self.powered_gravity, gas.abs()));
        let (rear_y, front_y) = (self.rear_axle, self.rear_axle + self.wheelbase);
        let (front_drive, rear_drive) = self.drive_shares();
        // GTA clamps the physics clock at 60 ms. Subdivide only longer gaps.
        let steps = (dt / 0.06).ceil();
        let h = dt / steps;
        for _ in 0..steps as i32 {
            let steer = if u.steering_cut { command * self.player_steering(command, &a, u.handbrake) } else { command };
            let drive = self.thrust(&mut a, gas) * h;
            let speed = (a.speed * a.speed + a.side * a.side).sqrt();
            let drag = (1.0 - self.drag * speed * h).max(0.0);
            let mut v = a.speed * drag - grade * h;
            let mut right = a.side * drag;
            let coasting = gas == 0.0 && brake == 0.0 && !u.handbrake;
            let coast = if coasting { self.coast_loss * (30.0 * h).min(1.0) } else { 0.0 };
            let stop = brake * self.brake_gain * h;
            let capacity = |prior: Grip, share: f64| {
                self.grip * h * share * if prior == Grip::Rolling { 1.0 } else { self.sliding }
            };
            // ProcessCarWheelPair locks only the rear pair on handbrake. ProcessWheel (0x6D6C3B) gives service braking
            // priority over thrust.
            let front_brake = stop * self.front_brake + 0.5 * coast;
            let rear_brake = if u.handbrake { f64::INFINITY } else { stop * (1.0 - self.front_brake) + 0.5 * coast };
            let driven = |brake: f64, share: f64| if brake != 0.0 { 0.0 } else { drive * share };
            let front = contact(
                v,
                right - front_y * a.yaw_rate,
                steer,
                driven(front_brake, front_drive),
                front_brake,
                capacity(a.front, self.front_grip),
            );
            let rear = contact(
                v,
                right - rear_y * a.yaw_rate,
                0.0,
                driven(rear_brake, rear_drive),
                rear_brake,
                capacity(a.rear, 1.0 - self.front_grip),
            );
            a.front = front.grip;
            a.rear = rear.grip;
            v += front.forward + rear.forward;
            right += front.right + rear.right;
            a.yaw_rate -= self.yaw_gain * (front_y * front.right + rear_y * rear.right);
            // Translate at post-impulse velocity, then express it in the new body basis.
            let angle = a.yaw_rate * h;
            let (c, s) = (cos(a.heading), sin(a.heading));
            a.x += h * (right * c - v * s);
            a.y += h * (right * s + v * c);
            a.heading += angle;
            if a.heading.abs() > PI {
                a.heading = remainder(a.heading, 2.0 * PI);
            }
            let (c, s) = (cos(angle), sin(angle));
            a.speed = v * c - right * s;
            a.side = right * c + v * s;
        }
        a
    }
}
