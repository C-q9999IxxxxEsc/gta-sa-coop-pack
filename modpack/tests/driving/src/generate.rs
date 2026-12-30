use crate::contact::{footprint, gap, obstacle};
use crate::host::{cos, input, sin};
use crate::random::Stream;
use crate::world::{Body, World, road};
use core::f32::consts::FRAC_PI_2;

/// Anything goes, except objects initially touching the car. Consumes the same draws even when one is discarded, so
/// later actors keep their identities.
pub fn mixed(r: &mut Stream) -> World {
    let turn = 0.1 * r.pick(0, 8) as f32;
    let grade = if r.pick(0, 2) != 0 { 0.0 } else { 0.12 };
    let mut w = road(r, turn, grade, 5, 25, 55);
    let me = footprint(&w.ego);
    for _ in 0..input("solids", r.pick(0, 5)) {
        let (along, right, turn) = (r.real(0.0, 70.0), r.real(-7.0, 7.0), r.real(-3.0, 3.0));
        w.solid(along, right, turn, r.real(0.1, 2.0), r.real(0.1, 2.0), r.real(0.1, 1.2));
        if gap(&me, &obstacle(&w.solids[w.ns - 1])) < 0.3 {
            w.ns -= 1;
        }
    }
    for i in 0..input("cars", r.pick(0, 4)) {
        let driver = r.pick(0, 2) > 0;
        let (along, right, turn) = (r.real(18.0, 70.0), r.real(-6.0, 6.0), r.real(-3.0, 3.0));
        w.car(along, right, turn, if driver { r.pick(0, 12) as f32 } else { 0.0 }, driver);
        w.cars[w.nc - 1].handle = 10 + i;
        if gap(&me, &footprint(&w.cars[w.nc - 1])) < 0.5 {
            w.nc -= 1;
        }
    }
    w.np = input("people", r.pick(0, 2)) as usize;
    for i in 0..w.np {
        let (along, right) = (r.real(20.0, 60.0), r.real(-6.0, 6.0));
        // A pedestrian's heading is absolute, not relative to the road.
        let q = Body { heading: 0.0, ..w.at(along, right) };
        let turn = r.real(-3.0, 3.0);
        w.people[i] = q.vehicle(50 + (w.np - i - 1) as i32, turn, 0.1 * r.pick(0, 20) as f32);
    }
    w
}

/// How the other actors move. See sim::advance.
#[derive(Clone, Copy, Default)]
pub struct Motion {
    pub leader: bool,
    pub crossing: bool,
    pub loose: bool,
    pub slides: bool,
    pub clock: f32,
    pub along: f32,
    pub speed: f32,
    pub start: f32,
    pub home: Body,
    pub side: f32,
    pub out: f32,
    pub friction: f32,
    /// How hard the leader stops.
    pub brake: f32,
}

pub fn journey(r: &mut Stream, m: &mut Motion) -> World {
    let kind = input("kind", r.pick(0, 6));
    let mut w = match kind {
        0 => road(r, 1.5, 0.0, 4, 40, 60),
        1 => road(r, 0.25, 0.15, 4, 30, 50),
        _ => road(r, 0.25, 0.0, 4, 30, 50),
    };
    let d = r.real(45.0, 65.0);
    match kind {
        2 => {
            let (right, turn) = (r.real(-1.0, 1.0), r.real(-0.6, 0.6));
            w.solid(d, right, turn, r.real(0.2, 1.3), r.real(0.2, 2.5), 0.8);
        }
        3 => {
            let opening = r.real(3.6, 6.0);
            let shift = r.real(-2.0, 2.0);
            w.solid(d, shift - (opening / 2.0 + 10.0), 0.0, 10.0, 0.2, 1.0);
            w.solid(d, shift + (opening / 2.0 + 10.0), 0.0, 10.0, 0.2, 1.0);
        }
        4 => {
            for i in 0..2 {
                w.car(d + 25.0 * i as f32, r.real(-2.0, 2.0), r.real(-0.5, 0.5), 0.0, false);
            }
        }
        5 => {
            for _ in 0..r.pick(3, 9) {
                let (along, right, turn) = (r.real(32.0, 110.0), r.real(-9.0, 9.0), r.real(-1.5, 1.5));
                w.solid(along, right, turn, r.real(0.1, 1.0), r.real(0.1, 1.0), 0.8);
            }
        }
        6 => {
            m.leader = true;
            m.brake = 4.0;
            m.along = d;
            m.speed = r.pick(5, 12) as f32;
            m.start = r.real(0.5, 2.0);
            w.car(d, 0.0, 0.0, m.speed, true);
        }
        _ => {}
    }
    w
}

