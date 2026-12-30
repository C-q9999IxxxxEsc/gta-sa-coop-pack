//! Lines the car could drive, how it would drive them, and what that would cost.
pub mod evaluate;
pub mod generate;
pub mod lattice;
pub mod leg;
pub mod path;
pub mod plan;
pub mod rollout;
pub mod score;
pub mod spline;
pub mod steering;

use crate::entities::traffic::forecast::Actor;
use crate::entities::vehicle::physics::Physics;
use crate::entities::world::World;
use crate::shared::math::{Lerp, Vec3, bracket, heading_dir, lerp_angle};
use alloc::vec::Vec;
use path::PathId;

/// Everything a plan is made for.
#[derive(Clone, Copy)]
pub struct Situation<'a> {
    pub world: &'a World,
    pub actors: &'a [Actor],
    pub physics: &'a Physics,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Profile {
    #[default]
    Cruise,
    Moderate,
    Slow,
    Follow,
    ComfortStop,
    EmergencyStop,
    PreviousTail,
    ReverseEscape,
}

impl Profile {
    pub fn is_stop(self) -> bool {
        matches!(self, Profile::ComfortStop | Profile::EmergencyStop)
    }
}

/// The shipped tuning; app/settings.rs maps the INI onto it. Metres and seconds.
#[derive(Clone, Debug, PartialEq)]
pub struct Settings {
    pub horizon: f32,
    pub step: f32,
    pub desired_speed: f32,

    /// Share of the car's grip to use in bends. The rest is for braking and corrections.
    pub cornering_grip: f32,
    pub comfort_brake: f32,
    /// When above the bend's braking envelope.
    pub corner_brake: f32,
    pub emergency_brake: f32,
    pub max_accel: f32,
    pub steer_rate: f32,
    pub follow_gap: f32,

    pub static_margin: f32,
    /// The car drives over anything this low.
    pub climb: f32,
    pub vehicle_margin: f32,
    pub person_margin: f32,
    /// Share of the forecast's spread that counts for the hard checks.
    pub hard_spread: f32,
    pub hard_person_spread: f32,
    /// Peak error; collisions use the poses of the rollout itself.
    pub max_tracking_error: f32,
    pub reject_tracking_error: bool,
    pub reject_forecast_hits: bool,
    pub reject_parked_hits: bool,
    /// People, and players' vehicles.
    pub reject_people_hits: bool,
    pub reject_scenery_hits: bool,
    /// Manoeuvres that reverse.
    pub allow_reverse: bool,

    pub static_buffer: f32,
    pub traffic_buffer: f32,

    pub progress_weight: f32,
    pub speed_weight: f32,
    /// For ending the rollout stopped, fading out by 8 m/s.
    pub stuck_weight: f32,
    pub lane_weight: f32,
    pub oncoming_weight: f32,
    pub comfort_weight: f32,
    /// Per squared metre of peak error up to the limit.
    pub tracking_weight: f32,
    pub skid_weight: f32,
    pub static_weight: f32,
    pub traffic_weight: f32,
    pub tail_penalty: f32,
    /// Of each actor hit, rising with the impact speed.
    pub contact_penalty: f32,
}

impl Default for Settings {
    fn default() -> Self {
        Settings {
            horizon: 1.85,
            step: 0.10,
            desired_speed: 25.0,
            cornering_grip: 0.70,
            comfort_brake: 9.5,
            corner_brake: 12.0,
            emergency_brake: 14.0,
            max_accel: 9.0,
            steer_rate: 4.2,
            follow_gap: 1.5,
            static_margin: 0.20,
            climb: crate::entities::scenery::STEP,
            vehicle_margin: 0.15,
            person_margin: 0.40,
            hard_spread: 0.20,
            hard_person_spread: 1.0,
            max_tracking_error: 3.0,
            reject_tracking_error: true,
            reject_forecast_hits: false,
            reject_parked_hits: false,
            reject_people_hits: false,
            reject_scenery_hits: true,
            allow_reverse: true,
            static_buffer: 0.85,
            traffic_buffer: 0.55,
            progress_weight: 12.0,
            speed_weight: 4.0,
            stuck_weight: 1.5,
            lane_weight: 0.25,
            oncoming_weight: 3.0,
            comfort_weight: 0.025,
            tracking_weight: 0.10,
            skid_weight: 3.0,
            static_weight: 1.0,
            traffic_weight: 4.5,
            tail_penalty: 0.03,
            contact_penalty: 8.0,
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Sample {
    pub time: f32,
    /// Of the model origin.
    pub position: Vec3,
    pub heading: f32,
    /// Signed.
    pub speed: f32,
    pub accel: f32,
    pub curvature: f32,
    pub steer: f32,
    pub gas: f32,
    pub brake: f32,
    pub distance: f32,
}

impl Lerp for Sample {
    fn lerp(self, to: Sample, f: f32) -> Sample {
        Sample {
            time: self.time.lerp(to.time, f),
            position: self.position.lerp(to.position, f),
            heading: lerp_angle(self.heading, to.heading, f),
            speed: self.speed.lerp(to.speed, f),
            accel: self.accel.lerp(to.accel, f),
            curvature: self.curvature.lerp(to.curvature, f),
            steer: self.steer.lerp(to.steer, f),
            gas: self.gas.lerp(to.gas, f),
            brake: self.brake.lerp(to.brake, f),
            distance: self.distance.lerp(to.distance, f),
        }
    }
}

#[derive(Clone, Debug, Default)]
pub struct Trajectory {
    pub id: PathId,
    pub profile: Profile,
    /// How far it leaves the lane, positive to the right.
    pub offset: f32,
    pub target_speed: f32,
    /// Peak distance from the path.
    pub tracking_error: f32,
    pub skidding_steps: u32,
    /// Path left beyond the end, large if it goes on.
    pub clear: f32,
    pub samples: Vec<Sample>,
}

impl Trajectory {
    pub fn new(id: PathId, profile: Profile, target_speed: f32) -> Trajectory {
        Trajectory { id, profile, target_speed, clear: 1e6, ..Trajectory::default() }
    }

    pub fn end(&self) -> Sample {
        self.samples.last().copied().unwrap_or_default()
    }

    /// Holds the first and last samples outside.
    pub fn at(&self, time: f32) -> Sample {
        let first = self.samples.first().copied().unwrap_or_default();
        if time <= first.time {
            return first;
        }
        if time >= self.end().time {
            return self.end();
        }
        bracket(&self.samples, time, |s| s.time).map_or(first, |(a, b, f)| Sample { time, ..a.lerp(*b, f) })
    }

    /// Goes straight on at the end.
    pub fn extended(&self, time: f32) -> Sample {
        let end = self.end();
        if time < end.time {
            return self.at(time);
        }
        let extra = time - end.time;
        let forward = heading_dir(end.heading);
        let position = Vec3 {
            x: end.position.x + forward.x * end.speed * extra,
            y: end.position.y + forward.y * end.speed * extra,
            ..end.position
        };
        Sample {
            time,
            position,
            heading: end.heading,
            speed: end.speed,
            distance: end.distance + end.speed.max(0.0) * extra,
            brake: if end.speed > 0.0 { 0.0 } else { 1.0 },
            ..Sample::default()
        }
    }
}
