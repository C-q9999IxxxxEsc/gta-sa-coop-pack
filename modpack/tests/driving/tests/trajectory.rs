//! How paths are driven, and which way of driving wins.
mod common;
use common::*;
use self_driving::entities::traffic::forecast::{Actor, Flags, Pose, forecast};
use self_driving::entities::trajectory::evaluate::{Choice, evaluate, select};
use self_driving::entities::trajectory::generate::generate;
use self_driving::entities::trajectory::path::{Family, Path, PathId, Point, Settings as Paths};
use self_driving::entities::trajectory::plan::{Candidate, Plan, violation};
use self_driving::entities::trajectory::{Profile, Sample, Settings, Situation, Trajectory, lattice};
use self_driving::entities::vehicle::physics::Physics;
use self_driving::entities::vehicle::{Bounds, Vehicle};
use self_driving::entities::world::World;
use self_driving::features::cruise;
use self_driving::features::follow::{Follower, Settings as Following};
use self_driving::shared::math::{Lerp, Vec3, vec3};
use std::f32::consts::FRAC_PI_2;

const FOLLOW: PathId = PathId { family: Family::Follow, variant: 0 };
const STOP: PathId = PathId { family: Family::Stop, variant: 0 };

fn ways(world: &World, actors: &[Actor], paths: &[Path], settings: &Settings) -> Vec<Trajectory> {
    generate(Situation { world, actors, physics: &Physics::default() }, paths, settings, None)
}

fn moving(speed: f32) -> World {
    straight(at(admiral(), Vec3::default(), 0.0, speed))
}

fn standing_actor(position: Vec3, person: bool) -> Actor {
    let pose = Pose { position, ..Pose::default() };
    Actor { person, handle: 123, model: 0, player: false, bounds: BOX, flags: Flags::default(), poses: vec![pose] }
}

/// Straight on at a steady speed.
fn steady(profile: Profile, x: f32, speed: f32, step: f32, steps: usize) -> Trajectory {
    let sample = |i: usize| {
        let (time, distance) = (i as f32 * step, i as f32 * step * speed);
        Sample { time, position: vec3(x, distance, 0.0), speed, distance, ..Sample::default() }
    };
    let samples = (0..=steps).map(sample).collect();
    Trajectory { samples, ..Trajectory::new(PathId::default(), profile, speed) }
}

fn only(world: &World, actors: &[Actor], trial: Trajectory, settings: &Settings) -> Candidate {
    evaluate(world, actors, vec![trial], settings).candidates.remove(0)
}

/// Long and strict, for a car that crosses in front of ours.
fn strict() -> Settings {
    Settings { reject_forecast_hits: true, horizon: 3.5, desired_speed: 12.5, ..Settings::default() }
}

/// It crosses our lane at y = 25 after two seconds.
fn crossing(y: f32) -> World {
    let mut world = moving(12.0);
    world.ms = 1000;
    let mut car = at(Vehicle { handle: 99, ..admiral() }, vec3(20.0, y, 0.0), FRAC_PI_2, 10.0);
    car.bounds = Some(Bounds { min: vec3(-1.0, -2.4, -0.8), max: vec3(1.0, 2.4, 0.9) });
    world.vehicles.push(car);
    world
}

fn cruise_on(world: &World, settings: &Settings) -> Plan {
    cruise(world, &straight_on(world), &Paths::default(), settings)
}

fn replan(world: &World, previous: &Plan) -> Plan {
    let (actors, physics) = (straight_on(world), Physics::default());
    cruise::plan(Situation { world, actors: &actors, physics: &physics }, &Paths::default(), &strict(), Some(previous))
}

#[test]
fn a_crossing_car_rules_out_the_way_that_meets_it() {
    let world = crossing(25.0);
    let plan = cruise_on(&world, &strict());
    assert!(plan.chosen().is_some() && plan.selected == cruise_on(&world, &strict()).selected);
    let straight = |c: &&Candidate| c.trajectory.id == FOLLOW && c.trajectory.profile == Profile::Cruise;
    let report = &plan.candidates.iter().find(straight).unwrap().report;
    assert!(report.violations & violation::DYNAMIC != 0 && report.hit_handle == 99);
    assert!(report.traffic_hit.is_some_and(|time| time > 1.3 && time < 2.6));
}

