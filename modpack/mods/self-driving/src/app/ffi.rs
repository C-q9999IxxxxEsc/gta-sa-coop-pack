//! The C interface, planner.h. Only this file touches the caller's pointers. A failed check stops the process instead of
//! driving on with bad data.
use super::driver::Driver;
use super::records::{BodyRecord, CollisionBox, Scan, Shapes, Sphere, VehicleRecord};
use super::settings::{Settings, Tunables};
use super::view::{self, Mark, Overlay};
use crate::entities::road::{Road, RoutePoint};
use crate::entities::scenery::ObjectKind;
use crate::entities::scenery::ground::measure;
use crate::features::manoeuvre::Search;
use crate::shared::math::{Vec2, Vec3};
use crate::widgets::supervisor::Mode;
use alloc::boxed::Box;
use core::ffi::c_void;

/// SAFETY: `data` must hold `len` values. It may be null if `len` is zero.
unsafe fn slice<'a, T>(data: *const T, len: usize) -> &'a [T] {
    if len == 0 { &[] } else { unsafe { core::slice::from_raw_parts(data, len) } }
}

/// Where to go, and how the game is looked at.
#[repr(C)]
pub struct Trip {
    route: *const RoutePoint,
    route_len: usize,
    /// How much of the way to the target the route covers.
    reach: f32,
    /// Changes with the route.
    revision: u32,
    target: Vec2,
    tunables: *const Tunables,
    ms: u32,
    hurry: bool,
    /// Plan now, without the last plan.
    force: bool,
    /// Passed to `scan`, which calls the `sd_add` functions for everything around.
    context: *mut c_void,
    scan: unsafe extern "C" fn(context: *mut c_void, scan: &mut Scan),
    /// The highest surface below a point, or NaN.
    ground: unsafe extern "C" fn(point: Vec3) -> f32,
}

#[repr(C)]
pub struct Pedals {
    steer: f32,
    gas: f32,
    brake: f32,
    target_speed: f32,
    lateral_error: f32,
    handbrake: bool,
}

#[repr(C)]
pub struct Collision {
    spheres: *const Sphere,
    boxes: *const CollisionBox,
    vertices: *const [i16; 3],
    triangles: *const [u16; 4],
    sphere_count: u16,
    box_count: u16,
    triangle_count: u16,
}

#[unsafe(no_mangle)]
extern "C" fn sd_new() -> *mut Driver {
    Box::into_raw(Box::default())
}

/// SAFETY: from `sd_new`, once.
#[unsafe(no_mangle)]
unsafe extern "C" fn sd_free(driver: *mut Driver) {
    drop(unsafe { Box::from_raw(driver) });
}

#[unsafe(no_mangle)]
extern "C" fn sd_change_route(driver: &mut Driver) {
    driver.change_route();
}

#[unsafe(no_mangle)]
extern "C" fn sd_was_ignored(driver: &mut Driver) {
    driver.was_ignored();
}

#[unsafe(no_mangle)]
unsafe extern "C" fn sd_step(driver: &mut Driver, trip: &Trip, ego: &VehicleRecord, out: &mut Pedals) {
    let (route, tunables) = unsafe { (slice(trip.route, trip.route_len), &*trip.tunables) };
    let settings = Settings { search: Search::Worker, ..Settings::new(tunables, trip.hurry) };
    let ego = ego.vehicle();
    let result = driver.step(
        &ego,
        |scenery| {
            let road = Road::ahead(ego.position(), route, trip.reach, trip.revision, trip.target);
            let mut scan = Scan::new(ego.clone(), road, trip.ms, tunables.prediction_range, scenery);
            unsafe { (trip.scan)(trip.context, &mut scan) };
            let Scan { mut world, scenery } = scan;
            measure(&mut world, scenery, &mut |point| {
                // A line that starts inside another box or tree hits it at its start. That is not ground.
                Some(unsafe { (trip.ground)(point) }).filter(|&ground| ground < point.z - 0.01)
            });
            world
        },
        trip.revision,
        &settings,
        trip.ms,
        trip.force,
    );
    let u = result.controls;
    *out = Pedals {
        steer: u.steer as f32,
        gas: u.gas as f32,
        brake: u.brake as f32,
        handbrake: u.handbrake,
        target_speed: result.target_speed,
        lateral_error: result.lateral_error,
    };
}

