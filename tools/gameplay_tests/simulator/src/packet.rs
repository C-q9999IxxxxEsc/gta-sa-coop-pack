//! Little-endian input and output for the Python tools. See ride_packet.py.
use crate::Result;
use self_driving::entities::road::{Lane, Node, Road, RoadMatch};
use self_driving::entities::scenery::{Object, ObjectKind, Part, Sides};
use self_driving::entities::vehicle::physics::{Drive, Gear, Transmission};
use self_driving::entities::vehicle::{Bounds, Handling, Motion, Pedestrian, Pose, Vehicle};
use self_driving::entities::world::{Coverage, World};
use self_driving::shared::math::{Vec2, Vec3, vec2, vec3};

pub struct Reader<'a> {
    data: &'a [u8],
}

macro_rules! numbers {
    ($($name:ident: $type:ty),+) => {
        $(pub fn $name(&mut self) -> Result<$type> {
            let (value, rest) = self.data.split_first_chunk().ok_or("short packet")?;
            self.data = rest;
            Ok(<$type>::from_le_bytes(*value))
        })+
    };
}

/// One moment of a recording.
#[derive(Default)]
pub struct Traffic {
    pub frame: u32,
    pub ms: u32,
    /// Real time, which goes on when the game is paused.
    pub elapsed: u32,
    pub coverage: Coverage,
    pub vehicles: Vec<Vehicle>,
    pub pedestrians: Vec<Pedestrian>,
}

impl<'a> Reader<'a> {
    pub fn new(data: &'a [u8]) -> Self {
        Reader { data }
    }

    numbers!(byte: u8, int: i32, count: u32, float: f32, double: f64);

    pub fn finish(&self) -> Result<()> {
        if self.data.is_empty() { Ok(()) } else { Err(format!("{} bytes too many", self.data.len())) }
    }

    pub fn is_empty(&self) -> bool {
        self.data.is_empty()
    }

    pub fn version(&mut self, expected: u32) -> Result<()> {
        if self.count()? == expected { Ok(()) } else { Err("unsupported packet version".into()) }
    }

    pub fn flag(&mut self) -> Result<bool> {
        Ok(self.byte()? != 0)
    }

    pub fn optional<T>(&mut self, read: impl FnOnce(&mut Self) -> Result<T>) -> Result<Option<T>> {
        if self.flag()? { read(self).map(Some) } else { Ok(None) }
    }

    pub fn list<T>(&mut self, mut read: impl FnMut(&mut Self) -> Result<T>) -> Result<Vec<T>> {
        let count = self.count()? as usize;
        if count > self.data.len() {
            return Err("bad list length".into());
        }
        (0..count).map(|_| read(self)).collect()
    }

    pub fn text(&mut self) -> Result<String> {
        String::from_utf8(self.list(Self::byte)?).map_err(|e| e.to_string())
    }

    pub fn array<const N: usize>(&mut self) -> Result<[f64; N]> {
        let mut out = [0.0; N];
        for value in &mut out {
            *value = self.double()?;
        }
        Ok(out)
    }

    pub fn vec2(&mut self) -> Result<Vec2> {
        Ok(vec2(self.float()?, self.float()?))
    }

    pub fn vec3(&mut self) -> Result<Vec3> {
        Ok(vec3(self.float()?, self.float()?, self.float()?))
    }

    fn shape(&mut self) -> Result<(i32, Option<Bounds>)> {
        Ok((self.int()?, self.optional(|r| Ok(Bounds { min: r.vec3()?, max: r.vec3()? }))?))
    }

    fn pose(&mut self) -> Result<Pose> {
        Ok(Pose {
            position: self.vec3()?,
            heading: self.float()?,
            right: self.vec3()?,
            forward: self.vec3()?,
            up: self.vec3()?,
        })
    }

    fn motion(&mut self) -> Result<Motion> {
        Ok(Motion { pose: self.pose()?, velocity: self.vec3()?, spin: self.vec3()? })
    }

    pub fn car(&mut self) -> Result<Vehicle> {
        let handle = self.int()?;
        let (model, bounds) = self.shape()?;
        let mut handling = Handling::default();
        for field in [
            &mut handling.wheelbase,
            &mut handling.steering_lock,
            &mut handling.traction_multiplier,
            &mut handling.traction_loss,
            &mut handling.traction_bias,
            &mut handling.brake_coefficient,
            &mut handling.brake_bias,
            &mut handling.rear_axle,
            &mut handling.drag,
        ] {
            *field = self.optional(Self::float)?;
        }
        let mut engine = || self.optional(Self::float);
        let engine = [engine()?, engine()?, engine()?, engine()?];
        let mut kind = || self.optional(Self::int);
        let kind = [kind()?, kind()?, kind()?];
        let mut gears = [Gear::default(); 6];
        for gear in &mut gears {
            *gear = Gear { max: self.float()?, up: self.float()?, down: self.float()? };
        }
        handling.transmission = transmission(engine, kind, gears);
        Ok(Vehicle {
            handle,
            model,
            bounds,
            handling,
            motion: self.motion()?,
            steer: self.float()?,
            gas: self.float()?,
            brake: self.float()?,
            has_driver: self.flag()?,
            player: self.flag()?,
            status: self.int()?,
            gear: self.int()?,
            inertia_ratio: self.float()?,
            inertia_smooth: self.float()?,
            standing: false,
        })
    }

