//! Small worlds. Distances in the tests are worked out for these, not for the shipped tuning.
#![allow(dead_code)] // each test program uses some of it
use self_driving::entities::road::{Road, RoutePoint};
use self_driving::entities::scenery::{Object, Part};
use self_driving::entities::traffic::forecast::{self, Actor, Model, forecast};
use self_driving::entities::trajectory::path::{self, Path, Point};
use self_driving::entities::trajectory::plan::Plan;
use self_driving::entities::trajectory::{Settings, Situation};
use self_driving::entities::vehicle::physics::Physics;
use self_driving::entities::vehicle::{Bounds, Handling, Pedestrian, Pose, Vehicle};
use self_driving::entities::world::World;
use self_driving::features::cruise;
use self_driving::shared::math::{Vec2, Vec3, heading_dir, vec3};

pub const BOX: Bounds = Bounds { min: vec3(-1.0, -2.0, -1.0), max: vec3(1.0, 2.0, 1.0) };
pub const ADMIRAL: Bounds = Bounds { min: vec3(-1.14, -2.93, -0.99), max: vec3(1.15, 2.61, 0.87) };

pub fn near(a: f32, b: f32, tolerance: f32) -> bool {
    (a - b).abs() < tolerance
}

fn vehicle(bounds: Bounds, wheelbase: f32, lock: f32, rear_axle: Option<f32>) -> Vehicle {
    let handling = Handling { wheelbase: Some(wheelbase), steering_lock: Some(lock), rear_axle, ..Handling::default() };
    Vehicle { bounds: Some(bounds), handling, ..Vehicle::default() }
}

/// 2 m by 4 m.
pub fn small_car() -> Vehicle {
    vehicle(BOX, 3.0, 0.52, None)
}

pub fn admiral() -> Vehicle {
    let car = vehicle(ADMIRAL, 3.48, 0.5236, Some(-1.74));
    Vehicle { handle: 1, model: 445, has_driver: true, status: Vehicle::STATUS_PHYSICS, ..car }
}

pub fn pose(position: Vec3, heading: f32) -> Pose {
    let forward = heading_dir(heading);
    Pose {
        position,
        heading,
        right: forward.right().at_height(0.0),
        forward: forward.at_height(0.0),
        up: vec3(0.0, 0.0, 1.0),
    }
}

/// Moving along its heading.
pub fn at(mut car: Vehicle, position: Vec3, heading: f32, speed: f32) -> Vehicle {
    car.motion.pose = pose(position, heading);
    car.motion.velocity = (heading_dir(heading) * speed).at_height(0.0);
    car
}

pub fn person(handle: i32, position: Vec3, velocity: Vec3) -> Pedestrian {
    let mut out = Pedestrian { handle, ..Pedestrian::default() };
    out.motion.pose.position = position;
    out.motion.velocity = velocity;
    out
}

pub fn node(x: f32, y: f32, z: f32, lane_offset: f32, forward_lanes: u8, opposite_lanes: u8) -> RoutePoint {
    RoutePoint { position: vec3(x, y, z), lane_offset, forward_lanes, opposite_lanes, pad: [0; 2] }
}

/// One lane each way, two metres from the centre line.
pub fn plain(points: &[[f32; 3]]) -> Vec<RoutePoint> {
    points.iter().map(|&[x, y, z]| node(x, y, z, 2.0, 1, 1)).collect()
}

/// One lane along the line itself.
pub fn one_way(points: &[[f32; 3]]) -> Vec<RoutePoint> {
    points.iter().map(|&[x, y, z]| node(x, y, z, 0.0, 1, 0)).collect()
}

pub fn road(car: Vec3, route: &[RoutePoint]) -> Road {
    Road::ahead(car, route, 1.0, 1, route[route.len() - 1].position.xy())
}

pub fn world(ego: Vehicle, route: &[RoutePoint]) -> World {
    World { road: road(ego.position(), route), ego, ..World::default() }
}

/// 120 m ahead, and more beyond.
pub fn straight(ego: Vehicle) -> World {
    let route = one_way(&[[0.0, 0.0, 0.0], [0.0, 40.0, 0.0], [0.0, 80.0, 0.0], [0.0, 120.0, 0.0]]);
    let mut world = world(ego, &route);
    world.road.truncated = true;
    world
}

/// A two-way road whose right lane goes through the origin.
pub fn two_way(ego: Vehicle) -> World {
    world(ego, &[node(-1.75, 0.0, 0.0, 1.75, 1, 1), node(-1.75, 60.0, 0.0, 1.75, 1, 1)])
}

pub fn part(center: [f32; 3], half: [f32; 3]) -> Part {
    let [center, half] = [center, half].map(|[x, y, z]| vec3(x, y, z));
    Part { center, half, ..Part::default() }
}

pub fn solid(parts: Vec<Part>) -> Object {
    Object { parts: Some(parts), ..Object::default() }
}

pub fn wall(center: [f32; 3], half: [f32; 3]) -> Object {
    solid(vec![part(center, half)])
}

pub fn path_settings() -> path::Settings {
    path::Settings {
        preview: 3.5,
        min_preview: 30.0,
        local_preview: 48.0,
        clearance: 0.35,
        roadside: 5.4,
        roadside_offset: 0.0,
        ..path::Settings::default()
    }
}

/// With a fixed horizon.
pub fn preview(settings: path::Settings, metres: f32) -> path::Settings {
    path::Settings { min_preview: metres, max_preview: metres, ..settings }
}

pub fn point(x: f32, y: f32, z: f32, distance: f32) -> Point {
    Point { position: vec3(x, y, z), distance, ..Point::default() }
}

pub fn line(id: path::PathId, points: Vec<Point>) -> Path {
    Path { id, points, ..Path::default() }
}

/// Where everyone goes on as now.
pub fn straight_on(world: &World) -> Vec<Actor> {
    let settings = forecast::Settings { model: Model::Velocity, horizon: 4.0, ..forecast::Settings::default() };
    forecast(world, &[], &settings)
}

pub fn cruise(world: &World, actors: &[Actor], paths: &path::Settings, settings: &Settings) -> Plan {
    let physics = Physics::default();
    cruise::plan(Situation { world, actors, physics: &physics }, paths, settings, None)
}

pub fn distance(a: Vec3, b: Vec3) -> f32 {
    (a.xy() - b.xy()).length()
}

pub fn origin() -> Vec2 {
    Vec2::ZERO
}
