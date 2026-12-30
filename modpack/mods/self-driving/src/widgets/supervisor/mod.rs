//! Picks what the car does: drive along the route, crawl, push, or a planned manoeuvre.
mod jam;
pub mod mode;

use crate::entities::scenery::memory::SceneryMemory;
use crate::entities::surroundings::{Senses, Surroundings, WaysOut};
use crate::entities::traffic::tracker::Tracker;
use crate::entities::trajectory::plan::{Plan, violation};
use crate::entities::trajectory::{Settings, Situation, path};
use crate::entities::vehicle::Vehicle;
use crate::entities::vehicle::physics::Physics;
use crate::entities::world::World;
use crate::features::manoeuvre::{Manoeuvre, Outcome, Search, Source};
use crate::features::{crawl, cruise};
use crate::shared::math::{Vec2, heading_dir};
use jam::Jam;
use mode::{Arbiter, Cruising, Pace};

/// Enough room to count as a way forward.
const WAY_OUT: f32 = 2.5;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mode {
    Cruise,
    Crawl,
    Manoeuvre,
}

/// Where and when no manoeuvre was found, to try again later or elsewhere.
struct Hopeless {
    at: Vec2,
    since: u32,
}

/// One control tick.
struct Moment {
    senses: Senses,
    /// The car may reverse or leave the route.
    may_manoeuvre: bool,
    /// Only looked for while it stands.
    ways_out: WaysOut,
}

/// One for each ride, shared by live driving and the simulator.
#[derive(Default)]
pub struct Supervisor {
    arbiter: Arbiter,
    manoeuvre: Option<Manoeuvre>,
    tracker: Tracker,
    surroundings: Surroundings,
    last_tick: Option<u32>,
    cruising: Cruising,
    /// Where cruising last did not work.
    failed_probe: Option<Vec2>,
    jam: Jam,
    hopeless: Option<Hopeless>,
    /// Since when the route has been behind the car.
    away_since: Option<u32>,
}

#[derive(Clone, Copy)]
pub struct Tuning<'a> {
    pub paths: &'a path::Settings,
    pub driving: &'a Settings,
}

/// The route leads away behind the car, here and over the next metres. A sharp bend does not.
fn is_route_behind(world: &World) -> bool {
    let Some(matched) = world.road.matched.filter(|m| m.distance <= 30.0) else { return false };
    let forward = heading_dir(world.ego.motion.pose.heading);
    let links = || world.road.nodes.windows(2).map(|pair| pair[1].position.xy() - pair[0].position.xy());
    let Some(first) = links().next() else { return false };
    let mut ahead = -matched.fraction * first.length();
    for along in links() {
        if ahead >= 15.0 {
            break;
        }
        let length = along.length();
        if forward.dot(along) > -0.34 * length {
            return false; // 110 degrees
        }
        ahead += length;
    }
    true
}

/// Parked vehicles do not make room, traffic does.
fn is_fixed_block(plan: &Plan, world: &World) -> bool {
    let (mut fixed, mut waiting) = (false, false);
    for c in plan.candidates.iter().filter(|c| c.trajectory.end().distance > WAY_OUT) {
        let r = &c.report;
        let traffic = r.violations & violation::DYNAMIC != 0;
        let parked = || !r.hit_person && world.vehicles.iter().any(|v| v.handle == r.hit_handle && v.is_parked());
        if r.violations & violation::STATIC != 0 || (traffic && parked()) {
            fixed = true;
        } else if traffic {
            waiting = true;
        }
    }
    fixed && !waiting
}

impl Supervisor {
    pub fn mode(&self) -> Mode {
        match (&self.manoeuvre, self.arbiter.pace) {
            (Some(_), _) => Mode::Manoeuvre,
            (None, Pace::Cruise) => Mode::Cruise,
            (None, Pace::Crawl) => Mode::Crawl,
        }
    }

    pub fn surroundings(&self) -> &Surroundings {
        &self.surroundings
    }

    pub fn is_pushing(&self) -> bool {
        self.jam.push.is_some()
    }

    /// The GPS changed the route to the same place. A manoeuvre under way still leads back to a lane.
    pub fn change_route(&mut self) {
        *self = Supervisor { manoeuvre: self.manoeuvre.take(), ..Supervisor::default() };
    }

    pub fn observe(&mut self, world: &mut World) {
        if self.last_tick.is_some_and(|last| world.ms < last) {
            *self = Supervisor::default();
        }
        self.tracker.observe(world);
        self.surroundings = Surroundings::new(world);
    }