#[test]
fn a_deeper_contact_costs_more_and_a_shallow_one_less_than_stopping() {
    let world = moving(12.0);
    let settings = Settings {
        desired_speed: 8.0,
        horizon: 1.0,
        progress_weight: 6.5,
        speed_weight: 2.5,
        traffic_weight: 2.5,
        ..Settings::default()
    };
    let passing = |x| {
        let actor = standing_actor(vec3(x, 4.0, 0.0), false);
        only(&world, &[actor], steady(Profile::Cruise, 0.0, 8.0, 0.25, 4), &settings)
    };
    let [clear, graze, deep] = [5.0, 2.2, 0.0].map(passing);
    assert!([&clear, &graze, &deep].iter().all(|c| c.report.is_feasible()));
    assert!(clear.score.traffic < graze.score.traffic && graze.score.traffic < deep.score.traffic);
    let actor = standing_actor(vec3(2.2, 4.0, 0.0), false);
    let stop = only(&world, &[actor], steady(Profile::ComfortStop, 0.0, 0.0, 0.25, 4), &settings);
    assert!(graze.score.total < stop.score.total);
}

fn tail(plan: &Plan) -> &Candidate {
    plan.candidates.iter().find(|c| c.trajectory.profile == Profile::PreviousTail).expect("the rest of the last plan")
}

#[test]
fn the_last_plan_goes_on_from_the_measured_car() {
    let first = cruise_on(&crossing(25.0), &strict());
    let there = first.chosen().unwrap().trajectory.samples[2];
    let mut world = crossing(25.0);
    world.ms += 200;
    world.vehicles[0].motion.pose.position.x -= 2.0;
    world.ego = at(admiral(), there.position, there.heading, 0.0);
    world.ego.motion.velocity.y = there.speed;
    assert!(tail(&replan(&world, &first)).report.is_feasible());

    // Pushed to the side, beside a thin pole. The old samples would be a metre clear of it.
    world.vehicles.clear();
    world.ego.motion.pose.position.x += 1.0;
    world.ego.motion.velocity.y = 11.0;
    let mut pole = wall([0.0; 3], [0.04, 0.04, 2.0]);
    pole.pose.position = world.ego.position() + vec3(1.25, 2.0, 0.0);
    world.objects.push(pole);
    let plan = replan(&world, &first);
    let tail = tail(&plan);
    let start = &tail.trajectory.samples[0];
    assert!(start.position.x == world.ego.position().x && near(start.speed, 11.0, 0.01));
    assert!(tail.report.violations & violation::STATIC != 0);
}

#[test]
fn a_pole_between_two_samples_is_hit() {
    let mut world = moving(12.0);
    world.objects.push(wall([0.0, 5.0, 0.0], [0.04, 0.04, 2.0]));
    let jump = || steady(Profile::Cruise, 0.0, 20.0, 0.5, 1);
    assert!(only(&world, &[], jump(), &strict()).report.violations & violation::STATIC != 0);
    // A model without parts blocks nothing, whatever its bounds.
    world.objects[0].parts = Some(Vec::new());
    world.objects[0].bounds = Some(Bounds { min: vec3(-10.0, -10.0, -1.0), max: vec3(10.0, 10.0, 1.0) });
    assert!(only(&world, &[], jump(), &strict()).report.is_feasible());
}

#[test]
fn a_standing_car_can_hold_or_launch() {
    let plan = cruise_on(&moving(0.0), &strict());
    let end = |profile| {
        let fits = |c: &&Candidate| c.trajectory.id == FOLLOW && c.trajectory.profile == profile;
        plan.candidates.iter().find(fits).unwrap().trajectory.end()
    };
    assert!(end(Profile::ComfortStop).distance < 0.05 && end(Profile::ComfortStop).speed < 0.05);
    assert!(end(Profile::Cruise).distance > 15.0 && end(Profile::Cruise).speed > 8.0);
    assert!(plan.chosen().unwrap().trajectory.end().distance > 15.0);
}

