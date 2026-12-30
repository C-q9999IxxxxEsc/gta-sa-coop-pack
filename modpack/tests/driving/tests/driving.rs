//! Whole decisions and closed drives: which way of driving is used when, and whether it gets the car there.
mod common;
use common::*;
use self_driving::app::driver::Driver;
use self_driving::app::settings::{Settings, Tunables};
use self_driving::app::view::{self, Mark, Overlay, Paint};
use self_driving::entities::road::{Road, RoutePoint};
use self_driving::entities::scenery::footprint::Footprint;
use self_driving::entities::surroundings::{Senses, Surroundings};
use self_driving::entities::traffic::forecast::forecast;
use self_driving::entities::traffic::tracker::Tracker;
use self_driving::entities::trajectory::path::Settings as Paths;
use self_driving::entities::trajectory::plan::Plan;
use self_driving::entities::trajectory::{self, Situation};
use self_driving::entities::vehicle::physics::{AxleState, Physics};
use self_driving::entities::vehicle::{Bounds, Pedestrian, Vehicle};
use self_driving::entities::world::World;
use self_driving::features::crawl;
use self_driving::features::manoeuvre::Search;
use self_driving::shared::math::{Vec3, vec3, wrap_angle};
use self_driving::widgets::supervisor::mode::{Arbiter, Cruising, Pace};
use self_driving::widgets::supervisor::{Mode, Supervisor, Tuning};
use std::f32::consts::{FRAC_PI_2, PI};

const DT: f64 = 0.04;

#[test]
fn the_shipped_settings_are_the_defaults() {
    let shipped = Settings::new(&Tunables::default(), false);
    assert_eq!(shipped.paths, Paths::default());
    assert_eq!(shipped.driving, trajectory::Settings::default());
    assert_eq!(shipped.follow, Default::default());
    let forecast = self_driving::entities::traffic::forecast::Settings::default();
    assert!(shipped.forecast.horizon == forecast.horizon && shipped.forecast.range == forecast.range);
    assert_eq!(Settings::new(&Tunables::default(), true).driving.desired_speed, 45.0);
    let d = &shipped.driving;
    assert!(d.comfort_brake < d.corner_brake && d.corner_brake < d.emergency_brake);
}

/// Drives the planner with the car model.
struct Drive {
    world: World,
    route: Vec<RoutePoint>,
    revision: u32,
    driver: Driver,
    settings: Settings,
    car: AxleState,
    /// The real car, which the planner may know badly.
    physics: Physics,
    ms: u32,
    reversed: f64,
    top_reverse: f64,
    /// The smallest distance between the middles of our car and another actor.
    closest: f32,
    disturbance: f32,
}

impl Drive {
    fn new(ego: Vehicle, route: Vec<RoutePoint>) -> Drive {
        Drive {
            car: AxleState::of(&ego),
            physics: Physics::from(&ego.handling),
            world: world(ego, &route),
            route,
            revision: 1,
            driver: Driver::default(),
            settings: Settings::new(&Tunables::default(), false),
            ms: 1000,
            reversed: 0.0,
            top_reverse: 0.0,
            closest: f32::MAX,
            disturbance: 0.0,
        }
    }

    fn wall(&mut self, center: [f32; 3], half: [f32; 3]) {
        self.world.objects.push(wall(center, half));
    }

    fn y(&self) -> f64 {
        self.car.y
    }

    fn heading(&self) -> f32 {
        wrap_angle(self.car.heading as f32)
    }

    fn mode(&self) -> Mode {
        self.driver.supervisor.mode()
    }

    /// To the nearest wall.
    fn gap(&self) -> f32 {
        let body = Footprint::new(&BOX.part(), self.world.ego.position().xy(), self.heading(), 0.0);
        let walls = self.world.objects.iter().flat_map(|o| o.solids());
        walls.map(|part| body.gap(&Footprint::new(&part, origin(), 0.0, 0.0))).fold(1e6, f32::min)
    }

