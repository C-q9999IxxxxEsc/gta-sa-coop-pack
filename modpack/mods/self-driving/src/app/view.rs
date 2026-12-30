//! What the driver sees and plans, as marks in the world for the HUD.
use super::driver::{Driver, Planned};
use crate::entities::scenery::BOX_BELOW_ROAD;
use crate::entities::scenery::footprint::Footprint;
use crate::entities::traffic::forecast::Actor;
use crate::entities::trajectory::plan::Candidate;
use crate::entities::trajectory::{Sample, Trajectory};
use crate::entities::world::World;
use crate::shared::math::{Vec2, Vec3, heading_dir};

/// How much to show.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Overlay {
    /// The way ahead, and only what is close to it.
    Path,
    /// Also the other ways it considered.
    Options,
    /// Everything it knows about.
    World,
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Paint {
    Drive,
    Brake,
    Reverse,
    /// Another way it could go.
    Option,
    /// One that would hit something.
    Rejected,
    Actor,
    /// Where an actor will probably go.
    Forecast,
    Solid,
}

/// A line, or an area with its corners in order. Mark in planner.h.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Mark {
    pub points: [Vec3; 4],
    pub corners: u8,
    pub paint: Paint,
}

/// Above the road, so that it does not cut into it.
const LIFT: f32 = 0.12;
const RIBBON: f32 = 0.45;
const MAX_SOLIDS: usize = 120;
/// Between the middles of our car and another one.
const CLOSE_ACTOR: f32 = 4.5;
const CLOSE_SOLID: f32 = 0.6;

struct View<'a> {
    planned: &'a Planned,
    world: &'a World,
    /// Seconds since the plan.
    now: f32,
    /// Our car's origin above the road.
    above_road: f32,
    draw: &'a mut dyn FnMut(Mark),
}

pub fn draw(driver: &Driver, overlay: Overlay, ms: u32, draw: &mut dyn FnMut(Mark)) {
    let (Some(planned), Some(world)) = (&driver.planned, driver.last_world()) else { return };
    let part = world.ego.part();
    let above_road = part.half.z - part.center.z - BOX_BELOW_ROAD - LIFT;
    let mut view = View { planned, world, now: ms.saturating_sub(planned.ms) as f32 * 0.001, above_road, draw };
    let chosen = planned.plan.chosen().map(|c| &c.trajectory);
    if overlay == Overlay::Options {
        view.options();
    }
    if let Some(chosen) = chosen {
        view.ribbon(chosen);
    }
    for actor in &planned.actors {
        if overlay == Overlay::World || chosen.is_some_and(|chosen| view.meets(actor, chosen)) {
            view.actor(actor);
        }
    }
    let (solids, origin) = driver.supervisor.surroundings().scenery();
    let shown = |solid: &&Footprint| {
        overlay == Overlay::World || chosen.is_some_and(|chosen| view.is_beside(solid, origin, chosen))
    };
    let near = solids.iter().filter(shown).take(MAX_SOLIDS).collect::<alloc::vec::Vec<_>>();
    for solid in near {
        view.solid(solid, origin);
    }
}

