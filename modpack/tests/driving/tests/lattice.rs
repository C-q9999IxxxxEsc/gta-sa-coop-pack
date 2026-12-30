//! Paths along the route and round obstacles.
mod common;
use common::*;
use self_driving::entities::road::corridor::Corridor;
use self_driving::entities::road::{Lane, Road};
use self_driving::entities::scenery::Part;
use self_driving::entities::traffic::forecast::forecast;
use self_driving::entities::trajectory::lattice::{self, Lattice, Status, entry};
use self_driving::entities::trajectory::path::{Family, Path, Settings as Paths};
use self_driving::entities::trajectory::{Profile, Settings, steering};
use self_driving::entities::vehicle::{Bounds, Vehicle};
use self_driving::entities::world::World;
use self_driving::shared::math::{Lerp, Vec2, Vec3, vec2, vec3};
use std::f32::consts::FRAC_PI_2;

const ALONG: [[f32; 3]; 2] = [[0.0, 0.0, 0.0], [0.0, 60.0, 0.0]];

fn paths(world: &World, settings: &Paths) -> Vec<Path> {
    lattice::build(world, settings).paths
}

fn is_bypass(path: &Path) -> bool {
    path.id.family == Family::Bypass
}

fn of(paths: &[Path], family: Family) -> Option<&Path> {
    paths.iter().find(|path| path.id.family == family)
}

fn end(path: &Path) -> Vec3 {
    path.points[path.points.len() - 1].position
}

/// Nodes beside the car's own with this status.
fn has_node(lattice: &Lattice, status: Status, fits: impl Fn(f32) -> bool) -> bool {
    lattice.nodes[1..].iter().any(|&(p, s)| s == status && fits(p.x))
}

fn single_lane() -> (World, Paths) {
    (world(small_car(), &one_way(&ALONG)), preview(path_settings(), 42.0))
}

#[test]
fn a_free_lane_has_one_path() {
    let (mut world, settings) = single_lane();
    let free = paths(&world, &settings);
    assert!(free.len() == 1 && free[0].id.family == Family::Follow && !free[0].occupied);
    let wide = Paths { roadside: 10.0, roadside_offset: 2.5, ..settings.clone() };
    assert!(paths(&world, &wide).iter().any(|p| is_bypass(p) && near(p.offset.abs(), 2.5, 0.2)));
    world.road = Road::default();
    assert!(paths(&world, &settings).is_empty());
}

#[test]
fn ways_round_traffic_lead_back_to_the_lane() {
    let (mut world, settings) = single_lane();
    let ahead = at(small_car(), vec3(0.0, 14.0, 0.0), 0.0, 2.0);
    world.vehicles.push(ahead);
    let all = paths(&world, &settings);
    assert!(of(&all, Family::Follow).is_some_and(|p| p.occupied));
    assert!(of(&all, Family::Stop).is_some_and(|p| p.length() > 5.0 && p.length() < 10.0));
    let free: Vec<_> = all.iter().filter(|p| is_bypass(p) && !p.occupied).collect();
    assert!(free.iter().all(|p| end(p).x.abs() < 0.01));
    assert!(free.iter().any(|p| p.offset < 0.0) && free.iter().any(|p| p.offset > 0.0));
    let narrow = Paths { roadside: 0.0, ..settings.clone() };
    assert!(paths(&world, &narrow).iter().all(|p| !is_bypass(p)));
    // Solid on the right.
    world.objects.push(wall([5.0, 15.0, 1.0], [3.0, 15.0, 2.0]));
    let left = paths(&world, &settings);
    assert!(left.len() > 2 && left.iter().all(|p| p.offset <= 0.0));
}

#[test]
fn only_what_stands_on_the_road_blocks_it() {
    let (mut world, settings) = single_lane();
    world.objects.push(wall([0.0, 8.025, 0.5], [15.0, 0.025, 1.5]));
    let blocked = paths(&world, &settings);
    assert!(blocked.len() == 1 && blocked[0].id.family == Family::Stop && blocked[0].length() < 6.0);
    let follows = |world: &World| paths(world, &settings)[0].id.family == Family::Follow;
    let mut above = world.clone();
    above.objects[0].pose.position.z = 8.0;
    assert!(follows(&above));
    // Detailed geometry instead of a box across the road.
    let object = &mut world.objects[0];
    object.bounds = Some(Bounds { min: vec3(-15.0, 8.0, -1.0), max: vec3(15.0, 8.05, 2.0) });
    object.parts = Some(vec![part([8.0, 8.0, 0.0], [0.2, 0.2, 3.0])]);
    assert!(follows(&world));
    world.objects[0].parts = None;
    assert!(!follows(&world));
}

