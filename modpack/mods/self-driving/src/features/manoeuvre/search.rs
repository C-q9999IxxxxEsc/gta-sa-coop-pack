//! Finds one complete way from a standstill to a lane, facing along it: Hybrid A* over forward and reverse arcs. Pure
//! geometry around the car, so it can run on another thread.
use crate::entities::scenery::Part;
use crate::entities::scenery::footprint::{Footprint, allowed_gap};
use crate::shared::map::Map;
use crate::shared::math::{Float, TAU, Vec2, acos, cos, heading_dir, vec2, wrap_angle};
use alloc::collections::BinaryHeap;
use alloc::vec;
use alloc::vec::Vec;
use core::cmp::Reverse;
use core::f32::consts::SQRT_2;
use core::sync::atomic::{AtomicBool, Ordering::Relaxed};

/// Between the points of a path.
pub const STEP: f32 = 0.8;
pub const REACH: f32 = 90.0;

/// To anything solid. Closer than `COMFORT` costs time.
const MARGIN: f32 = 0.2;
const COMFORT: f32 = 0.5;
const NEAR_COST: f32 = 0.4;
const FORWARD_SPEED: f32 = 5.0;
const REVERSE_SPEED: f32 = 4.0;
const SHIFT_COST: f32 = 1.0;
const STEER_COST: f32 = 0.06;
/// How exactly to end on a lane, and the free road needed beyond.
const GOAL_SIDE: f32 = 1.2;
const GOAL_TURN: f32 = 0.3;
const RUN_OUT: usize = 10;
const GUESS_SPEED: f32 = 5.0;
/// Per radian still to turn.
const TURN_COST: f32 = 0.9;
/// Over 1: a slightly longer way, found much sooner.
const GUESS_WEIGHT: f32 = 1.3;
const MAX_EXPANDED: usize = 100_000;
const HEADINGS: u32 = 72;
/// Steering positions to each side.
const STEERS: i8 = 2;
const NEVER: f32 = 1e30;

/// Part of a lane's centre line where the manoeuvre may end.
#[derive(Clone, Copy, Debug)]
pub struct Goal {
    pub start: Vec2,
    pub axis: Vec2,
    pub length: f32,
    /// Driving time left from `start`, relative to the best goal, and how much of it is spent along this part.
    pub cost: f32,
    pub seconds: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Gear {
    Forward,
    Reverse,
}

impl Gear {
    pub fn sign(self) -> f32 {
        if self == Gear::Forward { 1.0 } else { -1.0 }
    }
}

/// Positions are relative to the car's model origin.
#[derive(Clone, Debug)]
pub struct Problem {
    pub heading: f32,
    pub car: Part,
    pub rear_axle: f32,
    pub max_curvature: f32,
    /// Solid at the height of the ground there.
    pub solids: Vec<Footprint>,
    /// Solid as well, but the car can climb them if there is no other way.
    pub steps: Vec<Footprint>,
    pub goals: Vec<Goal>,
    /// The car cannot start this way.
    pub blocked: Option<Gear>,
}

#[derive(Clone, Copy, Debug)]
pub struct Waypoint {
    /// Of the model origin.
    pub position: Vec2,
    pub heading: f32,
    /// Of the arc that leads here, at the rear axle, positive to the left.
    pub curvature: f32,
    pub gear: Gear,
}

#[derive(Clone, Debug, Default)]
pub struct Way {
    /// The first is the car's own pose.
    pub points: Vec<Waypoint>,
    pub seconds: f32,
    pub expanded: usize,
    pub climbs: bool,
}

/// The lowest value first. Positive floats order like their bits.
#[derive(Default)]
struct Queue(BinaryHeap<Reverse<(u32, usize)>>);

impl Queue {
    /// None without memory: GTA has little address space left, and no way out is better than a crash.
    fn push(&mut self, value: f32, id: usize) -> Option<()> {
        self.0.try_reserve(1).ok()?;
        self.0.push(Reverse((value.to_bits(), id)));
        Some(())
    }

    fn pop(&mut self) -> Option<(f32, usize)> {
        self.0.pop().map(|Reverse((value, id))| (f32::from_bits(value), id))
    }
}

/// Square cells around the car.
#[derive(Clone, Copy)]
struct Grid {
    cell: f32,
    size: i32,
}

impl Grid {
    fn new(cell: f32) -> Grid {
        Grid { cell, size: (2.0 * (REACH + 10.0) / cell) as i32 }
    }