    pub fn nodes(&mut self) -> Result<Vec<Node>> {
        let links = self.list(|r| {
            let id = r.count()?;
            let position = r.vec3()?;
            let exits = r.list(|r| {
                let to = r.count()?;
                let _ = (r.vec3()?, r.int()?, r.float()?, r.optional(Self::vec2)?);
                Ok((to, r.optional(|r| r.list(Self::lane))?))
            })?;
            Ok((id, position, exits))
        })?;
        let next = links.iter().skip(1).map(|link| Some(link.0)).chain([None]);
        let lanes = |exits: &[(u32, Option<Vec<Lane>>)], next: Option<u32>| {
            exits.iter().find(|(to, _)| Some(*to) == next).and_then(|(_, lanes)| lanes.clone())
        };
        let node = |((_, position, exits), next): (&(_, _, Vec<_>), _)| Node {
            position: *position,
            lanes: lanes(exits, next),
        };
        Ok(links.iter().zip(next).map(node).collect())
    }

    fn lane(&mut self) -> Result<Lane> {
        Ok(Lane { index: self.int()?, oncoming: self.int()? != 1, anchor: self.vec2()?, offset: self.float()? })
    }

    pub fn objects(&mut self) -> Result<Vec<Object>> {
        let objects = self.list(|r| {
            let (model, bounds) = r.shape()?;
            let pose = r.pose()?;
            let kind = if r.int()? == 1 { ObjectKind::Building } else { ObjectKind::Object };
            let solid = r.flag()?;
            let velocity = r.optional(Self::vec3)?;
            let parts = r.optional(|r| r.list(Self::part))?;
            Ok(solid.then_some(Object { model, kind, pose, bounds, velocity, parts }))
        })?;
        Ok(objects.into_iter().flatten().collect())
    }

    fn part(&mut self) -> Result<Part> {
        let (center, half, yaw) = (self.vec3()?, self.vec3()?, self.float()?);
        let (low, high) = (self.float()?, self.float()?);
        Ok(Part { center, half, yaw, sides: (low >= 0.0 && high >= 0.0).then_some(Sides { low, high }) })
    }

    pub fn traffic(&mut self) -> Result<Traffic> {
        Ok(Traffic {
            frame: self.count()?,
            ms: self.count()?,
            elapsed: self.count()?,
            coverage: Coverage {
                vehicles: self.float()?,
                pedestrians: self.float()?,
                objects: self.float()?,
                objects_full: self.flag()?,
            },
            vehicles: self.list(Self::car)?,
            pedestrians: self.list(|r| {
                let handle = r.int()?;
                let (model, bounds) = r.shape()?;
                Ok(Pedestrian { handle, model, bounds, motion: r.motion()?, player: r.flag()? })
            })?,
        })
    }

    /// The cars and people of a snapshot.
    pub fn actors(&mut self) -> Result<World> {
        let Traffic { frame, ms, coverage, vehicles, pedestrians, .. } = self.traffic()?;
        Ok(World { frame, ms, ego: self.car()?, vehicles, pedestrians, coverage, ..World::default() })
    }

    pub fn world(&mut self) -> Result<World> {
        let mut world = self.actors()?;
        world.road = Road {
            revision: self.count()?,
            target: self.vec2()?,
            matched: self.optional(|r| {
                let (segment, projected) = (r.count()? as usize, r.vec3()?);
                let (fraction, distance, _, elevation) = (r.float()?, r.float()?, r.float()?, r.float()?);
                Ok(RoadMatch { segment, projected, fraction, distance, elevation })
            })?,
            nodes: self.nodes()?,
            truncated: self.flag()?,
            available: self.optional(Self::float)?,
        };
        world.objects = self.objects()?;
        Ok(world)
    }
}

/// None unless all of it was recorded.
pub fn transmission(engine: [Option<f32>; 4], kind: [Option<i32>; 3], gears: [Gear; 6]) -> Option<Transmission> {
    let [acceleration, inertia, max_speed, max_reverse] = engine;
    let [drive, count, boost] = kind;
    Some(Transmission {
        acceleration: acceleration?,
        inertia: inertia?,
        max_speed: max_speed?,
        max_reverse: max_reverse?,
        drive: Drive::from_letter(drive?.try_into().ok()?)?,
        boost: boost?,
        count: count?.try_into().ok()?,
        gears,
    })
}

#[derive(Default)]
pub struct Writer(Vec<u8>);

impl Writer {
    pub fn bytes(&self) -> &[u8] {
        &self.0
    }

    pub fn append(&mut self, other: &Writer) {
        self.0.extend(&other.0);
    }

    pub fn byte(&mut self, value: u8) {
        self.0.push(value);
    }

    pub fn flag(&mut self, value: bool) {
        self.byte(value.into());
    }

    pub fn int(&mut self, value: i32) {
        self.0.extend(value.to_le_bytes());
    }

    pub fn count(&mut self, value: usize) {
        self.0.extend((value as u32).to_le_bytes());
    }

    pub fn floats(&mut self, values: &[f32]) {
        self.0.extend(values.iter().flat_map(|value| value.to_le_bytes()));
    }

    pub fn doubles(&mut self, values: &[f64]) {
        self.0.extend(values.iter().flat_map(|value| value.to_le_bytes()));
    }

    pub fn short(&mut self, value: u16) {
        self.0.extend(value.to_le_bytes());
    }

    pub fn vec3(&mut self, v: Vec3) {
        self.floats(&[v.x, v.y, v.z]);
    }
}
