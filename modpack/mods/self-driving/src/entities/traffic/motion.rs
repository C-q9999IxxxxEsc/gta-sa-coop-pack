//! What a vehicle is doing now, from this snapshot and the last few.
use super::forecast::{Model, Settings};
use crate::entities::vehicle::{Motion, Pedestrian, Vehicle};
use crate::entities::world::World;
use crate::shared::math::{Vec2, double, heading_dir, tan, vec2, wrap_angle};
use alloc::vec;
use alloc::vec::Vec;

const HISTORY: f32 = 0.45;
const MAX_GAP: f32 = 0.30;

/// One past observation, `time` seconds before now or zero.
#[derive(Clone, Copy)]
pub(super) struct Seen {
    pub time: f32,
    pub position: Vec2,
    heading: f32,
    velocity: Vec2,
    status: i32,
}

pub(super) trait Actor: Sized {
    /// No real one covers more than this, or this much per second.
    const JUMP: (f32, f32);
    fn all(world: &World) -> &[Self];
    fn identity(&self) -> (i32, i32);
    fn motion(&self) -> &Motion;
    fn status(&self) -> i32 {
        0
    }
}

impl Actor for Vehicle {
    const JUMP: (f32, f32) = (5.0, 45.0);
    fn all(world: &World) -> &[Self] {
        &world.vehicles
    }
    fn identity(&self) -> (i32, i32) {
        (self.handle, self.model)
    }
    fn motion(&self) -> &Motion {
        &self.motion
    }
    fn status(&self) -> i32 {
        self.status
    }
}

impl Actor for Pedestrian {
    const JUMP: (f32, f32) = (2.0, 15.0);
    fn all(world: &World) -> &[Self] {
        &world.pedestrians
    }
    fn identity(&self) -> (i32, i32) {
        (self.handle, self.model)
    }
    fn motion(&self) -> &Motion {
        &self.motion
    }
}

fn seen<A: Actor>(actor: &A, time: f32) -> Seen {
    let Motion { pose, velocity, .. } = actor.motion();
    Seen { time, position: pose.position.xy(), heading: pose.heading, velocity: velocity.xy(), status: actor.status() }
}

/// Follow one actor back in time, oldest first. Stops at a gap, a reused handle or a jump no real actor could make.
pub(super) fn track<A: Actor>(actor: &A, world: &World, history: &[World]) -> Vec<Seen> {
    let mut last = seen(actor, 0.0);
    let mut out = vec![last];
    let mut next = world.ms;
    for past in history.iter().rev() {
        if past.ms >= next {
            continue;
        }
        let gap = (next - past.ms) as f32 * 1e-3;
        let age = (world.ms - past.ms) as f32 * 1e-3;
        if gap > MAX_GAP || age > HISTORY {
            break;
        }
        let Some(found) = A::all(past).iter().find(|a| a.identity().0 == actor.identity().0) else { break };
        let earlier = seen(found, -age);
        let (jump, speed) = A::JUMP;
        let moved = (last.position - earlier.position).length();
        if found.identity() != actor.identity() || moved > jump.max(speed * gap) {
            break;
        }
        out.push(earlier);
        last = earlier;
        next = past.ms;
    }
    out.reverse();
    out
}

/// Weighted slope of `value` over the last `window` seconds. The weights decay backwards.
pub(super) fn slope(points: &[(f32, f32)], window: f32, decay: f32) -> Option<f32> {
    let recent = || {
        points.iter().filter(|(time, _)| -time <= window).map(|&(time, value)| {
            let weight = double::exp(f64::from(time) / f64::from(decay));
            (weight, f64::from(time), f64::from(value))
        })
    };
    let (mut sum, mut time, mut value) = (0.0, 0.0, 0.0);
    let mut first = 0.0_f64;
    for (w, t, v) in recent() {
        sum += w;
        time += w * t;
        value += w * v;
        first = first.min(t);
    }
    if recent().count() < 2 || -first < f64::from(0.06_f32) || sum <= 0.0 {
        return None;
    }
    let (mean_time, mean) = (time / sum, value / sum);
    let (mut num, mut den) = (0.0, 0.0);
    for (w, t, v) in recent() {
        let dt = t - mean_time;
        num += w * dt * (v - mean);
        den += w * dt * dt;
    }
    (den >= 1e-6).then_some((num / den) as f32)
}

/// Velocity from past positions alone.
pub(super) fn history_velocity(track: &[Seen]) -> Option<Vec2> {
    let axis = |value: fn(&Seen) -> f32| {
        let points: Vec<_> = track.iter().map(|s| (s.time, value(s))).collect();
        slope(&points, 0.18, 0.10)
    };
    Some(vec2(axis(|s| s.position.x)?, axis(|s| s.position.y)?))
}

pub(super) struct Estimate {
    pub heading: f32,
    pub velocity: Vec2,
    pub speed: f32,
    pub accel: f32,
    pub yaw_rate: f32,
    pub parked: bool,
    pub used_history: bool,
}

/// STATUS_SIMPLE traffic moves a little faster than its MoveSpeed says.
fn speed_scale(status: i32) -> f32 {
    if status == Vehicle::STATUS_SIMPLE { 1.195 } else { 1.0 }
}

pub(super) fn estimate(car: &Vehicle, track: &[Seen], settings: &Settings) -> Estimate {
    let heading = wrap_angle(car.motion.pose.heading);
    let raw = car.motion.velocity.xy();
    let parked = car.is_parked();
    let mut out =
        Estimate { heading, velocity: Vec2::ZERO, speed: 0.0, accel: 0.0, yaw_rate: 0.0, parked, used_history: false };
    if parked {
        return out;
    }
    out.velocity = match settings.model {
        Model::Still => Vec2::ZERO,
        Model::Velocity => raw,
        Model::PastPositions => {
            let velocity = history_velocity(track);
            out.used_history = velocity.is_some();
            velocity.unwrap_or(raw)
        }
        Model::CorrectedVelocity | Model::Turning => raw * speed_scale(car.status),
    };
    out.speed = out.velocity.length();
    if track.len() >= 3 {
        let along = |s: &Seen| (s.velocity * speed_scale(s.status)).dot(heading_dir(s.heading));
        let speeds: Vec<_> = track.iter().map(|s| (s.time, along(s))).collect();
        if let Some(accel) = slope(&speeds, 0.32, 0.18) {
            out.used_history = true;
            out.accel = if accel.abs() < 0.35 { 0.0 } else { accel.clamp(-8.5, 4.5) };
        }
    }
    let mut unwrapped = track[0].heading;
    let mut headings = vec![(track[0].time, unwrapped)];
    for pair in track.windows(2) {
        unwrapped += wrap_angle(pair[1].heading - pair[0].heading);
        headings.push((pair[1].time, unwrapped));
    }
    let spin = car.motion.spin.z;
    let yaw_rate = if car.status == Vehicle::STATUS_PHYSICS && spin.abs() > 1e-4 {
        spin
    } else if let Some(rate) = slope(&headings, 0.20, 0.10) {
        out.used_history = true;
        rate
    } else if out.speed > 0.5 && car.steer.abs() > 1e-3 {
        let wheelbase = car.handling.wheelbase.unwrap_or(2.8);
        let forward = out.velocity.dot(heading_dir(heading));
        if wheelbase > 0.5 { (forward / wheelbase) * tan(car.steer) } else { 0.0 }
    } else {
        0.0
    };
    out.yaw_rate = if yaw_rate.abs() < 0.03 { 0.0 } else { yaw_rate.clamp(-1.8, 1.8) };
    out
}
