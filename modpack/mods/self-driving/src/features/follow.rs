//! Keeps the car on the chosen trajectory between plans.
use crate::entities::trajectory::plan::{Direction, Plan};
use crate::entities::trajectory::{Sample, Trajectory};
use crate::entities::vehicle::Vehicle;
use crate::entities::vehicle::pedals::{DIRECTION_CHANGE_SPEED, Request};
use crate::entities::vehicle::physics::{AxleState, Controls, Physics};
use crate::shared::math::{Lerp, Vec2, atan, heading_dir, wrap_angle};

#[derive(Clone, Debug, PartialEq)]
pub struct Settings {
    /// Per second.
    pub cross_track_gain: f32,
    pub heading_gain: f32,
    pub steer_rate: f32,
    /// Per second.
    pub speed_gain: f32,
    /// How fast it learns a disturbance such as a load or damage, and the largest one, in m/s².
    pub disturbance_gain: f32,
    pub max_disturbance: f32,
    pub max_brake: f32,
    pub stop_speed: f32,
    /// Less gas at full lock.
    pub steer_throttle: f32,
    /// Keep going this long after the end of the trajectory.
    pub grace: f32,
}

impl Default for Settings {
    fn default() -> Self {
        Settings {
            cross_track_gain: 0.80,
            heading_gain: 1.05,
            steer_rate: 7.5,
            speed_gain: 3.8,
            disturbance_gain: 0.45,
            max_disturbance: 3.5,
            max_brake: 18.0,
            stop_speed: 0.25,
            steer_throttle: 0.10,
            grace: 0.35,
        }
    }
}

