//! Harder worlds: sharper bends, narrower gaps, clutter, a car that brakes hard and cross traffic, all in one drive.
//! Higher levels are harder.
use crate::generate::{Motion, cross};
use crate::host::{angle, cos, input, length, note, sin};
use crate::planner::Session;
use crate::random::Stream;
use crate::sim::{Trip, advance, at_goal, audit};
use crate::world::{World, road};
use self_driving::entities::vehicle::physics::Controls;

#[derive(Clone, Copy, Default)]
pub struct Gate {
    pub at: f32,
    pub offset: f32,
}

#[derive(Default)]
pub struct Course {
    pub gates: [Gate; 6],
    pub n: usize,
}

impl Course {
    pub fn gates(&self) -> &[Gate] {
        &self.gates[..self.n]
    }

    /// Middle of the free way, metres right of the lane centre. Straight for 4 m on both sides of a gate, so that the
    /// whole car is through before it moves over.
    pub fn way(&self, station: f32) -> f32 {
        const HOLD: f32 = 4.0;
        let mut from = Gate { at: 14.0, offset: 0.0 };
        for &to in self.gates() {
            if station < to.at - HOLD {
                let a = from.at + HOLD;
                let span = to.at - HOLD - a;
                if span <= 0.0 || station <= a {
                    return from.offset;
                }
                return from.offset + (to.offset - from.offset) * (station - a) / span;
            }
            if station <= to.at + HOLD {
                return to.offset;
            }
            from = to;
        }
        from.offset
    }
}

pub fn gauntlet(r: &mut Stream, m: &mut Motion) -> (World, Course) {
    let mut c = Course::default();
    let level = input("level", r.pick(1, 5));
    let hard = level as f32;
    let mut w = road(r, 0.15 + 0.2 * hard, 0.03 * hard, 6, 30, 50);
    let leads = input("leader", r.pick(0, 1)) != 0;
    let crosses = input("crossing", r.pick(0, 1)) != 0;
    if leads {
        m.leader = true;
        m.along = r.real(40.0, 48.0);
        m.speed = r.pick(6, 14) as f32;
        m.start = r.real(0.5, 5.0);
        m.brake = 4.0 + 0.8 * hard;
        w.car(m.along, 0.0, 0.0, m.speed, true);
    }
    let shift = if leads { 0.0 } else { 0.5 + 0.7 * hard }; // the leader drives in the middle
    let width = 4.9 - 0.42 * hard + r.real(0.0, 0.4);
    note("width-cm", (100.0 * width) as i32);
    let mut walls = 0;
    for i in 0..6 {
        let station = 50.0 + 22.0 * i as f32 + r.real(0.0, 4.0);
        let kind = r.pick(0, 2);
        let offset = r.real(-shift, shift);
        if kind == 0 {
            continue;
        }
        c.gates[c.n] = Gate { at: station, offset };
        c.n += 1;
        if kind == 1 {
            // a wall with one opening
            w.solid(station, offset - (width / 2.0 + 5.0), 0.0, 5.0, 0.2, 1.0);
            w.solid(station, offset + (width / 2.0 + 5.0), 0.0, 5.0, 0.2, 1.0);
            walls += 1;
        } else {
            // something turned any way on one side of the free way
            let (x, y) = (r.real(0.2, 1.2), r.real(0.2, 1.2));
            let side = r.side();
            w.solid(station, offset + side * (width / 2.0 + length(x, y)), r.real(-1.5, 1.5), x, y, 0.8);
        }
    }
    note("gates", walls);
    note("clutter", c.n as i32 - walls);
    if crosses {
        m.crossing = true;
        let speed = input("other", r.pick(5, 7 + 2 * level)) as f32;
        let q = w.at(63.0 + 22.0 * r.pick(0, 3) as f32, 0.0); // between two gates
        let side = r.side();
        let first = r.real(10.0, 70.0);
        cross(&mut w, q, 6, side, first, 4.2 - 0.4 * hard, speed);
    }
    (w, c)
}

/// Can anybody do it? Stop, let the traffic go, then follow the free way at walking pace. This driver knows the course,
/// so it proves a way exists, no more.
pub fn possible(w: &World, m: &Motion, c: &Course, reach: f32) -> bool {
    let (mut w, mut m) = (*w, *m);
    let mut session = Session::new(&w, false);
    let mut trip = Trip::START;
    let mut station: f32 = 12.0;
    for i in 0..3500 {
        // Nearest station, never backwards.
        let mut best: f32 = 1000000.0;
        let from = station;
        for k in 0..41 {
            let s = from + 0.25 * k as f32; // the lane jumps sideways where two links meet
            let q = w.at(s, c.way(s));
            let d = length(q.x - w.ego.x, q.y - w.ego.y);
            if d < best {
                best = d;
                station = s;
            }
        }
        let ahead = station + reach;
        let q = w.at(ahead, c.way(ahead));
        let dx = q.x - w.ego.x;
        let dy = q.y - w.ego.y;
        let left = -(dx * cos(w.ego.heading) + dy * sin(w.ego.heading));
        let bend = 2.0 * left / (dx * dx + dy * dy);
        let wheel = angle(bend * 3.48, 1.0).clamp(-0.52, 0.52);
        let waiting = i < 750;
        let target = if waiting { 0.0 } else { 2.5 };
        let error = if i == 0 { -1.0 } else { target - session.speed() };
        let gas = if error > 1.0 {
            0.5
        } else if error > 0.0 {
            0.5 * error
        } else {
            0.0
        };
        let brake = if waiting {
            1.0
        } else if error < -0.5 {
            0.3
        } else {
            0.0
        };
        let controls = Controls { steer: wheel.into(), gas, brake, ..Controls::default() };
        session.apply(&controls, crate::sim::DT, &mut w.ego);
        advance(&mut w, &mut m);
        audit(&w, session.speed(), &mut trip);
        if trip.worst < -0.05 {
            return false;
        }
        if at_goal(&w) {
            return true;
        }
    }
    false
}
