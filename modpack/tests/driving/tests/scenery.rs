//! What counts as an obstacle.
mod common;
use common::*;
use self_driving::entities::scenery::ground::measure_sides;
use self_driving::entities::scenery::memory::SceneryMemory;
use self_driving::entities::scenery::walls::wall_parts;
use self_driving::entities::scenery::{BOX_BELOW_ROAD, Object, Part, STEP};
use self_driving::entities::trajectory::evaluate::evaluate;
use self_driving::entities::trajectory::lattice;
use self_driving::entities::trajectory::path::{Family, Settings as Paths};
use self_driving::entities::trajectory::{Sample, Settings, Trajectory};
use self_driving::entities::vehicle::{Bounds, Pose};
use self_driving::entities::world::{Coverage, World};
use self_driving::shared::math::{Vec3, vec3};

fn parts(triangle: [[f32; 3]; 3]) -> Vec<Part> {
    let mut out = Vec::new();
    wall_parts(triangle.map(|[x, y, z]| vec3(x, y, z)), &mut |part| out.push(part));
    out
}

/// The raised barrier at the San Fierro crossing (-1988, -587), model 1374, 78 degrees up.
#[test]
fn a_raised_barrier_is_not_a_wall_across_the_road() {
    let pose = Pose {
        right: vec3(1.0, 0.0, 0.0),
        forward: vec3(0.0, 0.2, 0.98),
        up: vec3(0.0, -0.98, 0.2),
        ..Pose::default()
    };
    let arm = part([0.0, 2.65, 0.15], [0.12, 3.89, 0.23]).upright(&pose, Vec3::default());
    assert!(arm.half.y < 1.1 && arm.top > 6.0 && arm.center.y - arm.half.y > -1.0);
}

#[test]
fn distances_to_large_models_are_to_their_box() {
    let pose = Pose {
        position: vec3(100.0, 0.0, 0.0),
        right: vec3(0.0, 1.0, 0.0),
        forward: vec3(-1.0, 0.0, 0.0),
        ..Pose::default()
    };
    let chunk = Bounds { min: vec3(-10.0, -80.0, -10.0), max: vec3(10.0, 80.0, 10.0) };
    assert_eq!(chunk.distance(&pose, Vec3::default()), 20.0);
    assert_eq!(chunk.distance(&pose, vec3(0.0, 90.0, 0.0)), 20.0_f32.hypot(80.0));
    assert_eq!(chunk.distance(&pose, vec3(100.0, 0.0, 70.0)), 60.0);
}

#[test]
fn a_long_wall_is_one_part() {
    let wall = parts([[-60.0, 0.0, 0.0], [60.0, 0.0, 0.0], [-60.0, 0.0, 4.0]]);
    assert!(wall.len() == 1 && wall[0].half.x == 60.0 && wall[0].is_solid());
    assert!(!Part { half: vec3(0.0, 1.0, 1.0), ..wall[0] }.is_solid());
}

/// Whether a car that arrives there would be too close to the object.
fn is_blocked(object: &Object, to: [f32; 3], heading: f32) -> bool {
    let to = vec3(to[0], to[1], to[2]);
    // From outside: a car starting deep inside a box would ignore it.
    let from = vec3(to.x + 6.0 * heading.sin(), to.y - 6.0 * heading.cos(), to.z);
    let mut world = World::default();
    world.ego = at(world.ego, from, heading, 0.0);
    world.ego.bounds = Some(Bounds { min: vec3(-1.205, -2.95, -0.85), max: vec3(1.2, 2.59, 0.884) });
    world.objects.push(object.clone());
    let sample = |time, position| Sample { time, position, heading, ..Sample::default() };
    let trial = Trajectory { samples: vec![sample(0.0, from), sample(0.1, to)], ..Trajectory::default() };
    let plan = evaluate(&world, &[], vec![trial], &Settings::default());
    plan.candidates[0].report.static_gap < 0.2
}

