//! The same signed acceleration and pedal limits for every rollout and for the follower.
use super::physics::{AxleState, Physics, grade_resistance};

/// Slower than this against the wanted direction, the car may be driven straight on.
pub const DIRECTION_CHANGE_SPEED: f32 = 0.10;

#[derive(Clone, Copy, Debug)]
pub struct Request {
    pub reverse: bool,
    pub stop: bool,
    /// Signed along the car's forward axis.
    pub accel: f32,
    pub max_brake: f32,
    pub stop_speed: f32,
    pub disturbance: f32,
    pub throttle_scale: f32,
}

impl Default for Request {
    fn default() -> Self {
        Request {
            reverse: false,
            stop: false,
            accel: 0.0,
            max_brake: 18.0,
            stop_speed: 0.25,
            disturbance: 0.0,
            throttle_scale: 1.0,
        }
    }
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Pedals {
    pub gas: f32,
    pub brake: f32,
    pub accel: f32,
    pub handbrake: bool,
    /// The engine had more to give, so the result says something about disturbances.
    pub unsaturated: bool,
}

impl Request {
    pub fn pedals(&self, state: &AxleState, physics: &Physics, grade: f32, dt: f32) -> Pedals {
        let mut out = Pedals::default();
        let dir = if self.reverse { -1.0 } else { 1.0 };
        let speed = state.speed as f32;
        let brake_gain = physics.brake_gain as f32;
        let braking_grade = grade_resistance(grade.into(), physics.gravity) as f32;
        if dir * speed < -DIRECTION_CHANGE_SPEED {
            // Brake against the current motion before changing direction.
            let decel = self.max_brake.min(speed.abs() / dt);
            out.accel = dir * decel;
            out.brake = ((decel + (dir * braking_grade).max(0.0)) / brake_gain).min(1.0);
            return out;
        }
        if self.stop && speed.abs() < self.stop_speed {
            out.brake = 1.0;
            out.handbrake = true;
            return out;
        }
        // Positive demand means propulsion in the selected direction, negative demand service braking.
        out.accel = dir * (dir * self.accel).clamp(-self.max_brake, 8.0);
        let drag = physics.drag as f32 * speed * speed.abs();
        let powered_grade = grade_resistance(grade.into(), physics.powered_gravity) as f32;
        let mut demand = dir * (out.accel + powered_grade + drag + self.disturbance);
        if demand < 0.0 {
            // The model uses unpowered gravity at zero throttle.
            demand = (dir * (out.accel + braking_grade + drag + self.disturbance)).min(0.0);
        }
        if demand > 0.10 {
            let least = if self.reverse { 2.0 } else { 1.5 };
            let thrust = (physics.full_throttle(state, self.reverse) as f32).max(least);
            let cap = if self.reverse { 0.85 } else { 1.0 };
            out.gas = dir * ((demand / thrust) * self.throttle_scale).clamp(0.0, cap);
            out.unsaturated = dir * out.gas > 0.0 && dir * out.gas < cap && out.accel == self.accel;
        } else if demand < -0.12 {
            let downhill = (-dir * braking_grade).max(0.0);
            let cap = ((self.max_brake + downhill) / brake_gain).min(if self.reverse { 0.85 } else { 1.0 });
            out.brake = (-demand / brake_gain).clamp(0.0, cap);
        }
        out
    }
}
