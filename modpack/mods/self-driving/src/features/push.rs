//! Last resort for a jam: short legs forward and back at full lock, straight through vehicles if need be, but never
//! through a person or a player's vehicle.
use crate::entities::surroundings::Surroundings;
use crate::entities::trajectory::evaluate::evaluate;
use crate::entities::trajectory::leg::Leg;
use crate::entities::trajectory::plan::{Direction, Plan};
use crate::entities::trajectory::{Settings, Situation, Trajectory};
use crate::shared::math::{Float, Vec2, wrap_angle};

const CRUISE: f32 = 3.2;
const LEG: f32 = 2.5;

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Push {
    pub since: u32,
    pub start: Vec2,
    pub legs: u32,
    pub reverse: bool,
    /// Which way the first leg turned the nose, positive to the left. Kept for the rest.
    side: f32,
    /// Steering of this leg, in thirds of the lock.
    turn: Option<i32>,
}

impl Push {
    pub fn new(since: u32, start: Vec2) -> Push {
        Push { since, start, legs: 0, reverse: false, side: 0.0, turn: None }
    }

    /// The next leg, the other way.
    pub fn next(&self, since: u32, start: Vec2) -> Push {
        Push { since, start, legs: self.legs + 1, turn: None, reverse: !self.reverse, ..*self }
    }

    pub fn turn_back(&mut self) {
        self.reverse = !self.reverse;
        self.turn = None;
    }

    fn drive(&self, now: Situation, turn: i32, steer_rate: f32) -> Trajectory {
        let mut leg = Leg::new(&now.world.ego, now.physics, self.reverse, CRUISE, steer_rate, turn);
        let steer = now.physics.steering_lock as f32 * turn as f32 / 3.0;
        let gear = if self.reverse { -1.0 } else { 1.0 };
        for _ in 0..80 {
            // Brake to a place, not to a clock that restarts with every plan.
            let left = (LEG - leg.distance).max(0.0);
            let stop = left <= 0.025;
            let speed = gear * CRUISE.min((8.0 * left).sqrt());
            let accel = gear * (gear * ((speed - leg.speed()) * 2.2)).clamp(-5.0, 3.0);
            leg.drive(steer, (!stop).then_some(accel));
            if stop && leg.has_stopped() {
                break;
            }
        }
        leg.finish()
    }

    pub fn plan(&mut self, now: Situation, settings: &Settings, surroundings: &Surroundings) -> Plan {
        let world = now.world;
        let settings = Settings {
            reject_forecast_hits: false,
            reject_parked_hits: false,
            reject_people_hits: true,
            person_margin: settings.person_margin.max(0.0),
            desired_speed: CRUISE,
            progress_weight: 0.0,
            lane_weight: 0.0,
            oncoming_weight: 0.0,
            ..settings.clone()
        };
        let legs = [0, 1, -1, 2, -2, 3, -3].map(|turn| self.drive(now, turn, settings.steer_rate));
        let mut plan = evaluate(world, now.actors, legs.into(), &settings);
        plan.direction = if self.reverse { Direction::Reverse } else { Direction::Forward };
        plan.speed_cap = CRUISE;
        plan.min_throttle = (0.4 + 0.4e-3 * (world.ms - self.since) as f32).min(1.0);
        plan.selected = None;
        let (mut best, mut turned) = (1e6, 0.0);
        for (i, c) in plan.candidates.iter_mut().enumerate().filter(|(_, c)| c.report.is_feasible()) {
            let end = c.trajectory.end();
            let rotation = wrap_angle(end.heading - world.ego.motion.pose.heading);
            let changes = self.turn.is_some_and(|turn| turn != c.trajectory.id.variant);
            c.score.total = c.score.traffic + c.score.scenery
                - 0.65 * surroundings.open_road(end.position, end.heading)
                - 6.0 * self.side * rotation
                + if changes { 4.0 } else { 0.0 };
            if c.score.total < best {
                best = c.score.total;
                turned = rotation;
                plan.selected = Some(i);
            }
        }
        if let Some(c) = plan.best() {
            self.turn = Some(c.trajectory.id.variant);
            if self.side == 0.0 && turned.abs() > 0.02 {
                self.side = turned.signum();
            }
        }
        plan
    }
}