pub fn hills(r: &mut Stream) -> World {
    let mut w = road(r, 0.25, 0.22, 6, 15, 60);
    for i in 0..3 {
        let (along, right, turn) = (r.real(0.0, 15.0), r.real(-1.0, 1.0), r.real(-1.0, 1.0));
        let (x, y, z) = (r.real(0.3, 1.2), r.real(0.3, 1.0), r.real(0.3, 0.5));
        w.solid(45.0 + 35.0 * i as f32 + along, right, turn, x, y, z);
    }
    w
}

pub fn loose(r: &mut Stream, m: &mut Motion) -> World {
    let mut w = road(r, 0.2, 0.0, 5, 25, 55);
    m.loose = true;
    m.slides = input("slides", r.pick(0, 1)) != 0;
    w.solid(r.real(45.0, 80.0), 0.0, 0.0, r.real(0.3, 1.3), r.real(0.3, 2.0), 0.8);
    m.home = w.solids[0];
    m.speed = 0.1 * input("dm-per-s", if m.slides { r.pick(20, 80) } else { r.pick(3, 12) }) as f32;
    m.side = r.side();
    m.start = r.real(0.0, 1.0);
    m.out = r.real(3.0, 12.0);
    m.friction = r.real(1.0, 4.0);
    w
}

/// Cars crossing the road at `q`, `spacing` seconds apart, the first one `first` metres away.
pub fn cross(w: &mut World, q: Body, count: usize, side: f32, first: f32, spacing: f32, speed: f32) {
    for i in 0..count {
        let d = -side * (first + spacing * i as f32 * speed);
        let p = Body { x: q.x + cos(q.heading) * d, y: q.y + sin(q.heading) * d, ..q };
        w.add_car(p.vehicle(10 + w.nc as i32, -side * FRAC_PI_2, speed));
    }
}

pub fn crossing(r: &mut Stream, m: &mut Motion) -> World {
    let mut w = road(r, 0.3, 0.0, 6, 25, 55);
    let q = w.at(r.real(40.0, 90.0), 0.0);
    let speed = input("other", r.pick(4, 14)) as f32;
    let side = r.side();
    let first = r.real(5.0, 60.0);
    m.crossing = true;
    cross(&mut w, q, 3, side, first, 4.0, speed);
    w
}

pub fn boxed(r: &mut Stream) -> World {
    let mut w = road(r, 0.2, 0.0, 5, 25, 55);
    w.start(0.0, 0.0, 0.0);
    let room = 0.01 * input("room-cm", r.pick(10, 130)) as f32;
    w.car(12.0 + 5.54 + room, 0.0, 0.0, 0.0, false);
    w.car(12.0 - 5.54 - room, 0.0, 0.0, 0.0, false);
    w
}

pub fn beside(r: &mut Stream) -> World {
    let mut w = road(r, 0.1, 0.0, 7, 25, 55);
    let right = input("right", r.pick(32, 38)) as f32;
    w.start(right, 0.0, 0.0);
    let q = w.ego;
    let (x, y) = (q.x - 7.0 * sin(q.heading), q.y + 7.0 * cos(q.heading));
    w.solids[0] = Body { x, y, hx: 0.4, hy: 0.4, hz: 0.8, ..q };
    w.ns = 1;
    w
}