    fn step(&mut self) {
        self.ms += 40;
        self.world.ms = self.ms;
        let end = self.route[self.route.len() - 1].position.xy();
        self.world.road = Road::ahead(self.world.ego.position(), &self.route, 1.0, self.revision, end);
        let world = &self.world;
        let out = self.driver.step(&world.ego, |_| world.clone(), self.revision, &self.settings, self.ms, false);
        let from = self.car;
        self.car = self.physics.simulate(&from, &out.controls, DT);
        let a = self.car;
        if a.speed < 0.0 {
            self.reversed += (a.x - from.x).hypot(a.y - from.y);
            self.top_reverse = self.top_reverse.max(-a.speed);
        }
        self.disturbance = self.disturbance.max(self.driver.follower.disturbance().abs());
        let ego = &mut self.world.ego;
        ego.motion.pose = pose(vec3(a.x as f32, a.y as f32, 0.0), a.heading as f32);
        let (forward, right) = (ego.motion.pose.forward, ego.motion.pose.right);
        ego.motion.velocity = forward * a.speed as f32 + right * a.side as f32;
        ego.motion.spin.z = a.yaw_rate as f32;
        (ego.steer, ego.gas, ego.gear) = (out.controls.steer as f32, out.controls.gas as f32, a.gear);
        let at = ego.position();
        let others = self.world.vehicles.iter_mut().map(|v| &mut v.motion);
        for motion in others.chain(self.world.pedestrians.iter_mut().map(|p| &mut p.motion)) {
            motion.pose.position = motion.pose.position + motion.velocity * DT as f32;
            self.closest = self.closest.min(distance(at, motion.pose.position));
        }
    }

    /// Until `done`: the seconds it took, if it was in time.
    fn until(&mut self, seconds: f32, done: impl Fn(&Drive) -> bool) -> Option<f32> {
        let from = self.ms;
        while self.ms - from < (seconds * 1000.0) as u32 {
            if done(self) {
                return Some((self.ms - from) as f32 * 0.001);
            }
            self.step();
            assert!(self.gap() > -0.06, "hit a wall at {:?}", self.world.ego.position());
        }
        None
    }

    fn run(&mut self, seconds: f32) {
        self.until(seconds, |_| false);
    }

    fn arrives(&mut self, seconds: f32) -> bool {
        let end = self.route[self.route.len() - 1].position;
        self.until(seconds, |d| distance(d.world.ego.position(), end) < 8.0).is_some()
    }
}

fn small(route: Vec<RoutePoint>) -> Drive {
    Drive::new(small_car(), route)
}

/// Northbound past the car, at this distance to its right.
fn northbound(x: f32) -> Vec<RoutePoint> {
    one_way(&[[x, -40.0, 0.0], [x, 80.0, 0.0]])
}

fn two_lanes() -> Vec<RoutePoint> {
    vec![node(-1.75, -60.0, 0.0, 1.75, 1, 1), node(-1.75, 60.0, 0.0, 1.75, 1, 1)]
}

/// Facing the wrong way.
fn turned() -> Drive {
    Drive::new(at(small_car(), Vec3::default(), PI, 0.0), two_lanes())
}

/// Collision boxes are approximate, so a stopped car can start inside a margin or touching something.
#[test]
fn touching_something_does_not_hold_the_car() {
    let drive = |center, half| {
        let mut drive = small(one_way(&[[0.0; 3], [0.0, 60.0, 0.0]]));
        drive.wall(center, half);
        drive
    };
    for gap in [0.02, 0.0, -0.05] {
        let mut beside = drive([1.1 + gap, 10.0, 0.0], [0.1, 40.0, 2.0]);
        assert!(beside.until(5.0, |d| d.y() > 15.0 || d.gap() < gap - 0.06).is_some() && beside.gap() >= gap - 0.06);
        let mut nose = drive([0.0, 2.1 + gap, 0.0], [1.2, 0.1, 2.0]);
        assert!(nose.until(5.0, |d| d.y() > 5.0 || d.gap() < gap - 0.06).is_some() && nose.gap() >= gap - 0.06);
    }
    // The car cannot really be a metre inside something solid.
    let mut inside = drive([0.0; 3], [3.0, 3.0, 2.0]);
    for _ in 0..125 {
        inside.step();
    }
    assert!(inside.y() > 15.0);
}

