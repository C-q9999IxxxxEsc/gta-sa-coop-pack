//! One planned way out of a place the car cannot leave forwards, or round to the route behind it. The search runs while
//! the car stands. The way is then driven to its end; every plan only checks it against traffic and new scenery.
mod drive;
mod problem;
pub mod search;

use crate::entities::scenery::memory::SceneryMemory;
use crate::entities::scenery::{CLIMB, STEP};
use crate::entities::trajectory::evaluate::evaluate;
use crate::entities::trajectory::plan::{Direction, Plan, Report, violation};
use crate::entities::trajectory::{Settings, Situation};
use crate::entities::vehicle::Motion;
use crate::shared::math::Vec2;
use crate::shared::task::Task;
use alloc::vec;
use core::sync::atomic::AtomicBool;
use drive::{Drive, Progress};
use search::{Gear, Problem, Way};

/// Keep this much to whatever blocks the way.
const KEEP_CLEAR: f32 = 0.5;
/// Milliseconds. Most searches are done by the next plan.
const REPLAY_SEARCH: u32 = 100;
const FIXED_BLOCK: u32 = 300;
const TRAFFIC_BLOCK: u32 = 4000;
/// GTA drivers stop for a car they would reach in about a second.
const GO_ON: f32 = 1.0;
const MAX_SEARCHES: u32 = 4;

/// Where the search runs.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Search {
    /// At once, and then waits a fixed time. A replay gives the same result every time.
    #[default]
    Inline,
    Worker,
}

#[derive(Clone, Copy)]
pub struct Source<'a> {
    pub scenery: &'a SceneryMemory,
    pub search: Search,
}

enum Job {
    Done(Option<Way>),
    Running(Task<Option<Way>>),
}

impl Job {
    /// `climb` allows a way over a step, if there is no other.
    fn start(problem: Problem, climb: bool, search: Search) -> Job {
        let run = move |cancel: &AtomicBool| {
            problem.solve(cancel).or_else(|| if climb { problem.solve_climbing(cancel) } else { None })
        };
        match search {
            Search::Inline => Job::Done(run(&AtomicBool::new(false))),
            Search::Worker => Task::spawn(run).map_or(Job::Done(None), Job::Running),
        }
    }

    /// None while it runs.
    fn result(&mut self) -> Option<Option<Way>> {
        match self {
            Job::Done(way) => Some(way.take()),
            Job::Running(task) => task.result(),
        }
    }
}

enum State {
    Stopping,
    Searching { job: Job, since: u32, at: Vec2 },
    Driving(Drive),
}

pub struct Manoeuvre {
    state: State,
    target: Vec2,
    last: u32,
    /// Without driving a way to its end.
    searches: u32,
    /// A way over a step has held the car.
    snagged: bool,
}

pub enum Outcome {
    /// Drive this, or brake if it chose nothing.
    Continue(Plan),
    /// The car is on the lane, or the target changed.
    Finished,
    /// There is no way.
    Failed,
}

impl Manoeuvre {
    pub fn new(now: Situation) -> Manoeuvre {
        let world = now.world;
        Manoeuvre { state: State::Stopping, target: world.road.target, last: world.ms, searches: 0, snagged: false }
    }

    pub fn is_driving(&self) -> bool {
        matches!(self.state, State::Driving(_))
    }

    fn search(&mut self, now: Situation, source: Source, blocked: Option<Gear>) {
        self.searches += 1;
        let problem = Problem::new(now.world, source.scenery, now.physics, blocked);
        self.state = State::Searching {
            job: Job::start(problem, !self.snagged, source.search),
            since: now.world.ms,
            at: now.world.ego.position().xy(),
        };
    }

    /// Anything that spoils the way means one new search from here, not another way of driving.
    fn search_again(&mut self, now: Situation, source: Source, blocked: Option<Gear>) -> Outcome {
        if self.searches >= MAX_SEARCHES {
            return Outcome::Failed;
        }
        if now.world.ego.motion.speed() > 0.3 {
            self.state = State::Stopping;
        } else {
            self.search(now, source, blocked);
        }
        Outcome::Continue(Plan::brake(now.world))
    }

