//! Where traffic will be over the next seconds. The same inputs always give the same forecast.
use super::motion::{Estimate, estimate, history_velocity, track};
use super::uncertainty::Behaviour;
use crate::entities::road::elevation::{Elevation, Track};
use crate::entities::vehicle::{Bounds, Pedestrian, Vehicle};
use crate::entities::world::World;
use crate::shared::math::{
    Float, Lerp, Vec2, Vec3, bracket, cos, dir_heading, exp, heading_dir, lerp_angle, sin, vec2,
};
use crate::shared::math::{vec3, wrap_angle};
use crate::shared::pool;
use alloc::vec::Vec;

/// The game always uses `Turning`. The others are baselines for the offline evaluation.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Model {
    Still,
    /// The velocity in the snapshot.
    Velocity,
    PastPositions,
    /// The velocity in the snapshot, corrected for simple traffic.
    CorrectedVelocity,
    /// With a turn and an acceleration that fade out.
    #[default]
    Turning,
}

#[derive(Clone, Copy, Debug)]
pub struct Settings {
    pub model: Model,
    pub horizon: f32,
    pub step: f32,
    /// Skip actors further from the car.
    pub range: f32,
}

impl Default for Settings {
    fn default() -> Self {
        Settings { model: Model::Turning, horizon: 3.0, step: 0.20, range: 100.0 }
    }
}

