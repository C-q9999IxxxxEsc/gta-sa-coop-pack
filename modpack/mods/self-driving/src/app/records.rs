//! What C++ reads out of the game, in GTA's own units, and what the planner makes of it. The layouts are in planner.h.
use crate::entities::road::Road;
use crate::entities::scenery::memory::SceneryMemory;
use crate::entities::scenery::walls::wall_parts;
use crate::entities::scenery::{Object, ObjectKind, Part};
use crate::entities::vehicle::physics::{Drive, Gear, Transmission};
use crate::entities::vehicle::{Bounds, Handling, Motion, Pedestrian, Pose, Vehicle};
use crate::entities::world::{Coverage, World};
use crate::shared::math::{Vec2, Vec3, dir_heading, vec2, vec3};
use alloc::vec::Vec;

/// GTA moves things once every 1/50 s.
const STEPS_PER_SECOND: f32 = 50.0;
const DEGREE: f32 = 0.017_453_292;

const VEHICLE_RANGE: f32 = 70.0;
const PERSON_RANGE: f32 = 60.0;
pub const OBJECT_RANGE: f32 = 60.0;
const MAX_VEHICLES: usize = 64;
const MAX_PEOPLE: usize = 96;
/// Anything further above or below is on another road, unless it is near the route.
const LEVEL: f32 = 5.0;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct BodyRecord {
    pub handle: i32,
    pub model: i32,
    pub position: Vec3,
    pub right: Vec3,
    pub forward: Vec3,
    pub up: Vec3,
    pub velocity: Vec3,
    pub spin: Vec3,
    /// Of its collision model, or all zero.
    pub bounds: Bounds,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct GearRecord {
    pub max: f32,
    pub up: f32,
    pub down: f32,
}

/// tHandlingData after cHandlingDataMgr::ConvertDataToGameUnits.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct HandlingRecord {
    pub brake: f32,
    pub brake_bias: f32,
    pub traction: f32,
    pub traction_loss: f32,
    pub traction_bias: f32,
    pub steering_lock: f32,
    pub drag: f32,
    pub engine_acceleration: f32,
    pub engine_inertia: f32,
    pub max_speed: f32,
    pub max_reverse: f32,
    pub gears: [GearRecord; 6],
    pub flags: u32,
    pub drive: u8,
    pub gear_count: u8,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct VehicleRecord {
    pub body: BodyRecord,
    pub handling: HandlingRecord,
    pub status: i32,
    pub steer: f32,
    pub gas: f32,
    pub brake: f32,
    /// CAutomobile's, or zero.
    pub inertia_ratio: f32,
    pub inertia_smooth: f32,
    pub gear: u8,
    pub bike: bool,
    pub automobile: bool,
    /// NPC_NEUTRAL_HANDL.
    pub neutral_handling: bool,
    pub has_driver: bool,
    pub player: bool,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Sphere {
    pub center: Vec3,
    pub radius: f32,
    pub surface: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CollisionBox {
    pub bounds: Bounds,
    pub surface: u32,
}

/// CCollisionData's arrays.
#[derive(Clone, Copy, Debug, Default)]
pub struct Shapes<'a> {
    pub spheres: &'a [Sphere],
    pub boxes: &'a [CollisionBox],
    /// In units of 1/128 m.
    pub vertices: &'a [[i16; 3]],
    /// Three vertices, then surface and light.
    pub triangles: &'a [[u16; 4]],
}

fn valid(value: f32, is_valid: impl Fn(f32) -> bool) -> Option<f32> {
    Some(value).filter(|&v| v.is_finite() && is_valid(v))
}

fn bounds(b: &Bounds) -> Option<Bounds> {
    let (lo, hi) = (b.min, b.max);
    (lo.is_finite() && hi.is_finite() && hi.x > lo.x && hi.y > lo.y && hi.z > lo.z).then_some(*b)
}

fn small_bounds(b: &Bounds) -> Option<Bounds> {
    bounds(b).filter(|b| {
        let size = b.max - b.min;
        size.x.max(size.y).max(size.z) <= 60.0
    })
}

impl BodyRecord {
    /// Level, with the pitch in `forward.z`.
    fn motion(&self) -> Motion {
        let level = |axis: Vec3, fallback: Vec2| {
            let length = axis.xy().length();
            if length > 0.001 {
                vec2(axis.x / length, axis.y / length).at_height(axis.z)
            } else {
                fallback.at_height(0.0)
            }
        };
        let forward = level(self.forward, vec2(0.0, 1.0));
        Motion {
            pose: Pose {
                position: self.position,
                heading: dir_heading(forward.xy()),
                right: level(self.right, vec2(1.0, 0.0)),
                forward,
                up: self.up,
            },
            velocity: self.velocity * STEPS_PER_SECOND,
            spin: self.spin * STEPS_PER_SECOND,
        }
    }

    /// Its exact axes.
    pub fn pose(&self) -> Pose {
        let BodyRecord { position, right, forward, up, .. } = *self;
        Pose { position, heading: dir_heading(forward.xy()), right, forward, up }
    }
}

impl HandlingRecord {
    fn transmission(&self) -> Option<Transmission> {
        let speed = |v: f32| v * STEPS_PER_SECOND;
        let count = usize::from(self.gear_count);
        let mut gears = [Gear::default(); 6];
        if !(1..gears.len()).contains(&count) {
            return None;
        }
        for (gear, g) in gears.iter_mut().zip(&self.gears).take(count + 1) {
            *gear = Gear { max: speed(g.max), up: speed(g.up), down: speed(g.down) };
        }
        Some(Transmission {
            acceleration: valid(self.engine_acceleration, |v| v > 0.0 && v <= 0.01)?,
            inertia: valid(self.engine_inertia, |v| (0.0..=150.0).contains(&v))?,
            max_speed: speed(valid(self.max_speed, |v| v > 0.0)?),
            max_reverse: speed(valid(self.max_reverse, |v| v < 0.0)?),
            drive: Drive::from_letter(self.drive)?,
            boost: if self.flags & 1 != 0 {
                5
            } else if self.flags & 2 != 0 {
                4
            } else {
                3
            },
            count,
            gears,
        })
    }
}

impl VehicleRecord {
    const STATUS_PLAYER: i32 = 0;
    const STATUS_REMOTE_CONTROLLED: i32 = 8;

    fn handling(&self, bounds: &Bounds) -> Handling {
        let h = &self.handling;
        let length = bounds.max.y - bounds.min.y;
        let (traction_bias, brake_bias) =
            (valid(h.traction_bias, |v| v > 0.0 && v < 1.0), valid(h.brake_bias, |v| (0.0..=1.0).contains(&v)));
        // ProcessCarWheelPair (0x6A5159): equal brake and traction shares, except for player and remote-controlled
        // cars.
        let shares =
            self.neutral_handling && ![Self::STATUS_PLAYER, Self::STATUS_REMOTE_CONTROLLED].contains(&self.status);
        Handling {
            wheelbase: Some(if self.bike { (length * 0.62).clamp(1.0, 2.2) } else { (length * 0.63).clamp(2.0, 4.3) }),
            rear_axle: Some((bounds.min.y * 0.62).clamp(-3.8, -0.5)),
            steering_lock: Some(
                valid(h.steering_lock, |v| (10.0..=70.0).contains(&v)).map_or(0.61, |degrees| degrees * DEGREE),
            ),
            brake_coefficient: valid(h.brake, |v| v > 0.0 && v <= 0.01),
            brake_bias: if shares { Some(0.5) } else { brake_bias },
            traction_multiplier: valid(h.traction, |v| v > 0.0 && v <= 3.0),
            traction_loss: valid(h.traction_loss, |v| v > 0.0 && v <= 1.0),
            traction_bias: if shares { Some(0.5) } else { traction_bias },
            drag: valid(h.drag, |v| (0.0..=100.0).contains(&v)),
            transmission: h.transmission(),
        }
    }

    pub fn vehicle(&self) -> Vehicle {
        const CAR: Bounds = Bounds { min: vec3(-1.05, -2.55, -0.9), max: vec3(1.05, 2.45, 0.9) };
        const BIKE: Bounds = Bounds { min: vec3(-0.55, -1.35, -0.8), max: vec3(0.55, 1.35, 0.8) };
        let bounds = small_bounds(&self.body.bounds).unwrap_or(if self.bike { BIKE } else { CAR });
        let handling = self.handling(&bounds);
        let gears = handling.transmission.map(|t| t.count);
        let inertia = |value: f32, lo: f32, hi: f32| {
            valid(value, |v| (lo..=hi).contains(&v)).filter(|_| self.automobile && gears.is_some())
        };
        Vehicle {
            handle: self.body.handle,
            model: self.body.model,
            bounds: Some(bounds),
            motion: self.body.motion(),
            steer: self.steer,
            gas: self.gas,
            brake: self.brake,
            has_driver: self.has_driver,
            player: self.player,
            status: self.status,
            gear: if gears.is_some_and(|count| usize::from(self.gear) <= count) { self.gear.into() } else { -1 },
            inertia_ratio: inertia(self.inertia_ratio, -10.0, 10.0).unwrap_or(0.0),
            inertia_smooth: inertia(self.inertia_smooth, 0.0, 1.0).unwrap_or(1.0),
            handling,
            standing: false,
        }
    }
}

impl Shapes<'_> {
    /// Steep triangles become upright boxes. Level ones are roads and ground.
    fn parts(&self) -> Vec<Part> {
        let mut out = Vec::new();
        let mut add = |part: Part| {
            if part.is_solid() {
                out.push(part);
            }
        };
        for sphere in self.spheres {
            let r = sphere.radius;
            add(Part { center: sphere.center, half: vec3(r, r, r), ..Part::default() });
        }
        for bounds in self.boxes.iter().filter_map(|b| bounds(&b.bounds)) {
            add(bounds.part());
        }
        for triangle in self.triangles {
            let vertex = |i: usize| {
                let [x, y, z] = self.vertices[usize::from(triangle[i])].map(|v| f32::from(v) / 128.0);
                vec3(x, y, z)
            };
            wall_parts([vertex(0), vertex(1), vertex(2)], &mut add);
        }
        out
    }
}

/// A snapshot while C++ goes through the game's pools.
pub struct Scan<'a> {
    pub world: World,
    pub scenery: &'a mut SceneryMemory,
}

