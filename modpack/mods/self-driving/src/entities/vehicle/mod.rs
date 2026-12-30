pub mod pedals;
pub mod physics;

use crate::entities::scenery::Part;
use crate::shared::math::{Float, Vec2, Vec3, heading_dir, vec3};
use physics::Transmission;

/// Local box: +X right, +Y forward, +Z up.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Bounds {
    pub min: Vec3,
    pub max: Vec3,
}

impl Bounds {
    pub const CAR: Bounds = Bounds { min: vec3(-1.15, -2.93, -0.99), max: vec3(1.15, 2.61, 0.87) };

    pub fn part(&self) -> Part {
        let (lo, hi) = (self.min, self.max);
        Part {
            center: vec3(0.5 * (lo.x + hi.x), 0.5 * (lo.y + hi.y), 0.5 * (lo.z + hi.z)),
            half: vec3(0.5 * (hi.x - lo.x), 0.5 * (hi.y - lo.y), 0.5 * (hi.z - lo.z)),
            ..Part::default()
        }
    }

    /// From a point to the box of something at `pose`.
    pub fn distance(&self, pose: &Pose, point: Vec3) -> f32 {
        let d = point - pose.position;
        let beyond = |axis: Vec3, lo: f32, hi: f32| {
            let v = d.dot(axis);
            v - v.clamp(lo, hi)
        };
        let x = beyond(pose.right, self.min.x, self.max.x);
        let y = beyond(pose.forward, self.min.y, self.max.y);
        let z = beyond(pose.up, self.min.z, self.max.z);
        (x * x + y * y + z * z).sqrt()
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Pose {
    pub position: Vec3,
    pub heading: f32,
    pub right: Vec3,
    /// Of a car or person: level XY, with the sine of the pitch in Z.
    pub forward: Vec3,
    pub up: Vec3,
}

impl Default for Pose {
    fn default() -> Self {
        let (right, forward, up) = (vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0), vec3(0.0, 0.0, 1.0));
        Pose { position: Vec3::default(), heading: 0.0, right, forward, up }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Motion {
    pub pose: Pose,
    pub velocity: Vec3,
    pub spin: Vec3,
}

impl Motion {
    pub fn speed(&self) -> f32 {
        self.velocity.xy().length()
    }

    /// Velocity along the heading and to its right.
    pub fn body_velocity(&self) -> Vec2 {
        let forward = heading_dir(self.pose.heading);
        let v = self.velocity.xy();
        Vec2 { x: v.dot(forward.right()), y: v.dot(forward) }
    }

    pub fn forward_speed(&self) -> f32 {
        self.body_velocity().y
    }
}

/// Handling values in GTA's own units, after its conversion at load. Missing ones keep the measured fallback.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Handling {
    pub wheelbase: Option<f32>,
    pub steering_lock: Option<f32>,
    /// Local +Y, typically negative.
    pub rear_axle: Option<f32>,
    pub traction_multiplier: Option<f32>,
    pub traction_loss: Option<f32>,
    pub traction_bias: Option<f32>,
    pub brake_coefficient: Option<f32>,
    pub brake_bias: Option<f32>,
    pub drag: Option<f32>,
    pub transmission: Option<Transmission>,
}

#[derive(Clone, Debug, PartialEq)]
pub struct Vehicle {
    pub handle: i32,
    pub model: i32,
    pub bounds: Option<Bounds>,
    pub handling: Handling,
    pub motion: Motion,
    pub steer: f32,
    pub gas: f32,
    pub brake: f32,
    pub has_driver: bool,
    /// Never pushed aside.
    pub player: bool,
    /// eEntityStatus.
    pub status: i32,
    /// -1 unknown, 0 reverse.
    pub gear: i32,
    /// The transmission's two smoothing values.
    pub inertia_ratio: f32,
    pub inertia_smooth: f32,
    /// Has stood long enough to count as an obstacle. Set by traffic::tracker.
    pub standing: bool,
}

impl Default for Vehicle {
    fn default() -> Self {
        Vehicle {
            handle: 0,
            model: 0,
            bounds: None,
            handling: Handling::default(),
            motion: Motion::default(),
            steer: 0.0,
            gas: 0.0,
            brake: 0.0,
            has_driver: false,
            player: false,
            status: 0,
            gear: -1,
            inertia_ratio: 0.0,
            inertia_smooth: 1.0,
            standing: false,
        }
    }
}

impl Vehicle {
    pub const STATUS_SIMPLE: i32 = 2;
    pub const STATUS_PHYSICS: i32 = 3;
    const STATUS_ABANDONED: i32 = 4;

    pub fn is_parked(&self) -> bool {
        self.standing || ((!self.has_driver || self.status == Self::STATUS_ABANDONED) && self.motion.speed() < 0.25)
    }

    pub fn part(&self) -> Part {
        self.bounds.unwrap_or(Bounds::CAR).part()
    }

    pub fn position(&self) -> Vec3 {
        self.motion.pose.position
    }
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Pedestrian {
    pub handle: i32,
    pub model: i32,
    pub bounds: Option<Bounds>,
    pub motion: Motion,
    pub player: bool,
}
