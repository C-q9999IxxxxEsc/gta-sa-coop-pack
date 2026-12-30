//! The car model, its pedals and the controller that follows a trajectory.
mod common;
use common::*;
use self_driving::entities::trajectory::plan::{Candidate, Direction, Plan};
use self_driving::entities::trajectory::{Sample, Trajectory};
use self_driving::entities::vehicle::pedals::{Pedals, Request};
use self_driving::entities::vehicle::physics::{
    AxleState, Controls, Drive, Gear, Grip, Physics, Transmission, grade_resistance,
};
use self_driving::entities::vehicle::{Handling, Vehicle};
use self_driving::features::follow::{Follower, Settings, Tick};
use self_driving::shared::math::vec3;

const DT: f64 = 0.04;

fn rolling(speed: f64) -> AxleState {
    AxleState { speed, ..AxleState::default() }
}

fn gas(gas: f64) -> Controls {
    Controls { gas, ..Controls::default() }
}

fn brake(brake: f64) -> Controls {
    Controls { brake, ..Controls::default() }
}

#[test]
fn the_previous_gear_decides_where_two_overlap() {
    let model = Physics::default();
    let lower = model.simulate(&rolling(17.0), &gas(1.0), DT);
    let higher = model.simulate(&AxleState { gear: 3, ..rolling(17.0) }, &gas(1.0), DT);
    assert!(lower.gear == 2 && higher.gear == 3 && lower.speed > higher.speed);
    assert_eq!(model.simulate(&rolling(17.0), &Controls::default(), 0.0).gear, -1);
}

#[test]
fn locked_wheels_slide_straight_on_with_less_grip() {
    let model = Physics::default();
    let start = AxleState { gear: 3, ..rolling(17.0) };
    let first = model.simulate(&start, &brake(1.0), DT);
    let held = model.simulate(&first, &Controls { steer: 0.3, ..brake(1.0) }, DT);
    assert!(held.gear == 2 && held.front == Grip::Locked && held.rear == Grip::Locked);
    assert!(held.yaw_rate == 0.0 && held.side == 0.0);
    let loss = |a: &AxleState, b: &AxleState| (a.speed - b.speed) / DT - model.drag * a.speed * a.speed;
    assert!((loss(&start, &first) - 29.25).abs() < 1e-8);
    assert!((loss(&first, &held) - 26.325).abs() < 1e-8);
    let released = model.simulate(&held, &gas(1.0), DT);
    assert!(released.front == Grip::Rolling && released.rear == Grip::Rolling);
    let stopped = model.simulate(&released, &brake(1.0), 1.0);
    assert_eq!(stopped.speed, 0.0);
    assert_eq!(model.simulate(&stopped, &brake(1.0), DT).y, stopped.y);
}

#[test]
fn reverse_thrust_ends_at_its_top_speed() {
    const TOP: f64 = 11.354;
    let model = Physics::default();
    let fast = model.simulate(&rolling(-11.35), &gas(-1.0), 0.033);
    assert!(fast.gear == 0 && fast.speed < -TOP);
    let coasting = model.simulate(&fast, &gas(-1.0), 0.047);
    assert!(coasting.speed > fast.speed && coasting.speed < -TOP);
    assert_eq!(model.simulate(&coasting, &brake(1.0), 1.0).speed, 0.0);
}

#[test]
fn left_and_right_are_symmetric() {
    let model = Physics::default();
    let start = AxleState { gear: 3, ..rolling(17.0) };
    let turn = |steer| model.simulate(&start, &Controls { steer, ..gas(0.24) }, DT);
    let (left, right) = (turn(0.3), turn(-0.3));
    assert!(left.x < 0.0 && left.x == -right.x && left.y == right.y && left.side == -right.side);
    assert!(left.heading > 0.0 && left.heading == -right.heading);
    assert!(left.front == Grip::Skidding && left.rear == Grip::Rolling);
}

