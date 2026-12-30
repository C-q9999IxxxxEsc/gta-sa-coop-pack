//! Drive along the route.
use crate::entities::trajectory::evaluate::evaluate;
use crate::entities::trajectory::generate::{Previous, generate};
use crate::entities::trajectory::plan::Plan;
use crate::entities::trajectory::{Settings, Situation, lattice, path, steering};

pub fn plan(now: Situation, paths: &path::Settings, settings: &Settings, previous: Option<&Plan>) -> Plan {
    let previous = previous.and_then(|old| Some(Previous { ms: old.ms, trajectory: &old.chosen()?.trajectory }));
    let trials = generate(now, &lattice::build(now.world, paths).paths, settings, previous);
    evaluate(now.world, now.actors, trials, settings)
}

/// Turns that leave the route.
pub fn turn(now: Situation, paths: &path::Settings, settings: &Settings) -> Plan {
    let trials = generate(now, &steering::fan(now.world, paths), settings, None);
    evaluate(now.world, now.actors, trials, settings)
}