#[test]
fn the_car_backs_off_a_wall_once_and_goes_round() {
    let mut drive = small(northbound(0.0));
    drive.wall([0.0, 2.12, 0.0], [3.0, 0.1, 2.0]);
    assert!(drive.until(12.0, |d| d.y() > 10.0).is_some_and(|t| t < 9.0));
    assert!(drive.reversed > 1.0 && drive.reversed < 13.0);
}

#[test]
fn the_car_backs_all_the_way_out_of_an_alley() {
    let mut drive = small(northbound(8.0));
    drive.wall([0.0, 2.5, 0.0], [2.3, 0.1, 2.0]);
    drive.wall([-2.3, -11.0, 0.0], [0.1, 13.5, 2.0]);
    drive.wall([2.3, -11.0, 0.0], [0.1, 13.5, 2.0]);
    assert!(drive.until(25.0, |d| d.car.x > 6.0 && d.y() > 0.0).is_some_and(|t| t < 20.0));
    assert!(drive.reversed > 22.0 && drive.top_reverse < 6.5);
}

#[test]
fn a_route_behind_the_car_is_reason_enough_to_turn_round() {
    let mut drive = turned();
    assert!(drive.until(12.0, |d| d.heading().abs() < 0.5).is_some_and(|t| t < 8.0));
    assert!(drive.until(6.0, |d| d.mode() != Mode::Manoeuvre).is_some());
}

#[test]
fn only_another_destination_interrupts_a_manoeuvre() {
    let mut drive = turned();
    assert!(drive.until(3.0, |d| d.car.speed.abs() > 1.0).is_some() && drive.mode() == Mode::Manoeuvre);
    drive.revision = 2;
    drive.step();
    drive.step();
    assert!(drive.mode() == Mode::Manoeuvre && drive.car.speed.abs() > 1.0);
    // The other lane leads straight on to the new place.
    drive.route = vec![node(1.75, 60.0, 0.0, 1.75, 1, 1), node(1.75, -260.0, 0.0, 1.75, 1, 1)];
    drive.revision = 3;
    drive.run(0.3);
    assert!(drive.mode() != Mode::Manoeuvre);
}

#[test]
fn the_car_waits_for_someone_behind_it() {
    let mut drive = small(northbound(0.0));
    drive.wall([0.0, 2.12, 0.0], [5.0, 0.1, 2.0]);
    drive.wall([-2.3, -11.0, 0.0], [0.1, 13.0, 2.0]);
    drive.wall([2.3, -11.0, 0.0], [0.1, 13.0, 2.0]);
    drive.world.pedestrians.push(person(9, vec3(0.0, -3.0, 0.0), Vec3::default()));
    drive.run(5.0);
    assert!(drive.reversed < 0.3);
    drive.world.pedestrians.clear();
    drive.run(6.0);
    assert!(drive.reversed > 5.0);
}

#[test]
fn a_walled_in_car_waits_until_there_is_a_way_out() {
    let mut drive = small(two_lanes());
    for y in [3.0, -3.0] {
        drive.wall([0.0, y, 0.0], [4.0, 0.1, 2.0]);
    }
    for x in [-2.0, 2.0] {
        drive.wall([x, 0.0, 0.0], [0.1, 4.0, 2.0]);
    }
    drive.run(6.0);
    assert!(drive.y().abs() < 1.2); // no rocking to and fro
    drive.world.objects.remove(0);
    assert!(drive.until(8.0, |d| d.y() > 10.0).is_some());
}