impl View<'_> {
    fn on_road(&self, position: Vec3) -> Vec3 {
        Vec3 { z: position.z - self.above_road, ..position }
    }

    /// The left and right edge of the ribbon.
    fn edges(&self, sample: &Sample) -> [Vec3; 2] {
        let p = self.on_road(sample.position);
        let side = heading_dir(sample.heading).right() * RIBBON;
        [p.xy() - side, p.xy() + side].map(|edge| edge.at_height(p.z))
    }

    fn line(&mut self, a: Vec3, b: Vec3, paint: Paint) {
        (self.draw)(Mark { points: [a, b, b, b], corners: 2, paint });
    }

    fn outline(&mut self, f: &Footprint, origin: Vec2, z: f32, paint: Paint) -> [Vec3; 4] {
        let (x, y) = (f.right * f.half.x, f.forward * f.half.y);
        let middle = origin + f.center;
        let corners = [middle - x - y, middle + x - y, middle + x + y, middle - x + y].map(|p| p.at_height(z));
        for i in 0..4 {
            self.line(corners[i], corners[(i + 1) % 4], paint);
        }
        corners
    }

    /// The part of the chosen way that is still ahead.
    fn ribbon(&mut self, chosen: &Trajectory) {
        let now = self.now;
        let mut from = chosen.at(now);
        for to in chosen.samples.iter().filter(|s| s.time > now) {
            let paint = if to.speed < -0.1 {
                Paint::Reverse
            } else if to.brake > 0.05 {
                Paint::Brake
            } else {
                Paint::Drive
            };
            let ([a, b], [d, c]) = (self.edges(&from), self.edges(to));
            (self.draw)(Mark { points: [a, b, c, d], corners: 4, paint });
            from = *to;
        }
    }

    /// One line for each path: the furthest it could go, or up to what it would hit.
    fn options(&mut self) {
        let plan = &self.planned.plan;
        let rank = |c: &Candidate| (c.report.is_feasible(), c.trajectory.end().distance);
        for (i, c) in plan.candidates.iter().enumerate() {
            let id = c.trajectory.id;
            let beaten = |(j, other): (usize, &Candidate)| {
                other.trajectory.id == id && (rank(other) > rank(c) || (rank(other) == rank(c) && j < i))
            };
            if Some(i) == plan.selected || plan.candidates.iter().enumerate().any(beaten) {
                continue;
            }
            let paint = if c.report.is_feasible() { Paint::Option } else { Paint::Rejected };
            let end = c.report.first_hit();
            let mut from: Option<Vec3> = None;
            for sample in c.trajectory.samples.iter().step_by(2).take_while(|s| s.time <= end) {
                let to = self.on_road(sample.position);
                if let Some(from) = from {
                    self.line(from, to, paint);
                }
                from = Some(to);
            }
        }
    }

    fn actor(&mut self, actor: &Actor) {
        let here = actor.at(self.now);
        let z = here.position.z + actor.bounds.min.z + LIFT;
        let footprint = Footprint::new(&actor.bounds.part(), here.position.xy(), here.heading, 0.0);
        self.outline(&footprint, Vec2::ZERO, z, Paint::Actor);
        if here.speed < 0.5 {
            return;
        }
        let now = self.now;
        let down = Vec3 { x: 0.0, y: 0.0, z: actor.bounds.min.z + LIFT };
        let mut from = here.position + down;
        for pose in actor.poses.iter().filter(|pose| pose.time > now) {
            let to = pose.position + down;
            self.line(from, to, Paint::Forecast);
            from = to;
        }
    }

    /// Whether we pass close to each other.
    fn meets(&self, actor: &Actor, chosen: &Trajectory) -> bool {
        chosen.samples.iter().filter(|s| s.time >= self.now).any(|s| {
            let d = actor.at(s.time).position - s.position;
            d.xy().length() < CLOSE_ACTOR && d.z.abs() < 3.0
        })
    }

    fn is_beside(&self, solid: &Footprint, origin: Vec3, chosen: &Trajectory) -> bool {
        let part = self.world.ego.part();
        chosen.samples.iter().step_by(2).any(|s| {
            let p = s.position - origin;
            let car = Footprint::new(&part, p.xy(), s.heading, p.z);
            solid.is_level_with(&car) && car.gap(solid) < CLOSE_SOLID
        })
    }

    /// Its outline, up to a metre above the road.
    fn solid(&mut self, solid: &Footprint, origin: Vec3) {
        let road = self.on_road(origin).z;
        let top = (origin.z + solid.top).clamp(road, road + 1.0);
        let corners = self.outline(solid, origin.xy(), top, Paint::Solid);
        for corner in corners.into_iter().filter(|_| top > road + 0.2) {
            self.line(corner, Vec3 { z: road, ..corner }, Paint::Solid);
        }
    }
}
