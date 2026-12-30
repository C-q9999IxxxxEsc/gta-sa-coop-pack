//! Smooth paths along the route: in the lane, round obstacles, or up to one. Knots across the road ahead are joined by
//! curves, and the best different branches become paths.
mod branch;
mod clearance;
mod layer;

use super::path::{Family, Path, PathId, Settings};
use crate::entities::road::corridor::{Corridor, Knot};
use crate::entities::scenery::Part;
use crate::entities::world::World;
use crate::shared::math::{Float, Vec2, Vec3, heading_dir, tan};
use alloc::vec;
use alloc::vec::Vec;
use branch::{Branch, Edge, Section, choose};
use clearance::{Clearance, Margins, Obstacle};
pub use layer::entry;
use layer::{Layer, Node};

const MAX_LAYERS: usize = 4;
const HARD_MARGIN: f32 = 0.05;
const CURVATURE_TOLERANCE: f32 = 0.0001;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord)]
pub enum Status {
    #[default]
    Open,
    /// By something that can move away.
    Occupied,
    Solid,
    TooSharp,
}

/// The paths, and what they were chosen from, for the ride viewer. Relative to the car, except for the paths.
#[derive(Default)]
pub struct Lattice {
    pub paths: Vec<Path>,
    pub nodes: Vec<(Vec2, Status)>,
    pub edges: Vec<(usize, usize, Status)>,
    pub obstacles: Vec<Part>,
}

/// What stays the same while a lattice is built.
struct Site<'a> {
    settings: &'a Settings,
    origin: Vec3,
    car: Part,
    corridor: Corridor,
    obstacles: Vec<Obstacle>,
    margins: Margins,
    /// The tightest curve.
    limit: f32,
    start_offset: f32,
}

impl Site<'_> {
    fn clearance(&self, p: Vec2, forward: Vec2, z: f32) -> Clearance {
        Clearance::of(&self.car, p, forward, z, &self.obstacles)
    }

    fn connect(&self, nodes: &[Node], from: usize, to: usize) -> Edge {
        Edge::connect(self, (from, &nodes[from]), (to, &nodes[to]))
    }
}

pub fn build(world: &World, settings: &Settings) -> Lattice {
    let mut lattice = build_with(world, settings, settings.clearance.max(HARD_MARGIN)).unwrap_or_default();
    let moves = |path: &Path| path.id.family != Family::Stop;
    if !lattice.paths.iter().any(moves) {
        let tight = build_with(world, settings, HARD_MARGIN).unwrap_or_default();
        lattice.paths.extend(tight.paths.into_iter().filter(moves));
    }
    lattice
}