    pub fn plan(&mut self, now: Situation, settings: &Settings, source: Source) -> Outcome {
        let world = now.world;
        let ego = &world.ego;
        let speed = ego.motion.speed();
        let elapsed = world.ms.wrapping_sub(self.last);
        self.last = world.ms;
        let wait = || Outcome::Continue(Plan::brake(world));
        if (world.road.target - self.target).length() > 15.0 || elapsed > 2000 {
            return Outcome::Finished;
        }
        if matches!(self.state, State::Stopping) {
            if speed > 0.3 {
                return wait();
            }
            self.search(now, source, None);
        }
        if let State::Searching { job, since, at } = &mut self.state {
            if source.search == Search::Inline && world.ms - *since < REPLAY_SEARCH {
                return wait();
            }
            let Some(way) = job.result() else { return wait() };
            let at = *at;
            if (ego.position().xy() - at).length() > 1.0 {
                self.state = State::Stopping; // pushed away meanwhile
                return wait();
            }
            let Some(way) = way.filter(|way| way.points.len() >= 2) else { return Outcome::Failed };
            self.state = State::Driving(Drive::new(way, at));
        }
        let State::Driving(drive) = &mut self.state else { return wait() };

        match drive.advance(ego, now.physics) {
            Progress::Arrived => return Outcome::Finished,
            Progress::Lost => return self.search_again(now, source, None),
            Progress::OnTheWay => {}
        }
        // Something the boxes do not show holds the car.
        let gear = drive.gear();
        if speed > 1.0 || gear.sign() * ego.gas < 0.2 {
            drive.missed = 0.0;
        } else {
            drive.missed += (1.5 * ego.gas.abs() - speed).max(0.0) * (elapsed as f32 * 0.001).min(0.25);
        }
        if drive.missed > 1.2 {
            self.snagged |= drive.climbs;
            return self.search_again(now, source, Some(gear));
        }
        let (plan, fixed) = check(drive, now, settings);
        if let Some(plan) = plan {
            drive.blocked_since = None;
            return Outcome::Continue(plan);
        }
        let since = *drive.blocked_since.get_or_insert(world.ms);
        if world.ms - since > if fixed { FIXED_BLOCK } else { TRAFFIC_BLOCK } {
            return self.search_again(now, source, None);
        }
        wait()
    }
}

/// How to go on now, if the car can. Otherwise, whether whatever is in the way stays there.
fn check(drive: &Drive, now: Situation, settings: &Settings) -> (Option<Plan>, bool) {
    let settings = Settings {
        reject_parked_hits: true,
        reject_scenery_hits: true,
        // Slow enough to stop for anyone who steps closer.
        person_margin: settings.person_margin.clamp(0.0, 0.2),
        hard_person_spread: settings.hard_person_spread * 0.25,
        vehicle_margin: settings.vehicle_margin.min(0.1),
        // The search kept more. The rest is for following the way.
        static_margin: 0.05,
        climb: if drive.climbs { CLIMB } else { STEP },
        progress_weight: 0.0,
        lane_weight: 0.0,
        oncoming_weight: 0.0,
        desired_speed: drive::SPEED,
        ..settings.clone()
    };
    let evaluate = |limit: f32, yields: bool| {
        let settings = Settings { reject_forecast_hits: yields, reject_people_hits: yields, ..settings.clone() };
        let leg = drive.rollout(now, settings.steer_rate, limit);
        let direction = if drive.gear() == Gear::Reverse { Direction::Reverse } else { Direction::Forward };
        Plan { direction, ..evaluate(now.world, now.actors, vec![leg], &settings) }
    };
    let report = |plan: &Plan| plan.candidates[0].report.clone();
    let whole = evaluate(1e6, true);
    let way = report(&whole);
    if way.is_feasible() {
        return (Some(whole), false);
    }
    // Scenery, or someone who stands there and may be waiting for us in turn.
    let stands = |handle: i32, motion: &Motion| handle == way.hit_handle && motion.speed() < 0.3;
    let fixed = way.violations & violation::STATIC != 0
        || if way.hit_person {
            now.world.pedestrians.iter().any(|p| stands(p.handle, &p.motion))
        } else {
            now.world.vehicles.iter().any(|v| stands(v.handle, &v.motion))
        };
    let staying = report(&evaluate(0.0, true));
    if staying.is_feasible() {
        return (as_far_as_safe(&whole, &way, evaluate), fixed);
    }
    if let Some(hit) = staying.traffic_hit.filter(|_| !fixed) {
        // Already in someone's way: unless they reach us sooner, clearing the road is no worse than standing in it.
        let on = evaluate(1e6, false);
        let go = report(&on);
        if go.is_feasible() && go.people_hit == 0 && go.traffic_hit.is_none_or(|at| at >= GO_ON.min(hit)) {
            return (Some(on), fixed);
        }
    }
    (None, fixed)
}

/// Go as far as it stays safe to stand.
fn as_far_as_safe(whole: &Plan, way: &Report, evaluate: impl Fn(f32, bool) -> Plan) -> Option<Plan> {
    let hit = way.first_hit();
    let mut before = whole.candidates[0].trajectory.samples.iter().filter(|s| s.time < hit);
    let (mut safe, mut bad) = (0.0, before.next_back().map_or(0.0, |s| s.distance));
    let mut best = None;
    for _ in 0..4 {
        if bad - safe <= 0.3 {
            break;
        }
        let middle = 0.5 * (safe + bad);
        let shorter = evaluate(middle, true);
        if shorter.candidates[0].report.is_feasible() {
            safe = middle;
            best = Some(shorter);
        } else {
            bad = middle;
        }
    }
    best.filter(|_| safe > KEEP_CLEAR)
}