/// A quarter circle to the left, of 20 m radius.
fn arc() -> Vec<[f32; 3]> {
    let on = |i: i32| {
        let angle = FRAC_PI_2 * i as f32 / 32.0;
        [-20.0 * (1.0 - angle.cos()), 20.0 * angle.sin(), 0.0]
    };
    (0..=32).map(on).collect()
}

#[test]
fn offset_paths_turn_with_the_bend() {
    let mut world = world(small_car(), &one_way(&arc()));
    // The lattice's 12 m and the 4 m its guide looks further.
    let corridor = Corridor::new(&world.road, Vec3::default(), 16.0).unwrap();
    let curvature = corridor.home().knot(12.0).curvature;
    assert!(near(curvature, 1.0 / 20.0, 0.01));
    let check = |world: &World, roadside_offset: f32, offset: f32| {
        let settings = Paths { roadside_offset, ..preview(path_settings(), 12.0) };
        let paths = paths(world, &settings);
        let path = paths.iter().find(|p| is_bypass(p) && near(p.offset, offset, 0.05)).expect("a path beside the lane");
        let expected = curvature / (1.0 + curvature * path.offset);
        assert!(near(path.points[path.points.len() - 1].curvature, expected, 0.0001));
    };
    check(&world, 2.2, 2.2);
    check(&world, 2.2, -2.2);
    // The same for an oncoming lane.
    let ends: Vec<_> = world.road.nodes.iter().skip(1).map(|node| node.position.xy()).collect();
    for (node, next) in world.road.nodes.iter_mut().zip(ends) {
        let along = next - node.position.xy();
        let left = along.left() * (2.2 / along.length());
        let lane = Lane { oncoming: true, anchor: node.position.xy() + left, offset: -2.2, index: 0 };
        node.lanes.as_mut().unwrap().push(lane);
    }
    check(&world, 0.0, -2.2);
}

#[test]
fn a_tight_corner_has_no_nodes_beyond_its_centre() {
    for side in [-1.0, 1.0] {
        let corner =
            [[0.0, 0.0, 0.0], [0.0, 10.0, 0.0], [0.0, 12.0, 0.0], [2.0 * side, 12.0, 0.0], [10.0 * side, 12.0, 0.0]];
        let world = world(small_car(), &one_way(&corner));
        let corridor = Corridor::new(&world.road, Vec3::default(), 16.0).unwrap();
        let middle = corridor.guide(0).knot(12.0);
        assert!(1.0 + middle.curvature * side * 6.5 < 0.0);
        let settings = Paths { roadside: 6.5, roadside_offset: 6.5, ..preview(path_settings(), 12.0) };
        let lattice = lattice::build(&world, &settings);
        let offsets: Vec<_> = lattice.nodes[1..].iter().map(|&(p, _)| middle.offset(p)).collect();
        assert!(offsets.iter().all(|d| 1.0 + middle.curvature * d > 0.0));
        assert!(offsets.iter().any(|d| near(*d, -side * 6.5, 0.01)));
    }
}

#[test]
fn a_short_approach_still_finds_a_way_round_the_corner() {
    let corner = [[0.0, 0.0, 0.0], [0.0, 3.0, 0.0], [-2.0, 6.0, 0.0], [-14.0, 6.0, 0.0], [-60.0, 6.0, 0.0]];
    let car = at(admiral(), Vec3::default(), 0.0, 7.0);
    let car = Vehicle { bounds: Some(BOX), ..car };
    let settings = Paths { roadside: 6.5, roadside_offset: 2.0, ..preview(path_settings(), 42.0) };
    let plan = cruise(&world(car, &one_way(&corner)), &[], &settings, &Settings::default());
    assert_eq!(plan.chosen().unwrap().trajectory.id.family, Family::Bypass);
}