/// Measured at LS airport: a launch, then alternate steering at 24% gas.
#[test]
fn a_recorded_trial_ends_at_the_recorded_speed() {
    let model = Physics::default();
    let mut car = AxleState::default();
    for i in 0..130 {
        let launch = i < 50;
        let steer = if launch { 0.0 } else { [-0.3, 0.3][i / 10 % 2] };
        let controls = Controls { steer, ..gas(if launch { 1.0 } else { 0.24 }) };
        car = model.simulate(&car, &controls, [0.033337, 0.047][i % 2]);
        if i == 49 {
            assert!((car.speed - 17.87).abs() < 0.3);
        }
    }
    assert!((car.speed.hypot(car.side) - 13.09).abs() < 0.7);
}

#[test]
fn a_player_gets_less_steering_at_speed_as_in_the_game() {
    let model = Physics::default();
    let sliding = |speed, side| AxleState { side, ..rolling(speed) };
    let share = |steer, state: AxleState| model.player_steering(steer, &state, false);
    assert!([0.0, -28.0, 14.0].into_iter().all(|speed| share(0.1, rolling(speed)) == 1.0));
    // The same sum in GTA units: tarmac 4.5, traction multiplier .65, speed in m/s / 50.
    let traction = 0.65 * 0.004 * 0.25;
    for speed in [18.0, 22.0, 28.0, 34.0_f64] {
        let sine: f64 = 4.5 * traction * 4.0 * 4.0 / (speed * speed / 2500.0);
        let gta = sine.min(1.0).asin() / model.steering_lock;
        assert!(gta < 1.0 && (share(0.1, rolling(speed)) - gta).abs() < 1e-9);
        assert_eq!(share(0.01, rolling(speed)), share(-0.5, rolling(speed)));
    }
    // Countersteering and the handbrake keep the whole angle. Sliding into the turn does not.
    assert!(share(-0.1, sliding(28.0, 2.6)) == 1.0 && share(0.1, sliding(28.0, -2.6)) == 1.0);
    assert!(share(-0.1, sliding(28.0, 2.4)) < 1.0 && share(0.1, sliding(28.0, -2.4)) < 1.0);
    assert!(share(0.1, sliding(28.0, 2.6)) < 1.0 && share(-0.1, sliding(28.0, -2.6)) < 1.0);
    assert_eq!(model.player_steering(0.1, &rolling(28.0), true), 1.0);

    // Off by default. When on, it equals sending the narrowed angle.
    let turn = |steer, steering_cut| {
        model.simulate(&rolling(28.0), &Controls { steer, steering_cut, ..Controls::default() }, DT).yaw_rate
    };
    let narrowed = turn(0.1 * share(0.1, rolling(28.0)), false);
    assert!(turn(0.1, true) == narrowed && narrowed < turn(0.1, false));
}

fn taxi() -> (Handling, Transmission) {
    let gear = |max, up, down| Gear { max, up, down };
    let transmission = Transmission {
        acceleration: 0.00152,
        inertia: 0.0,
        max_speed: 40.0,
        max_reverse: -10.0,
        drive: Drive::Front,
        boost: 3,
        count: 5,
        gears: [
            gear(-10.0, -0.5, -10.0),
            gear(12.0, 8.0, -0.5),
            gear(22.0, 16.0, 6.0),
            gear(30.0, 24.0, 13.0),
            gear(36.0, 32.0, 22.0),
            gear(40.0, 40.0, 30.0),
        ],
    };
    let handling = Handling {
        wheelbase: Some(2.7),
        rear_axle: Some(-1.35),
        steering_lock: Some(0.61),
        brake_coefficient: Some(0.00364),
        brake_bias: Some(0.60),
        traction_multiplier: Some(0.80),
        traction_bias: Some(0.45),
        traction_loss: Some(0.75),
        drag: Some(2.2),
        transmission: None,
    };
    (handling, transmission)
}

fn physics(handling: &Handling, transmission: Transmission) -> Physics {
    Physics::from(&Handling { transmission: Some(transmission), ..handling.clone() })
}

