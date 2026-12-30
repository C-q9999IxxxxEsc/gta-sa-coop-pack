//! Follows a way that was found.
use super::search::{Gear, STEP, Way, Waypoint};
use crate::entities::trajectory::leg::Leg;
use crate::entities::trajectory::{Situation, Trajectory};
use crate::entities::vehicle::Vehicle;
use crate::entities::vehicle::physics::Physics;
use crate::shared::math::{Float, Vec2, atan, cos, heading_dir, wrap_angle};
use alloc::vec::Vec;

pub const SPEED: f32 = 6.0;
const BRAKE: f32 = 6.0;
/// Of a rollout: 3 s.
const STEPS: usize = 60;
/// Further off the way than this, it has to search again.
const LOST: f32 = 1.0;
const LOST_TURN: f32 = 0.5;

pub struct Drive {
    /// In world coordinates.
    points: Vec<Waypoint>,
    /// The point the car drives to.
    next: usize,
    pub climbs: bool,
    /// Travel the throttle asked for and the car did not make.
    pub missed: f32,
    pub blocked_since: Option<u32>,
}

pub enum Progress {
    OnTheWay,
    Arrived,
    Lost,
}

/// Where the car is beside an arc that ends at a point.
struct Tracking {
    /// To the point, along its heading in the driving direction.
    left: f32,
    /// Off the arc, positive to the right.
    side: f32,
    /// The car's heading minus the arc's.
    turn: f32,
}

fn rear_axle(origin: Vec2, heading: f32, axle: f32) -> Vec2 {
    origin + heading_dir(heading) * axle
}

impl Tracking {
    fn new(to: &Waypoint, car: Vec2, heading: f32, axle: f32) -> Tracking {
        let forward = heading_dir(to.heading);
        let d = rear_axle(car, heading, axle) - rear_axle(to.position, to.heading, axle);
        let back = d.dot(forward);
        let k = to.curvature;
        // The arc bends left of its tangent.
        let bow = if k.abs() > 1e-5 { (1.0 - cos(k * back)) / k } else { 0.0 };
        Tracking {
            left: -to.gear.sign() * back,
            side: d.dot(forward.right()) + bow,
            turn: wrap_angle(heading - to.heading - k * back),
        }
    }
}

impl Drive {
    pub fn new(way: Way, origin: Vec2) -> Drive {
        let points = way.points.into_iter().map(|p| Waypoint { position: p.position + origin, ..p }).collect();
        Drive { points, next: 1, climbs: way.climbs, missed: 0.0, blocked_since: None }
    }

    pub fn gear(&self) -> Gear {
        self.points[self.next].gear
    }

    /// The last point before the car changes gear, and whether the way ends there.
    fn leg_end(&self) -> (usize, bool) {
        let leg = self.points[self.next..].iter().take_while(|p| p.gear == self.gear()).count();
        let end = self.next + leg - 1;
        (end, end + 1 == self.points.len())
    }

    /// Pass the points behind the car.
    pub fn advance(&mut self, ego: &Vehicle, physics: &Physics) -> Progress {
        let speed = ego.motion.forward_speed();
        while self.next < self.points.len() {
            let (end, last) = self.leg_end();
            let to = &self.points[self.next];
            let t = Tracking::new(to, ego.position().xy(), ego.motion.pose.heading, physics.rear_axle as f32);
            let passed = if self.next < end {
                t.left <= 0.0
            } else if last {
                t.left <= 1.0
            } else {
                t.left <= 0.3 && speed.abs() < 0.3
            };
            if !passed {
                let lost = t.side.abs() >= LOST || t.turn.abs() >= LOST_TURN;
                return if lost { Progress::Lost } else { Progress::OnTheWay };
            }
            self.next += 1;
        }
        Progress::Arrived
    }

    /// Drive on along this leg with the car model and stop at its end, or after `limit` metres.
    pub fn rollout(&self, now: Situation, steer_rate: f32, limit: f32) -> Trajectory {
        let physics = now.physics;
        let (lock, axle) = (physics.steering_lock as f32, physics.rear_axle as f32);
        let gear = self.gear().sign();
        let (end, last) = self.leg_end();
        let mut leg = Leg::new(&now.world.ego, physics, self.gear() == Gear::Reverse, SPEED, steer_rate, 0);
        let mut next = self.next;
        for _ in 0..STEPS {
            let track = |to: &Waypoint| Tracking::new(to, leg.position(), leg.state.heading as f32, axle);
            let mut to = self.points[next];
            let mut t = track(&to);
            while next < end && t.left <= 0.0 {
                next += 1;
                to = self.points[next];
                t = track(&to);
            }
            if last && next == end && t.left <= 0.0 {
                to.curvature = 0.0; // straight on beyond the way
                t = track(&to);
            }
            // Behind the last point comes free road, so there is no need to stop on it.
            let on_leg = if last { 1e6 } else { t.left.max(0.0) + STEP * (end - next) as f32 };
            let left = on_leg.min(limit - leg.distance);
            let wanted = atan(to.curvature * physics.wheelbase as f32) + 0.35 * t.side - gear * (1.1 * t.turn);
            let wanted = wanted.clamp(-lock, lock);
            let turn = steer_rate * crate::entities::trajectory::leg::STEP;
            let steer = leg.steer + (wanted - leg.steer).clamp(-turn, turn);
            // Turn the wheels before moving off, or the car runs wide of the arc.
            let speed = leg.speed();
            let top = if (wanted - steer).abs() > 0.1 && speed.abs() < 1.0 { 0.2 } else { SPEED };
            let stop = left <= 0.05;
            let target = gear * top.min((2.0 * BRAKE * left).sqrt());
            leg.drive(wanted, (!stop).then(|| ((target - speed) * 6.0).clamp(-8.0, 8.0)));
            if stop && leg.has_stopped() {
                break;
            }
        }
        leg.finish()
    }
}