/// One lane each way, 3.5 m apart, with the car in the right one.
fn oncoming_lane(length: f32, lanes: &[f32]) -> World {
    let mut world = world(at(small_car(), Vec3::default(), 0.0, 8.0), &one_way(&[[0.0; 3], [0.0, length, 0.0]]));
    let lane = |(index, &offset): (usize, &f32)| Lane {
        index: index as i32,
        oncoming: offset < 0.0,
        anchor: vec2(offset, 25.0),
        offset,
    };
    world.road.nodes[0].lanes = Some(lanes.iter().enumerate().map(lane).collect());
    world
}

fn parked(x: f32, y: f32) -> Vehicle {
    at(small_car(), vec3(x, y, 0.0), 0.0, 0.0)
}

#[test]
fn oncoming_lanes_can_be_used_to_pass() {
    let mut world = oncoming_lane(50.0, &[0.0, -3.5]);
    world.vehicles.push(parked(0.0, 14.0));
    let settings = preview(path_settings(), 42.0);
    assert!(paths(&world, &settings).iter().any(|p| is_bypass(p) && p.offset < -3.0));
    let driving = Settings { desired_speed: 8.0, oncoming_weight: 0.8, ..Settings::default() };
    let offset = |world: &World| {
        let plan = cruise(world, &straight_on(world), &settings, &driving);
        let chosen = &plan.chosen().unwrap().trajectory;
        assert_eq!(chosen.id.family, Family::Bypass);
        chosen.offset
    };
    assert!(offset(&world).abs() > 3.0);
    world.objects.push(wall([5.0, 15.0, 1.0], [3.0, 15.0, 2.0]));
    assert!(offset(&world) < -3.0);
}

fn long_preview() -> Paths {
    Paths { roadside: 6.5, roadside_offset: 2.0, local_preview: 60.0, ..preview(path_settings(), 60.0) }
}

#[test]
fn a_whole_queue_can_be_passed_at_once() {
    let mut world = oncoming_lane(65.0, &[0.0, -3.5]);
    world.vehicles = [11.5, 26.0, 42.0, 58.0].map(|y| parked(0.0, y)).into();
    let all = paths(&world, &long_preview());
    assert!(all.iter().filter(|p| is_bypass(p)).all(|p| !p.occupied));
    assert!(all.iter().any(|p| is_bypass(p) && p.id.variant > 0 && end(p).x < -3.0));

    // Already alongside, going straight on is one of the ways.
    world.vehicles.clear();
    world.ego.motion.pose.position.x = -3.5;
    let beside = paths(&world, &long_preview());
    assert!(beside.iter().any(|p| is_bypass(p) && p.id.variant == 1 && near(end(p).x, -3.5, 0.01)));
    world.vehicles.push(parked(-3.5, 12.0));
    let blocked = lattice::build(&world, &long_preview());
    assert!(has_node(&blocked, Status::Open, |x| x < -2.35)); // relative to the car
}

#[test]
fn many_lanes_leave_room_for_the_gaps_between_cars() {
    let mut world = oncoming_lane(65.0, &[0.0, -3.5, 3.5, 7.0, 10.5]);
    world.vehicles = vec![parked(0.0, 12.0), parked(10.5, 12.0)];
    let crowded = lattice::build(&world, &long_preview());
    assert!(has_node(&crowded, Status::Open, |x| x > 4.0 && x < 6.5));
    assert!(has_node(&crowded, Status::Open, |x| x > 13.0));
}

#[test]
fn the_entry_of_the_narrowest_opening_is_its_middle() {
    let (a, b): (f32, f32) = (0.021, 0.121);
    assert!(b - a >= 0.1 && a + 0.05 > b - 0.05);
    assert_eq!(entry(0.0, (a, b)), a.midpoint(b));
    assert_eq!(entry(1.0, (a, b)), a.midpoint(b));
    assert_eq!(entry(0.3, (0.2, 0.4)), 0.3);
}