#[test]
fn handling_data_sets_forces_and_gears() {
    let (handling, transmission) = taxi();
    let taxi = physics(&handling, transmission);
    let close = |a: f64, b: f64| (a - b).abs() < 1e-5;
    assert!(close(taxi.brake_gain, 36.4) && close(taxi.front_brake, 0.60) && close(taxi.drag, 0.0011));
    assert!(close(taxi.grip, 36.0) && close(taxi.front_grip, 0.45) && close(taxi.sliding, 0.75));
    assert!(close(taxi.full_throttle(&rolling(2.0), false), 12.16));
    assert_eq!(taxi.full_throttle(&rolling(41.0), false), 0.0);
    let first = AxleState { gear: 1, ..rolling(2.0) };
    let next = taxi.simulate(&first, &gas(1.0), 0.05);
    assert!(next.gear == 1 && (next.speed - 2.60778).abs() < 0.002);
    assert_eq!(taxi.simulate(&AxleState { speed: 10.0, ..first }, &Controls::default(), 0.02).gear, 2);

    let rear = physics(&handling, Transmission { drive: Drive::Rear, ..transmission });
    let powered = rear.simulate(&first, &gas(1.0), 0.05);
    assert!(powered.speed > 2.0 && powered.rear == Grip::Rolling);
    // GTA applies the thrust at each driven wheel.
    let all = physics(&handling, Transmission { drive: Drive::All, acceleration: 0.00076, ..transmission });
    assert!(close(all.full_throttle(&rolling(2.0), false), taxi.full_throttle(&rolling(2.0), false)));
}

#[test]
fn a_shift_leaves_the_engines_inertia_alone() {
    let (handling, transmission) = taxi();
    let taxi = physics(&handling, Transmission { inertia: 10.0, ..transmission });
    let start = AxleState { gear: 1, inertia_ratio: 0.8, inertia_smooth: 0.3, ..rolling(10.0) };
    let shifted = taxi.simulate(&start, &gas(1.0), DT);
    assert!(shifted.gear == 2 && shifted.inertia_ratio == 0.8 && shifted.inertia_smooth == 0.3);
    assert!((shifted.speed - (10.0 + (3.04 * 2.6875 - 0.11) * DT)).abs() < 1e-5);
    // The next tick goes on from there.
    let resumed = taxi.simulate(&shifted, &gas(1.0), DT);
    assert!((resumed.inertia_smooth - (0.15 + 0.85 * 0.3)).abs() < 1e-6);
    assert!((taxi.full_throttle(&shifted, false) - 3.04 * 2.6875 * 0.405).abs() < 1e-5);
    // Second gear holds until its downshift threshold.
    let second = |speed| AxleState { gear: 2, speed, ..start };
    assert!(taxi.full_throttle(&second(7.0), false) < taxi.full_throttle(&rolling(7.0), false));
    let down = taxi.simulate(&second(5.0), &gas(1.0), DT);
    assert!(down.gear == 1 && down.inertia_ratio == 0.8 && down.inertia_smooth == 0.3);
    let handbrake = taxi.simulate(&second(5.0), &Controls { handbrake: true, ..Controls::default() }, DT);
    assert!(handbrake.front == Grip::Rolling && handbrake.rear == Grip::Locked);
    let braking = |gas| taxi.simulate(&second(5.0), &Controls { gas, ..brake(0.3) }, DT).speed;
    assert_eq!(braking(0.0), braking(1.0));
}

#[test]
fn a_broken_transmission_falls_back_to_the_measured_engine() {
    let (handling, transmission) = taxi();
    let measured = Physics::from(&handling).full_throttle(&rolling(2.0), false);
    let thrust = |t| physics(&handling, t).full_throttle(&rolling(2.0), false);
    assert_ne!(thrust(transmission), measured);
    assert_eq!(thrust(Transmission { count: 6, ..transmission }), measured); // six slots include reverse
    let mut gears = transmission.gears;
    gears[3] = Gear::default();
    assert_eq!(thrust(Transmission { gears, ..transmission }), measured);
}

/// A plan with one trajectory from the origin.
fn plan(direction: Direction, samples: Vec<Sample>) -> Plan {
    let trajectory = Trajectory { samples, ..Trajectory::default() };
    let candidates = vec![Candidate { trajectory, ..Candidate::default() }];
    Plan { candidates, selected: Some(0), direction, ..Plan::default() }
}

