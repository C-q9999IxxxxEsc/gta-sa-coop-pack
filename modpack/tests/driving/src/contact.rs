//! An independent double-precision separating-axis audit. Never consult the planner's clearance functions, candidate
//! validity or collision flags.
use crate::host::{cos64, sin64};
use crate::world::Body;

#[derive(Clone, Copy)]
pub struct Footprint {
    pub x: f64,
    pub y: f64,
    pub c: f64,
    pub s: f64,
    pub hx: f64,
    pub hy: f64,
    pub bottom: f64,
    pub top: f64,
}

/// The test car, an Admiral, whose bounds are not symmetric.
pub fn admiral(x: f64, y: f64, z: f64, heading: f64) -> Footprint {
    let c = cos64(heading);
    let s = sin64(heading);
    // Rounded to f32 like the bounds in planner.rs.
    let dx = f64::from((1.15_f32 - 1.14) * 0.5);
    let dy = f64::from((2.61_f32 - 2.93) * 0.5);
    let (x, y) = (x + c * dx - s * dy, y + s * dx + c * dy);
    Footprint { x, y, c, s, hx: 1.145, hy: 2.77, bottom: z - 0.99, top: z + 0.87 }
}

pub fn footprint(q: &Body) -> Footprint {
    admiral(q.x.into(), q.y.into(), q.z.into(), q.heading.into())
}

pub fn obstacle(q: &Body) -> Footprint {
    let (heading, z, hz) = (f64::from(q.heading), f64::from(q.z), f64::from(q.hz));
    Footprint {
        x: q.x.into(),
        y: q.y.into(),
        c: cos64(heading),
        s: sin64(heading),
        hx: q.hx.into(),
        hy: q.hy.into(),
        bottom: z - hz,
        top: z + hz,
    }
}

pub fn level(car: &Footprint, part: &Footprint) -> bool {
    part.top > car.bottom + 0.5 && part.bottom < car.top - 0.01
}

/// Negative when they overlap.
pub fn gap(a: &Footprint, b: &Footprint) -> f64 {
    let reach = |q: &Footprint, x: f64, y: f64| (q.c * x + q.s * y).abs() * q.hx + (q.c * y - q.s * x).abs() * q.hy;
    let mut best = f64::NEG_INFINITY;
    for (x, y) in [(a.c, a.s), (-a.s, a.c), (b.c, b.s), (-b.s, b.c)] {
        let d = ((b.x - a.x) * x + (b.y - a.y) * y).abs() - reach(a, x, y) - reach(b, x, y);
        if d > best {
            best = d;
        }
    }
    best
}

#[test]
fn signed_gap_rotated_boxes_and_deck_rejection() {
    let a = Footprint { x: 0.0, y: 0.0, c: 1.0, s: 0.0, hx: 1.0, hy: 2.0, bottom: -1.0, top: 1.0 };
    let mut q = Footprint { c: 0.0, s: 1.0, x: 2.9, ..a };
    assert!((gap(&a, &q) + 0.1).abs() < 0.00001);
    q.x = 3.5;
    assert!((gap(&q, &a) - 0.5).abs() < 0.00001);
    q.bottom = 4.0;
    assert!(!level(&a, &q));
}