#[test]
fn a_narrow_gap_beside_a_blocked_lane_is_kept() {
    let mut world = two_way(small_car());
    let queued = || Vehicle { has_driver: true, ..small_car() };
    let mut gap = |left: f32, right: f32, metres: f32| {
        world.vehicles = [left - 2.35, right + 2.35].map(|x| at(queued(), vec3(x, 12.8, 0.0), 0.0, 0.0)).into();
        lattice::build(&world, &preview(path_settings(), metres))
    };
    let tight = gap(0.2, 0.4, 42.0);
    assert!(tight.nodes[1].0.x == 0.0 && tight.nodes[1].1 == Status::Occupied);
    assert!(tight.paths.iter().any(|p| is_bypass(p) && !p.occupied && near(p.offset, 0.3, 0.01)));
    // The gap beside the oncoming lane has more room than the lane itself.
    for half in [0.1, 0.35] {
        let gap = gap(-3.8 - half, -3.8 + half, 12.0);
        assert!(gap.nodes[2].1 == Status::Open && near(gap.nodes[2].0.x, -3.8, 0.01));
        assert!(gap.paths.iter().any(|p| is_bypass(p) && near(p.offset, -3.8, 0.01)));
    }
}

/// Eleven lanes compete for ten nodes. The only opening the car can reach admits centres from 0.5 to 2 m.
#[test]
fn openings_win_over_blocked_lanes() {
    let mut world = two_way(small_car());
    let lane = |offset: f32, index: i32, oncoming| Lane { index, oncoming, anchor: vec2(offset, 30.0), offset };
    let forward = (0..7).map(|i| lane(2.5 * i as f32, i, false));
    let oncoming = (1..=4).map(|i| lane(-2.5 * i as f32, i, true));
    world.road.nodes[0].lanes = Some(forward.chain(oncoming).collect());
    let between = |lo: f32, hi: f32| wall([(lo + hi) * 0.5, 12.0, 0.0], [(hi - lo) * 0.5, 0.1, 1.0]);
    world.objects = vec![between(-7.8, -0.85), between(3.35, 12.5)];
    let settings = Paths { roadside: 10.5, ..preview(path_settings(), 12.0) };
    let full = lattice::build(&world, &settings);
    assert!(full.nodes.len() == 11 && full.nodes[1].0.x == 0.0 && full.nodes[1].1 == Status::Solid);
    for wanted in [15.0, -10.0, 1.25, 0.55] {
        assert!(has_node(&full, Status::Open, |x| near(x, wanted, 0.01)), "{wanted}");
    }
    let reaches = |&(from, to, status): &(usize, usize, Status)| {
        from == 0 && status == Status::Open && near(full.nodes[to].0.x, 1.25, 0.01)
    };
    assert!(full.edges.iter().any(reaches));
    assert!(full.paths.iter().any(|p| is_bypass(p) && (0.5..=2.0).contains(&p.offset)));

    // With something that moves across the whole right side, solid nodes go first.
    world.objects[1] = between(3.35, 26.0);
    world.objects[1].velocity = Some(vec3(0.0, 1.0, 0.0));
    let mixed = lattice::build(&world, &settings);
    assert!(mixed.nodes.len() == 11 && mixed.nodes[1].1 == Status::Solid);
    assert!(mixed.nodes[2..].iter().all(|n| n.1 != Status::Solid));
    assert!(mixed.nodes[2..].iter().any(|n| n.1 == Status::Occupied));
}

#[test]
fn a_broken_world_has_no_paths() {
    let (clean, _) = single_lane();
    let check = |spoil: fn(&mut World)| {
        let mut world = clean.clone();
        spoil(&mut world);
        let lattice = lattice::build(&world, &Paths::default());
        assert!(lattice.nodes.is_empty() && lattice.paths.is_empty());
    };
    check(|w| w.ego.motion.velocity.x = f32::NAN);
    check(|w| w.ego.motion.pose.position.y = f32::INFINITY);
    check(|w| w.ego.motion.pose.heading = f32::NAN);
    check(|w| w.ego.steer = f32::NAN);
    check(|w| w.ego.bounds.as_mut().unwrap().max.x = f32::NAN);
    check(|w| w.road.matched.as_mut().unwrap().fraction = f32::NAN);
    check(|w| w.road.nodes[0].lanes.as_mut().unwrap()[0].anchor.x = f32::NAN);
}

