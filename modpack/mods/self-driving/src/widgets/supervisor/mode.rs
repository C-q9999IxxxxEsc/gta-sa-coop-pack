use crate::entities::surroundings::Senses;
use crate::entities::trajectory::plan::Plan;
use crate::entities::world::World;
use crate::shared::math::{dir_heading, wrap_angle};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Pace {
    #[default]
    Cruise,
    Crawl,
}

/// Whether cruising works.
#[derive(Clone, Copy, Debug, Default)]
pub struct Cruising {
    /// The longest way that does not end in a stop.
    pub reach: f32,
    /// Degrees between the car and the route.
    pub heading_error: f32,
}

pub fn heading_error(world: &World) -> f32 {
    let [a, b, ..] = &world.road.nodes[..] else { return 0.0 };
    wrap_angle(dir_heading(b.position.xy() - a.position.xy()) - world.ego.motion.pose.heading) * 57.29578
}

impl Cruising {
    pub fn diagnose(world: &World, plan: &Plan) -> Cruising {
        let feasible = plan.candidates.iter().filter(|c| c.report.is_feasible() && !c.trajectory.profile.is_stop());
        let moving = feasible.map(|c| c.trajectory.end()).filter(|end| end.speed > 0.25);
        Cruising { reach: moving.fold(0.0, |reach, end| reach.max(end.distance)), heading_error: heading_error(world) }
    }

    fn is_viable(&self) -> bool {
        self.reach > 12.0
    }

    pub fn is_open(&self) -> bool {
        self.is_viable() && self.heading_error.abs() < 25.0
    }
}

/// Cruise or crawl, and whether something holds the car.
#[derive(Clone, Copy, Debug, Default)]
pub struct Arbiter {
    pub pace: Pace,
    /// Distance the car should have moved but did not.
    missed: f32,
}

impl Arbiter {
    pub fn update(&mut self, senses: &Senses, cruising: &Cruising) -> Pace {
        // Cautious: ordinary acceleration past 1.5 m/s repays the deficit before a clean launch can become a snag.
        let expected = 1.5 * senses.throttle.abs().clamp(0.0, 1.0);
        if senses.speed > 1.5 {
            self.missed = 0.0;
        } else if senses.throttle > 0.25 && expected > senses.speed {
            self.missed += (expected - senses.speed) * senses.elapsed;
        }
        let crawl = match self.pace {
            Pace::Crawl => !(senses.clear_ahead > 18.0 && cruising.is_open()),
            Pace::Cruise => senses.speed < 5.0 && (!cruising.is_viable() || senses.clear_ahead < 12.0),
        };
        self.pace = if crawl { Pace::Crawl } else { Pace::Cruise };
        self.pace
    }

    /// The car pushes without moving.
    pub fn is_held(&self) -> bool {
        self.missed > 0.8
    }
}
