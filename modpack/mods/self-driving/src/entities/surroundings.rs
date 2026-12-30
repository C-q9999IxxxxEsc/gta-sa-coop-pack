//! What stands right around the car. Prepared once per snapshot, then measured from the car's latest pose on every
//! control tick.
use super::scenery::Part;
use super::scenery::STEP;
use super::scenery::footprint::{Footprint, allowed_gap};
use super::trajectory::evaluate::static_boxes;
use super::vehicle::Vehicle;
use super::vehicle::physics::Physics;
use super::world::World;
use crate::shared::math::{Vec2, Vec3, double, heading_dir};
use alloc::vec::Vec;

/// As far as `Senses::clear_ahead` looks.
const VIEW: f32 = 24.0;

#[derive(Default)]
pub struct Surroundings {
    origin: Vec3,
    car: Part,
    scenery: Vec<Footprint>,
    parked: Vec<Footprint>,
    traffic: Vec<Footprint>,
    /// Indices of what a turn at crawl speed can reach: scenery, then parked vehicles.
    within_reach: Vec<usize>,
    complete: bool,
}

#[derive(Clone, Copy, Debug)]
pub struct Senses {
    pub position: Vec2,
    pub speed: f32,
    /// Seconds since the last tick.
    pub elapsed: f32,
    pub throttle: f32,
    /// Free road straight ahead.
    pub clear_ahead: f32,
    pub vehicle_gap: f32,
    /// A parked vehicle stands across the way.
    pub is_boxed_in: bool,
    /// All scenery around is known.
    pub complete: bool,
}

/// How far the car could drive forward, without checking the actual rollouts.
#[derive(Clone, Copy, Debug, Default)]
pub struct WaysOut {
    pub longest: f32,
    /// One of them leads past whatever is ahead.
    pub sideways: bool,
}

/// The interval of signed travel along the car's forward axis where it overlaps the other box, within `lo..hi`. This
/// measures from the bumper even for oblique walls.
fn overlap(car: &Footprint, other: &Footprint, mut lo: f32, mut hi: f32) -> Option<(f32, f32)> {
    if !other.is_level_with(car) {
        return None;
    }
    let delta = other.center - car.center;
    for axis in car.axes(other) {
        let (d, r) = (delta.dot(axis), car.radius(axis) + other.radius(axis));
        let v = car.forward.dot(axis);
        if v.abs() < 1e-5 {
            if d.abs() > r {
                return None;
            }
            continue;
        }
        let (a, b) = ((d - r) / v, (d + r) / v);
        lo = lo.max(a.min(b));
        hi = hi.min(a.max(b));
        if lo > hi {
            return None;
        }
    }
    Some((lo, hi))
}

impl Surroundings {
    pub fn new(world: &World) -> Surroundings {
        let origin = world.ego.position();
        let car = world.ego.part();
        let mut out = Surroundings {
            origin,
            car,
            scenery: static_boxes(world, 32.0, &[], &car, 26.0, STEP),
            complete: !world.coverage.objects_full,
            ..Surroundings::default()
        };
        for other in &world.vehicles {
            let pose = &other.motion.pose;
            let p = pose.position - origin;
            let outline = Footprint::new(&other.part(), p.xy(), pose.heading, p.z);
            if other.is_parked() { &mut out.parked } else { &mut out.traffic }.push(outline);
        }
        // Even the outer corner of a 7 m turn only sweeps a small part of the longer corridor straight ahead.
        let rear = world.ego.handling.rear_axle.unwrap_or(-2.0);
        let reach = 9.0 + car.half.x + car.half.y + car.center.x.abs() + car.center.y.abs() + 2.0 * rear.abs();
        let near = |b: &Footprint| {
            let r = reach + b.half.x + b.half.y;
            b.center.x.abs() <= r && b.center.y.abs() <= r
        };
        out.within_reach = out.fixed().enumerate().filter(|(_, b)| near(b)).map(|(i, _)| i).collect();
        out
    }

    fn fixed(&self) -> impl Iterator<Item = &Footprint> {
        self.scenery.iter().chain(&self.parked)
    }

    /// Relative to the origin.
    pub fn scenery(&self) -> (&[Footprint], Vec3) {
        (&self.scenery, self.origin)
    }