/// The game searches in the background, with the same result.
#[test]
fn a_background_search_finds_the_way_and_can_be_abandoned() {
    for finish in [true, false] {
        let mut drive = turned();
        drive.settings.search = Search::Worker;
        assert!(drive.until(1.0, |d| d.mode() == Mode::Manoeuvre).is_some());
        if !finish {
            continue; // the driver is gone while the search may still run
        }
        for _ in 0..2000 {
            if drive.car.speed.abs() >= 1.0 {
                break;
            }
            drive.step();
            std::thread::sleep(std::time::Duration::from_millis(2));
        }
        assert!(drive.until(12.0, |d| d.heading().abs() < 0.5).is_some());
    }
}

fn block(handle: i32, x: f32, y: f32, heading: f32, bounds: Bounds) -> Vehicle {
    let car = Vehicle { handle, bounds: Some(bounds), has_driver: false, status: 4, ..admiral() };
    at(car, vec3(x, y, 0.0), heading, 0.0)
}

/// A drive of an Admiral that never may hit anyone.
fn careful(speed: f32, heading: f32, route: &[[f32; 3]], pace: f32) -> Drive {
    let mut drive = Drive::new(at(admiral(), Vec3::default(), heading, speed), one_way(route));
    drive.settings.driving.reject_forecast_hits = true;
    drive.settings.driving.desired_speed = pace;
    drive
}

const CORNER: [[f32; 3]; 3] = [[0.0; 3], [0.0, 60.0, 0.0], [-55.0, 60.0, 0.0]];
const STRAIGHT: [[f32; 3]; 3] = [[0.0; 3], [0.0, 45.0, 0.0], [0.0, 85.0, 0.0]];

#[test]
fn a_corner_is_taken_from_a_standstill_also_by_a_weaker_car_than_expected() {
    let mut drive = careful(0.0, 0.0, &CORNER, 14.0);
    assert!(drive.arrives(16.0));
    let mut weaker = careful(0.0, 0.0, &CORNER, 14.0);
    weaker.physics.grip *= 0.80;
    weaker.physics.scale_thrust(0.80);
    assert!(weaker.arrives(18.0));
    assert!(weaker.disturbance > 1.5 * drive.disturbance, "{} {}", weaker.disturbance, drive.disturbance);
}

#[test]
fn the_car_yields_to_whoever_crosses() {
    let mut car = careful(12.0, 0.0, &STRAIGHT, 13.0);
    car.world.vehicles.push(at(Vehicle { handle: 50, ..admiral() }, vec3(22.0, 32.0, 0.0), FRAC_PI_2, 9.0));
    assert!(car.arrives(14.0) && car.closest > 3.2);
    let mut walker = careful(10.0, 0.0, &STRAIGHT, 12.0);
    walker.world.pedestrians.push(person(77, vec3(-4.0, 28.0, 0.0), vec3(1.5, 0.0, 0.0)));
    assert!(walker.arrives(14.0) && walker.closest > 2.0);
}

const SHORT: [[f32; 3]; 3] = [[0.0; 3], [0.0, 35.0, 0.0], [0.0, 70.0, 0.0]];

#[test]
fn a_wedged_car_backs_out_and_passes() {
    let mut drive = careful(0.0, 0.0, &SHORT, 12.0);
    drive.world.vehicles = vec![block(61, 0.3, 6.2, 0.0, ADMIRAL), block(62, 3.2, 2.5, 0.0, ADMIRAL)];
    assert!(drive.arrives(20.0) && drive.reversed > 0.5 && drive.top_reverse > 0.5);
}

/// From live drives at a downtown junction.
#[test]
fn contact_does_not_rule_out_the_way_out() {
    // A car we scraped, abandoned against our front left corner.
    let mut drive = careful(0.0, 0.0, &SHORT, 12.0);
    drive.world.vehicles.push(block(63, -3.6, 4.0, 0.92, ADMIRAL));
    drive.world.pedestrians.push(Pedestrian { model: 103, ..person(78, vec3(-3.2, 1.1, 0.0), Vec3::default()) });
    assert!(drive.arrives(20.0));
    // Alongside a stopped car whose driver stays in.
    const OTHER: Bounds = Bounds { min: vec3(-1.06, -2.66, -0.9), max: vec3(1.06, 2.66, 0.8) };
    for side in [-3.06, -3.10, -3.16, -3.20, -3.22, -3.28] {
        let mut drive = careful(0.0, 0.26, &[[0.0; 3], [-6.0, 35.0, 0.0], [-12.0, 70.0, 0.0]], 12.0);
        let place = drive.world.ego.motion.pose;
        let at = place.right * side + place.forward * 0.7;
        let beside = Vehicle { has_driver: true, status: 3, ..block(64, at.x, at.y, -0.13, OTHER) };
        drive.world.vehicles.push(beside);
        assert!(drive.arrives(14.0), "{side}");
    }
}

