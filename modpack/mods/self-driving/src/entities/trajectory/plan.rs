//! What comes out of the evaluation.
use super::Trajectory;
use super::score::Score;
use crate::entities::world::World;
use alloc::vec::Vec;

pub mod violation {
    pub const EMPTY: u32 = 1;
    pub const STATIC: u32 = 2;
    pub const DYNAMIC: u32 = 4;
    pub const TRACKING: u32 = 8;
}

/// What the car would come close to or hit. Times are None without a collision.
#[derive(Clone, Debug)]
pub struct Report {
    pub violations: u32,
    pub static_gap: f32,
    pub traffic_gap: f32,
    /// With the forecast's spread added.
    pub spread_gap: f32,
    pub static_hit: Option<f32>,
    pub traffic_hit: Option<f32>,
    pub hit_handle: i32,
    pub hit_person: bool,
    pub brake_margin: f32,
    /// How much further from the lane it gets than it started.
    pub lane_drift: f32,
    /// People it probably runs into.
    pub people_hit: u32,
    /// It probably hits a vehicle or player.
    pub blocked: bool,
}

impl Default for Report {
    fn default() -> Self {
        Report {
            violations: 0,
            static_gap: 1e6,
            traffic_gap: 1e6,
            spread_gap: 1e6,
            static_hit: None,
            traffic_hit: None,
            hit_handle: -1,
            hit_person: false,
            brake_margin: 1e6,
            lane_drift: 0.0,
            people_hit: 0,
            blocked: false,
        }
    }
}

impl Report {
    pub fn is_feasible(&self) -> bool {
        self.violations == 0
    }

    pub fn first_hit(&self) -> f32 {
        self.static_hit.unwrap_or(1e6).min(self.traffic_hit.unwrap_or(1e6))
    }
}

#[derive(Clone, Debug, Default)]
pub struct Candidate {
    pub trajectory: Trajectory,
    pub report: Report,
    pub score: Score,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Direction {
    #[default]
    Forward,
    Reverse,
}

#[derive(Clone, Debug, Default)]
pub struct Plan {
    pub ms: u32,
    pub candidates: Vec<Candidate>,
    /// The best one, even if it is not feasible.
    pub selected: Option<usize>,
    pub direction: Direction,
    /// Zero leaves the trajectory's own speeds in charge.
    pub speed_cap: f32,
    /// Pedal floor while pushing something out of the way.
    pub min_throttle: f32,
}

impl Plan {
    /// Without a chosen trajectory the car brakes.
    pub fn brake(world: &World) -> Plan {
        Plan { ms: world.ms, ..Plan::default() }
    }

    pub fn best(&self) -> Option<&Candidate> {
        self.candidates.get(self.selected?)
    }

    /// What the car may drive.
    pub fn chosen(&self) -> Option<&Candidate> {
        self.best().filter(|c| c.report.is_feasible())
    }
}
