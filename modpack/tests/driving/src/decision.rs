//! Properties of single decisions, with the same generator and vehicle as the drives.
use crate::host::{check, cos, input, mismatch, note, sin};
use crate::planner::{Decision, Session, motion};
use crate::random::Stream;
use crate::sim::legal;
use crate::world::World;
use self_driving::entities::trajectory::plan::{Direction, Report};
use self_driving::entities::trajectory::score::Score;
use self_driving::entities::vehicle::Vehicle;
use self_driving::entities::vehicle::physics::Physics;
use self_driving::features::follow::{Follower, Settings};

fn same(label: &'static str, a: &Decision, b: &Decision) {
    if a.mode != b.mode {
        mismatch(label, a.mode as i32, b.mode as i32);
    }
    let (a, b) = (a.plan.chosen(), b.plan.chosen());
    if a.is_some() != b.is_some() {
        mismatch(label, a.is_some().into(), b.is_some().into());
    }
    if let (Some(a), Some(b)) = (a, b) {
        check(label, (a.score.total - b.score.total).abs() <= 0.01);
    }
}

pub fn context(w: &World, mut session: Session) {
    let plain = session.decide(1000);
    same("same-later", &plain, &session.decide(5000000));
    let mut shuffled = *w;
    shuffled.cars[..w.nc].reverse();
    shuffled.people[..w.np].reverse();
    shuffled.solids[..w.ns].reverse();
    session.show(&shuffled);
    same("same-in-any-order", &plain, &session.decide(1000));
    let mut extra = *w;
    extra.solid(30.0, 0.0, 0.0, 1.0, 1.0, 1.0);
    extra.solids[w.ns].disabled = 1;
    extra.solid(30.0, 0.0, 0.0, 15.0, 15.0, 0.5);
    extra.solids[w.ns + 1].z = w.at(30.0, 0.0).z + 9.0;
    extra.solid(-90.0, 0.0, 0.0, 1.0, 1.0, 1.0);
    extra.solids[w.ns + 2].heading = 0.0;
    session.show(&extra);
    same("same-with-irrelevant-solids", &plain, &session.decide(1000));
}

pub fn more(r: &mut Stream, w: &mut World, session: &mut Session) {
    let trials = session.trials();
    let before = session.evaluate(trials.clone());
    let scenery = r.coin();
    let (along, right) = (r.real(17.0, 60.0), r.real(-4.0, 4.0));
    if scenery {
        w.solid(along, right, 0.0, r.real(0.1, 2.0), r.real(0.1, 2.0), 1.0);
    } else {
        w.car(along, right, r.real(-2.0, 2.0), r.pick(0, 9) as f32, true);
    }
    session.show(w);
    let after = session.evaluate(trials);
    for (i, (a, b)) in before.candidates.iter().zip(&after.candidates).enumerate() {
        note("candidate", i as i32);
        compare((&a.report, &a.score), (&b.report, &b.score), scenery);
    }
}

/// One candidate before and after adding an obstacle.
fn compare(before: (&Report, &Score), after: (&Report, &Score), scenery: bool) {
    let lost = before.0.violations & !after.0.violations;
    if lost != 0 {
        mismatch("still-rejected", 0, lost as i32);
    }
    check("scenery-cost-grows", after.1.scenery >= before.1.scenery - 0.0001);
    if scenery {
        check("traffic-cost-unchanged", (after.1.traffic - before.1.traffic).abs() < 0.0001);
    }
}

pub fn follower(r: &mut Stream, w: &World, session: &Session) {
    let plan = session.decide(1000).plan;
    let mut q = w.ego;
    let aside = r.real(-1.5, 1.5);
    q.x += aside * cos(q.heading);
    q.y += aside * sin(q.heading);
    q.heading += r.real(-0.4, 0.4);
    let v = r.real(-3.0, 25.0);
    q.vx = -sin(q.heading) * v;
    q.vy = cos(q.heading) * v;
    let previous = r.real(-0.5, 0.5);
    let wait = input("wait-ms", r.pick(1, 3000));
    let grade = r.real(-0.3, 0.3);
    let (settings, physics) = (Settings::default(), Physics::default());
    let mut follower = Follower::steering(previous, 1000);
    let ego = Vehicle { motion: motion(&q), ..session.ego().clone() };
    let Some(c) = follower.follow(&ego, &plan, 1000 + wait as u32, grade, &physics, &settings) else { return };
    let u = c.controls;
    check("legal-command", legal(u.steer, u.gas, u.brake) && (u.gas == 0.0 || u.brake == 0.0));
    if c.expired {
        check("old-plan-brakes", u.gas == 0.0 && u.brake > 0.0);
    } else {
        check("right-gear", if plan.direction == Direction::Forward { u.gas >= 0.0 } else { u.gas <= 0.0 });
        let dt = f64::from(wait.clamp(5, 250)) * 0.001;
        check("steering-rate", (u.steer - f64::from(previous)).abs() <= 7.5 * dt + 0.0001);
    }
}