/// The last tick.
#[derive(Clone, Copy, Debug)]
struct Memory {
    ms: u32,
    steer: f32,
    speed: f32,
    accel: f32,
    disturbance: f32,
    direction: Direction,
    /// The pedals were not at their limits, so the result says something about disturbances.
    unsaturated: bool,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Follower {
    memory: Option<Memory>,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Tick {
    pub controls: Controls,
    /// Positive if the car is right of the trajectory.
    pub lateral_error: f32,
    pub target_speed: f32,
    pub expired: bool,
}

/// The point that is steered along the trajectory.
fn tracked(sample: &Sample, axle: f32) -> Vec2 {
    along(sample.position.xy(), sample.heading, axle)
}

fn along(p: Vec2, heading: f32, axle: f32) -> Vec2 {
    if axle == 0.0 { p } else { p + heading_dir(heading) * axle }
}

/// The nearest point of the trajectory around its time `t`.
fn nearest(trajectory: &Trajectory, p: Vec2, t: f32, axle: f32) -> Sample {
    let mut distance = 1e18;
    let mut best = t;
    for pair in trajectory.samples.windows(2) {
        if pair[1].time < t - 0.5 || pair[0].time > t + 0.8 {
            continue;
        }
        let from = tracked(&pair[0], axle);
        let leg = tracked(&pair[1], axle) - from;
        let length = leg.dot(leg);
        let f = if length > 1e-6 { ((p - from).dot(leg) / length).clamp(0.0, 1.0) } else { 0.0 };
        let away = p - (from + leg * f);
        if away.dot(away) < distance {
            distance = away.dot(away);
            best = pair[0].time.lerp(pair[1].time, f);
        }
    }
    trajectory.at(best)
}

impl Follower {
    /// As if it had steered this way at `ms`, standing still.
    pub fn steering(steer: f32, ms: u32) -> Follower {
        let direction = Direction::Forward;
        let memory = Memory { ms, steer, speed: 0.0, accel: 0.0, disturbance: 0.0, direction, unsaturated: false };
        Follower { memory: Some(memory) }
    }

    pub fn disturbance(&self) -> f32 {
        self.memory.map_or(0.0, |m| m.disturbance)
    }

    /// For a tick whose controls never reached the car.
    pub fn skip(&mut self) {
        if let Some(memory) = &mut self.memory {
            memory.unsaturated = false;
        }
    }

    /// None without a trajectory that the car may drive. `grade` is that of the road.
    pub fn follow(
        &mut self, ego: &Vehicle, plan: &Plan, ms: u32, grade: f32, physics: &Physics, s: &Settings,
    ) -> Option<Tick> {
        let trajectory = &plan.chosen()?.trajectory;
        let grade = grade.clamp(-0.35, 0.35);
        let lock = physics.steering_lock as f32;
        let heading = wrap_angle(ego.motion.pose.heading);
        let speed = ego.motion.velocity.xy().dot(heading_dir(heading));
        let reverse = plan.direction == Direction::Reverse;
        let dir = if reverse { -1.0 } else { 1.0 };
        let newer = self.memory.filter(|m| ms > m.ms);
        let dt = newer.map_or(0.05, |m| ((ms - m.ms) as f32 * 1e-3).clamp(0.005, 0.25));
        let last_steer = self.memory.map_or(ego.steer.clamp(-lock, lock), |m| m.steer);
        let mut memory = Memory {
            ms,
            steer: last_steer.clamp(-lock, lock),
            speed,
            accel: 0.0,
            disturbance: 0.0,
            direction: plan.direction,
            unsaturated: false,
        };
        let mut out = Tick::default();
        out.controls.grade = grade.into();

        let end = trajectory.end().time;
        let elapsed = ms.saturating_sub(plan.ms) as f32 * 1e-3;
        if elapsed > end + s.grace {
            // Come to rest if there is no new trajectory.
            self.memory = Some(memory);
            out.expired = true;
            out.controls = Controls {
                steer: memory.steer.into(),
                brake: 0.5,
                handbrake: speed.abs() < s.stop_speed,
                ..out.controls
            };
            return Some(out);
        }

        // Speed comes from the right time, steering from the nearest place.
        let t = elapsed.clamp(0.0, end);
        let axle = if reverse { physics.rear_axle as f32 } else { 0.0 };
        let p = along(ego.position().xy(), heading, axle);
        let reference = trajectory.at((t + 0.08).min(end));
        let place = nearest(trajectory, p, t, axle);
        out.lateral_error = (p - tracked(&place, axle)).dot(heading_dir(place.heading).right());

        // Reverse changes the sign of the heading feedback, but not of the cross-track feedback.
        let cross_track = atan(s.cross_track_gain * out.lateral_error / (speed.abs() + 0.5).max(2.0));
        let heading_error = s.heading_gain * wrap_angle(place.heading - heading);
        let steer = (reference.steer + dir * heading_error + cross_track).clamp(-lock, lock);
        let turn = s.steer_rate * dt;
        memory.steer = (last_steer + (steer - last_steer).clamp(-turn, turn)).clamp(-lock, lock);

        let capped = plan.speed_cap > 0.0 && dir * reference.speed >= plan.speed_cap;
        let (target, planned) = if capped {
            (dir * plan.speed_cap, dir * (dir * reference.accel).min(0.0))
        } else {
            (reference.speed, reference.accel)
        };
        out.target_speed = target;
        let stop = dir * target < 0.12 && dir * planned <= 0.10;

        if let Some(m) = self.memory.filter(|m| m.direction == plan.direction) {
            memory.disturbance = m.disturbance;
            if m.unsaturated && newer.is_some() && (0.01..=0.20).contains(&dt) && dir * speed > 0.5 {
                let error = (m.accel - (speed - m.speed) / dt).clamp(-6.0, 6.0);
                memory.disturbance =
                    (m.disturbance + s.disturbance_gain * error * dt).clamp(-s.max_disturbance, s.max_disturbance);
            }
        }

        let lock_share = memory.steer.abs() / lock.max(0.1);
        let request = Request {
            reverse,
            stop,
            accel: planned + s.speed_gain * (target - speed),
            max_brake: s.max_brake,
            stop_speed: s.stop_speed,
            disturbance: memory.disturbance,
            throttle_scale: if reverse { 1.0 } else { 1.0 - s.steer_throttle * lock_share * lock_share },
        };
        let mut pedals = request.pedals(&AxleState::drivetrain(ego, speed), physics, grade, dt);
        let turning_back = dir * speed < -DIRECTION_CHANGE_SPEED;
        if pedals.handbrake || turning_back {
            memory.disturbance = 0.0;
        }
        // The least throttle of a push cannot cancel the brakes before a change of direction or at the end.
        let push = plan.min_throttle > 0.0 && !stop && !turning_back && dir * speed < 1.0;
        if push {
            pedals.gas = dir * (dir * pedals.gas).max(plan.min_throttle);
            pedals.brake = 0.0;
            pedals.handbrake = false;
        }
        memory.accel = pedals.accel;
        memory.unsaturated = pedals.unsaturated && !push;
        self.memory = Some(memory);
        out.controls = Controls {
            steer: memory.steer.into(),
            gas: pedals.gas.into(),
            brake: pedals.brake.into(),
            handbrake: pedals.handbrake,
            ..out.controls
        };
        Some(out)
    }
}