#[test]
fn broken_obstacles_are_left_out() {
    let (mut world, _) = single_lane();
    world.objects.push(wall([0.0, 14.0, 0.0], [1.0, 2.0, 1.0]));
    let clean = lattice::build(&world, &Paths::default());
    assert!(clean.obstacles.len() == 1 && !clean.paths.is_empty());
    let parts = world.objects[0].parts.as_mut().unwrap();
    parts.push(part([f32::NAN, 14.0, 0.0], [1.0, 2.0, 1.0]));
    parts.push(part([3.0, 14.0, 0.0], [1.0, f32::INFINITY, 1.0]));
    parts.push(Part { yaw: f32::NAN, ..part([-3.0, 14.0, 0.0], [1.0, 2.0, 1.0]) });
    world.vehicles.push(at(small_car(), vec3(f32::NAN, 0.0, 0.0), 0.0, 0.0));
    let filtered = lattice::build(&world, &Paths::default());
    assert!(filtered.obstacles.len() == 1 && filtered.nodes.len() == clean.nodes.len());
    let key = |lattice: &Lattice| -> Vec<_> { lattice.paths.iter().map(|p| (p.id, p.offset, p.static_gap)).collect() };
    assert_eq!(key(&filtered), key(&clean));
}

fn comfortable() -> Paths {
    Paths { clearance: 0.40, ..preview(Paths::default(), 42.0) }
}

#[test]
fn a_tight_way_through_beats_none() {
    let mut world = two_way(small_car());
    world.objects = [1.25, -1.25].map(|x| wall([x, 20.0, 0.0], [0.1, 25.0, 3.0])).into();
    let paths = paths(&world, &comfortable());
    let path = paths.iter().find(|p| p.id.family != Family::Stop).unwrap();
    assert!(near(path.static_gap.unwrap(), 0.15, 0.025));
}

#[test]
fn a_parked_car_is_passed_but_a_queued_one_may_leave() {
    let mut world = two_way(small_car());
    world.objects = [-1.6, 3.6].map(|x| wall([x, 20.0, 0.0], [0.1, 25.0, 3.0])).into();
    world.vehicles.push(at(small_car(), vec3(0.0, 18.0, 0.0), 0.0, 0.1));
    let settings = Paths { roadside_offset: 2.25, ..comfortable() };
    let pass = paths(&world, &settings);
    assert!(pass.iter().all(|p| p.id.family != Family::Follow && !p.occupied));
    let squeezes =
        |p: &Path| is_bypass(p) && p.offset > 2.0 && p.static_gap.is_some_and(|gap| (0.05..0.40).contains(&gap));
    assert!(pass.iter().any(squeezes));
    assert!(end(of(&pass, Family::Stop).unwrap()).y < 14.0);
    for (has_driver, speed) in [(true, 0.0), (false, 0.25)] {
        world.vehicles[0].has_driver = has_driver;
        world.vehicles[0].motion.velocity.y = speed;
        assert!(of(&paths(&world, &settings), Family::Follow).is_some_and(|p| p.occupied));
    }
}

#[test]
fn a_car_too_close_to_a_wall_may_only_move_away() {
    let settings = Paths { roadside_offset: 1.5, ..comfortable() };
    let beside = wall([1.25, 20.0, 0.0], [0.1, 25.0, 3.0]);
    let mut turned = world(
        at(small_car(), vec3(-0.4637, 0.0, 0.0), 0.25, 0.0),
        &[node(-2.25, 0.0, 0.0, 1.75, 1, 1), node(-2.25, 60.0, 0.0, 1.75, 1, 1)],
    );
    turned.objects.push(beside.clone());
    let edge = |lattice: &Lattice, fits: &dyn Fn(f32) -> bool, status: &dyn Fn(Status) -> bool| {
        lattice.edges.iter().any(|&(from, to, s)| from == 0 && fits(lattice.nodes[to].0.x) && status(s))
    };
    let escape = lattice::build(&turned, &settings);
    assert_eq!(escape.nodes[0].1, Status::Solid);
    assert!(edge(&escape, &|x| x < -0.5, &|s| s < Status::Solid));

    let mut parallel = two_way(small_car());
    parallel.objects.push(beside);
    let held = lattice::build(&parallel, &settings);
    assert_eq!(held.nodes[0].1, Status::Solid);
    assert!(held.edges.contains(&(0, 1, Status::Solid)));
    assert!(edge(&held, &|x| x > 0.1, &|s| s == Status::Solid));
}

