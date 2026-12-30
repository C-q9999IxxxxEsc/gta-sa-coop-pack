//! Forecasts of vehicles and people.
mod common;
use common::*;
use self_driving::entities::road::RoutePoint;
use self_driving::entities::traffic::forecast::{Actor, Flags, Model, Pose, Settings as Forecast, forecast};
use self_driving::entities::traffic::tracker::Tracker;
use self_driving::entities::trajectory::evaluate::evaluate;
use self_driving::entities::trajectory::{Sample, Settings, Trajectory};
use self_driving::entities::vehicle::Vehicle;
use self_driving::entities::world::World;
use self_driving::shared::math::{Vec2, dir_heading, vec2, vec3};

fn driven(handle: i32, status: i32, x: f32, y: f32, speed: f32) -> Vehicle {
    let car = Vehicle { handle, status, has_driver: status != 4, ..small_car() };
    at(car, vec3(x, y, 5.0), 0.0, speed)
}

#[test]
fn everyone_goes_on_at_their_real_speed() {
    let mut world = World { ms: 1000, ..World::default() };
    world.vehicles = vec![
        driven(10, Vehicle::STATUS_SIMPLE, 2.7, 10.0, 10.0),
        driven(11, Vehicle::STATUS_PHYSICS, -2.7, 10.0, 10.0),
        driven(12, 4, 8.0, 5.0, 0.0),  // parked
        driven(13, 4, 12.0, 5.0, 4.0), // rolling without a driver
    ];
    // The same handle as a vehicle, from another pool.
    world.pedestrians.push(person(10, vec3(6.0, 8.0, 5.0), vec3(0.0, 1.5, 0.0)));
    let settings = Forecast { model: Model::CorrectedVelocity, horizon: 2.0, step: 0.2, ..Forecast::default() };
    let actors = forecast(&world, &[], &settings);
    let ends: Vec<_> = actors.iter().map(|a| a.poses[a.poses.len() - 1].position.y).collect();
    for (end, expected) in ends.iter().zip([33.9, 30.0, 5.0, 13.0, 11.0]) {
        assert!(near(*end, expected, 0.05), "{ends:?}");
    }
    assert!(actors[2].flags.parked && !actors[3].flags.parked && actors[4].person);
    let again = forecast(&world, &[], &settings);
    assert!(actors.iter().zip(&again).all(|(a, b)| a.poses == b.poses));
}

#[test]
fn headings_between_poses_go_the_short_way_round() {
    let pose = |time, heading, along| Pose { time, heading, along, ..Pose::default() };
    let actor = Actor {
        person: false,
        handle: 1,
        model: 445,
        player: false,
        bounds: BOX,
        flags: Flags::default(),
        poses: vec![pose(0.0, 3.0, 0.0), pose(1.0, -3.0, 1.0)],
    };
    let middle = actor.at(0.5);
    assert!(near(middle.heading.abs(), std::f32::consts::PI, 0.02) && near(middle.along, 0.5, 0.0001));
}

/// Which stopped cars may be driven round or backed away from as if they were walls.
#[test]
fn stopped_cars_become_obstacles_after_a_while() {
    let is_obstacle = |has_driver, heading, speed: f32, ms: u32| {
        let mut world = World::default();
        world.vehicles.push(Vehicle { handle: 5, has_driver, ..small_car() });
        let mut tracker = Tracker::default();
        for ms in (0..=ms).step_by(100) {
            world.ms = ms;
            let car = &mut world.vehicles[0];
            car.motion.pose = pose(vec3(0.0, speed * ms as f32 * 0.001, 0.0), heading);
            car.motion.velocity.y = speed;
            tracker.observe(&mut world);
        }
        world.vehicles[0].standing
    };
    assert!(is_obstacle(false, 0.0, 0.0, 0)); // parked
    assert!(!is_obstacle(false, 0.0, 3.0, 3000)); // empty, but rolling
    assert!(!is_obstacle(true, 0.1, 0.0, 3000)); // waiting at the lights, facing our way
    assert!(is_obstacle(true, 0.1, 0.0, 7000)); // not a queue any more
    assert!(is_obstacle(true, 1.57, 0.0, 2000)); // across the road
}

/// The forecast height of a car on this route after some seconds.
fn height(car: &Vehicle, route: &[RoutePoint], time: f32) -> f32 {
    let mut world = World::default();
    world.ego.motion.pose.position.z = 1.0;
    if !route.is_empty() {
        world.road = road(world.ego.position(), route);
    }
    world.vehicles.push(car.clone());
    let settings = Forecast { model: Model::Velocity, ..Forecast::default() };
    forecast(&world, &[], &settings)[0].at(time).position.z
}

fn northbound(x: f32, z: f32) -> Vehicle {
    at(Vehicle { has_driver: true, ..Vehicle::default() }, vec3(x, 0.0, z), 0.0, 10.0)
}

