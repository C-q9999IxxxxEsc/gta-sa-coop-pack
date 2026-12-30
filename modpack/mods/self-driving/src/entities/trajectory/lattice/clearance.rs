use super::{HARD_MARGIN, Status};
use crate::entities::road::corridor::Corridor;
use crate::entities::scenery::footprint::Footprint;
use crate::entities::scenery::{Part, STEP};
use crate::entities::vehicle::Pose;
use crate::entities::world::World;
use crate::shared::math::{Vec2, Vec3, atan2, vec3};
use alloc::vec::Vec;

pub struct Obstacle {
    solid: Footprint,
    /// Can move away.
    pub moves: bool,
    /// Solid at the height of the road.
    on_road: bool,
}

impl core::ops::Deref for Obstacle {
    type Target = Footprint;
    fn deref(&self) -> &Footprint {
        &self.solid
    }
}

/// Everything beside the route as far as `horizon`, relative to the car.
pub fn obstacles(world: &World, corridor: &Corridor, horizon: f32, width: f32) -> Vec<Obstacle> {
    let origin = world.ego.position();
    let mut out = Vec::new();
    let mut add = |pose: &Pose, part: Part, moves: bool| {
        let h = part.half;
        if !part.is_finite() || h.x < 0.0 || h.y < 0.0 || h.z < 0.0 {
            return;
        }
        let solid = part.upright(pose, origin);
        let p = solid.center;
        let reach = horizon + width + (h.x + h.y + h.z);
        // A corrupt transform must not get into the clearances.
        if !solid.is_finite() || p.x.abs() > reach || p.y.abs() > reach {
            return;
        }
        let solid = Footprint::of(solid, part.pass_height(solid.top, STEP));
        for s in &corridor.segments {
            let t = (p - s.origin).dot(s.axis).clamp(0.0, s.end - s.start);
            let deck = s.height(t);
            if solid.bottom <= deck + 2.0
                && solid.top >= deck - 1.5
                && (p - s.origin - s.axis * t).norm() <= width + solid.half.x + solid.half.y
            {
                let on_road = solid.bottom < deck + 1.0 && solid.top > deck - 0.65;
                out.push(Obstacle { solid, moves, on_road });
                break;
            }
        }
    };
    // A parked car cannot vacate the path while we retry with a tight margin.
    for car in &world.vehicles {
        if let Some(bounds) = car.bounds {
            add(&car.motion.pose, bounds.part(), !car.is_parked());
        }
    }
    for person in &world.pedestrians {
        add(&person.motion.pose, Part { half: vec3(0.4, 0.4, 1.0), ..Part::default() }, true);
    }
    for object in &world.objects {
        let moves = object.velocity.is_some_and(|v| v.xy().norm() > 0.2);
        for part in object.solids() {
            add(&object.pose, part, moves);
        }
    }
    out
}

pub fn parts_near_road(obstacles: &[Obstacle]) -> Vec<Part> {
    let part = |o: &Obstacle| Part {
        center: o.center.at_height((o.bottom + o.top) / 2.0),
        half: Vec3 { z: (o.top - o.bottom) / 2.0, ..o.half.at_height(0.0) },
        yaw: atan2(o.right.y, o.right.x),
        sides: None,
    };
    obstacles.iter().filter(|o| !o.moves && o.on_road).map(part).collect()
}

/// The smallest gaps to things that stay and things that can move away, if they are near.
#[derive(Clone, Copy, Debug)]
pub struct Clearance {
    pub fixed: f32,
    pub traffic: f32,
}

impl Clearance {
    pub const FREE: Clearance = Clearance { fixed: 1e6, traffic: 1e6 };

    pub fn of<'a>(
        car: &Part, p: Vec2, forward: Vec2, z: f32, obstacles: impl IntoIterator<Item = &'a Obstacle>,
    ) -> Clearance {
        let car = Footprint::facing(car, p, forward, z);
        let mut out = Clearance::FREE;
        for o in obstacles {
            if !o.is_level_with(&car) {
                continue;
            }
            let d = o.center - car.center;
            let range = o.half.x + o.half.y + car.half.x + car.half.y + 4.0;
            if d.x.abs() > range || d.y.abs() > range {
                continue;
            }
            let gap = if o.moves { &mut out.traffic } else { &mut out.fixed };
            *gap = gap.min(car.gap(o));
        }
        out
    }

    pub fn and(self, other: Clearance) -> Clearance {
        Clearance { fixed: self.fixed.min(other.fixed), traffic: self.traffic.min(other.traffic) }
    }

    pub fn smallest(&self) -> f32 {
        self.fixed.min(self.traffic)
    }

    pub fn status(&self, margin: f32) -> Status {
        if self.fixed < margin {
            Status::Solid
        } else if self.traffic < margin {
            Status::Occupied
        } else {
            Status::Open
        }
    }
}

#[derive(Clone, Copy)]
pub struct Margins {
    pub comfort: f32,
    /// The gap the car has now.
    pub start: f32,
}

/// Follows the gap to fixed things along a path. A car that starts too close may take a few metres to get clear, but not
/// come closer.
pub struct Escape {
    comfort: f32,
    previous: f32,
    cleared: bool,
}

impl Escape {
    const WINDOW: f32 = 3.0;

    pub fn starts_close(margins: &Margins) -> bool {
        margins.start > HARD_MARGIN && margins.start < margins.comfort
    }

    /// From a node with this gap. Only the car's own position counts as a close start.
    pub fn new(margins: &Margins, fixed: f32, at_car: bool) -> Escape {
        Escape { comfort: margins.comfort, previous: fixed, cleared: !(at_car && Self::starts_close(margins)) }
    }

    /// Whether the car cannot go on to the next point.
    pub fn is_blocked(&mut self, fixed: f32, distance: f32) -> bool {
        let close = fixed < self.comfort;
        let closing = fixed < self.previous - 0.005;
        if fixed < HARD_MARGIN || (close && (closing || self.cleared || distance > Self::WINDOW)) {
            return true;
        }
        self.cleared |= !close;
        self.previous = fixed;
        false
    }
}