#[test]
fn something_right_ahead_still_leaves_a_place_to_stop() {
    let mut close = two_way(small_car());
    close.objects.push(wall([0.0, 2.7, 0.0], [10.0, 0.1, 3.0]));
    assert!(of(&paths(&close, &comfortable()), Family::Stop).is_some_and(Path::is_drivable));
    let mut touching = two_way(small_car());
    touching.objects.push(wall([0.0, 2.04, 0.0], [10.0, 0.1, 3.0]));
    assert!(paths(&touching, &comfortable()).iter().all(|p| p.id.family == Family::Stop));
    let plan = cruise(&touching, &[], &comfortable(), &Settings::default());
    assert!(plan.best().unwrap().trajectory.end().distance < 0.1);
}

/// Every layer only has a node in the lane. A long curve can still leave it at a section it skips, and return.
#[test]
fn skipped_layers_count_for_how_far_a_path_leaves_the_lane() {
    let settings = Paths { local_preview: 56.0, ..preview(path_settings(), 56.0) };
    let route = one_way(&[[0.0; 3], [0.0, 80.0, 0.0]]);
    for sign in [-1.0, 1.0] {
        let world = world(at(small_car(), Vec3::default(), sign * 0.22, 0.0), &route);
        let lattice = lattice::build(&world, &settings);
        assert_eq!(lattice.nodes.len(), 5);
        let mut returned = false;
        for path in lattice.paths.iter().filter(|p| is_bypass(p)) {
            assert!(end(path).x.abs() < 0.001 && sign * path.id.variant as f32 > 0.0);
            let crossing = |&(node, _): &(Vec2, Status)| {
                let i = path.points.iter().position(|p| p.position.y >= node.y).unwrap();
                let (a, b) = (path.points[i - 1].position, path.points[i].position);
                a.x.lerp(b.x, (node.y - a.y) / (b.y - a.y))
            };
            let peak =
                lattice.nodes[1..4].iter().map(crossing).fold(0.0, |a: f32, b| if b.abs() > a.abs() { b } else { a });
            assert!(near(path.offset, peak, 0.001));
            returned |= sign * peak < -1.0;
        }
        assert!(returned);
    }
    // Off centre, a long curve to a node beside the lane can also swing out further before it.
    let world = world(at(small_car(), vec3(0.5, 0.0, 0.0), -0.22, 0.0), &route);
    let beside = paths(&world, &Paths { roadside_offset: 1.0, ..settings });
    assert!(beside.iter().any(|p| is_bypass(p) && p.id.variant < 0 && near(end(p).x, 1.0, 0.001) && p.offset > 2.0));
}

fn overtaker() -> Vehicle {
    at(admiral(), vec3(2.1, 0.0, 0.0), 0.0, 32.0)
}

fn overtaking() -> Paths {
    Paths { local_preview: 56.0, roadside: 6.5, clearance: 0.18, ..path_settings() }
}

#[test]
fn shifts_of_a_lane_come_in_several_lengths() {
    let route = [node(0.0, 0.0, 0.0, 2.1, 1, 2), node(0.0, 80.0, 0.0, 2.1, 2, 0), node(0.0, 120.0, 0.0, 2.1, 1, 1)];
    let mut world = world(overtaker(), &route);
    let corridor = Corridor::new(&world.road, world.ego.position(), 120.0).unwrap();
    let [first, second] = &corridor.segments[..] else { panic!("two links") };
    assert!(
        first.lanes.len() == 1 && first.oncoming.len() == 2 && second.lanes.len() == 2 && second.oncoming.is_empty()
    );
    assert!(near(first.oncoming[0].anchor.x, -4.2, 0.01) && near(first.oncoming[1].anchor.x, -8.4, 0.01));

    let open = lattice::build(&world, &overtaking());
    let to_oncoming = |&&(from, to, status): &&(usize, usize, Status)| {
        from == 0 && status == Status::Open && near(open.nodes[to].0.x, -4.2, 0.01)
    };
    assert_eq!(open.edges.iter().filter(to_oncoming).count(), 4);
    // The speeds that the three long ones support at 10.5 m/s² sideways.
    for speed in [18.0, 27.0, 37.0] {
        assert!(open.paths.iter().any(|p| is_bypass(p) && near((10.5 / p.max_curvature).sqrt(), speed, 1.0)));
    }
    // The longest one must still be there with a car ahead and other offsets to try.
    world.vehicles.push(at(overtaker(), vec3(2.1, 46.0, 0.0), 0.0, 0.0));
    let settings = Settings { desired_speed: 45.0, cornering_grip: 0.36, ..Settings::default() };
    let actors = forecast(&world, &[], &Default::default());
    let plan = cruise(&world, &actors, &Paths { roadside_offset: 2.0, ..overtaking() }, &settings);
    assert!(plan.candidates.iter().map(|c| &c.trajectory).any(|t| {
        t.profile == Profile::Cruise
            && t.id.family == Family::Bypass
            && near(t.offset, -4.2, 0.01)
            && t.samples.iter().all(|s| s.speed >= 32.0)
    }));
}

