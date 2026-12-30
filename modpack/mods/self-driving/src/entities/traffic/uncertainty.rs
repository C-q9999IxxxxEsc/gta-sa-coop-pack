//! How far off a forecast can be, as one standard deviation along and across the actor. Cross-validated on recorded
//! Downtown runs.
use super::forecast::Pose;
use crate::shared::math::{Float, PI};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Behaviour {
    Parked,
    /// Standing, with a driver.
    Queued,
    Turning,
    Driving,
    Standing,
    Walking,
}

/// Longitudinal spread of moving vehicles: at once, per second and per second squared, and its limit.
const VEHICLE: (f32, f32, f32, f32) = (0.25, 0.65, 2.10, 11.0);

impl Behaviour {
    pub fn apply(self, poses: &mut [Pose]) {
        for pose in poses {
            (pose.along, pose.across, pose.angle) = self.spread(pose.time);
        }
    }

    fn spread(self, t: f32) -> (f32, f32, f32) {
        if t <= 0.00001 {
            return (0.0, 0.0, 0.0);
        }
        let ramp = (t / 0.25).min(1.0);
        match self {
            Behaviour::Parked => (0.25 * ramp, 0.25 * ramp, 0.02 * ramp),
            Behaviour::Queued => (
                (0.10 * ramp + 0.05 * t + 0.5 * 0.42 * t * t).min(7.0),
                (0.12 * ramp + 0.15 * t.sqrt()).min(0.60),
                (0.06 * t).min(0.35),
            ),
            Behaviour::Standing => {
                let radius = (0.08 * ramp + 0.48 * t).min(2.5);
                (radius, radius, (0.5 * t).min(PI))
            }
            Behaviour::Walking => {
                ((0.08 * ramp + 0.42 * t).min(3.5), (0.08 * ramp + 0.28 * t).min(2.5), (0.25 * t).min(1.2))
            }
            Behaviour::Turning | Behaviour::Driving => {
                let scale = if self == Behaviour::Turning { 1.15 } else { 1.10 };
                let (start, linear, square, limit) = VEHICLE;
                let along = start * ramp + linear * t + 0.5 * square * t * t;
                ((scale * along).min(limit * scale), (0.15 * ramp + 1.25 * t).min(3.8), (0.28 * t).min(0.80))
            }
        }
    }
}