#[test]
fn a_place_to_stop_never_raises_the_speed() {
    let path = line(STOP, vec![point(0.0, 0.0, 0.0, 0.0), point(0.0, 8.0, 0.0, 8.0)]);
    let standing = ways(&moving(0.0), &[], &[path], &strict());
    assert_eq!(standing.iter().map(|t| t.profile).collect::<Vec<_>>(), [Profile::ComfortStop, Profile::EmergencyStop]);
    assert!(standing.iter().all(|t| t.end().distance == 0.0));
    let far = [0.0, 10.0, 30.0].map(|y| point(0.0, y, 0.0, y)).into();
    let fast = Settings { desired_speed: 45.0, ..strict() };
    let approach = &ways(&moving(13.0), &[], &[line(STOP, far)], &fast)[0];
    assert!(approach.target_speed == 13.0 && approach.samples[1].speed <= 13.01);
}

#[test]
fn a_car_does_not_launch_into_the_one_ahead() {
    let mut world = moving(0.0);
    world.vehicles.push(at(Vehicle { handle: 2, ..admiral() }, vec3(0.0, 5.6, 0.0), 0.0, 0.0));
    let plan = cruise_on(&world, &strict());
    assert!(plan.best().unwrap().trajectory.end().distance < 0.1);
    let physics = Physics::default();
    let tick = Follower::default().follow(&world.ego, &plan, world.ms, 0.0, &physics, &Following::default());
    // Without a chosen way the driver brakes by itself.
    assert!(tick.is_none_or(|t| t.controls.gas == 0.0 && t.controls.brake > 0.0));
}

#[test]
fn progress_counts_beyond_the_end_of_the_route() {
    let world = moving(12.0);
    let settings = Settings { reject_forecast_hits: false, ..strict() };
    let score = |profile, step: f32| {
        let mut trial = steady(profile, 0.0, 12.0, 0.1, 35);
        for (i, sample) in trial.samples.iter_mut().enumerate() {
            sample.distance = i as f32 * step;
            sample.position.y = sample.distance;
        }
        only(&world, &[], trial, &settings)
    };
    let (inside, beyond) = (score(Profile::Cruise, 1.0), score(Profile::Cruise, 5.0));
    assert!(inside.score.lane.abs() < 0.05 && beyond.score.lane.abs() < 0.05);
    assert!(beyond.score.progress < inside.score.progress);
    assert!(score(Profile::PreviousTail, 5.0).report.violations & violation::TRACKING == 0);
    // Four metres to the left is the oncoming side.
    let settings = Settings { lane_weight: 0.0, oncoming_weight: 1.0, ..settings };
    assert!(only(&world, &[], steady(Profile::Cruise, -4.0, 10.0, 0.1, 8), &settings).score.lane > 0.4);
}

#[test]
fn a_fast_car_may_also_roll_through_slowly() {
    let lane = || line(FOLLOW, vec![point(0.0, 0.0, 0.0, 0.0), point(0.0, 100.0, 0.0, 100.0)]);
    let slow = |desired_speed| -> Vec<f32> {
        let all = ways(&moving(0.0), &[], &[lane()], &Settings { desired_speed, ..strict() });
        all.iter().filter(|t| t.profile == Profile::Slow).map(|t| t.target_speed).collect()
    };
    let fast = slow(45.0);
    assert!(
        fast.len() == 2 && fast.iter().any(|v| near(*v, 8.0, 0.001)) && fast.iter().all(|v| !near(*v, 18.0, 0.001))
    );
    assert_eq!(slow(20.0).len(), 1);

    // Here every option of 15 m/s and more would hit the crossing car, and stopping is not needed.
    let plan = cruise_on(&crossing(30.0), &Settings { desired_speed: 45.0, ..strict() });
    let drives = |c: &&Candidate| matches!(c.trajectory.profile, Profile::Cruise | Profile::Moderate | Profile::Slow);
    assert!(plan.candidates.iter().filter(drives).all(|c| c.trajectory.target_speed < 15.0 || !c.report.is_feasible()));
    let chosen = &plan.chosen().unwrap().trajectory;
    assert!(chosen.profile == Profile::Slow && near(chosen.target_speed, 8.0, 0.001));
}