/// countryw_10.col, model 17078: the foot of the cliff is beneath the uphill road, but its top corner is a real
/// obstacle.
#[test]
fn a_cliff_does_not_reach_onto_the_road() {
    let place = |parts: Vec<Part>| {
        let mut cliff = solid(parts);
        cliff.pose.position = vec3(-1696.84375, -748.0078125, 39.453125);
        cliff
    };
    let face =
        [[-30.53125, 20.84375, -6.671875], [-38.8515625, 16.109375, -18.9453125], [-34.3828125, 22.46875, -18.9453125]];
    let cliff = parts(face);
    assert_eq!(cliff.len(), 10);
    let mut z = face[0][2];
    for part in &cliff {
        assert!(part.half.z <= 1.0 && near(part.center.z + part.half.z, z, 0.0001));
        assert!(z <= face[0][2] - 2.0 || part.half.z <= 0.25);
        z = part.center.z - part.half.z;
    }
    assert!(near(z, face[1][2], 0.0001));
    let cliff = place(cliff);
    assert!(!is_blocked(&cliff, [-1738.19, -727.63, 31.8], -2.5));
    assert!(is_blocked(&cliff, [-1727.375, -727.1640625, 32.78125], -2.5));

    // One crest band of 2 m would span almost the whole uphill edge of 22 m.
    let crest = place(parts([
        [-48.5390625, 26.6953125, -20.9765625],
        [-54.234375, 17.6875, -10.3203125],
        [-47.875, 38.3828125, -12.375],
    ]));
    assert!(!is_blocked(&crest, [-1748.35, -714.51, 29.47], -2.55));
    assert!(is_blocked(&crest, [-1751.078125, -730.3203125, 29.1328125], -2.5));
}

/// Both are from Flint County, where the car braked hard for solids it was driving past.
#[test]
fn parts_hug_their_face() {
    let top = |face, x: f32, y: f32| {
        let over = |part: &&Part| {
            let (dx, dy) = (x - part.center.x, y - part.center.y);
            let (s, c) = part.yaw.sin_cos();
            (dx * c + dy * s).abs() <= part.half.x + 0.05 && (dy * c - dx * s).abs() <= part.half.y + 0.05
        };
        parts(face).iter().filter(over).map(|part| part.center.z + part.half.z).reduce(f32::max)
    };
    // cuntwroad29: a 0.32 m curb falling 0.21 m over 21 m is lower at its low end.
    let curb = [[-972.38, -396.86, 35.59], [-967.74, -376.37, 35.06], [-967.61, -376.41, 35.38]];
    assert!(top(curb, -967.8, -376.9).is_some_and(|z| z > 35.3 && z < 35.5));
    // cuntwland07b: at the height of the road, the hillside is still five metres away from it.
    let hill = [[-1410.84, -835.05, 102.87], [-1441.07, -829.55, 75.86], [-1410.59, -827.79, 80.44]];
    assert!(top(hill, -1424.0, -825.6).is_none() && top(hill, -1424.0, -829.3).is_some_and(|z| z > 79.0));
}

/// Both triangles of a roadsSFSE39 curb rise 2.44 m along the road. Only the lip across it counts.
#[test]
fn a_curb_on_a_hill_is_not_a_wall() {
    for (height, walls) in [(0.1484375, 0), (1.0, 2)] {
        let (a, b) = ([0.0; 3], [0.0, 20.0, 2.4375]);
        let (c, d) = ([-0.0078125, 0.0, height], [-0.0078125, 20.0, 2.4375 + height]);
        assert_eq!(parts([c, a, b]).len() + parts([b, d, c]).len(), walls);
    }
}

/// A face along x with its top at `top`, and ground at these heights to its left and right.
fn measured(top: f32, left: Option<f32>, right: Option<f32>) -> Part {
    let face = part([0.0, 0.0, top - 2.0], [5.0, 0.025, 2.0]);
    let mut ground = |p: Vec3| if p.y > 0.0 { left } else { right }.filter(|&z| z <= p.z);
    Part { sides: measure_sides(&face, &Pose::default(), &mut ground), ..face }
}

/// Whether it stops a car on this ground, planned `error` metres too high.
fn stops(part: &Part, top: f32, ground: f32, error: f32) -> bool {
    ground - BOX_BELOW_ROAD + error <= part.pass_height(top, STEP)
}

