//! How long each stage of a plan takes, without GTA or a recording.
use crate::Result;
use self_driving::entities::road::{Lane, Node, Road, RoadMatch};
use self_driving::entities::traffic::forecast::{self, forecast};
use self_driving::entities::trajectory::evaluate::evaluate;
use self_driving::entities::trajectory::generate::generate;
use self_driving::entities::trajectory::{Settings, Situation, lattice, path};
use self_driving::entities::vehicle::physics::Physics;
use self_driving::entities::vehicle::{Bounds, Handling, Vehicle};
use self_driving::entities::world::World;
use self_driving::shared::math::{vec2, vec3};
use std::time::Instant;

fn scene(traffic: i32) -> World {
    let mut ego = Vehicle {
        handle: 1,
        model: 445,
        bounds: Some(Bounds { min: vec3(-1.14, -2.93, -0.99), max: vec3(1.15, 2.61, 0.87) }),
        handling: Handling {
            wheelbase: Some(3.48),
            steering_lock: Some(0.5236),
            rear_axle: Some(-1.74),
            ..Handling::default()
        },
        has_driver: true,
        status: Vehicle::STATUS_PHYSICS,
        ..Vehicle::default()
    };
    ego.motion.velocity.y = 12.0;
    let other = |i: i32| {
        let mut car = Vehicle { handle: i + 2, ..ego.clone() };
        let side = if i % 2 == 0 { 1.0 } else { -1.0 };
        car.motion.pose.position = vec3(side * (4 + 4 * (i % 6 / 2)) as f32, (4 + 10 * (i / 6)) as f32, 0.0);
        car.motion.velocity.y = 5.0;
        car
    };
    let node = |i: i32| {
        let y = i as f32 * 40.0;
        let lane = Lane { anchor: vec2(0.0, y + 20.0), ..Lane::default() };
        Node { position: vec3(0.0, y, 0.0), lanes: (i < 3).then(|| vec![lane]) }
    };
    World {
        vehicles: (0..traffic).map(other).collect(),
        road: Road {
            matched: Some(RoadMatch::default()),
            nodes: (0..4).map(node).collect(),
            truncated: true,
            available: Some(120.0),
            ..Road::default()
        },
        ego,
        ..World::default()
    }
}

pub fn run() -> Result<()> {
    const WARM_UP: usize = 20;
    const RUNS: usize = 301;
    let settings = Settings { desired_speed: 18.0, ..Settings::default() };
    let physics = Physics::default();
    for traffic in [0, 36] {
        let world = scene(traffic);
        let mut times: [Vec<f64>; 5] = Default::default();
        for run in 0..WARM_UP + RUNS {
            let mut marks = vec![Instant::now()];
            let actors = forecast(&world, &[], &forecast::Settings::default());
            marks.push(Instant::now());
            let paths = lattice::build(&world, &path::Settings::default()).paths;
            marks.push(Instant::now());
            let now = Situation { world: &world, actors: &actors, physics: &physics };
            let trials = generate(now, &paths, &settings, None);
            marks.push(Instant::now());
            let plan = evaluate(&world, &actors, trials, &settings);
            marks.push(Instant::now());
            if plan.chosen().is_none() {
                return Err("no plan".into());
            }
            if run >= WARM_UP {
                let stages = marks.windows(2).map(|pair| pair[1] - pair[0]).chain([marks[4] - marks[0]]);
                times.iter_mut().zip(stages).for_each(|(times, stage)| times.push(stage.as_secs_f64() * 1e6));
            }
        }
        print!("{traffic} actors; median us forecast/paths/rollouts/evaluation/total:");
        for times in &mut times {
            times.sort_by(f64::total_cmp);
            print!(" {:.1}", times[times.len() / 2]);
        }
        println!();
    }
    Ok(())
}