#[test]
fn a_follower_stops_at_the_destination_and_not_behind_it() {
    let mut world = moving(12.0);
    world.road = road(Vec3::default(), &one_way(&[[0.0; 3], [0.0, 15.0, 0.0]]));
    let lane = line(FOLLOW, vec![point(0.0, 0.0, 0.0, 0.0), point(0.0, 15.0, 0.0, 15.0)]);
    let mut leader = standing_actor(vec3(0.0, 12.0, 0.0), false);
    leader.poses = vec![
        Pose { position: vec3(0.0, 12.0, 0.0), speed: 6.0, ..Pose::default() },
        Pose { time: 3.0, position: vec3(0.0, 30.0, 0.0), speed: 6.0, ..Pose::default() },
    ];
    let settings = Settings { horizon: 4.0, ..Settings::default() };
    let all = ways(&world, &[leader], &[lane], &settings);
    let follow = all.iter().find(|t| t.profile == Profile::Follow).unwrap();
    assert!(follow.end().distance > 12.0 && follow.end().distance <= 14.0);
}

/// 10 m radius.
#[test]
fn the_cornering_speed_follows_the_share_of_grip() {
    let on = |i: i32| {
        let (distance, angle) = (i as f32 * 0.25, i as f32 * 0.025);
        let position = vec3(-10.0 * (1.0 - angle.cos()), 10.0 * angle.sin(), 0.0);
        Point { position, heading: angle, curvature: 0.1, distance }
    };
    let arc = line(FOLLOW, (0..=400).map(on).collect());
    let peak = |cornering_grip| {
        let settings = Settings { horizon: 4.5, desired_speed: 22.0, cornering_grip, ..strict() };
        let all = ways(&moving(0.0), &[], std::slice::from_ref(&arc), &settings);
        let cruise = all.iter().find(|t| t.profile == Profile::Cruise).unwrap();
        cruise.samples.iter().map(|s| s.speed).fold(0.0, f32::max)
    };
    assert!(peak(0.27) > peak(0.09) + 1.5);
}

/// 50 m: an approach, a bend from 18 to 38 m, and a straight.
fn bend(approach: f32, turn: f32) -> Path {
    let mut here = Point::default();
    let mut points = Vec::new();
    for i in 0..=100 {
        let distance = 0.5 * i as f32;
        let k = if distance < 18.0 {
            approach
        } else if distance < 38.0 {
            turn
        } else {
            0.0
        };
        points.push(Point { curvature: k, distance, ..here });
        let middle = here.heading + 0.25 * k;
        here.position = here.position + vec3(-0.5 * middle.sin(), 0.5 * middle.cos(), 0.0);
        here.heading += 0.5 * k;
    }
    line(FOLLOW, points)
}

fn open_road(speed: f32) -> World {
    let mut world = World::default();
    world.road.truncated = true;
    world.ego.motion.velocity.y = speed;
    world
}

fn corner_settings() -> Settings {
    Settings { desired_speed: 45.0, cornering_grip: 0.36, emergency_brake: 9.0, ..Settings::default() }
}

#[test]
fn only_a_bend_allows_harder_braking() {
    let s = corner_settings();
    let world = open_road(25.0);
    let corner = ways(&world, &[], &[bend(0.0, 0.08)], &s);
    let straight = ways(&world, &[], &[bend(0.0, 0.0)], &s);
    assert!(corner.len() == straight.len() && corner.len() >= 5);
    for (c, straight) in corner.iter().zip(&straight) {
        let brakes = -c.samples[1].accel;
        match c.profile {
            Profile::ComfortStop => assert!(brakes <= s.comfort_brake + 0.1),
            Profile::EmergencyStop => assert!(brakes <= s.emergency_brake + 0.1),
            _ => {
                assert!(brakes > s.comfort_brake + 1.0 && brakes <= s.corner_brake + 0.1);
                assert!(-straight.samples[1].accel <= s.comfort_brake + 0.1 && c.samples[1].brake > 0.30);
            }
        }
    }
    // Where the bend starts.
    let entry = |t: &Trajectory| {
        let i = t.samples.iter().position(|s| s.distance >= 18.0).unwrap();
        let (a, b) = (&t.samples[i - 1], &t.samples[i]);
        a.speed.lerp(b.speed, (18.0 - a.distance) / (b.distance - a.distance))
    };
    let gentle = ways(&world, &[], &[bend(0.0, 0.08)], &Settings { corner_brake: s.comfort_brake, ..s });
    assert!(entry(&corner[0]) + 2.0 < entry(&gentle[0]));
}

