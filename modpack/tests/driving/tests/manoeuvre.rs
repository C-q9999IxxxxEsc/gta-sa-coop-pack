//! The search for a way out.
mod common;
use common::*;
use self_driving::entities::scenery::footprint::Footprint;
use self_driving::entities::scenery::memory::SceneryMemory;
use self_driving::entities::scenery::{Part, Sides};
use self_driving::entities::vehicle::physics::Physics;
use self_driving::features::manoeuvre::search::{Gear, Goal, Problem, STEP, Waypoint};
use self_driving::shared::math::{heading_dir, vec2, wrap_angle};
use std::sync::atomic::AtomicBool;

static GO: AtomicBool = AtomicBool::new(false);

fn solid(center: [f32; 2], half: [f32; 2]) -> Footprint {
    let part = part([center[0], center[1], 0.0], [half[0], half[1], 1.0]);
    Footprint { pass: 1.0, ..Footprint::new(&part, origin(), 0.0, 0.0) }
}

/// A lane three metres to the right.
fn problem(solids: Vec<Footprint>) -> Problem {
    let lane = Goal { start: vec2(3.0, -60.0), axis: vec2(0.0, 1.0), length: 120.0, cost: 10.0, seconds: 10.0 };
    Problem {
        heading: 0.0,
        car: BOX.part(),
        rear_axle: -1.7,
        max_curvature: 0.18,
        solids,
        steps: Vec::new(),
        goals: vec![lane],
        blocked: None,
    }
}

#[test]
fn the_way_is_drivable_and_clear() {
    let problem = problem(vec![solid([0.0, 3.0], [2.0, 0.2]), solid([-2.0, -4.0], [0.1, 8.0])]);
    let way = problem.solve(&GO).unwrap();
    assert!(!way.climbs && way.points.len() > 5);
    for at in &way.points {
        let car = Footprint::new(&problem.car, at.position, at.heading, 0.0);
        assert!(problem.solids.iter().all(|solid| car.gap(solid) > 0.15));
        assert!(at.curvature.abs() <= problem.max_curvature + 1e-4);
    }
    let axle = |at: &Waypoint| at.position + heading_dir(at.heading) * problem.rear_axle;
    for pair in way.points.windows(2) {
        let (from, to) = (&pair[0], &pair[1]);
        assert!((axle(to) - axle(from)).length() < STEP + 0.01);
        assert!(wrap_angle(to.heading - from.heading - to.curvature * to.gear.sign() * STEP).abs() < 0.001);
    }
    let end = way.points[way.points.len() - 1];
    assert!(end.gear == Gear::Forward && near(end.position.x, 3.0, 1.3) && end.heading.abs() < 0.35);
}

#[test]
fn a_car_held_in_one_direction_starts_the_other_way() {
    let first = |blocked| Problem { blocked, ..problem(Vec::new()) }.solve(&GO).unwrap().points[1].gear;
    assert_eq!(first(None), Gear::Forward);
    assert_eq!(first(Some(Gear::Forward)), Gear::Reverse);
}

#[test]
fn a_search_without_a_goal_ends() {
    assert!(Problem { goals: Vec::new(), ..problem(Vec::new()) }.solve(&GO).is_none());
    // Out of reach, every pose would be tried.
    let far = Goal { start: vec2(200.0, 0.0), axis: vec2(0.0, 1.0), length: 10.0, cost: 1.0, seconds: 1.0 };
    assert!(Problem { goals: vec![far], ..problem(Vec::new()) }.solve(&AtomicBool::new(true)).is_none());
}

/// Steps count by their height above the ground on either side.
#[test]
fn steps_are_climbed_only_in_need() {
    // Below the origin of a car with these bounds.
    const GROUND: f32 = -0.9;
    let search = |low, high, top: f32| {
        let mut world = world(small_car(), &one_way(&[[0.0, 20.0, 0.0], [0.0, 80.0, 0.0]]));
        for (center, half) in [
            ([-6.0, 0.0, 0.0], [0.1, 10.0, 2.0]),
            ([6.0, 0.0, 0.0], [0.1, 10.0, 2.0]),
            ([0.0, -10.0, 0.0], [6.0, 0.1, 2.0]),
        ] {
            world.objects.push(wall(center, half));
        }
        // The fourth side is the step.
        let step = Part { sides: Some(Sides { low, high }), ..part([0.0, 10.0, top - 1.0], [6.0, 0.1, 1.0]) };
        world.objects.push(common::solid(vec![step]));
        let problem = Problem::new(&world, &SceneryMemory::default(), &Physics::default(), None);
        (problem.solve(&GO).is_some(), problem.solve_climbing(&GO).is_some())
    };
    assert!(search(0.3, 0.1, GROUND + 0.3).0); // a curb
    assert_eq!(search(0.37, 0.0, GROUND + 0.37), (false, true));
    assert_eq!(search(0.8, 0.0, GROUND + 0.8), (false, false)); // a retaining wall, from below
    assert_eq!(search(2.0, 0.0, GROUND), (false, false)); // and from above: a drop
}