fn is_near(z: f32, expected: f32) {
    assert!(near(z, expected, 0.002), "{z} instead of {expected}");
}

#[test]
fn forecasts_follow_dips_and_crests() {
    for rise in [-3.0, 3.0] {
        let route = plain(&[[0.0, 0.0, 0.0], [0.0, 10.0, rise], [0.0, 20.0, 0.0]]);
        is_near(height(&northbound(2.0, 1.5), &route, 1.0), 1.5 + rise);
        is_near(height(&northbound(2.0, 1.5), &route, 2.0), 1.5);
        is_near(height(&northbound(2.0, 8.0), &route, 1.0), 8.0); // on another deck
    }
}

#[test]
fn other_traffic_keeps_its_own_slope() {
    let route = plain(&[[0.0, 0.0, 0.0], [0.0, 10.0, 3.0], [0.0, 20.0, 0.0]]);
    let mut crossing = northbound(2.0, 1.5);
    crossing.motion.pose.forward = vec3(1.0, 0.0, 0.196116);
    crossing.motion.velocity = vec3(10.0, 0.0, 0.0);
    is_near(height(&crossing, &route, 1.0), 3.5);
    let mut parked = crossing.clone();
    parked.has_driver = false;
    parked.motion.velocity = vec3(0.0, 0.0, 0.0);
    is_near(height(&parked, &route, 2.0), 1.5);
    crossing.motion.velocity.x = -10.0; // in reverse, and not without limit
    is_near(height(&crossing, &[], 1.0), -0.5);
    is_near(height(&crossing, &[], 2.0), -1.5);
    crossing.motion.pose.forward.z = f32::NAN;
    is_near(height(&crossing, &[], 1.0), 1.5);
    // Beyond the known route: a metre more than its last height.
    let mut on = northbound(2.0, 1.5);
    on.motion.pose.forward.z = 0.0995037;
    is_near(height(&on, &plain(&[[0.0, 0.0, 0.0], [0.0, 10.0, 3.0]]), 2.0), 5.5);
}

#[test]
fn forecasts_never_jump_to_another_part_of_the_route() {
    // A ramp above becomes closer at y = 10.
    let ramp = [[0.0, 0.0, 0.0], [0.0, 30.0, 6.0], [20.0, 30.0, 10.0], [20.0, 10.0, 12.0], [-20.0, 10.0, 12.0]];
    is_near(height(&northbound(2.0, 1.5), &plain(&ramp), 0.8), 3.1);
    is_near(height(&northbound(2.0, 1.5), &plain(&ramp), 2.0), 3.1);
    // At a shallow crossing the height alone does not show the change. Both links run north, far apart on the route.
    let crossing =
        [[0.0, 0.0, 0.0], [0.0, 30.0, 6.0], [20.0, 30.0, 6.0], [20.0, 0.0, 1.0], [1.0, 7.5, 1.6], [1.0, 30.0, 1.6]];
    is_near(height(&northbound(1.0, 1.5), &plain(&crossing), 2.0), 2.7);
}

/// Whether the car's trajectory comes near an actor, as seen by the evaluation.
fn meets(world: &World, actor: &Actor, samples: Vec<Sample>) -> bool {
    let trial = Trajectory { samples, ..Trajectory::default() };
    let plan = evaluate(world, std::slice::from_ref(actor), vec![trial], &Settings::default());
    plan.candidates[0].report.traffic_gap < 1.0
}

#[test]
fn vehicles_count_on_the_roads_height_and_people_on_the_cars() {
    let mut car = World::default();
    car.ego.motion.pose.position.z = 1.0;
    car.road = road(car.ego.position(), &plain(&[[0.0, 0.0, 0.0], [0.0, 40.0, 8.0]]));
    let sample = |time, y| Sample { time, position: vec3(0.0, y, 1.0), ..Sample::default() };
    let sees = |world: &World, z: f32, person: bool| {
        let pose = Pose { position: vec3(0.0, 20.0, z), ..Pose::default() };
        let flags = Flags::default();
        let actor = Actor { person, handle: 1, model: 0, player: false, bounds: BOX, flags, poses: vec![pose] };
        meets(world, &actor, vec![sample(0.0, 0.0), sample(1.0, 20.0)])
    };
    assert!(sees(&car, 8.0, false) && !sees(&car, 8.01, false));
    assert!(!sees(&car, 5.0, true) && sees(&car, 1.0, true) && !sees(&car, 1.0, false));
    // Without a route to trust, the car's planned height counts.
    let mut other_deck = car.clone();
    other_deck.road.matched.as_mut().unwrap().projected.z += 0.02;
    assert!(sees(&other_deck, 1.0, false));
    car.road.matched = None;
    assert!(sees(&car, 1.0, false));
}