/// The first planned speed of a car with this grip at the start of a bend that tightens.
fn entry_speed(grip: f64, cornering_grip: f32) -> f32 {
    let (world, settings) = (open_road(20.0), Settings { cornering_grip, ..corner_settings() });
    let physics = Physics { grip, ..Physics::default() };
    let now = Situation { world: &world, actors: &[], physics: &physics };
    generate(now, &[bend(0.019, 0.08)], &settings, None)[0].samples[1].speed
}

#[test]
fn braking_shares_the_grip_with_the_bend() {
    // The same speed in the bend, but more or less grip left to brake for it.
    assert!(entry_speed(11.0, 10.5 / 11.0) + 0.1 < entry_speed(25.0, 10.5 / 25.0));
}

#[test]
fn a_car_with_more_grip_corners_faster() {
    assert!(entry_speed(16.0, 0.7) + 0.1 < entry_speed(29.0, 0.7));
}

#[test]
fn a_sliding_car_keeps_braking() {
    let settings = Settings { step: 0.05, ..corner_settings() };
    let brake = |spin| {
        let mut world = open_road(25.0);
        world.ego.motion.spin.z = spin;
        let stop = ways(&world, &[], &[bend(0.0, 0.0)], &settings).pop().unwrap();
        assert_eq!(stop.profile, Profile::EmergencyStop);
        stop.samples[1].brake
    };
    assert!(brake(1.5) > 0.0 && brake(1.5) == brake(0.0));
}

#[test]
fn wide_and_skidding_rollouts_cost_more() {
    let settings = Settings { comfort_weight: 0.0, ..Settings::default() };
    let trial = |error, skids, step: f32, speed| {
        let trial = steady(Profile::Cruise, 0.0, speed, step, 10);
        Trajectory { tracking_error: error, skidding_steps: skids, ..trial }
    };
    let world = World::default();
    let score = |error, skids, step| only(&world, &[], trial(error, skids, step, 10.0), &settings);
    let (clean, slight, wide) = (score(0.0, 0, 0.1), score(0.5, 0, 0.1), score(2.0, 0, 0.1));
    assert!(clean.score.tracking == 0.0 && slight.score.tracking > 0.0);
    assert!(wide.report.is_feasible() && wide.score.total > slight.score.total);
    assert_eq!(wide.score.tracking, 4.0 * settings.tracking_weight);
    assert!(score(3.0, 0, 0.1).report.is_feasible());
    assert!(score(3.1, 0, 0.1).report.violations & violation::TRACKING != 0);
    let lenient = Settings { reject_tracking_error: false, ..settings.clone() };
    let over = only(&world, &[], trial(3.1, 0, 0.1, 10.0), &lenient);
    assert!(over.report.is_feasible() && over.score.tracking > score(3.0, 0, 0.1).score.tracking);

    // The same share of the time costs the same at any sample rate.
    let (brief, skid) = (score(0.0, 1, 0.1), score(0.0, 10, 0.1));
    assert!(brief.score.total > clean.score.total && skid.score.total > brief.score.total);
    assert!(skid.report.is_feasible() && skid.score.tracking == 0.5 * settings.skid_weight);
    assert!([score(0.0, 5, 0.05), score(0.0, 20, 0.2)].iter().all(|c| c.score.tracking == skid.score.tracking));

    // A little more progress does not make up for metres of drift or a long skid.
    let comfort = Settings { comfort_weight: 0.04, ..settings.clone() };
    for worse in [trial(3.0, 0, 0.1, 10.0), trial(0.0, 10, 0.1, 10.0)] {
        let plan = evaluate(&world, &[], vec![worse, trial(0.0, 0, 0.1, 9.0)], &comfort);
        assert!(plan.selected == Some(1) && plan.candidates[0].report.is_feasible());
    }
}

/// What the car does about something in its way, on the shipped settings.
struct Outcome {
    stops: bool,
    hits: bool,
}

#[derive(Clone, Copy, PartialEq)]
enum Kind {
    Person,
    Player,
    Car,
}