    fn outline(&self, position: Vec3, heading: f32) -> Footprint {
        Footprint::new(&self.car, position.xy() - self.origin.xy(), heading, position.z - self.origin.z)
    }

    pub fn sense(&self, ego: &Vehicle, elapsed: f32) -> Senses {
        let car = self.outline(ego.position(), ego.motion.pose.heading);
        let mut out = Senses {
            position: ego.position().xy(),
            speed: ego.motion.speed(),
            elapsed,
            throttle: ego.gas,
            clear_ahead: VIEW,
            vehicle_gap: 1e6,
            is_boxed_in: false,
            complete: self.complete,
        };
        for (i, b) in self.fixed().enumerate().filter(|(_, b)| b.is_level_with(&car)) {
            // Touching something with the side leaves both directions free. Only an overlap at the nose or tail blocks,
            // and only that way.
            let mut body = car;
            if car.gap(b) <= 0.0 {
                body.half.x = (car.half.x + car.side_depth(b) - 0.05).max(0.1);
            }
            let Some((mut lo, mut hi)) = overlap(&body, b, -10.0, VIEW) else { continue };
            if lo < 0.0 && hi > 0.0 {
                let ahead = (b.center - car.center).dot(car.forward) > 0.0;
                *if ahead { &mut lo } else { &mut hi } = 0.0;
            }
            if hi >= 0.0 {
                out.clear_ahead = out.clear_ahead.min(lo.max(0.0));
                let across = car.forward.dot(b.forward) < 0.5;
                out.is_boxed_in |= i >= self.scenery.len() && lo < 6.0 && across;
            }
        }
        let vehicles = self.parked.iter().chain(&self.traffic).filter(|b| b.is_level_with(&car));
        out.vehicle_gap = vehicles.fold(out.vehicle_gap, |gap, b| gap.min(car.gap(b)));
        out
    }

    /// Free road ahead of a pose, up to 12 m.
    pub fn open_road(&self, position: Vec3, heading: f32) -> f32 {
        let car = self.outline(position, heading);
        self.fixed().fold(12.0, |open, b| overlap(&car, b, 0.0, open).map_or(open, |(lo, _)| lo))
    }

    pub fn ways_out(&self, ego: &Vehicle, physics: &Physics, margin: f32) -> WaysOut {
        const STEPS: i32 = 14;
        let mut out = WaysOut::default();
        let position = ego.position() - self.origin;
        let heading = ego.motion.pose.heading;
        let forward = heading_dir(heading);
        let start = self.outline(ego.position(), heading);
        let near: Vec<_> = self
            .within_reach
            .iter()
            .map(|&i| match i.checked_sub(self.scenery.len()) {
                None => (&self.scenery[i], margin),
                Some(i) => (&self.parked[i], 0.12),
            })
            .filter(|(b, _)| b.is_level_with(&start))
            .map(|(b, margin)| (b, allowed_gap(start.gap(b), margin)))
            .collect();
        let rear = physics.rear_axle as f32;
        let sharpest = (double::tan(physics.steering_lock) / physics.wheelbase) as f32;
        for turn in [0, 1, -1, 2, -2, 3, -3] {
            let mut axle = position.xy() + forward * rear;
            let mut heading = heading;
            for step in 1..=STEPS {
                let d = step as f32 * 0.5;
                // The same 1.5 m of steering as for a turn from a standstill. Instant full lock can falsely report a
                // way round while the nose is wedged.
                let k = sharpest * turn as f32 / 3.0 * ((d - 0.25) / 1.5).min(1.0);
                axle = axle + heading_dir(heading + 0.25 * k) * 0.5;
                heading += 0.5 * k;
                let p = axle - heading_dir(heading) * rear;
                let car = Footprint::new(&self.car, p, heading, position.z);
                if near.iter().any(|(b, allowed)| car.gap(b) < *allowed) {
                    break;
                }
                out.longest = out.longest.max(d);
                out.sideways |= d >= 4.0 && (p - position.xy()).dot(forward.right()).abs() > 1.0;
            }
            if out.longest > 6.0 && out.sideways {
                break;
            }
        }
        out
    }
}