impl<'a> Scan<'a> {
    pub fn new(ego: Vehicle, road: Road, ms: u32, range: f32, scenery: &'a mut SceneryMemory) -> Scan<'a> {
        let coverage = Coverage {
            vehicles: VEHICLE_RANGE.min(range),
            pedestrians: PERSON_RANGE.min(range),
            objects: OBJECT_RANGE,
            objects_full: false,
        };
        Scan { world: World { ms, ego, road, coverage, ..World::default() }, scenery }
    }

    fn is_level(&self, position: Vec3) -> bool {
        (position.z - self.world.ego.position().z).abs() <= LEVEL
    }

    fn distance(&self, position: Vec3) -> f32 {
        (position.xy() - self.world.ego.position().xy()).length()
    }

    pub fn add_vehicle(&mut self, record: &VehicleRecord) {
        let at = record.body.position;
        if record.body.handle >= 0
            && at.is_finite()
            && self.world.vehicles.len() < MAX_VEHICLES
            && self.distance(at) <= self.world.coverage.vehicles
            // On hills, also traffic near the road ahead.
            && (self.is_level(at) || self.world.road.is_near(at))
        {
            self.world.vehicles.push(record.vehicle());
        }
    }

    pub fn add_person(&mut self, body: &BodyRecord, player: bool) {
        const BOUNDS: Bounds = Bounds { min: vec3(-0.35, -0.35, -0.9), max: vec3(0.35, 0.35, 0.9) };
        if body.handle >= 0
            && self.world.pedestrians.len() < MAX_PEOPLE
            && self.is_level(body.position)
            && self.distance(body.position) <= self.world.coverage.pedestrians
        {
            self.world.pedestrians.push(Pedestrian {
                handle: body.handle,
                model: body.model,
                bounds: Some(small_bounds(&body.bounds).unwrap_or(BOUNDS)),
                motion: body.motion(),
                player,
            });
        }
    }

    /// `moves` for things that can be knocked away. A lamp's origin can be over 5 m above us while its base is on the
    /// road ahead, so only the distance to its bounds counts.
    pub fn add_object(&mut self, body: &BodyRecord, kind: ObjectKind, moves: bool, shapes: Shapes) {
        let pose = body.pose();
        let bounds = bounds(&body.bounds);
        let is_near = |b: &Bounds| b.distance(&pose, self.world.ego.position()) <= OBJECT_RANGE;
        if bounds.map_or(kind == ObjectKind::Object, |b| !is_near(&b)) {
            return;
        }
        // CCollision::ProcessColModels (0x4185C0) ignores models without collision data, so nothing can hit them.
        // Their overall bounds must not become a wall.
        let known = self.scenery.get(body.model, pose.position).and_then(|entry| entry.object.parts.clone());
        self.world.objects.push(Object {
            model: body.model,
            kind,
            pose,
            bounds: bounds.filter(|_| kind == ObjectKind::Object),
            velocity: moves.then(|| body.velocity * STEPS_PER_SECOND),
            parts: Some(known.unwrap_or_else(|| shapes.parts())),
        });
    }
}