    fn sense(&self, ego: &Vehicle, ms: u32, settings: &Settings, physics: &Physics) -> Moment {
        let elapsed = self.last_tick.map_or(0.0, |last| ((ms - last) as f32 * 0.001).min(0.25));
        let senses = self.surroundings.sense(ego, elapsed);
        let may_manoeuvre = senses.complete && settings.allow_reverse && settings.reject_scenery_hits;
        let looks = may_manoeuvre && senses.speed < 0.8 && self.manoeuvre.is_none();
        let ways_out =
            if looks { self.surroundings.ways_out(ego, physics, settings.static_margin) } else { WaysOut::default() };
        Moment { senses, may_manoeuvre, ways_out }
    }

    /// Whether to change what the car does now, with a fresh snapshot, instead of at the next regular plan.
    pub fn needs_replan(&mut self, ego: &Vehicle, ms: u32, settings: &Settings, physics: &Physics) -> bool {
        if self.last_tick.is_none_or(|last| ms < last) {
            return true;
        }
        if self.manoeuvre.is_some() {
            return false; // the next regular one is soon enough
        }
        let moment = self.sense(ego, ms, settings, physics);
        if !self.is_pushing() {
            // Preview a transition without charging this interval twice when the fresh world arrives. Never go back to
            // crawling on an old diagnosis of cruising.
            let mut next = self.arbiter;
            let cruising = if self.arbiter.pace == Pace::Cruise { self.cruising } else { Cruising::default() };
            if next.update(&moment.senses, &cruising) != self.arbiter.pace {
                return true;
            }
            self.arbiter = next;
        }
        self.last_tick = Some(ms);
        false
    }

    /// Decide on a manoeuvre while driving away from the route. A car that cannot move at all is found out later.
    fn wants_to_turn_round(&mut self, world: &World, moment: &Moment) -> bool {
        const AWAY: u32 = 100;
        /// It has to stop first.
        const FAST: f32 = 12.0;
        let senses = &moment.senses;
        if !moment.may_manoeuvre || senses.speed > FAST || !is_route_behind(world) {
            self.away_since = None;
            return false;
        }
        if self.hopeless.as_ref().is_some_and(|h| (senses.position - h.at).length() < 15.0) {
            return false;
        }
        let since = *self.away_since.get_or_insert(world.ms);
        // On the move it may be a passing glitch at a junction. Standing costs nothing to look.
        senses.speed < 0.5 || world.ms - since >= AWAY
    }

    /// None once there is no manoeuvre, or it has ended.
    fn manoeuvre(&mut self, now: Situation, settings: &Settings, source: Source) -> Option<Plan> {
        let failed = match self.manoeuvre.as_mut()?.plan(now, settings, source) {
            Outcome::Continue(plan) => return Some(plan),
            Outcome::Finished => false,
            Outcome::Failed => true,
        };
        self.manoeuvre = None;
        self.arbiter = Arbiter::default();
        self.away_since = None;
        self.hopeless = failed.then(|| Hopeless { at: now.world.ego.position().xy(), since: now.world.ms });
        None
    }

    fn push(&mut self, now: Situation, tuning: Tuning) -> Option<Plan> {
        let ms = now.world.ms;
        let push = self.jam.push.as_mut()?;
        if push.legs > 0 && push.since == ms {
            // Room made so far may be enough to drive off.
            let free = crawl::plan(now, tuning.paths, tuning.driving, &self.surroundings);
            if free.chosen().is_some_and(|c| !c.report.blocked && c.trajectory.end().distance > WAY_OUT) {
                self.jam.give_up(ms);
                return None;
            }
        }
        for _ in 0..2 {
            let plan = push.plan(now, tuning.driving, &self.surroundings);
            if plan.chosen().is_some() {
                return Some(plan);
            }
            push.turn_back();
        }
        self.jam.give_up(ms);
        None
    }

    /// Along the route, or by a turn off it if that has no way forward.
    fn cruise(&self, now: Situation, tuning: Tuning, previous: Option<&Plan>) -> Plan {
        let plan = cruise::plan(now, tuning.paths, tuning.driving, previous);
        if self.arbiter.pace == Pace::Crawl || plan.chosen().is_some_and(|c| !c.trajectory.profile.is_stop()) {
            return plan;
        }
        let turn = cruise::turn(now, tuning.paths, tuning.driving);
        let better = turn.chosen().is_some_and(|c| {
            c.trajectory.end().speed > 0.5
                && !c.report.blocked
                // Waiting a moment beats leaving the route, unless the car is already across it.
                && (c.report.lane_drift < 3.0 || mode::heading_error(now.world).abs() > 45.0)
                && plan.chosen().is_none_or(|stop| c.score.total < stop.score.total)
        });
        if better { turn } else { plan }
    }

