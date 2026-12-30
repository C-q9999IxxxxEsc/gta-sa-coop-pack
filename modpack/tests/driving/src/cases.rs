//! The seeded properties.
use crate::decision::{context, follower, more};
use crate::gauntlet::{gauntlet, possible};
use crate::generate::{Motion, beside, boxed, crossing, hills, journey, loose, mixed};
use crate::host::{check, input, note};
use crate::planner::Session;
use crate::random::Stream;
use crate::samples;
use crate::sim::drive;
use crate::world::World;

/// `seeds` is how many an ordinary run takes: many for a single decision, few for a whole drive, none for a test that
/// only runs on request.
pub struct Case {
    pub name: &'static str,
    pub seeds: u32,
    pub test: fn(u32),
}

const fn case(name: &'static str, seeds: u32, test: fn(u32)) -> Case {
    Case { name, seeds, test }
}

pub static CASES: [Case; 14] = [
    case("property-clear-of-scenery", 128, clear_of_scenery),
    case("property-context", 128, same_context),
    case("property-follower", 128, follows),
    case("property-forecasts", 128, forecasts),
    case("property-more-obstacles", 128, more_obstacles),
    case("property-paths", 128, paths),
    case("property-rollouts", 128, rollouts),
    case("property-beside-the-route", 8, beside_the_route),
    case("property-boxed-in", 8, boxed_in),
    case("property-crossing-traffic", 8, crossing_traffic),
    case("property-hill-scenery", 8, hill_scenery),
    case("property-journey", 24, whole_journey),
    case("property-moving-scenery", 8, moving_scenery),
    case("property-gauntlet", 0, run_gauntlet),
];

/// A mixed world, loaded into the planner.
fn open(r: &mut Stream) -> (World, Session) {
    let w = mixed(r);
    let session = Session::new(&w, false);
    (w, session)
}

fn same_context(seed: u32) {
    let (w, session) = open(&mut Stream::new(seed));
    context(&w, session);
}

fn clear_of_scenery(seed: u32) {
    let (w, session) = open(&mut Stream::new(seed));
    if let Some(chosen) = session.decide(1000).plan.chosen() {
        samples::clear(&chosen.trajectory.samples, w.solids());
    }
}

fn rollouts(seed: u32) {
    let (w, session) = open(&mut Stream::new(seed));
    let plan = session.decide(1000).plan;
    let chosen = plan.chosen().and(plan.selected);
    for (i, c) in plan.candidates.iter().enumerate() {
        samples::trajectory(&w.ego, c.trajectory.profile, chosen == Some(i), &c.trajectory.samples);
    }
}

fn more_obstacles(seed: u32) {
    let mut r = Stream::new(seed);
    let (mut w, mut session) = open(&mut r);
    more(&mut r, &mut w, &mut session);
}

fn paths(seed: u32) {
    let (w, session) = open(&mut Stream::new(seed));
    for path in session.paths() {
        samples::path(&w.ego, path.id.family, &path.points);
    }
}

fn forecasts(seed: u32) {
    let (_, session) = open(&mut Stream::new(seed));
    for actor in session.forecast() {
        samples::forecast(actor.flags, &actor.poses);
    }
}

fn follows(seed: u32) {
    let mut r = Stream::new(seed);
    let (w, session) = open(&mut r);
    follower(&mut r, &w, &session);
}

fn whole_journey(seed: u32) {
    let mut r = Stream::new(seed);
    let mut m = Motion::default();
    let hurry = input("hurry", r.pick(0, 1)) != 0;
    let w = journey(&mut r, &mut m);
    let trip = drive(&w, &m, hurry, 40, true);
    check("no-contact", !trip.contact());
    check("arrives", trip.arrived);
}

fn hill_scenery(seed: u32) {
    let w = hills(&mut Stream::new(seed));
    check("no-contact", !drive(&w, &Motion::default(), false, 30, true).contact());
}

fn moving_scenery(seed: u32) {
    let mut m = Motion::default();
    let w = loose(&mut Stream::new(seed), &mut m);
    check("no-frontal-contact", !drive(&w, &m, false, 30, true).frontal);
}

fn crossing_traffic(seed: u32) {
    let mut m = Motion::default();
    let w = crossing(&mut Stream::new(seed), &mut m);
    check("no-contact", !drive(&w, &m, false, 30, true).contact());
}

fn boxed_in(seed: u32) {
    let w = boxed(&mut Stream::new(seed));
    check("gets-out", drive(&w, &Motion::default(), false, 45, false).arrived);
}

fn beside_the_route(seed: u32) {
    let w = beside(&mut Stream::new(seed));
    check("arrives", drive(&w, &Motion::default(), false, 70, true).arrived);
}

/// The planner is expected to fail some of these. A failure counts only if a slow driver that knows the course gets
/// through the same world.
fn run_gauntlet(seed: u32) {
    let mut r = Stream::new(seed);
    let mut m = Motion::default();
    let hurry = input("hurry", r.pick(0, 1)) != 0;
    let (w, course) = gauntlet(&mut r, &mut m);
    let trip = drive(&w, &m, hurry, 60, true);
    if !trip.contact() && trip.arrived {
        return;
    }
    // Cars here never brake for us. One that runs into our standing car proves nothing.
    if trip.contact() && trip.car != 0 && trip.speed.abs() < 0.5 {
        return note("bumped", 1);
    }
    if ![5.0, 3.0, 7.5].into_iter().any(|reach| possible(&w, &m, &course, reach)) {
        return note("unfair", 1);
    }
    const SCENERY: i32 = 0;
    const CAR_AHEAD: i32 = 1;
    const CROSS_TRAFFIC: i32 = 2;
    let ahead = m.leader && trip.car == 10;
    note(
        "hit",
        if trip.car == 0 {
            SCENERY
        } else if ahead {
            CAR_AHEAD
        } else {
            CROSS_TRAFFIC
        },
    );
    note("speed-cm", (100.0 * trip.speed) as i32);
    check("no-contact", !trip.contact());
    check("arrives", trip.arrived);
}
