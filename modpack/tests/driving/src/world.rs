//! Metres, seconds, heading zero north and positive left. The fixed capacities bound the generators, not the planner.
use crate::host::{angle, cos, input, length, sin};
use crate::random::Stream;

#[derive(Clone, Copy, Default)]
pub struct Node {
    pub x: f32,
    pub y: f32,
    pub z: f32,
}

/// The car, another vehicle, a person or a box.
#[derive(Clone, Copy, Default)]
pub struct Body {
    pub x: f32,
    pub y: f32,
    pub z: f32,
    pub heading: f32,
    pub vx: f32,
    pub vy: f32,
    pub spin: f32,
    pub hx: f32,
    pub hy: f32,
    pub hz: f32,
    pub handle: i32,
    pub disabled: i32,
}

impl Body {
    pub fn vehicle(self, handle: i32, turn: f32, speed: f32) -> Body {
        let heading = self.heading + turn;
        Body { handle, z: self.z + 1.0, heading, vx: -sin(heading) * speed, vy: cos(heading) * speed, ..self }
    }
}

#[derive(Clone, Copy, Default)]
pub struct World {
    pub nodes: [Node; 7],
    pub n: usize,
    pub lanes: i32,
    pub opposite: i32,
    pub lane: i32,
    pub ego: Body,
    pub cars: [Body; 8],
    pub nc: usize,
    pub people: [Body; 2],
    pub np: usize,
    pub solids: [Body; 16],
    pub ns: usize,
}

impl World {
    pub fn cars(&self) -> &[Body] {
        &self.cars[..self.nc]
    }

    pub fn solids(&self) -> &[Body] {
        &self.solids[..self.ns]
    }

    pub fn goal(&self) -> Node {
        self.nodes[self.n - 1]
    }

    /// A point along our lane, `right` metres off its centre.
    pub fn at(&self, metres: f32, right: f32) -> Body {
        let mut along = metres;
        for i in 1..self.n {
            let (a, b) = (self.nodes[i - 1], self.nodes[i]);
            let dx = b.x - a.x;
            let dy = b.y - a.y;
            let length = length(dx, dy);
            if along > length && i + 1 < self.n {
                along -= length;
                continue;
            }
            let mut offset: f32 = if self.opposite != 0 || self.lanes % 2 == 0 { 2.7 } else { 0.0 };
            if self.opposite == 0 {
                offset -= (self.lanes / 2) as f32 * 5.4;
            }
            let side = (offset + self.lane as f32 * 5.4 + right) / length;
            let t = along / length;
            return Body {
                x: a.x + dx * t + dy * side,
                y: a.y + dy * t - dx * side,
                z: a.z + (b.z - a.z) * t,
                heading: angle(-dx, dy),
                ..Body::default()
            };
        }
        unreachable!("a road has at least two nodes")
    }

    pub fn start(&mut self, right: f32, turn: f32, speed: f32) {
        self.ego = self.at(12.0, right).vehicle(1, turn, speed);
    }

    pub fn add_car(&mut self, car: Body) {
        self.cars[self.nc] = car;
        self.nc += 1;
    }

    pub fn car(&mut self, along: f32, right: f32, turn: f32, speed: f32, driver: bool) {
        let car = self.at(along, right).vehicle(10 + self.nc as i32, turn, speed);
        self.add_car(Body { disabled: (!driver).into(), ..car });
    }

    /// A box with half sizes x, y and z.
    pub fn solid(&mut self, along: f32, right: f32, turn: f32, x: f32, y: f32, z: f32) {
        let q = self.at(along, right);
        self.solids[self.ns] = Body { z: q.z + z, heading: q.heading + turn, hx: x, hy: y, hz: z, ..q };
        self.ns += 1;
    }
}

pub fn road(r: &mut Stream, turn: f32, grade: f32, n: usize, lo: i32, hi: i32) -> World {
    let mut w = World { n, ..World::default() };
    let mut q = Node { x: r.real(-2500.0, 2500.0), y: r.real(-2500.0, 2500.0), z: r.real(0.0, 60.0) };
    w.lanes = input("lanes", r.pick(1, 3));
    w.opposite = input("opposite", r.pick(0, 2));
    let mut heading = r.real(-3.1, 3.1);
    for node in &mut w.nodes[..n] {
        *node = q;
        let length = r.pick(lo, hi) as f32;
        q.x -= sin(heading) * length;
        q.y += cos(heading) * length;
        q.z += r.real(-grade, grade) * length;
        heading += r.real(-turn, turn);
    }
    w.lane = r.pick(0, w.lanes - 1);
    let (right, turn) = (r.real(-0.8, 0.8), r.real(-0.15, 0.15));
    w.start(right, turn, input("speed", r.pick(0, 18)) as f32);
    w
}