const YAW_DECAY: f32 = 1.4;
const ACCEL_DECAY: f32 = 0.9;
const MAX_TURN: f32 = core::f32::consts::FRAC_PI_2;
const MAX_SPEED: f32 = 35.0;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Pose {
    pub time: f32,
    pub position: Vec3,
    pub heading: f32,
    pub speed: f32,
    /// Standard deviations, see `Behaviour`.
    pub along: f32,
    pub across: f32,
    pub angle: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Flags {
    pub parked: bool,
    pub queued: bool,
    pub turning: bool,
    pub used_history: bool,
}

#[derive(Clone, Debug)]
pub struct Actor {
    pub person: bool,
    pub handle: i32,
    pub model: i32,
    /// A co-op player, on foot or driving, is never an acceptable hit.
    pub player: bool,
    pub bounds: Bounds,
    pub flags: Flags,
    /// Never empty, `step` apart from now on.
    pub poses: Vec<Pose>,
}

impl Actor {
    pub fn at(&self, time: f32) -> Pose {
        let (first, last) = (self.poses[0], self.poses[self.poses.len() - 1]);
        if time <= first.time {
            return first;
        }
        if time >= last.time {
            return last;
        }
        let Some((a, b, f)) = bracket(&self.poses, time, |p| p.time) else { return first };
        Pose {
            time,
            position: a.position.lerp(b.position, f),
            heading: lerp_angle(a.heading, b.heading, f),
            speed: a.speed.lerp(b.speed, f),
            along: a.along.lerp(b.along, f),
            across: a.across.lerp(b.across, f),
            angle: a.angle.lerp(b.angle, f),
        }
    }
}

struct Clock {
    step: f32,
    steps: usize,
}

fn drive(car: &Vehicle, now: &Estimate, clock: &Clock, model: Model) -> (Flags, Vec<Pose>) {
    let turns = model == Model::Turning;
    let flags = Flags {
        parked: now.parked,
        queued: !now.parked && now.speed < 0.25,
        turning: turns && now.yaw_rate.abs() > 0.12,
        used_history: now.used_history,
    };
    let start = car.position();
    let pose = |k: usize, xy: Vec2, heading: f32, speed: f32| Pose {
        time: k as f32 * clock.step,
        position: xy.at_height(start.z),
        heading,
        speed,
        ..Pose::default()
    };
    let mut poses = Vec::with_capacity(clock.steps + 1);
    poses.push(pose(0, start.xy(), now.heading, now.speed));
    if now.parked || model == Model::Still {
        poses.extend((1..=clock.steps).map(|k| pose(k, start.xy(), now.heading, 0.0)));
        return (flags, poses);
    }
    if !turns {
        let at = |k: usize| start.xy() + now.velocity * (k as f32 * clock.step);
        poses.extend((1..=clock.steps).map(|k| pose(k, at(k), now.heading, now.speed)));
        return (flags, poses);
    }
    const PARTS: usize = 4;
    let h = clock.step / PARTS as f32;
    let facing = heading_dir(now.heading);
    let backwards = if now.velocity.dot(facing) < -0.25 { -1.0 } else { 1.0 };
    let unit = |v: Vec2, fallback: Vec2| {
        let length = v.length();
        if length > 1e-4 { v * (1.0 / length) } else { fallback }
    };
    let mut dir = if now.speed > 0.15 { unit(now.velocity, facing) } else { facing };
    let (mut at, mut heading, mut speed, mut turned) = (start.xy(), now.heading, now.speed, 0.0_f32);
    for k in 1..=clock.steps {
        for part in 0..PARTS {
            let time = (k - 1) as f32 * clock.step + (part as f32 + 0.5) * h;
            let rate = if turned >= MAX_TURN { 0.0 } else { now.yaw_rate * exp(-time / YAW_DECAY) };
            let mut angle = rate * h;
            if turned + angle.abs() > MAX_TURN {
                angle = (MAX_TURN - turned).max(0.0).copysign(angle);
            }
            turned += angle.abs();
            let next = (speed + now.accel * exp(-time / ACCEL_DECAY) * h).clamp(0.0, MAX_SPEED);
            let average = 0.5 * (speed + next);
            let middle = heading + 0.5 * angle;
            let rotate = |c: f32, s: f32| vec2(dir.x * c - dir.y * s, dir.x * s + dir.y * c);
            at = at + rotate(cos(0.5 * angle), sin(0.5 * angle)) * (average * h);
            dir = unit(rotate(cos(angle), sin(angle)), heading_dir(middle) * backwards);
            heading = wrap_angle(heading + angle);
            speed = next;
        }
        poses.push(pose(k, at, heading, speed));
    }
    (flags, poses)
}

fn follow_road(poses: &mut [Pose], elevation: &Elevation, mut track: Track) {
    // The first pose is the measured one, even for a vehicle that is not on the road.
    for pose in &mut poses[1..] {
        pose.position.z = elevation.advance(&mut track, pose.position);
    }
}

fn vehicle(
    car: &Vehicle, world: &World, history: &[World], elevation: &Elevation, s: &Settings, clock: &Clock,
) -> Actor {
    let now = estimate(car, &track(car, world, history), s);
    let (flags, mut poses) = drive(car, &now, clock, s.model);
    follow_road(&mut poses, elevation, elevation.traffic(&car.motion.pose));
    let behaviour = match flags {
        Flags { parked: true, .. } => Behaviour::Parked,
        Flags { queued: true, .. } => Behaviour::Queued,
        Flags { turning: true, .. } => Behaviour::Turning,
        _ => Behaviour::Driving,
    };
    behaviour.apply(&mut poses);
    const BOUNDS: Bounds = Bounds { min: vec3(-1.0, -2.4, -0.8), max: vec3(1.0, 2.4, 0.9) };
    Actor {
        person: false,
        handle: car.handle,
        model: car.model,
        player: car.player,
        bounds: car.bounds.unwrap_or(BOUNDS),
        flags,
        poses,
    }
}

fn pedestrian(person: &Pedestrian, world: &World, history: &[World], s: &Settings, clock: &Clock) -> Actor {
    let from = if s.model == Model::PastPositions { history_velocity(&track(person, world, history)) } else { None };
    let velocity = if s.model == Model::Still { Vec2::ZERO } else { from.unwrap_or(person.motion.velocity.xy()) };
    let speed = velocity.length();
    let standing = speed < 0.15;
    let (heading, velocity, speed) = if standing {
        (wrap_angle(person.motion.pose.heading), Vec2::ZERO, 0.0)
    } else {
        (dir_heading(velocity), velocity, speed)
    };
    let start = person.motion.pose.position;
    let mut poses: Vec<_> = (0..=clock.steps)
        .map(|k| {
            let time = k as f32 * clock.step;
            let position = (start.xy() + velocity * time).at_height(start.z);
            Pose { time, position, heading, speed, ..Pose::default() }
        })
        .collect();
    if standing { Behaviour::Standing } else { Behaviour::Walking }.apply(&mut poses);
    const BOUNDS: Bounds = Bounds { min: vec3(-0.35, -0.35, -0.9), max: vec3(0.35, 0.35, 0.9) };
    Actor {
        person: true,
        handle: person.handle,
        model: person.model,
        player: person.player,
        bounds: person.bounds.unwrap_or(BOUNDS),
        flags: Flags { queued: standing, used_history: from.is_some(), ..Flags::default() },
        poses,
    }
}

/// `history` holds earlier snapshots, oldest first.
pub fn forecast(world: &World, history: &[World], settings: &Settings) -> Vec<Actor> {
    let step = settings.step.clamp(0.02, 1.0);
    let horizon = settings.horizon.clamp(step, 10.0);
    let clock = Clock { step, steps: ((horizon / step).round() as usize).max(1) };
    let ego = world.ego.position().xy();
    let near = |at: Vec3| {
        let d = at.xy() - ego;
        d.dot(d) <= settings.range * settings.range
    };
    let elevation = Elevation::new(&world.road);
    let cars: Vec<_> = world.vehicles.iter().filter(|car| near(car.position())).collect();
    let mut actors = pool::map(cars.len(), 8, |i| vehicle(cars[i], world, history, &elevation, settings, &clock));
    let people = world.pedestrians.iter().filter(|person| near(person.motion.pose.position));
    actors.extend(people.map(|person| pedestrian(person, world, history, settings, &clock)));
    actors
}