    fn len(&self) -> usize {
        (self.size * self.size) as usize
    }

    fn axis(&self, v: f32) -> i32 {
        (v / self.cell).floor() as i32 + self.size / 2
    }

    fn index(&self, i: i32, j: i32) -> Option<usize> {
        let inside = 0..self.size;
        (inside.contains(&i) && inside.contains(&j)).then_some((i * self.size + j) as usize)
    }

    fn at(&self, p: Vec2) -> Option<usize> {
        self.index(self.axis(p.x), self.axis(p.y))
    }

    /// Cells up to `radius` cells away, with the steps to them.
    fn around(&self, cell: usize, radius: i32) -> impl Iterator<Item = (usize, i32, i32)> + use<> {
        let grid = *self;
        let (i, j) = (cell as i32 / grid.size, cell as i32 % grid.size);
        let offsets = -radius..=radius;
        offsets
            .clone()
            .flat_map(move |a| offsets.clone().filter_map(move |b| grid.index(i + a, j + b).map(|cell| (cell, a, b))))
    }

    /// Cells whose centre is closer than `reach` to the box.
    fn near(&self, b: &Footprint, reach: f32, mut visit: impl FnMut(usize)) {
        let e = vec2(b.radius(vec2(1.0, 0.0)) + reach, b.radius(vec2(0.0, 1.0)) + reach);
        let range = |lo: f32, hi: f32| self.axis(lo).max(0)..=self.axis(hi).min(self.size - 1);
        let middle = |i: i32| ((i - self.size / 2) as f32 + 0.5) * self.cell;
        for i in range(b.center.x - e.x, b.center.x + e.x) {
            for j in range(b.center.y - e.y, b.center.y + e.y) {
                let d = vec2(middle(i), middle(j)) - b.center;
                let out = vec2(d.dot(b.right).abs() - b.half.x, d.dot(b.forward).abs() - b.half.y);
                if out.max(Vec2::ZERO).length() < reach {
                    visit((i * self.size + j) as usize);
                }
            }
        }
    }
}

struct Walls<'a> {
    problem: &'a Problem,
    grid: Grid,
    /// What is near each cell, with the gap owed to it: one touching at the start may not come closer.
    cells: Vec<Vec<(&'a Footprint, f32)>>,
}

impl<'a> Walls<'a> {
    fn new(problem: &'a Problem, solids: &'a [Footprint]) -> Walls<'a> {
        let grid = Grid::new(1.0);
        let mut cells = vec![Vec::new(); grid.len()];
        let part = &problem.car;
        let corner = vec2(part.center.x.abs() + part.half.x, part.center.y.abs() + part.half.y);
        let car = Footprint::new(part, Vec2::ZERO, problem.heading, 0.0);
        for solid in solids {
            let owed = allowed_gap(car.gap(solid), MARGIN);
            grid.near(solid, corner.length() + COMFORT + 0.75, |cell| cells[cell].push((solid, owed)));
        }
        Walls { problem, grid, cells }
    }

    /// Free space around the pose up to `COMFORT`, or None when it hits something or leaves the searched area.
    fn clear(&self, at: Vec2, heading: f32) -> Option<f32> {
        let cell = self.grid.at(at).filter(|_| at.length() <= REACH)?;
        let car = Footprint::new(&self.problem.car, at, heading, 0.0);
        self.cells[cell].iter().try_fold(COMFORT, |best, (solid, owed)| {
            let gap = car.gap(solid);
            (gap >= *owed).then(|| best.min(gap.max(0.0)))
        })
    }
}

/// Time to a goal round the obstacles for something as wide as the car that can turn on the spot, and part of the time
/// to turn to the lane there. Without the second the search tries every heading all the way.
struct Guess<'a> {
    goals: &'a [Goal],
    grid: Grid,
    /// With the goal reached soonest.
    cells: Vec<(f32, u8)>,
}