fn approach(kind: Kind, walled: bool, position: Vec3, velocity: Vec3, speed: f32) -> Outcome {
    let mut world = moving(speed);
    world.ms = 1000;
    if kind == Kind::Car {
        let mut car = at(Vehicle { handle: 7, ..admiral() }, position, 0.0, 0.0);
        car.motion.velocity = velocity;
        world.vehicles.push(car);
    } else {
        let mut person = person(7, position, velocity);
        person.player = kind == Kind::Player;
        world.pedestrians.push(person);
    }
    if walled {
        world.objects.push(solid([-2.0, 2.0].map(|x| part([x, 40.0, 0.0], [0.2, 60.0, 2.0])).into()));
    }
    let actors = forecast(&world, &[], &Default::default());
    let plan = cruise(&world, &actors, &Paths::default(), &Settings::default());
    let chosen = plan.chosen().unwrap();
    let hits = chosen.report.hit_handle == 7 && chosen.report.traffic_gap < 0.0;
    Outcome { stops: chosen.trajectory.end().speed < 0.5, hits }
}

#[test]
fn nobody_is_hit_if_there_is_another_way() {
    let still = Vec3::default();
    for speed in [6.0, 12.0, 18.0] {
        for kind in [Kind::Person, Kind::Player, Kind::Car] {
            assert!(!approach(kind, false, vec3(0.0, 24.0, 0.0), still, speed).hits);
        }
        assert!(!approach(Kind::Person, false, vec3(0.0, 24.0, 0.0), still, speed).stops);
        // Someone crossing leaves in time for a slower approach.
        let crossing = approach(Kind::Person, true, vec3(-0.5, 20.0, 0.0), vec3(2.5, 0.0, 0.0), speed);
        assert!(!crossing.hits && !crossing.stops);
        // With nowhere else to go the car stops for a player or a car, but not for a pedestrian.
        if speed <= 12.0 {
            let blocked = approach(Kind::Person, true, vec3(0.0, 12.0, 0.0), still, speed);
            assert!(blocked.hits && !blocked.stops);
        }
        for kind in [Kind::Player, Kind::Car] {
            assert!(!approach(kind, true, vec3(0.0, 28.0, 0.0), still, speed).hits);
        }
    }
}

#[test]
fn working_in_parallel_changes_nothing() {
    let mut world = moving(12.0);
    let other = |i: i32| {
        let side = if i % 2 == 0 { 1.0 } else { -1.0 };
        let position = vec3(side * (4 + 4 * (i % 6 / 2)) as f32, (4 + 10 * (i / 6)) as f32, 0.0);
        at(Vehicle { handle: i + 2, ..admiral() }, position, 0.0, 5.0)
    };
    world.vehicles = (0..36).map(other).collect();
    let actors = forecast(&world, &[], &Default::default());
    let paths = lattice::build(&world, &Paths::default()).paths;
    let settings = Settings::default();
    let mut trials = ways(&world, &actors, &paths, &settings);
    assert!(actors.len() == 36 && paths.len() >= 8 && trials.len() >= 24);
    // One path at a time takes no other thread, and may add a stop of its own.
    let mut one_by_one = Vec::new();
    for path in &paths {
        let all = ways(&world, &actors, std::slice::from_ref(path), &settings);
        let own = |t: &Trajectory| path.id.family != Family::Bypass || t.profile != Profile::EmergencyStop;
        one_by_one.extend(all.into_iter().filter(own));
    }
    assert_eq!(trials.len(), one_by_one.len());
    for (a, b) in trials.iter().zip(&one_by_one) {
        assert!(a.id == b.id && a.profile == b.profile && a.samples == b.samples);
    }
    // One with other times in the middle must not affect those after it.
    trials[12].samples.iter_mut().for_each(|sample| sample.time *= 0.7);
    let together = evaluate(&world, &actors, trials.clone(), &settings);
    for (trial, a) in trials.into_iter().zip(&together.candidates) {
        let b = only(&world, &actors, trial, &settings);
        assert!(a.score.total == b.score.total && a.report.violations == b.report.violations);
        assert!(a.report.traffic_gap == b.report.traffic_gap && a.report.traffic_hit == b.report.traffic_hit);
    }
}

#[test]
fn broken_trajectories_are_never_chosen() {
    let hold = steady(Profile::Cruise, 0.0, 0.0, 0.5, 1);
    let mut broken = hold.clone();
    broken.samples[1].position.x = f32::NAN;
    let plan = evaluate(&World::default(), &[], vec![broken, hold.clone()], &Settings::default());
    assert!(plan.selected == Some(1) && plan.chosen().is_some());
    let mut still = hold;
    still.samples[1].time = 0.0;
    assert!(evaluate(&World::default(), &[], vec![still], &Settings::default()).chosen().is_none());
}