#[test]
fn each_side_offers_early_smooth_and_returning_paths() {
    let route = [node(0.0, 0.0, 0.0, 2.1, 2, 1), node(0.0, 80.0, 0.0, 2.1, 1, 1)];
    let lattice = lattice::build(&world(overtaker(), &route), &overtaking());
    let first_layer = lattice.nodes[1].0.y;
    for sign in [1, -1] {
        let side: Vec<_> = lattice.paths.iter().filter(|p| is_bypass(p) && sign * p.id.variant > 0).collect();
        let variants: Vec<_> = side.iter().map(|p| sign * p.id.variant).collect();
        assert_eq!(variants, [1, 2, 3, 4, 5]);
        let at_first = |p: &Path| p.points.iter().find(|q| q.position.y >= first_layer).unwrap().position.x;
        assert!(side.iter().any(|p| (at_first(p) - 2.1).abs() >= 0.4));
        assert!(side.iter().any(|p| p.max_curvature < 0.008));
        assert!(side.iter().any(|p| near(end(p).x, 2.1, 0.8)));
    }
}

#[test]
fn a_long_curve_goes_over_a_crest() {
    let world = world(overtaker(), &plain(&[[0.0; 3], [0.0, 12.0, 4.0], [0.0, 80.0, 0.0]]));
    let paths = paths(&world, &Paths { roadside_offset: 2.0, ..overtaking() });
    assert!(!paths.is_empty());
    for p in paths.iter().flat_map(|p| &p.points).map(|p| p.position) {
        let ground = if p.y < 12.0 { p.y / 3.0 } else { 4.0 * (80.0 - p.y) / 68.0 };
        assert!(near(p.z, ground, 0.1));
    }
}

#[test]
fn the_steering_fan_needs_no_road() {
    let mut world = World::default();
    let settings = path_settings();
    assert!(steering::fan(&world, &settings).is_empty());
    world.ego = at(small_car(), vec3(2.0, 5.0, 1.0), 0.0, 0.0);
    world.ego.handling.rear_axle = Some(-1.7);
    let fan = steering::fan(&world, &settings);
    assert_eq!(fan.len(), 9);
    let limit = 0.52_f32.tan() / 3.0 + 0.00001;
    for path in &fan {
        assert!(path.points.len() == 61 && path.length() == 30.0);
        let mirror = fan.iter().find(|p| p.id.family == path.id.family && p.id.variant == -path.id.variant).unwrap();
        for (i, (a, b)) in path.points.iter().zip(&mirror.points).enumerate() {
            assert!(a.distance == i as f32 * 0.5 && a.position.z == 1.0 && a.curvature.abs() <= limit);
            assert!(near(a.position.x + b.position.x, 4.0, 0.001) && near(a.position.y, b.position.y, 0.001));
            assert!(near(a.heading, -b.heading, 0.001));
        }
    }
    assert_eq!(end(&fan[0]), vec3(2.0, 35.0, 1.0));
    let sharpest = fan.iter().find(|p| p.id.variant == 4).unwrap();
    assert!(end(sharpest).x < -18.0 && near(sharpest.points[60].heading, FRAC_PI_2, 0.001));

    // At speed the wheels need their time.
    world.ego.motion.velocity.y = 30.0;
    let slow = Paths { steer_rate: 2.0, ..settings };
    for path in steering::fan(&world, &slow) {
        assert_eq!(path.length(), 105.0);
        let steer = |curvature: f32| (3.0 * curvature).atan();
        for pair in path.points.windows(2) {
            assert!((steer(pair[1].curvature) - steer(pair[0].curvature)).abs() <= 2.0 * 0.5 / 30.0 + 0.00001);
        }
    }
}