impl<'a> Guess<'a> {
    fn new(problem: &'a Problem, solids: &[Footprint]) -> Option<Guess<'a>> {
        let grid = Grid::new(0.5);
        let mut wall = vec![false; grid.len()];
        for solid in solids {
            grid.near(solid, (problem.car.half.x - 0.1).max(0.3), |cell| wall[cell] = true);
        }
        let mut cells = vec![(NEVER, 0); grid.len()];
        let mut open = Queue::default();
        let reach = |cells: &mut Vec<(f32, u8)>, open: &mut Queue, cell: usize, value: f32, goal: u8| {
            if wall[cell] || value >= cells[cell].0 {
                return Some(());
            }
            cells[cell] = (value, goal);
            open.push(value, cell)
        };
        for (goal, i) in problem.goals.iter().zip(0..=u8::MAX) {
            let mut s = 0.0;
            while s <= goal.length {
                let at = goal.start + goal.axis * s;
                if let Some(cell) = grid.at(at).filter(|_| at.length() < REACH - 1.0) {
                    let left = (goal.cost - goal.seconds * s / goal.length).max(0.0);
                    reach(&mut cells, &mut open, cell, left, i)?;
                }
                s += grid.cell;
            }
        }
        while let Some((value, cell)) = open.pop() {
            let (best, goal) = cells[cell];
            if value > best {
                continue;
            }
            for (next, a, b) in grid.around(cell, 1).filter(|&(next, ..)| next != cell) {
                let steps = if a != 0 && b != 0 { SQRT_2 } else { 1.0 };
                reach(&mut cells, &mut open, next, value + grid.cell * steps / GUESS_SPEED, goal)?;
            }
        }
        Some(Guess { goals: &problem.goals, grid, cells })
    }

    fn at(&self, p: Vec2, heading: f32) -> Option<f32> {
        let cell = self.grid.at(p)?;
        let (mut best, mut goal) = self.cells[cell];
        if best >= NEVER {
            // The origin can be closer to a wall than the middle of the car ever is.
            for (near, ..) in self.grid.around(cell, 2) {
                if self.cells[near].0 < best {
                    (best, goal) = self.cells[near];
                }
            }
        }
        let turn = |goal: &Goal| acos(goal.axis.dot(heading_dir(heading)).clamp(-1.0, 1.0));
        (best < NEVER).then(|| best + turn(&self.goals[goal as usize]) * TURN_COST)
    }
}

#[derive(Clone, Copy)]
struct Node {
    p: Vec2,
    heading: f32,
    cost: f32,
    /// How the car got here. None at the start.
    from: Option<Arc>,
}

#[derive(Clone, Copy)]
struct Arc {
    parent: u32,
    gear: Gear,
    steer: i8,
}

impl Node {
    /// Close enough to count as the same place.
    fn key(&self) -> u32 {
        let axis = |v: f32| ((v + 100.0) * 2.0) as u32;
        let turn = (wrap_angle(self.heading) / TAU * HEADINGS as f32 + HEADINGS as f32 + 0.5) as u32 % HEADINGS;
        let reverse = self.from.is_some_and(|arc| arc.gear == Gear::Reverse);
        ((axis(self.p.x) * 400 + axis(self.p.y)) * HEADINGS + turn) * 2 + u32::from(reverse)
    }
}

impl Problem {
    /// None if there is no way, it was cancelled, or memory ran out.
    pub fn solve(&self, cancel: &AtomicBool) -> Option<Way> {
        let solid = [&self.solids[..], &self.steps[..]].concat();
        self.search(&solid, cancel)
    }

    /// The same over the steps.
    pub fn solve_climbing(&self, cancel: &AtomicBool) -> Option<Way> {
        if self.steps.is_empty() {
            return None;
        }
        self.search(&self.solids, cancel).map(|way| Way { climbs: true, ..way })
    }

    fn curvature(&self, steer: i8) -> f32 {
        self.max_curvature * f32::from(steer) / f32::from(STEERS)
    }

    /// Half a step along an arc.
    fn half_step(&self, p: Vec2, heading: f32, curvature: f32, gear: Gear) -> (Vec2, f32) {
        let ds = gear.sign() * STEP / 2.0;
        let axle = p + heading_dir(heading) * self.rear_axle + heading_dir(heading + curvature * ds / 2.0) * ds;
        let heading = heading + curvature * ds;
        (axle - heading_dir(heading) * self.rear_axle, heading)
    }