struct Decision {
    supervisor: Supervisor,
    plan: Plan,
}

fn decide(mut supervisor: Supervisor, mut world: World, paths: &Paths, driving: &trajectory::Settings) -> Decision {
    supervisor.observe(&mut world);
    let actors = forecast(&world, &[], &Default::default());
    let now = Situation { world: &world, actors: &actors, physics: &Physics::default() };
    let plan = supervisor.plan(now, Tuning { paths, driving }, None, &Default::default(), Search::Inline);
    Decision { supervisor, plan }
}

/// Losing the route's paths at speed must not mean full braking while a turn is still open.
#[test]
fn a_turn_off_the_route_beats_full_braking() {
    let mut gap = straight(at(small_car(), Vec3::default(), 0.0, 10.0));
    gap.ms = 1000;
    // The only gap is 3 m wide and 4.5 m to the left.
    let walls = vec![part([10.0, 22.0, 0.0], [13.0, 0.2, 2.0]), part([-10.0, 22.0, 0.0], [4.0, 0.2, 2.0])];
    gap.objects.push(solid(walls));
    // Far enough ahead to reach the gap, whatever the shipped horizon is.
    let paths = Paths { preview: 2.5, ..Paths::default() };
    let driving = trajectory::Settings { horizon: 2.5, ..trajectory::Settings::default() };
    let through = decide(Supervisor::default(), gap, &paths, &driving);
    assert_eq!(through.supervisor.mode(), Mode::Cruise);
    let end = through.plan.chosen().unwrap().trajectory.end();
    assert!(end.speed > 2.0 && end.position.x < -2.0);

    // Sliding across the road: the route has no path from here, but the car can steer back.
    let mut across = straight(small_car());
    across.ego = at(small_car(), Vec3::default(), 1.4, 8.0);
    across.ms = 1000;
    let back = decide(Supervisor::default(), across, &Paths::default(), &Default::default());
    let end = back.plan.chosen().unwrap().trajectory.end();
    assert!(end.speed > 2.0 && end.heading < 1.0);
}

/// When a car boxed in by others starts to push.
fn pushes_after(gap: f32, behind: bool, player: bool) -> Option<u32> {
    let mut supervisor = Supervisor::default();
    for ms in (0..=6000).step_by(100) {
        let mut world = straight(small_car());
        world.ms = 1000 + ms;
        let block = |handle, side: f32| {
            let car = Vehicle { handle, has_driver: true, player, ..small_car() };
            at(car, vec3(0.0, side * (4.0 + gap), 0.0), 0.0, 0.0)
        };
        world.vehicles.push(block(5, 1.0));
        if behind {
            world.vehicles.push(block(6, -1.0));
        }
        let decision = decide(supervisor, world, &Paths::default(), &Default::default());
        if decision.supervisor.is_pushing() {
            assert!(decision.plan.chosen().is_some() && decision.plan.min_throttle > 0.3);
            return Some(ms);
        }
        supervisor = decision.supervisor;
    }
    None
}

#[test]
fn a_boxed_in_car_waits_and_then_pushes_but_never_a_player_or_a_queue() {
    assert!(pushes_after(0.15, true, false).is_some_and(|ms| (3000..4000).contains(&ms)));
    assert_eq!(pushes_after(0.15, true, true), None);
    assert_eq!(pushes_after(2.0, false, false), None);
}

