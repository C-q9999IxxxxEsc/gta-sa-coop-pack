//! From GTA's units and layouts to the planner's.
mod common;
use common::*;
use self_driving::app::records::{BodyRecord, CollisionBox, GearRecord, HandlingRecord, Scan, Shapes, VehicleRecord};
use self_driving::entities::scenery::ObjectKind;
use self_driving::entities::scenery::memory::SceneryMemory;
use self_driving::entities::vehicle::Bounds;
use self_driving::entities::vehicle::physics::Drive;
use self_driving::shared::math::{Vec3, vec3};

fn body(position: Vec3) -> BodyRecord {
    BodyRecord {
        handle: 5,
        position,
        right: vec3(1.0, 0.0, 0.0),
        forward: vec3(0.0, 1.0, 0.0),
        up: vec3(0.0, 0.0, 1.0),
        bounds: BOX,
        ..BodyRecord::default()
    }
}

fn car() -> VehicleRecord {
    let gear = |max, up, down| GearRecord { max, up, down };
    VehicleRecord {
        body: BodyRecord { velocity: vec3(0.0, 0.2, 0.0), ..body(Vec3::default()) },
        handling: HandlingRecord {
            brake: 0.0034,
            brake_bias: 0.52,
            traction: 0.65,
            traction_loss: 0.9,
            traction_bias: 0.51,
            steering_lock: 30.0,
            drag: 2.0,
            engine_acceleration: 0.0015,
            engine_inertia: 10.0,
            max_speed: 0.8,
            max_reverse: -0.2,
            gears: [
                gear(-0.2, -0.01, -0.2),
                gear(0.3, 0.2, -0.01),
                gear(0.8, 0.8, 0.1),
                gear(9.0, 9.0, 9.0),
                GearRecord::default(),
                GearRecord::default(),
            ],
            flags: 2,
            drive: b'R',
            gear_count: 2,
        },
        status: 3,
        gear: 2,
        automobile: true,
        inertia_ratio: 0.5,
        inertia_smooth: 0.7,
        ..VehicleRecord::default()
    }
}

#[test]
fn a_vehicle_is_converted_to_metres_and_seconds() {
    let v = car().vehicle();
    assert!(near(v.motion.velocity.y, 10.0, 1e-4) && v.gear == 2 && v.inertia_ratio == 0.5 && v.inertia_smooth == 0.7);
    let h = &v.handling;
    assert!(near(h.steering_lock.unwrap(), 0.5236, 1e-4) && near(h.wheelbase.unwrap(), 2.52, 1e-4));
    assert!(near(h.rear_axle.unwrap(), -1.24, 1e-4) && h.brake_bias == Some(0.52));
    let t = h.transmission.unwrap();
    assert!(t.drive == Drive::Rear && t.boost == 4 && t.count == 2);
    assert!(near(t.max_speed, 40.0, 1e-4) && near(t.gears[1].up, 10.0, 1e-4) && t.gears[3].max == 0.0);
}

#[test]
fn values_that_make_no_sense_are_ignored() {
    let mut broken = car();
    broken.handling = HandlingRecord {
        brake: 5.0,
        traction: f32::NAN,
        steering_lock: 2.0,
        drag: -1.0,
        gear_count: 9,
        ..broken.handling
    };
    broken.body.bounds = Bounds { max: vec3(1000.0, 2.0, 1.0), ..BOX };
    let v = broken.vehicle();
    let h = &v.handling;
    assert!(
        h.brake_coefficient.is_none()
            && h.traction_multiplier.is_none()
            && h.drag.is_none()
            && h.transmission.is_none()
    );
    assert!(h.steering_lock == Some(0.61) && v.bounds.unwrap().max.x == 1.05);
    assert!(v.gear == -1 && v.inertia_smooth == 1.0);
}

#[test]
fn neutral_handling_is_only_for_npcs() {
    let shares = |status| {
        let h = VehicleRecord { neutral_handling: true, status, ..car() }.vehicle().handling;
        (h.brake_bias, h.traction_bias)
    };
    assert_eq!(shares(3), (Some(0.5), Some(0.5)));
    assert_eq!(shares(0), (Some(0.52), Some(0.51)));
    assert_eq!(shares(8), (Some(0.52), Some(0.51)));
}

#[test]
fn traffic_on_the_roads_deck_counts_however_high() {
    for rise in [-18.0, 18.0] {
        let route = plain(&[[0.0; 3], [0.0, 60.0, rise], [0.0, 90.0, rise]]);
        let mut ego = small_car();
        ego.motion.pose.position.z = 1.0;
        let sees = |x: f32, y: f32, z: f32, has_route: bool| {
            let mut scenery = SceneryMemory::default();
            let road = if has_route { road(ego.position(), &route) } else { Default::default() };
            let mut scan = Scan::new(ego.clone(), road, 0, 100.0, &mut scenery);
            scan.add_vehicle(&VehicleRecord { body: body(vec3(x, y, z)), ..car() });
            !scan.world.vehicles.is_empty()
        };
        let there = 1.0 + rise * 2.0 / 3.0;
        assert!(!sees(0.0, 40.0, there, false) && sees(0.0, -10.0, 1.0, true));
        assert!(sees(0.0, 40.0, there, true) && !sees(0.0, 40.0, there + 6.0, true)); // a separate deck
        assert!(!sees(0.0, 71.0, 1.0 + rise, true) && !sees(30.0, 40.0, there, true));
    }
}

#[test]
fn collision_models_become_parts_once() {
    let mut scenery = SceneryMemory::default();
    let mut scan = Scan::new(small_car(), Default::default(), 0, 100.0, &mut scenery);
    let boxes = [CollisionBox { bounds: BOX, surface: 0 }];
    let vertices = [[0, 0, 0], [1280, 0, 0], [0, 0, 512], [1280, 1280, 0]];
    let triangles = [[0, 1, 2, 0], [0, 1, 3, 0]]; // a wall and level ground
    let shapes = Shapes { boxes: &boxes, vertices: &vertices, triangles: &triangles, ..Shapes::default() };
    let there = body(vec3(0.0, 20.0, 0.0));
    scan.add_object(&there, ObjectKind::Building, false, shapes);
    // Too far away, or an object without a model.
    scan.add_object(&body(vec3(0.0, 90.0, 0.0)), ObjectKind::Building, false, shapes);
    scan.add_object(&BodyRecord { bounds: Bounds::default(), ..there }, ObjectKind::Object, true, shapes);
    let [object] = &scan.world.objects[..] else { panic!("one object") };
    assert_eq!(object.parts.as_ref().unwrap().len(), 2);
    let world = std::mem::take(&mut scan.world);
    scenery.observe(&world);
    // Known scenery is not read again.
    let mut scan = Scan::new(small_car(), Default::default(), 0, 100.0, &mut scenery);
    scan.add_object(&there, ObjectKind::Building, false, Shapes::default());
    assert_eq!(scan.world.objects[0].parts.as_ref().unwrap().len(), 2);
}
