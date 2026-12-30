//! Buildings, street furniture and loose objects.
pub mod footprint;
pub mod ground;
pub mod memory;
pub mod walls;

use super::vehicle::{Bounds, Pose};
use crate::shared::math::{Vec2, Vec3, cos, sin, vec2};
use alloc::vec::Vec;

/// Anything lower above the ground passes under the car or its wheels climb it. Road curbs in San Andreas reach
/// 0.356 m, and at 0.35 m some would block a lane. The park step at (-1582, 750) that traps cars is 0.367 m.
pub const STEP: f32 = 0.36;
/// A car has climbed the park step at 5 m/s. Only for a car that has no other way out.
pub const CLIMB: f32 = 0.4;
/// How far a car's collision box reaches below the road.
pub const BOX_BELOW_ROAD: f32 = 0.1;
/// The same limit as `STEP` above that box, where the ground was not measured.
pub const STEP_HEIGHT: f32 = 0.45;

/// Height of a part's top above the ground beside it, on its lowest and highest side.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Sides {
    pub low: f32,
    pub high: f32,
}

/// One box of a collision model, turned by `yaw` in the model's frame.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Part {
    pub center: Vec3,
    pub half: Vec3,
    pub yaw: f32,
    /// None until measured.
    pub sides: Option<Sides>,
}

impl Part {
    /// Scenery can span a whole block. Cull by distance to the bounds, not part size.
    pub fn is_solid(&self) -> bool {
        self.is_finite() && self.half.x > 0.0 && self.half.y > 0.0 && self.half.z > 0.0
    }

    pub fn is_finite(&self) -> bool {
        self.center.is_finite() && self.half.is_finite() && self.yaw.is_finite()
    }

    /// The height that the bottom of the car has to exceed to pass over this part, whose top is at `top`. Whether it is
    /// in the way must not depend on a few centimetres of planned height.
    pub fn pass_height(&self, top: f32, step: f32) -> f32 {
        match self.sides {
            Some(s) if s.low <= step => -1e6, // a curb, or a support buried under the road
            // A step or retaining wall: halfway between the ground it blocks and the ground above it.
            Some(s) if s.high <= step => top - BOX_BELOW_ROAD - s.high - ((s.low - s.high) * 0.5).min(1.0),
            _ => top - STEP_HEIGHT,
        }
    }

    /// Enclose a tilted part in an upright box, keeping its local yaw.
    pub fn upright(&self, pose: &Pose, origin: Vec3) -> Upright {
        let (c, h) = (self.center, self.half);
        let (px, py, pz) = (pose.right.xy(), pose.forward.xy(), pose.up.xy());
        let center = pose.position.xy() - origin.xy() + px * c.x + py * c.y + pz * c.z;
        let z = pose.position.z - origin.z + pose.right.z * c.x + pose.forward.z * c.y + pose.up.z * c.z;
        let (co, si) = (cos(self.yaw), sin(self.yaw));
        let (x, y) = (px * co + py * si, py * co - px * si);
        let length = x.norm();
        let right = if length > 0.001 { x * (1.0 / length) } else { vec2(1.0, 0.0) };
        let forward = right.left();
        let extent = |axis: Vec2| axis.dot(x).abs() * h.x + axis.dot(y).abs() * h.y + axis.dot(pz).abs() * h.z;
        let height = (pose.right.z * co + pose.forward.z * si).abs() * h.x
            + (pose.forward.z * co - pose.right.z * si).abs() * h.y
            + pose.up.z.abs() * h.z;
        let half = vec2(extent(right), extent(forward));
        Upright { center, right, forward, half, bottom: z - height, top: z + height }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct Upright {
    pub center: Vec2,
    pub right: Vec2,
    pub forward: Vec2,
    pub half: Vec2,
    pub bottom: f32,
    pub top: f32,
}

impl Upright {
    pub fn is_finite(&self) -> bool {
        self.center.is_finite()
            && self.right.is_finite()
            && self.half.is_finite()
            && self.bottom.is_finite()
            && self.top.is_finite()
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum ObjectKind {
    Building,
    #[default]
    Object,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Object {
    pub model: i32,
    pub kind: ObjectKind,
    /// Its exact axes. Levelling a tilted object would stretch it: a raised crossing barrier became a wall across the
    /// road.
    pub pose: Pose,
    /// For models without parts.
    pub bounds: Option<Bounds>,
    pub velocity: Option<Vec3>,
    /// None if the collision data is missing, which makes the bounds count. A model with no parts blocks nothing.
    pub parts: Option<Vec<Part>>,
}

impl Object {
    /// What a car can hit.
    pub fn solids(&self) -> impl Iterator<Item = Part> + '_ {
        let bounds = if self.parts.is_none() { self.bounds } else { None };
        self.parts.iter().flatten().copied().chain(bounds.map(|b| b.part()))
    }

    pub fn speed(&self) -> f32 {
        self.velocity.map_or(0.0, |v| v.xy().length())
    }
}