#[test]
fn crawling_leads_back_to_the_route() {
    let mut world = straight(small_car());
    world.ego = at(small_car(), vec3(-14.0, 0.0, 0.0), 0.0, 4.0);
    let now = Situation { world: &world, actors: &[], physics: &Physics::default() };
    let plan = crawl::plan(now, &Paths::default(), &Default::default(), &Surroundings::new(&world));
    let end = plan.chosen().unwrap().trajectory.end();
    assert!(end.position.x > -13.0 && end.heading < -0.3);
}

#[test]
fn a_car_across_the_way_is_noticed_once_it_stands() {
    let mut world = World { ego: small_car(), ..World::default() };
    let across = Vehicle { handle: 41, has_driver: true, ..small_car() };
    world.vehicles.push(at(across, vec3(0.0, 5.0, 0.0), FRAC_PI_2, 0.0));
    let mut tracker = Tracker::default();
    let mut sense = |world: &mut World, ms, x| {
        world.ms = ms;
        world.vehicles[0].motion.pose.position.x = x;
        tracker.observe(world);
        Surroundings::new(world).sense(&world.ego, 0.04)
    };
    assert!(sense(&mut world, 0, 0.0).clear_ahead > 18.0);
    assert!(!sense(&mut world, 1500, 0.49).is_boxed_in);
    let standing = sense(&mut world, 1501, 0.49);
    assert!(standing.is_boxed_in && near(standing.clear_ahead, 2.0, 0.001));
    assert!(!sense(&mut world, 1600, 0.51).is_boxed_in); // it moved in all, not since the last look
    world.vehicles[0].has_driver = false;
    assert!(sense(&mut world, 1700, 0.51).is_boxed_in);
    world.vehicles[0].motion.pose.position.z = 8.0;
    assert!(sense(&mut world, 1800, 0.51).clear_ahead > 18.0);
}

const FREE: Senses = Senses {
    position: self_driving::shared::math::vec2(0.0, 0.0),
    speed: 0.0,
    elapsed: 0.04,
    throttle: 0.0,
    clear_ahead: 24.0,
    vehicle_gap: 1e6,
    is_boxed_in: false,
    complete: true,
};

#[test]
fn crawling_starts_and_ends_at_different_distances() {
    let mut arbiter = Arbiter::default();
    let open = Cruising { reach: 25.0, heading_error: 0.0 };
    let mut pace =
        |speed, clear_ahead, cruising: &Cruising| arbiter.update(&Senses { speed, clear_ahead, ..FREE }, cruising);
    assert_eq!(pace(5.0, 5.0, &open), Pace::Cruise);
    assert_eq!(pace(4.99, 5.0, &open), Pace::Crawl);
    assert_eq!(pace(4.99, 18.0, &open), Pace::Crawl);
    assert_eq!(pace(4.99, 19.0, &Cruising { heading_error: -25.0, ..open }), Pace::Crawl);
    assert_eq!(pace(4.99, 19.0, &Cruising { reach: 0.0, ..open }), Pace::Crawl);
    assert_eq!(pace(4.99, 19.0, &open), Pace::Cruise);
}

/// Neither time nor rocking without gas counts.
#[test]
fn only_a_car_that_pushes_without_moving_is_held() {
    let open = Cruising { reach: 25.0, heading_error: 0.0 };
    let mut arbiter = Arbiter::default();
    let mut run = |throttle, speed, ticks| {
        for _ in 0..ticks {
            arbiter.update(&Senses { throttle, speed, elapsed: 0.075, ..FREE }, &open);
        }
        arbiter.is_held()
    };
    assert!(!run(0.0, 0.0, 100) && !run(1.0, 0.0, 7));
    assert!(!run(1.0, 1.6, 1)); // it moves after all
    assert!(!run(1.0, 0.0, 7) && run(1.0, 0.0, 1));
}