#[unsafe(no_mangle)]
extern "C" fn sd_add_vehicle(scan: &mut Scan, vehicle: &VehicleRecord) {
    scan.add_vehicle(vehicle);
}

#[unsafe(no_mangle)]
extern "C" fn sd_add_person(scan: &mut Scan, person: &BodyRecord, player: bool) {
    scan.add_person(person, player);
}

/// SAFETY: the triangles' indices must be valid. The game's own collision checks rely on that too.
#[unsafe(no_mangle)]
unsafe extern "C" fn sd_add_object(scan: &mut Scan, body: &BodyRecord, building: bool, moves: bool, c: &Collision) {
    let shapes = unsafe {
        let triangles = slice(c.triangles, c.triangle_count.into());
        let last = triangles.iter().flat_map(|t| &t[..3]).max();
        Shapes {
            spheres: slice(c.spheres, c.sphere_count.into()),
            boxes: slice(c.boxes, c.box_count.into()),
            vertices: slice(c.vertices, last.map_or(0, |&last| usize::from(last) + 1)),
            triangles,
        }
    };
    let kind = if building { ObjectKind::Building } else { ObjectKind::Object };
    scan.add_object(body, kind, moves, shapes);
}

/// There were more objects than C++ could list.
#[unsafe(no_mangle)]
extern "C" fn sd_objects_full(scan: &mut Scan) {
    scan.world.coverage.objects_full = true;
}

/// What the driver is doing now.
#[repr(u8)]
enum Activity {
    Cruise,
    Crawl,
    Manoeuvre,
    Push,
}

/// For the HUD and live tests.
#[repr(C)]
pub struct State {
    candidates: u32,
    /// That would touch something.
    contacts: u32,
    actors: u32,
    objects: u32,
    planned: u32,
    target_speed: f32,
    /// 255 if none is selected.
    profile: u8,
    family: u8,
    activity: Activity,
    active: bool,
    feasible: bool,
}

#[unsafe(no_mangle)]
extern "C" fn sd_state(driver: &Driver, out: &mut State) {
    let planned = driver.planned.as_ref();
    let plan = planned.map(|planned| &planned.plan);
    let best = plan.and_then(|plan| plan.best()).map(|c| &c.trajectory);
    let candidates = plan.map_or(&[][..], |plan| &plan.candidates);
    let contacts = candidates.iter().filter(|c| c.report.static_hit.or(c.report.traffic_hit).is_some());
    *out = State {
        candidates: candidates.len() as u32,
        contacts: contacts.count() as u32,
        actors: planned.map_or(0, |planned| planned.actors.len() as u32),
        objects: driver.last_world().map_or(0, |world| world.objects.len() as u32),
        planned: planned.map_or(0, |planned| planned.ms),
        target_speed: best.map_or(0.0, |t| t.target_speed),
        profile: best.map_or(255, |t| t.profile as u8),
        family: best.map_or(255, |t| t.id.family as u8),
        activity: match driver.supervisor.mode() {
            _ if driver.supervisor.is_pushing() => Activity::Push,
            Mode::Cruise => Activity::Cruise,
            Mode::Crawl => Activity::Crawl,
            Mode::Manoeuvre => Activity::Manoeuvre,
        },
        active: planned.is_some(),
        feasible: plan.is_some_and(|plan| plan.chosen().is_some()),
    };
}

/// Calls `draw` for everything to show. `overlay` counts from one.
#[unsafe(no_mangle)]
unsafe extern "C" fn sd_view(
    driver: &Driver, overlay: u8, ms: u32, context: *mut c_void, draw: unsafe extern "C" fn(*mut c_void, &Mark),
) {
    let overlay = match overlay {
        1 => Overlay::Path,
        2 => Overlay::Options,
        3 => Overlay::World,
        _ => return,
    };
    view::draw(driver, overlay, ms, &mut |mark| unsafe { draw(context, &mark) });
}