/// So that planned heights a little off do not decide what a wall is.
#[test]
fn the_ground_on_both_sides_decides_what_a_wall_is() {
    // Model 10754, San Fierro: a support whose top ends just under the road on both sides.
    let buried = measured(13.96, Some(14.18), Some(14.11));
    assert!([-1.0, 0.0, 1.0].iter().all(|&error| !stops(&buried, 13.96, 14.18, error)));
    // The tallest curb is driven over, from either side.
    let curb = measured(0.32, Some(0.32), Some(0.0));
    assert!([-0.3, 0.0, 0.3].iter().all(|&error| !stops(&curb, 0.32, 0.0, error)));
    // Model 10044, a park: a step of 0.37 m blocks, but does not hold a car that is already on it.
    let step = measured(6.19, Some(6.19), Some(5.82));
    assert!([-0.5, -0.15, 0.0, 0.15].iter().all(|&error| stops(&step, 6.19, 5.82, error)));
    assert!([-0.15, 0.0, 0.5].iter().all(|&error| !stops(&step, 6.19, 6.19, error)));
    // A retaining wall below the road is solid from below, and nothing for a car on the road planned 80 cm too low.
    let retaining = measured(14.0, Some(14.0), Some(9.5));
    assert!(stops(&retaining, 14.0, 9.5, 0.0) && stops(&retaining, 14.0, 9.5, 2.0));
    assert!(!stops(&retaining, 14.0, 14.0, -0.8) && stops(&retaining, 14.0, 14.0, -1.5));
    let wall = measured(1.0, Some(0.0), Some(0.0));
    assert!(stops(&wall, 1.0, 0.0, 0.6) && !stops(&wall, 1.0, 1.5, 0.0));
    // Without ground on one side only the height counts.
    let unknown = measured(0.4, Some(0.0), None);
    assert!(unknown.sides.is_none() && !stops(&unknown, 0.4, 0.0, 0.1) && stops(&unknown, 0.6, 0.0, 0.0));
}

#[test]
fn scenery_is_remembered_until_it_moves_or_is_far_away() {
    let mut memory = SceneryMemory::default();
    let mut coverage = Coverage { objects: 60.0, ..Coverage::default() };
    let object = |model, y| {
        let mut object = wall([0.0, 0.0, 1.0], [2.0, 0.1, 1.0]);
        object.model = model;
        object.pose.position.y = y;
        object
    };
    let (wall, lamp) = (object(1, 0.0), object(2, 5.0));
    let see = |memory: &mut SceneryMemory, coverage, y: f32, objects: &[&Object]| {
        let mut world = World { coverage, objects: objects.iter().map(|&o| o.clone()).collect(), ..World::default() };
        world.ego.motion.pose.position.y = y;
        memory.observe(&world);
        memory.objects().len()
    };
    assert_eq!(see(&mut memory, coverage, 0.0, &[&wall, &lamp]), 2);
    memory.get_mut(&wall).unwrap().measured[0] = true;
    assert_eq!(see(&mut memory, coverage, 80.0, &[]), 2); // out of view
    assert_eq!(see(&mut memory, coverage, 0.0, &[&wall, &lamp]), 2);
    assert!(memory.get(1, wall.pose.position).unwrap().measured[0]);
    assert_eq!(see(&mut memory, coverage, 0.0, &[&wall]), 1); // knocked away in view
    assert_eq!(see(&mut memory, coverage, 0.0, &[&wall, &object(2, 6.0)]), 2);
    coverage.objects_full = true;
    assert_eq!(see(&mut memory, coverage, 0.0, &[&wall]), 2); // the game did not list everything
    assert_eq!(see(&mut memory, coverage, 101.0, &[]), 2);
    assert_eq!(see(&mut memory, coverage, 110.0, &[]), 0);
}

/// The lamp stands on the road uphill, although its origin is over five metres above the car.
#[test]
fn a_lamp_uphill_is_passed_on_both_sides() {
    let mut car = at(small_car(), vec3(2.38, 0.0, 0.0), -0.156, 0.0);
    car.bounds = Some(Bounds { min: vec3(-1.205, -2.95, -0.82), max: vec3(1.2, 2.59, 0.88) });
    (car.handling.wheelbase, car.handling.steering_lock, car.steer) = (Some(3.49), Some(0.61), 0.068);
    let route = [node(-2.68, 0.0, 0.0, 2.68, 1, 1), node(-2.68, 60.0, 7.2, 2.68, 1, 1)];
    let mut world = world(car.clone(), &route);
    let mut lamp = wall([1.125, 0.0, -0.8], [0.28, 0.28, 3.8]);
    lamp.pose.position = vec3(1.64, 12.7, 5.1);
    world.objects.push(lamp);
    let mut ahead = car;
    ahead.has_driver = true;
    ahead.motion.pose.position = vec3(0.56, 10.0, 1.2);
    world.vehicles.push(ahead);
    let lattice = lattice::build(&world, &Paths::default());
    assert_eq!(lattice.obstacles.len(), 1);
    let right = lattice.paths.iter().filter(|p| p.id.family == Family::Bypass && p.id.variant < 0);
    let beside: Vec<_> =
        right.map(|p| p.points.iter().find(|q| q.position.y >= lattice.nodes[1].0.y).unwrap().position.x).collect();
    assert!(beside.iter().any(|x| *x > 5.0 && *x < 5.8) && beside.iter().any(|x| *x > 6.3));
}