#[test]
fn a_snapshot_is_only_taken_when_a_plan_is_due() {
    let mut world = straight(at(Vehicle { handle: 2, ..admiral() }, Vec3::default(), 0.0, 12.0));
    let settings = Settings::new(&Tunables::default(), false);
    let mut driver = Driver::default();
    let mut samples = 0;
    let mut tick = |world: &mut World, ms, route| {
        world.ms = ms;
        let sample = |_: &mut _| {
            samples += 1;
            world.clone()
        };
        let out = driver.step(&world.ego, sample, route, &settings, ms, false);
        (out.replanned, samples)
    };
    assert_eq!(tick(&mut world, 100, 1), (true, 1));
    assert_eq!(tick(&mut world, 130, 1), (false, 1));
    assert_eq!(tick(&mut world, 175, 1), (true, 2)); // the interval has passed
    assert_eq!(tick(&mut world, 180, 2), (true, 3)); // another route
    assert_eq!(tick(&mut world, 120, 2), (true, 4)); // the clock went back
    world.ego.handle = 3;
    assert_eq!(tick(&mut world, 125, 2), (true, 5));
}

/// A new route forgets the plan, not the scenery.
#[test]
fn scenery_outlives_a_route() {
    let mut world = straight(small_car());
    world.objects.push(wall([20.0, 0.0, 0.0], [1.0, 1.0, 1.0]));
    let mut driver = Driver::default();
    let settings = Settings::new(&Tunables::default(), false);
    let mut known = Vec::new();
    for ms in [100, 200] {
        world.ms = ms;
        let sample = |memory: &mut self_driving::entities::scenery::memory::SceneryMemory| {
            known.push(memory.objects().len());
            world.clone()
        };
        driver.step(&world.ego, sample, 1, &settings, ms, false);
        driver.change_route();
        assert!(driver.planned.is_none());
    }
    assert_eq!(known, [0, 1]);
}

/// What the HUD shows of a standing world.
fn marks(world: &World, overlay: Overlay) -> Vec<Mark> {
    let mut driver = Driver::default();
    let settings = Settings::new(&Tunables::default(), false);
    driver.step(&world.ego, |_| world.clone(), 1, &settings, world.ms, false);
    let mut out = Vec::new();
    view::draw(&driver, overlay, world.ms, &mut |mark| out.push(mark));
    out
}

#[test]
fn each_view_shows_more() {
    let mut world = straight(at(admiral(), Vec3::default(), 0.0, 12.0));
    world.ms = 1000;
    world.vehicles.push(at(Vehicle { handle: 2, ..admiral() }, vec3(0.0, 14.0, 0.0), 0.0, 6.0));
    world.vehicles.push(at(Vehicle { handle: 3, ..admiral() }, vec3(20.0, 40.0, 0.0), 0.0, 6.0));
    world.objects.push(wall([-12.0, 15.0, 0.5], [0.5, 0.5, 2.0]));
    let count = |marks: &[Mark], paint| marks.iter().filter(|mark| mark.paint == paint).count();
    let [path, options, all] = [Overlay::Path, Overlay::Options, Overlay::World].map(|o| marks(&world, o));
    let ribbon = path.iter().filter(|mark| mark.corners == 4).count();
    assert!(ribbon > 10 && [&options, &all].iter().all(|m| m.iter().filter(|m| m.corners == 4).count() == ribbon));
    // Each vehicle is an outline of four lines.
    assert!(count(&path, Paint::Actor) <= 4 && count(&all, Paint::Actor) == 8);
    assert!(count(&path, Paint::Solid) == 0 && count(&all, Paint::Solid) == 8);
    assert!(count(&path, Paint::Option) == 0 && count(&options, Paint::Option) > 10);
    // Everything lies on the road, not at the height of the cars' middles.
    let road = -0.89;
    assert!(path.iter().flat_map(|mark| mark.points).all(|p| near(p.z, road, 0.2)));
}

#[test]
fn nothing_is_shown_without_a_plan() {
    let mut shown = 0;
    view::draw(&Driver::default(), Overlay::World, 0, &mut |_| shown += 1);
    assert_eq!(shown, 0);
}