/// One encounter from a recorded ride: we drive to `end` in `time` while a car goes to `forecast`.
struct Encounter {
    time: f32,
    ego: [f32; 3],
    end: [f32; 3],
    car: [f32; 3],
    forward: [f32; 3],
    forecast: [f32; 2],
    route: &'static [[f32; 3]],
}

impl Encounter {
    /// Whether the snapshot and then the evaluation see it.
    fn is_seen(&self) -> (bool, bool) {
        let [ego, end, car, forward] = [self.ego, self.end, self.car, self.forward].map(|[x, y, z]| vec3(x, y, z));
        let mut world = World::default();
        world.ego.motion.pose.position = ego;
        world.road = road(ego, &plain(self.route));
        let mut other = Vehicle { has_driver: true, ..Vehicle::default() };
        other.motion.pose.position = car;
        other.motion.pose.forward = forward;
        other.motion.pose.heading = dir_heading(forward.xy());
        let moved: Vec2 = vec2(self.forecast[0], self.forecast[1]) - car.xy();
        other.motion.velocity = (moved * (1.0 / self.time)).at_height(0.0);
        world.vehicles.push(other);
        let actors = straight_on(&world);
        assert_eq!(actors[0].poses[0].position.z, car.z);
        let sample = |time, position| Sample { time, position, ..Sample::default() };
        let near_road = (car.z - ego.z).abs() <= 5.0 || world.road.is_near(car);
        let trial = Trajectory { samples: vec![sample(0.0, ego), sample(self.time, end)], ..Trajectory::default() };
        let plan = evaluate(&world, &actors, vec![trial], &Settings::default());
        (near_road, plan.candidates[0].report.traffic_gap < 10.0)
    }
}

const HILL: &[[f32; 3]] = &[
    [-1799.125, -33.75, 14.125],
    [-1799.0, -50.625, 12.625],
    [-1799.125, -65.75, 10.75],
    [-1799.125, -74.25, 9.375],
    [-1799.125, -86.125, 7.5],
    [-1799.125, -96.625, 5.875],
    [-1799.125, -106.25, 4.5],
    [-1799.125, -116.25, 4.5],
    [-1799.125, -134.25, 4.875],
];

#[test]
fn cars_on_a_bridge_are_not_in_the_way() {
    let bridges = [
        Encounter {
            time: 1.4,
            ego: [1683.947, -1438.609, 13.258],
            end: [1643.371, -1438.729, 13.258],
            car: [1654.749, -1453.528, 26.317],
            forward: [-0.6434, 0.7622, 0.0714],
            forecast: [1642.095, -1436.987],
            route: &[[1684.75, -1440.75, 12.375], [1657.75, -1440.75, 12.375], [1640.625, -1440.875, 12.375]],
        },
        Encounter {
            time: 1.4,
            ego: [1858.613, -1498.204, 3.290],
            end: [1845.666, -1497.604, 3.671],
            car: [1846.452, -1476.883, 13.249],
            forward: [-0.0133, -0.9999, -0.0025],
            forecast: [1846.030, -1497.821],
            route: &[[1864.375, -1500.375, 2.25], [1851.75, -1500.375, 2.5], [1833.5, -1500.75, 3.625]],
        },
    ];
    for bridge in bridges {
        assert_eq!(bridge.is_seen(), (false, false));
        // The same car on our level would be.
        let level = Encounter { car: [bridge.car[0], bridge.car[1], bridge.end[2]], ..bridge };
        assert!(level.is_seen().1);
    }
}

#[test]
fn cars_on_the_same_hill_are() {
    let hills = [
        // Oncoming, against a level tail of an older plan.
        Encounter {
            time: 1.4,
            ego: [-1796.726, -36.787, 14.940],
            end: [-1796.917, -67.041, 14.940],
            car: [-1796.446, -84.506, 8.565],
            forward: [-0.00057, 1.0, 0.15844],
            forecast: [-1796.163, -67.333],
            route: HILL,
        },
        Encounter {
            time: 1.8,
            ego: [-1799.183, -64.793, 11.698],
            end: [-1799.219, -117.304, 3.809],
            car: [-1801.451, -77.380, 9.764],
            forward: [-0.08425, -0.99644, -0.16729],
            forecast: [-1801.011, -118.351],
            route: HILL,
        },
        Encounter {
            time: 1.6,
            ego: [-1620.539, 733.026, 14.131],
            end: [-1582.684, 729.293, 7.731],
            car: [-1603.053, 725.734, 11.075],
            forward: [1.0, -0.005, -0.17795],
            forecast: [-1586.014, 726.071],
            route: &[
                [-1621.625, 731.125, 13.375],
                [-1618.625, 731.125, 13.125],
                [-1601.625, 731.25, 10.0],
                [-1592.875, 731.125, 8.5],
                [-1577.625, 731.125, 6.125],
            ],
        },
    ];
    for hill in hills {
        assert_eq!(hill.is_seen(), (true, true));
    }
}