    /// The cost of ending here, if the car can and it is less than `best`.
    fn arrive(&self, node: &Node, walls: &Walls, best: f32) -> Option<f32> {
        let forward = heading_dir(node.heading);
        let mut out = None;
        for goal in &self.goals {
            let d = node.p - goal.start;
            let along = d.dot(goal.axis);
            if !(0.0..=goal.length).contains(&along)
                || d.dot(goal.axis.right()).abs() > GOAL_SIDE
                || forward.dot(goal.axis) < cos(GOAL_TURN)
            {
                continue;
            }
            let cost = node.cost + (goal.cost - goal.seconds * along / goal.length).max(0.0);
            let is_free = |ahead: usize| walls.clear(node.p + forward * ahead as f32, node.heading).is_some();
            if cost < out.unwrap_or(best) && (1..=RUN_OUT).all(is_free) {
                out = Some(cost);
            }
        }
        out
    }

    fn search(&self, solids: &[Footprint], cancel: &AtomicBool) -> Option<Way> {
        if self.goals.is_empty() {
            return None;
        }
        let walls = Walls::new(self, solids);
        let guess = Guess::new(self, solids)?;
        let mut nodes = vec![Node { p: Vec2::ZERO, heading: self.heading, cost: 0.0, from: None }];
        let mut seen: Map<f32> = Map::new()?;
        let mut open = Queue::default();
        open.push(0.0, 0)?;
        let mut goal: Option<(usize, f32)> = None;
        let mut expanded = 0;
        while expanded < MAX_EXPANDED {
            if expanded % 256 == 0 && cancel.load(Relaxed) {
                return None;
            }
            let Some((estimate, id)) = open.pop() else { break };
            let best = goal.map_or(NEVER, |(_, cost)| cost);
            if estimate >= best {
                break;
            }
            let node = nodes[id];
            if node.from.is_some() && node.cost > seen.get(node.key()).unwrap_or(NEVER) + 1e-4 {
                continue;
            }
            expanded += 1;
            if node.from.is_some_and(|arc| arc.gear == Gear::Forward) {
                goal = self.arrive(&node, &walls, best).map(|cost| (id, cost)).or(goal);
            }
            for gear in [Gear::Forward, Gear::Reverse] {
                if node.from.is_none() && self.blocked == Some(gear) {
                    continue;
                }
                for steer in -STEERS..=STEERS {
                    let curvature = self.curvature(steer);
                    let (p, heading) = self.half_step(node.p, node.heading, curvature, gear);
                    let Some(room) = walls.clear(p, heading) else { continue };
                    let (p, heading) = self.half_step(p, heading, curvature, gear);
                    let Some(room) = walls.clear(p, heading).map(|r| r.min(room)) else { continue };
                    let speed = if gear == Gear::Forward { FORWARD_SPEED } else { REVERSE_SPEED };
                    let turned = steer - node.from.map_or(0, |arc| arc.steer);
                    let shifts = node.from.is_some_and(|arc| arc.gear != gear);
                    let cost = node.cost
                        + (STEP / speed
                            + STEER_COST * f32::from(turned.abs())
                            + NEAR_COST * (COMFORT - room)
                            + if shifts { SHIFT_COST } else { 0.0 });
                    let Some(left) = guess.at(p, heading) else { continue };
                    let next = Node { p, heading, cost, from: Some(Arc { parent: id as u32, gear, steer }) };
                    if seen.get(next.key()).is_some_and(|known| known <= cost) {
                        continue;
                    }
                    seen.insert(next.key(), cost)?;
                    open.push(cost + GUESS_WEIGHT * left, nodes.len())?;
                    nodes.try_reserve(1).ok()?;
                    nodes.push(next);
                }
            }
        }
        let (last, _) = goal?;
        let mut points = Vec::new();
        let mut id = Some(last);
        while let Some(node) = id.map(|id| nodes[id]) {
            points.push(Waypoint {
                position: node.p,
                heading: wrap_angle(node.heading),
                curvature: self.curvature(node.from.map_or(0, |arc| arc.steer)),
                gear: node.from.map_or(Gear::Forward, |arc| arc.gear),
            });
            id = node.from.map(|arc| arc.parent as usize);
        }
        points.reverse();
        Some(Way { points, seconds: nodes[last].cost, expanded, climbs: false })
    }
}