    /// Whether to look if cruising works.
    fn probes(&mut self, senses: &Senses) -> bool {
        const OPEN: f32 = 18.0;
        if senses.clear_ahead <= OPEN {
            self.failed_probe = None;
        }
        match self.arbiter.pace {
            Pace::Cruise => senses.speed >= 5.0 || senses.clear_ahead >= 12.0,
            Pace::Crawl => {
                senses.clear_ahead > OPEN && self.failed_probe.is_none_or(|at| (senses.position - at).length() > 1.0)
            }
        }
    }

    pub fn plan(
        &mut self, now: Situation, tuning: Tuning, previous: Option<&Plan>, scenery: &SceneryMemory, search: Search,
    ) -> Plan {
        const RETRY: u32 = 2000;
        let Situation { world, physics, .. } = now;
        let settings = tuning.driving;
        let source = Source { scenery, search };
        let mut moment = self.sense(&world.ego, world.ms, settings, physics);
        let position = moment.senses.position;
        self.last_tick = Some(world.ms);
        let searching = self.manoeuvre.as_ref().map(|m| !m.is_driving());
        self.jam.watch(&moment.senses, world.ms, searching, moment.may_manoeuvre, self.hopeless.is_some());
        if let Some(plan) = self.push(now, tuning) {
            return plan;
        }
        if self.manoeuvre.is_none() && self.wants_to_turn_round(world, &moment) {
            self.manoeuvre = Some(Manoeuvre::new(now));
        }
        if self.manoeuvre.is_some() {
            if let Some(plan) = self.manoeuvre(now, settings, source) {
                return plan;
            }
            // Nothing has passed since the last look.
            moment = self.sense(&world.ego, world.ms, settings, physics);
        }
        let before = self.arbiter.pace;
        let senses = moment.senses;
        let mut cruise_plan = Plan::default();
        self.cruising = Cruising::default();
        if self.probes(&senses) {
            cruise_plan = self.cruise(now, tuning, previous.filter(|_| before == Pace::Cruise));
            self.cruising = Cruising::diagnose(world, &cruise_plan);
            if !self.cruising.is_open() {
                self.failed_probe = Some(position);
            }
        }
        // `ways_out` is optimistic about how fast the wheels turn. When pinched, confirm a marginal departure with the
        // actual rollouts of a crawl, once. Crawling needs those anyway: standing still, also believe them when fixed
        // things reject every departure. Traffic alone means waiting.
        let mut crawl_plan = None;
        let mut has_way_out = moment.ways_out.longest > WAY_OUT;
        let tight = senses.clear_ahead < WAY_OUT || senses.is_boxed_in;
        let stands = moment.may_manoeuvre && senses.speed < 0.8;
        if stands && (tight || before == Pace::Crawl) && has_way_out {
            let plan = crawl::plan(now, tuning.paths, settings, &self.surroundings);
            let least = if tight { WAY_OUT } else { 0.5 };
            let open = plan.candidates.iter().any(|c| c.report.is_feasible() && c.trajectory.end().distance > least);
            has_way_out = open || !(tight || is_fixed_block(&plan, world));
            crawl_plan = Some(plan);
        }
        let pace = self.arbiter.update(&senses, &self.cruising);
        let stuck =
            stands && (!has_way_out || (senses.is_boxed_in && !moment.ways_out.sideways) || self.arbiter.is_held());
        let retry = |h: &Hopeless| world.ms - h.since >= RETRY || (position - h.at).length() > 2.0;
        if stuck && self.hopeless.as_ref().is_none_or(retry) {
            self.manoeuvre = Some(Manoeuvre::new(now));
            if let Some(plan) = self.manoeuvre(now, settings, source) {
                return plan;
            }
        }
        match pace {
            Pace::Cruise => {
                self.failed_probe = None;
                cruise_plan
            }
            Pace::Crawl => crawl_plan.unwrap_or_else(|| crawl::plan(now, tuning.paths, settings, &self.surroundings)),
        }
    }
}
