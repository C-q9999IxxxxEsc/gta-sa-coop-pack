use super::road::Road;
use super::scenery::Object;
use super::vehicle::{Pedestrian, Vehicle};
use alloc::vec::Vec;

/// How far the snapshot reaches.
#[derive(Clone, Copy, Debug, Default)]
pub struct Coverage {
    pub vehicles: f32,
    pub pedestrians: f32,
    pub objects: f32,
    /// More objects around than were read.
    pub objects_full: bool,
}

/// Everything around the car at one moment.
#[derive(Clone, Debug, Default)]
pub struct World {
    pub frame: u32,
    pub ms: u32,
    pub ego: Vehicle,
    pub road: Road,
    pub vehicles: Vec<Vehicle>,
    pub pedestrians: Vec<Pedestrian>,
    pub objects: Vec<Object>,
    pub coverage: Coverage,
}