fn sign(direction: Direction) -> f32 {
    if direction == Direction::Reverse { -1.0 } else { 1.0 }
}

/// Keep the speed for a second.
fn steady(direction: Direction, speed: f32, accel: f32) -> Plan {
    let start = Sample { speed, accel, ..Sample::default() };
    plan(direction, vec![start, Sample { time: 1.0, position: vec3(0.0, speed, 0.0), ..start }])
}

fn moving(speed: f32) -> Vehicle {
    let mut car = Vehicle::default();
    car.motion.velocity.y = speed;
    car
}

fn follow_with(follower: &mut Follower, car: &Vehicle, plan: &Plan, ms: u32, grade: f32) -> Tick {
    follower.follow(car, plan, ms, grade, &Physics::from(&car.handling), &Settings::default()).expect("a chosen plan")
}

fn follow(car: &Vehicle, plan: &Plan, grade: f32) -> Tick {
    follow_with(&mut Follower::default(), car, plan, 50, grade)
}

fn reverse(speed: f32, target: f32, accel: f32, grade: f32) -> Controls {
    follow(&moving(speed), &steady(Direction::Reverse, target, accel), grade).controls
}

#[test]
fn reversing_steers_the_rear_axle() {
    let mut car = Vehicle { motion: moving(0.0).motion, ..Vehicle::default() };
    car.motion.pose.heading = 0.2;
    car.handling.rear_axle = Some(-2.0);
    let samples = |speed: f32| {
        let start = Sample { speed, ..Sample::default() };
        vec![start, Sample { time: 1.0, position: vec3(0.0, speed, 0.0), ..start }]
    };
    let back = Plan { speed_cap: 2.0, ..plan(Direction::Reverse, samples(-3.0)) };
    let out = follow(&car, &back, 0.0);
    assert_eq!(out.target_speed, -2.0);
    assert!(near(out.lateral_error, 2.0 * 0.2_f32.sin(), 0.0001));
    assert!(out.controls.steer > 0.0 && out.controls.gas < 0.0);
    assert_eq!(follow(&car, &plan(Direction::Forward, samples(3.0)), 0.0).lateral_error, 0.0);
}

#[test]
fn a_push_still_brakes_before_reversing_and_holds_at_its_end() {
    let push = |plan| Plan { min_throttle: 0.8, speed_cap: 2.0, ..plan };
    let changing = follow(&moving(0.6), &push(steady(Direction::Reverse, -3.0, 0.0)), 0.0).controls;
    assert!(changing.gas == 0.0 && changing.brake > 0.0);
    let parked = follow(&moving(0.0), &push(steady(Direction::Reverse, 0.0, 0.0)), 0.0).controls;
    assert!(parked.gas == 0.0 && parked.handbrake);
}

#[test]
fn pedals_have_limits_in_both_directions() {
    let pedals = |accel| -> Pedals {
        let request = Request { reverse: true, accel, ..Request::default() };
        request.pedals(&rolling(-2.0), &Physics::default(), 0.0, 0.05)
    };
    let (drive, stop) = (pedals(-30.0), pedals(30.0));
    assert!(drive.accel == -8.0 && drive.gas < 0.0);
    assert!(stop.accel == 18.0 && stop.brake > 0.0);
    // At the right speed, small requests must still reach the pedals.
    let (gas, brake, coast) =
        (reverse(-2.0, -2.0, -0.4, 0.0), reverse(-2.0, -2.0, 0.4, 0.0), reverse(-2.0, -2.0, 0.0, 0.0));
    assert!(gas.gas < 0.0 && gas.gas > -0.15 && gas.brake == 0.0);
    assert!(brake.brake > 0.0 && brake.brake < 0.10 && brake.gas == 0.0);
    assert!(coast.gas == 0.0 && coast.brake == 0.0);
}

