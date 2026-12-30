//! Whether the car really touches something. Independent of the planner's own checks and of the generated worlds' car.
use self_driving::entities::scenery::footprint::Footprint;
use self_driving::entities::vehicle::Vehicle;
use self_driving::shared::math::Vec2;

fn radius(a: &Footprint, axis: Vec2) -> f32 {
    a.right.dot(axis).abs() * a.half.x + a.forward.dot(axis).abs() * a.half.y
}

/// Negative when they overlap.
pub fn gap(a: &Footprint, b: &Footprint) -> f32 {
    [a.right, a.forward, b.right, b.forward]
        .into_iter()
        .map(|axis| (b.center - a.center).dot(axis).abs() - radius(a, axis) - radius(b, axis))
        .fold(f32::NEG_INFINITY, f32::max)
}

/// Whether the car drives over or under the part.
pub fn passes(car: &Footprint, part: &Footprint) -> bool {
    part.bottom > car.top || car.bottom > part.pass
}

pub fn outline(car: &Vehicle) -> Footprint {
    let pose = &car.motion.pose;
    Footprint::new(&car.part(), pose.position.xy(), pose.heading, pose.position.z)
}
