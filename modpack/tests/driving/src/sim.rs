//! One 40 ms closed-loop step: the production planner and axle integrator supply the next car. The scene, timing,
//! contact audit and stopping rules live here.
use crate::contact::{footprint, gap, level, obstacle};
use crate::generate::Motion;
use crate::host::{angle, check, cos, floor, length, note, sin};
use crate::planner::Session;
use crate::world::{Body, World};

pub const DT: f32 = 0.04;

fn clamp(x: f32, hi: f32) -> f32 {
    if x < 0.0 {
        0.0
    } else if x > hi {
        hi
    } else {
        x
    }
}

pub fn advance(w: &mut World, m: &mut Motion) {
    m.clock += DT;
    if m.crossing {
        for car in &mut w.cars[..w.nc] {
            car.x += car.vx * DT;
            car.y += car.vy * DT;
        }
    }
    if m.leader {
        // Stop for five seconds, then accelerate. Average the lane centre on both sides of the link boundary to avoid
        // a lateral jump.
        let t = m.clock - m.start;
        let v = clamp(if t < 5.0 { m.speed - m.brake * t } else { 3.0 * (t - 5.0) }, m.speed);
        m.along += v * DT;
        let a = w.at(m.along - 4.0, 0.0);
        let b = w.at(m.along, 0.0);
        let c = w.at(m.along + 4.0, 0.0);
        let (x, y) = ((a.x + b.x + c.x) / 3.0, (a.y + b.y + c.y) / 3.0);
        w.cars[0] = Body { x, y, heading: angle(a.x - c.x, c.y - a.y), ..b }.vehicle(10, 0.0, v);
    } else if m.loose {
        let (d, v) = if m.slides {
            let t = clamp(m.clock - m.start, m.speed / m.friction);
            let d = m.side * (m.speed * t - m.friction * t * t / 2.0 - m.out);
            (d, if t > 0.0 { m.side * (m.speed - m.friction * t) } else { 0.0 })
        } else {
            let t = m.clock * m.speed;
            let phase = t - floor(t / 4.0) * 4.0;
            if phase < 2.0 { (phase - 1.0, m.speed) } else { (3.0 - phase, -m.speed) }
        };
        let q = m.home;
        let (c, s) = (cos(q.heading), sin(q.heading));
        w.solids[0] = Body { x: q.x + d * c, y: q.y + d * s, vx: v * c, vy: v * s, ..q };
    }
}

pub struct Trip {
    /// The smallest gap to anything, and at that moment the handle of the car, 0 for scenery, and our speed.
    pub worst: f64,
    pub car: i32,
    pub speed: f64,
    pub arrived: bool,
    pub frontal: bool,
}

impl Trip {
    pub const START: Trip = Trip { worst: 99.0, car: 0, speed: 0.0, arrived: false, frontal: false };

    pub fn contact(&self) -> bool {
        self.worst <= -0.05
    }

    fn closest(&mut self, gap: f64, car: i32, speed: f64) {
        if gap < self.worst {
            (self.worst, self.car, self.speed) = (gap, car, speed);
        }
    }
}

pub fn audit(w: &World, speed: f64, trip: &mut Trip) {
    let me = footprint(&w.ego);
    for q in w.solids() {
        let part = obstacle(q);
        if !level(&me, &part) {
            continue;
        }
        let d = gap(&me, &part);
        trip.closest(d, 0, speed);
        let ahead = (part.y - me.y) * me.c - (part.x - me.x) * me.s;
        if d < -0.05 && ahead > me.hy * 0.5 && speed > length(q.vx, q.vy).into() {
            trip.frontal = true;
        }
    }
    for car in w.cars() {
        trip.closest(gap(&me, &footprint(car)), car.handle, speed);
    }
}

pub fn at_goal(w: &World) -> bool {
    let goal = w.goal();
    length(w.ego.x - goal.x, w.ego.y - goal.y) < 18.0
}

/// Drive to the end of the road. With `stop`, end at the first contact.
pub fn drive(w: &World, m: &Motion, hurry: bool, seconds: u32, stop: bool) -> Trip {
    let (mut w, mut m) = (*w, *m);
    let mut session = Session::new(&w, hurry);
    let mut trip = Trip::START;
    let mut ms = 0;
    while ms < seconds * 1000 {
        let controls = session.plan(1000 + ms);
        session.apply(&controls, DT, &mut w.ego);
        check("legal-command", legal(controls.steer, controls.gas, controls.brake));
        if m.leader || m.crossing || m.loose {
            advance(&mut w, &mut m);
            session.show(&w);
        }
        audit(&w, session.speed(), &mut trip);
        if stop && trip.worst < -0.05 {
            break;
        }
        if at_goal(&w) {
            trip.arrived = true;
            break;
        }
        ms += 40;
    }
    note("ms", ms.min(seconds * 1000 - 40) as i32);
    note("gap-mm", (1000.0 * trip.worst) as i32);
    trip
}

pub fn legal(steer: f64, gas: f64, brake: f64) -> bool {
    steer.abs() < 0.5237 && gas.abs() <= 1.0 && (0.0..=1.0).contains(&brake)
}