#[test]
fn a_car_that_touches_ours_may_leave_but_none_may_come_closer() {
    let settings = Settings { reject_forecast_hits: true, ..Settings::default() };
    let hold = || steady(Profile::Cruise, 0.0, 0.0, 0.5, 1);
    let small = Bounds { min: vec3(-0.5, -0.5, -0.5), max: vec3(0.5, 0.5, 0.5) };
    let meets = |from: f32, to: f32| {
        let pose = |time, x| Pose { time, position: vec3(x, 0.0, 0.0), ..Pose::default() };
        let poses = vec![pose(0.0, from), pose(0.5, to)];
        let actor = Actor { bounds: small, poses, ..standing_actor(Vec3::default(), false) };
        let report = only(&World::default(), &[actor], hold(), &settings).report;
        assert!(report.is_feasible() || report.hit_handle == 123);
        !report.is_feasible()
    };
    assert!(meets(-16.0, 22.0)); // right through, between two samples
    assert!(!meets(20.0, 20.0) && !meets(0.0, 0.0) && meets(5.0, 1.7));
}

#[test]
fn ties_go_to_the_first_and_no_cost_makes_up_for_a_collision() {
    let clear = Choice { cost: 1.0, gap: 5.0, time: 1.5, ..Choice::default() };
    let invalid = Choice { violations: violation::STATIC, cost: -50.0, gap: -0.5, time: 0.5, ..clear };
    let hold = Choice {
        rank: 2,
        violations: violation::DYNAMIC,
        cost: 100.0,
        gap: -0.5,
        time: 0.1,
        brakes: true,
        holds: true,
    };
    assert_eq!(select(&[invalid, clear, clear]), Some(1));
    assert_eq!(select(&[invalid, hold]), Some(1));
    assert_eq!(select(&[]), None);
}

/// A leader on the road ahead, however high that is.
#[test]
fn leaders_are_seen_on_the_slope_of_the_road() {
    for rise in [-18.0, 18.0] {
        let mut world = World::default();
        world.ego.motion.pose.position.z = 1.0;
        world.road = road(world.ego.position(), &plain(&[[0.0; 3], [0.0, 60.0, rise], [0.0, 90.0, rise]]));
        let there = 1.0 + rise * 2.0 / 3.0;
        // A path without a route is level. The road is not.
        for end in [1.0 + rise, 1.0] {
            let path = || line(PathId::default(), vec![point(0.0, 0.0, 1.0, 0.0), point(0.0, 60.0, end, 60.0)]);
            let follows = |z: f32, enters: bool| {
                let mut actor = standing_actor(vec3(if enters { 10.0 } else { 0.0 }, 40.0, z), false);
                if enters {
                    actor.poses.push(Pose { time: 1.5, position: vec3(0.0, 40.0, z), ..Pose::default() });
                }
                let all = ways(&world, &[actor], &[path()], &Settings::default());
                all.iter().any(|t| t.profile == Profile::Follow)
            };
            assert!(follows(there, false) && !follows(1.0, false));
            assert!(end != 1.0 || (follows(there, true) && !follows(1.0, true)));
        }
        // Height and speed belong to the same moment, and the brakes make up for the slope.
        world.ego.motion.velocity.y = 20.0;
        let path = line(PathId::default(), vec![point(0.0, 0.0, 1.0, 0.0), point(0.0, 60.0, 1.0 + rise, 60.0)]);
        let settings = Settings { desired_speed: 5.0, ..Settings::default() };
        let trial = ways(&world, &[], &[path], &settings).remove(0);
        let first = trial.samples[1];
        assert!(near(first.position.z, 1.0 + first.position.y * rise / 60.0, 0.001) && near(first.speed, 19.05, 0.03));
        assert_eq!(first.brake > 0.28, rise < 0.0);
        let candidates = vec![Candidate { trajectory: trial, ..Candidate::default() }];
        let plan = Plan { candidates, selected: Some(0), ..Plan::default() };
        let (physics, following) = (Physics::default(), Following::default());
        let tick = Follower::default().follow(&world.ego, &plan, 0, rise / 60.0, &physics, &following).unwrap();
        assert_eq!(tick.controls.brake > 0.28, rise < 0.0);
    }
}