#[test]
fn hills_help_and_hinder_reversing() {
    let model = Physics::default();
    // Nose uphill: gravity pulls the car back although it is slower than planned.
    let downhill = reverse(-2.0, -2.2, 0.0, 0.10);
    let demand =
        grade_resistance(0.10, model.gravity) - 4.0 * model.drag - 0.2 * f64::from(Settings::default().speed_gain);
    assert!(downhill.gas == 0.0 && (downhill.brake - demand / model.brake_gain).abs() < 1e-5);
    let uphill = reverse(-2.2, -2.0, 0.0, -0.10);
    assert!(uphill.gas < 0.0 && uphill.brake == 0.0);
}

#[test]
fn the_car_brakes_before_it_changes_direction() {
    for direction in [Direction::Reverse, Direction::Forward] {
        let dir = sign(direction);
        for target in [0.0, dir * 2.0] {
            let rolling = follow(&moving(-dir * 0.4), &steady(direction, target, 0.0), 0.0).controls;
            assert!(rolling.gas == 0.0 && rolling.brake > 0.0 && !rolling.handbrake);
        }
        let launch = follow(&moving(0.0), &steady(direction, dir * 0.2, 0.0), 0.0).controls;
        assert!(f64::from(dir) * launch.gas > 0.0 && launch.brake == 0.0 && !launch.handbrake);
    }
    assert!(reverse(0.0, -0.08, -1.0, 0.0).gas < 0.0);
    let hold = reverse(0.0, 0.0, 0.0, 0.0);
    assert!(hold.gas == 0.0 && hold.brake == 1.0 && hold.handbrake);
}

/// The speed stays the same whatever the pedals ask for. Only an interval of unlimited thrust says something about a
/// disturbance.
#[test]
fn disturbances_are_learned_from_thrust_within_its_limits() {
    for direction in [Direction::Forward, Direction::Reverse] {
        let dir = sign(direction);
        let mut follower = Follower::default();
        let mut ms = 0;
        let mut step = |follower: &mut Follower, accel: f32, grade: f32, speed: f32| {
            ms += 50;
            let car = moving(dir * speed);
            let start = Sample { speed: dir * speed, accel: dir * accel, ..Sample::default() };
            let plan = Plan { ms: ms - 50, ..plan(direction, vec![start, Sample { time: 1.0, ..start }]) };
            follow_with(follower, &car, &plan, ms, dir * grade).controls
        };
        let drive = step(&mut follower, 2.0, 0.0, 4.0);
        let brake = step(&mut follower, -2.0, 0.0, 4.0);
        assert!(f64::from(dir) * drive.gas > 0.0 && brake.brake > 0.0);
        let learned = follower.disturbance();
        assert!(near(learned, dir * 2.0 * 0.05 * Settings::default().disturbance_gain, 1e-5));
        let coast = step(&mut follower, 0.0, 0.0, 4.0);
        assert!(coast.gas == 0.0 && coast.brake == 0.0 && follower.disturbance() == learned);
        let cap = if direction == Direction::Reverse { 0.85_f32 } else { 1.0 };
        let saturated = step(&mut follower, 7.0, 0.35, 3.9);
        assert!(saturated.gas.abs() == f64::from(cap) && follower.disturbance() == learned);
        let limited = step(&mut follower, 30.0, 0.0, 4.0);
        assert!(limited.gas.abs() < f64::from(cap) && follower.disturbance() == learned);
        step(&mut follower, 2.0, 0.0, 4.0);
        assert_eq!(follower.disturbance(), learned);
        step(&mut follower, 2.0, 0.0, 4.0);
        assert!(dir * follower.disturbance() > dir * learned);

        // An expired plan, another direction or the handbrake makes it forget.
        let mut expired = follower;
        assert!(follow_with(&mut expired, &moving(0.0), &steady(direction, dir, 0.0), 5000, 0.0).expired);
        assert_eq!(expired.disturbance(), 0.0);
        let mut turned = follower;
        let other = if direction == Direction::Reverse { Direction::Forward } else { Direction::Reverse };
        follow_with(&mut turned, &moving(0.0), &steady(other, -dir * 0.2, 0.0), 600, 0.0);
        assert_eq!(turned.disturbance(), 0.0);
        assert!(step(&mut follower, 0.0, 0.0, 0.0).handbrake && follower.disturbance() == 0.0);
    }
}
