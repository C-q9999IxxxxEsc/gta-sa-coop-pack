//! Turns from the current pose that need no route. Used when the lattice has nothing to offer.
use super::path::{Family, Path, PathId, Point, Settings};
use crate::entities::road::elevation::Elevation;
use crate::entities::vehicle::Vehicle;
use crate::entities::world::World;
use crate::shared::math::{Float, PI, Vec2, Vec3, cos, heading_dir, sin, tan, vec2, wrap_angle};
use alloc::vec;
use alloc::vec::Vec;

/// Degrees, and the share of the horizon spent on them. Broad bends use more of it. Tight turns unwind early, so they
/// continue along the exit heading instead of tracing circles.
const TURNS: [(f32, f32); 4] = [(12.0, 0.95), (30.0, 0.80), (55.0, 0.65), (90.0, 0.45)];

/// Curvature that ramps up, holds and unwinds.
struct Bend {
    ramp: f32,
    length: f32,
    peak: f32,
}

impl Bend {
    fn curvature(&self, distance: f32) -> f32 {
        if distance >= self.length {
            return 0.0;
        }
        self.peak * (distance / self.ramp).min((self.length - distance) / self.ramp).min(1.0)
    }

    /// The exact integral, which keeps the final heading independent of the spacing of the points.
    fn rotation(&self, distance: f32) -> f32 {
        let (ramp, left) = (self.ramp, self.length - distance);
        let area = self.length - ramp;
        let turned = if left <= 0.0 {
            area
        } else if distance < ramp {
            0.5 * distance * distance / ramp
        } else if left < ramp {
            area - 0.5 * left * left / ramp
        } else {
            distance - 0.5 * ramp
        };
        self.peak * turned
    }
}

/// Integrates the rear axle, but reports the model origin, which the footprint is relative to.
fn trace(id: PathId, bend: &Bend, car: &Vehicle, rear: f32, horizon: f32, spacing: f32) -> Path {
    let (origin, heading) = (car.position(), car.motion.pose.heading);
    let start = Point { position: origin, heading, curvature: 0.0, distance: 0.0 };
    let mut path = Path { id, points: vec![start], ..Path::default() };
    let mut axle = vec2(-sin(heading) * rear, cos(heading) * rear);
    let mut settled: Option<(Vec2, Vec2, f32)> = None;
    let count = (horizon / spacing).ceil() as usize;
    let mut previous = 0.0;
    for i in 1..=count {
        let s = if i == count { horizon } else { (i as f32 * spacing).min(horizon) };
        if s <= previous {
            break;
        }
        // Continue along the settled heading without further integration.
        if let Some((from, tangent, since)) = settled {
            let position = (from + tangent * (s - since)).at_height(origin.z);
            let heading = path.points[path.points.len() - 1].heading;
            path.points.push(Point { position, heading, curvature: 0.0, distance: s });
            previous = s;
            continue;
        }
        let steps = ((s - previous) / 0.5).ceil().max(1.0) as usize;
        let ds = (s - previous) / steps as f32;
        for j in 0..steps {
            let middle = heading + bend.rotation(previous + (j as f32 + 0.5) * ds);
            axle = vec2(axle.x - ds * sin(middle), axle.y + ds * cos(middle));
        }
        let angle = heading + bend.rotation(s);
        let forward = heading_dir(angle);
        let position = origin.xy() + (axle - forward * rear);
        if s >= bend.length {
            settled = Some((position, forward, s));
        }
        let curvature = bend.curvature(s);
        path.points.push(Point {
            position: position.at_height(origin.z),
            heading: wrap_angle(angle),
            curvature,
            distance: s,
        });
        path.max_curvature = path.max_curvature.max(curvature.abs());
        previous = s;
    }
    path
}

pub fn fan(world: &World, settings: &Settings) -> Vec<Path> {
    let car = &world.ego;
    let base = car.handling.wheelbase.unwrap_or(0.0);
    let lock = car.handling.steering_lock.unwrap_or(0.0);
    if !(base > 0.1 && base.is_finite() && lock > 0.0 && lock < PI / 2.0) {
        return Vec::new();
    }
    let rear = car.handling.rear_axle.unwrap_or(-base / 2.0);
    // Rolling back or creeping, it starts like a standing car.
    let moving = car.motion.forward_speed() >= 1.0;
    let speed = if moving { car.motion.speed() } else { 0.0 };
    let horizon = (speed * settings.preview).clamp(settings.min_preview, settings.max_preview);
    let limit = tan(lock) / base;
    // From straight wheels to full lock, at no less than a low-speed departure.
    let ramp = (limit * base * speed.max(2.0) / settings.steer_rate).max(1.5);
    let trace =
        |family, variant, bend: Bend| trace(PathId { family, variant }, &bend, car, rear, horizon, settings.spacing);
    let mut fan = vec![trace(Family::Straighten, 0, Bend { ramp, length: ramp, peak: 0.0 })];
    for (variant, (degrees, share)) in (1..).zip(TURNS) {
        let length = (share * horizon).max(2.0 * ramp);
        let peak = limit.min(degrees * (PI / 180.0) / (length - ramp));
        fan.push(trace(Family::Turn, variant, Bend { ramp, length, peak }));
        fan.push(trace(Family::Turn, -variant, Bend { ramp, length, peak: -peak }));
    }
    // A level fan would make walls out of the road ahead on a hill, or drive over obstacles.
    let elevation = Elevation::new(&world.road);
    let here = elevation.ego(car.position());
    for path in &mut fan {
        let mut track = here;
        let mut z = car.position().z;
        for point in &mut path.points {
            z = elevation.advance(&mut track, Vec3 { z, ..point.position });
            point.position.z = z;
        }
    }
    fan
}
