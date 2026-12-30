//! One leg of a push or manoeuvre, driven with the car model and the follower's pedals. It includes its braking, also
//! when it is planned again halfway.
use super::path::{Family, PathId};
use super::{Profile, Sample, Trajectory};
use crate::entities::vehicle::Vehicle;
use crate::entities::vehicle::pedals::Request;
use crate::entities::vehicle::physics::{AxleState, Controls, Physics};
use crate::shared::math::{Vec2, Vec3, grade_of, heading_dir, vec2};

pub const STEP: f32 = 0.05;

pub struct Leg<'a> {
    physics: &'a Physics,
    start: Vec3,
    forward: Vec2,
    grade: f32,
    reverse: bool,
    steer_rate: f32,
    pub state: AxleState,
    pub steer: f32,
    pub distance: f32,
    out: Trajectory,
}

impl<'a> Leg<'a> {
    pub fn new(
        ego: &Vehicle, physics: &'a Physics, reverse: bool, cruise: f32, steer_rate: f32, variant: i32,
    ) -> Leg<'a> {
        let pose = &ego.motion.pose;
        let lock = physics.steering_lock as f32;
        let state = AxleState::of(ego);
        let steer = ego.steer.clamp(-lock, lock);
        let id = PathId { family: Family::Avoid, variant };
        let profile = if reverse { Profile::ReverseEscape } else { Profile::Slow };
        let mut out = Trajectory::new(id, profile, if reverse { -cruise } else { cruise });
        out.samples.push(Sample {
            position: pose.position,
            heading: pose.heading,
            speed: state.speed as f32,
            steer,
            ..Sample::default()
        });
        let grade = grade_of(pose.forward.z.clamp(-0.33, 0.33));
        let (start, forward) = (pose.position, heading_dir(pose.heading));
        Leg { physics, start, forward, grade, reverse, steer_rate, state, steer, distance: 0.0, out }
    }

    pub fn speed(&self) -> f32 {
        self.state.speed as f32
    }

    pub fn position(&self) -> Vec2 {
        vec2(self.state.x as f32, self.state.y as f32)
    }

    /// Turn the wheels towards `steer`, then stop or accelerate.
    pub fn drive(&mut self, steer: f32, accel: Option<f32>) {
        let turn = self.steer_rate * STEP;
        self.steer += (steer - self.steer).clamp(-turn, turn);
        let before = self.speed();
        let grade = self.grade * heading_dir(self.state.heading as f32).dot(self.forward);
        let accel = accel.ok_or(-before / STEP);
        let request = Request {
            reverse: self.reverse,
            stop: accel.is_err(),
            accel: accel.unwrap_or_else(|stop| stop),
            ..Request::default()
        };
        let pedals = request.pedals(&self.state, self.physics, grade, STEP);
        let controls = Controls {
            steer: self.steer.into(),
            gas: pedals.gas.into(),
            brake: pedals.brake.into(),
            grade: grade.into(),
            handbrake: pedals.handbrake,
            steering_cut: false,
        };
        let from = self.position();
        self.state = self.physics.simulate(&self.state, &controls, STEP.into());
        let a = &self.state;
        let heading = a.heading as f32;
        let p = self.position();
        let moved = (p - from).dot(heading_dir(heading));
        self.distance += if self.reverse { -moved } else { moved }.max(0.0);
        self.out.skidding_steps += u32::from(a.is_skidding());
        let z = self.start.z + self.grade * (p - self.start.xy()).dot(self.forward);
        self.out.samples.push(Sample {
            time: self.steps() as f32 * STEP,
            position: p.at_height(z),
            heading,
            speed: self.speed(),
            accel: (self.speed() - before) / STEP,
            curvature: a.curvature(0.4).unwrap_or(0.0),
            steer: self.steer,
            gas: pedals.gas,
            brake: pedals.brake,
            distance: self.distance,
        });
    }

    /// Taken so far, counting the start.
    fn steps(&self) -> usize {
        self.out.samples.len()
    }

    /// Whether it stands at the end of the leg, not still at the start.
    pub fn has_stopped(&self) -> bool {
        self.state.speed.abs() < 0.05 && self.steps() > 4
    }

    pub fn finish(self) -> Trajectory {
        self.out
    }
}