fn build_with(world: &World, settings: &Settings, margin: f32) -> Option<Lattice> {
    let car = &world.ego;
    let pose = &car.motion.pose;
    let (base, lock) = (car.handling.wheelbase?, car.handling.steering_lock?);
    let part = car.bounds?.part();
    let preview = car.motion.speed() * settings.preview;
    let numbers = [base, pose.heading, car.steer, preview];
    if !(base > 0.1 && lock > 0.0 && lock < 1.57)
        || !numbers.iter().all(|v| v.is_finite())
        || !pose.position.is_finite()
        || !part.is_finite()
    {
        return None;
    }
    let horizon = preview.clamp(settings.min_preview, settings.max_preview).min(settings.local_preview).min(60.0);
    let corridor = Corridor::new(&world.road, pose.position, horizon + 4.0).filter(Corridor::is_finite)?;
    let horizon = horizon.min(corridor.end());
    if horizon < 1.0 {
        return None;
    }
    let obstacles = clearance::obstacles(world, &corridor, horizon, 10.0 + settings.roadside);
    let limit = tan(lock) / base;
    let start = Knot {
        tangent: heading_dir(pose.heading),
        curvature: tan(car.steer.clamp(-lock, lock)) / base,
        ..Knot::default()
    };
    let here = corridor.home().knot(0.0);
    let start_offset = here.offset(start.p);
    if !here.is_finite() || !start_offset.is_finite() {
        return None;
    }
    let mut site = Site {
        settings,
        origin: pose.position,
        car: part,
        corridor,
        obstacles,
        margins: Margins { comfort: margin, start: 0.0 },
        limit,
        start_offset,
    };
    let initial = site.clearance(start.p, start.tangent, 0.0);
    site.margins.start = initial.fixed;
    let site = site;

    let mut nodes = vec![Node { knot: start, offset: start_offset, gap: initial, status: initial.status(margin) }];
    let mut edges: Vec<Edge> = Vec::new();
    let mut branches = vec![Branch::default()];
    // Along the home lane, even through obstacles.
    let mut direct = Branch::default();
    let mut direct_open = true;
    let mut direct_node = 0;
    let mut previous = 0..1;
    let mut sections: Vec<Section> = Vec::new();
    let mut first_blocker = None;
    let layers = ((horizon / 13.0).round() as usize).clamp(1, MAX_LAYERS);
    // Finish a close dodge sooner, leaving room for a lane-width quintic (peak curvature about 6 * lateral shift /
    // length²) at steering lock.
    let first = (horizon / layers as f32).min((6.0_f32 * 3.8 / limit).sqrt().max(10.0));
    let step = if layers > 1 { (horizon - first) / (layers - 1) as f32 } else { horizon };
    for level in 0..layers {
        let station = if level + 1 == layers { horizon } else { first + level as f32 * step };
        let layer = Layer::build(&site, station, step, nodes[previous.start].knot.tangent)?;
        if layer.obstructed {
            first_blocker.get_or_insert(level);
        }
        let begin = nodes.len();
        nodes.extend(layer.nodes);
        let next = begin..nodes.len();
        let first_edge = edges.len();
        for from in previous.clone() {
            for to in next.clone() {
                let edge = site.connect(&nodes, from, to);
                if direct_open && (from, to) == (direct_node, begin) {
                    if edge.status != Status::TooSharp {
                        direct.edges.push(edges.len());
                    }
                    direct_open = edge.status < Status::Solid;
                }
                edges.push(edge);
            }
        }
        direct_node = begin;
        let mut longer = Vec::new();
        for branch in &branches {
            let from = branch.edges.last().map_or(0, |&edge| edges[edge].to);
            let row = first_edge + (from - previous.start) * next.len();
            for index in (row..row + next.len()).filter(|&i| edges[i].status < Status::Solid) {
                longer.push(branch.clone().extended(index, &edges[index], &nodes, level));
            }
        }
        // A single curve from the car can spread the shift over the entire available distance. Later edges still join
        // adjacent layers.
        if level > 0 {
            for to in next.clone() {
                let edge = site.connect(&nodes, 0, to);
                if edge.status < Status::Solid {
                    let Some(offsets) = branch::crossings(&edge.curve, &sections) else { continue };
                    longer.push(Branch::skipping(offsets).extended(edges.len(), &edge, &nodes, level));
                }
                edges.push(edge);
            }
        }
        sections.push(layer.section);
        branches = longer;
        previous = next;
    }

    let mut lattice = Lattice {
        nodes: nodes.iter().map(|node| (node.knot.p, node.status)).collect(),
        edges: edges.iter().map(|edge| (edge.from, edge.to, edge.status)).collect(),
        obstacles: clearance::parts_near_road(&site.obstacles),
        ..Lattice::default()
    };
    if direct_open {
        lattice.paths.extend(direct.path(&site, &edges, PathId { family: Family::Follow, variant: 0 }));
    }
    lattice.paths.extend(direct.stop(&site, &edges));
    for (branch, variant) in choose(&mut branches, start_offset, layers, first_blocker) {
        lattice.paths.extend(branch.path(&site, &edges, PathId { family: Family::Bypass, variant }));
    }
    Some(lattice)
}
