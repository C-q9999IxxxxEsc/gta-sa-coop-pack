//! The real generators and sample checks, without the planner.
use crate::contact::{footprint, gap, obstacle};
use crate::gauntlet::gauntlet;
use crate::generate::{Motion, mixed};
use crate::random::Stream;
use crate::samples::{path, trajectory};
use crate::world::{Body, road};
use self_driving::entities::trajectory::path::{Family, Point};
use self_driving::entities::trajectory::{Profile, Sample};
use self_driving::shared::math::vec3;

#[test]
fn mixed_worlds_start_clear_of_vehicles_and_scenery() {
    for seed in 0..256 {
        let w = mixed(&mut Stream::new(seed));
        assert!(w.n == 5 && w.lane >= 0 && w.lane < w.lanes);
        let ego = footprint(&w.ego);
        assert!(w.cars().iter().all(|car| gap(&ego, &footprint(car)) >= 0.5), "seed {seed}");
        assert!(w.solids().iter().all(|part| gap(&ego, &obstacle(part)) >= 0.3), "seed {seed}");
    }
}

#[test]
fn lateral_offsets_follow_the_local_road_frame() {
    for seed in 0..256 {
        let mut r = Stream::new(seed);
        let w = road(&mut r, 0.8, 0.15, 5, 25, 55);
        let station = r.pick(-100, 250) as f32;
        let side = r.pick(-40, 40) as f32;
        let (a, b) = (w.at(station, 0.0), w.at(station, side));
        assert!(a.heading == b.heading && a.z == b.z);
        assert!((b.x - a.x - side * a.heading.cos()).abs() < 0.001, "seed {seed}");
        assert!((b.y - a.y - side * a.heading.sin()).abs() < 0.001, "seed {seed}");
    }
}

#[test]
fn straight_motion_agrees_with_path_and_rollout_checks() {
    for speed in 1..=25 {
        for tenths in 1..=20 {
            let (speed, time) = (speed as f32, tenths as f32 * 0.1);
            let distance = speed * time;
            let ego = Body { vy: speed, ..Body::default() };
            let position = vec3(0.0, distance, 0.0);
            path(&ego, Family::Lane, &[Point::default(), Point { position, distance, ..Point::default() }]);
            let start = Sample { speed, ..Sample::default() };
            trajectory(&ego, Profile::Cruise, true, &[start, Sample { time, position, distance, ..start }]);
        }
    }
}

#[test]
fn the_free_way_passes_through_the_middle_of_every_gate() {
    for seed in 0..256 {
        let (w, course) = gauntlet(&mut Stream::new(seed), &mut Motion::default());
        for gate in course.gates() {
            assert_eq!(course.way(gate.at), gate.offset);
            // The gate's own walls leave room for a car driving straight through. In a sharp bend, those of the next
            // gate can stand in the way; the reference driver sorts out such worlds.
            let car = w.at(gate.at, gate.offset).vehicle(1, 0.0, 0.0);
            let own = |q: &&Body| q.hx == 5.0 && q.heading == car.heading && (q.x - car.x).hypot(q.y - car.y) < 12.0;
            for wall in w.solids().iter().filter(own) {
                assert!(gap(&footprint(&car), &obstacle(wall)) > 0.1, "seed {seed}");
            }
        }
    }
}
