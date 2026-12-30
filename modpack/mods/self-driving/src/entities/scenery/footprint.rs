//! Upright boxes with an outline in the plane, for collision checks.
use super::{Part, STEP_HEIGHT, Upright};
use crate::shared::math::{Vec2, exp, heading_dir, vec2, wrap_angle};

/// A stopped car can start inside a margin or slightly inside a box, as collision boxes are cruder than the game's
/// shapes. It may leave or slide along, but not get closer.
const CORNER_SWING: f32 = 0.01;
/// Far deeper than contact allows: the box does not match the real shape.
pub const FALSE_OVERLAP: f32 = -0.5;

#[derive(Clone, Copy, Debug)]
pub struct Footprint {
    pub center: Vec2,
    pub right: Vec2,
    pub forward: Vec2,
    pub half: Vec2,
    pub bottom: f32,
    pub top: f32,
    /// A car whose bottom is higher drives over it.
    pub pass: f32,
    pub velocity: Vec2,
}

impl Footprint {
    pub fn new(part: &Part, position: Vec2, heading: f32, z: f32) -> Footprint {
        Footprint::facing(part, position, heading_dir(heading), z)
    }

    pub fn facing(part: &Part, position: Vec2, forward: Vec2, z: f32) -> Footprint {
        let right = forward.right();
        let top = z + part.center.z + part.half.z;
        Footprint {
            center: position + right * part.center.x + forward * part.center.y,
            right,
            forward,
            half: part.half.xy(),
            bottom: z + part.center.z - part.half.z,
            top,
            pass: top - STEP_HEIGHT,
            velocity: Vec2::ZERO,
        }
    }

    pub fn of(solid: Upright, pass: f32) -> Footprint {
        let Upright { center, right, forward, half, bottom, top } = solid;
        Footprint { center, right, forward, half, bottom, top, pass, velocity: Vec2::ZERO }
    }

    /// How far a loose object has slid by then. It slides to a stop.
    pub fn drift(&self, time: f32) -> Vec2 {
        const SLIDE: f32 = 1.0;
        if self.velocity == Vec2::ZERO {
            return Vec2::ZERO;
        }
        self.velocity * (SLIDE * (1.0 - exp(-time / SLIDE)))
    }

    pub fn radius(&self, axis: Vec2) -> f32 {
        self.right.dot(axis).abs() * self.half.x + self.forward.dot(axis).abs() * self.half.y
    }

    /// Whether a car of these heights runs into this one instead of passing over or under it.
    pub fn is_level_with(&self, car: &Footprint) -> bool {
        self.bottom <= car.top && car.bottom <= self.pass
    }

    pub fn axes(&self, other: &Footprint) -> [Vec2; 4] {
        [self.right, self.forward, other.right, other.forward]
    }

    /// Between the outlines, negative when they overlap.
    pub fn gap(&self, other: &Footprint) -> f32 {
        let d = other.center - self.center;
        self.axes(other)
            .into_iter()
            .fold(-1e6, |gap: f32, axis| gap.max(d.dot(axis).abs() - self.radius(axis) - other.radius(axis)))
    }

    /// Signed gap across our width. Negative while the other box reaches past our side.
    pub fn side_depth(&self, other: &Footprint) -> f32 {
        (other.center - self.center).dot(self.right).abs() - self.half.x - other.radius(self.right)
    }
}

/// The gap a car that starts at `start` has to keep.
pub fn allowed_gap(start: f32, margin: f32) -> f32 {
    margin.min(start - CORNER_SWING)
}

#[derive(Clone, Copy)]
pub struct Placement {
    pub position: Vec2,
    pub heading: f32,
    pub z: f32,
}

/// Whether the car comes closer than `margin` anywhere between two poses. In the midpoint frame each corner moves by at
/// most R * |turn| / 2 from rotation. Subdivides only if the enclosing rectangle can touch the margin.
pub fn swept_conflict(car: &Part, obstacle: &Footprint, margin: f32, a: Placement, b: Placement, depth: u32) -> bool {
    let turn = wrap_angle(b.heading - a.heading);
    let mid =
        Placement { position: (a.position + b.position) * 0.5, heading: a.heading + turn * 0.5, z: (a.z + b.z) * 0.5 };
    let mut body = Footprint::new(car, mid.position, mid.heading, mid.z);
    let dz = (a.z - b.z).abs() * 0.5;
    if obstacle.bottom > body.top + dz || body.bottom - dz > obstacle.pass {
        return false;
    }
    let corner = vec2(car.center.x.abs() + car.half.x, car.center.y.abs() + car.half.y);
    let rotation = 0.5 * turn.abs() * corner.length();
    let step = b.position - a.position;
    body.half.x += 0.5 * step.dot(body.right).abs() + rotation;
    body.half.y += 0.5 * step.dot(body.forward).abs() + rotation;
    if body.gap(obstacle) >= margin {
        return false;
    }
    depth == 6
        || swept_conflict(car, obstacle, margin, a, mid, depth + 1)
        || swept_conflict(car, obstacle, margin, mid, b, depth + 1)
}
