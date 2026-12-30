//! Rules for everything the planner produces, checked on its own records.
use crate::contact::{Footprint, admiral, gap, level, obstacle};
use crate::host::{angle64, check, cos64, floor64, length, note, sin64};
use crate::world::Body;
use self_driving::entities::traffic::forecast::{Flags, Pose};
use self_driving::entities::trajectory::path::{Family, Point};
use self_driving::entities::trajectory::{Profile, Sample};

/// The smallest angle from b to a.
fn turn(a: f64, b: f64) -> f64 {
    const TAU: f64 = std::f64::consts::TAU;
    let d = a - b;
    d - floor64((d / TAU) + 0.5) * TAU
}

fn lerp(a: f32, b: f32, f: f64) -> f64 {
    f64::from(a) + (f64::from(b) - f64::from(a)) * f
}

/// Checks the spaces between samples too; a 10 cm miss still fails.
pub fn clear(xs: &[Sample], parts: &[Body]) {
    check("chosen-has-samples", !xs.is_empty());
    if parts.is_empty() {
        return;
    }
    // Compute each static box once, not once for every interpolated pose.
    let mut boxes = [Footprint { x: 0.0, y: 0.0, c: 1.0, s: 0.0, hx: 0.0, hy: 0.0, bottom: 0.0, top: 0.0 }; 16];
    let boxes = &mut boxes[..parts.len()];
    for (part, q) in boxes.iter_mut().zip(parts) {
        *part = obstacle(q);
    }
    let mut worst: f64 = 99.0;
    for pair in xs.windows(2) {
        let (a, b) = (&pair[0], &pair[1]);
        let heading = f64::from(a.heading);
        let angle = turn(b.heading.into(), heading);
        for k in 0..41 {
            let f = f64::from(k) / 40.0;
            let me = admiral(
                lerp(a.position.x, b.position.x, f),
                lerp(a.position.y, b.position.y, f),
                lerp(a.position.z, b.position.z, f),
                heading + f * angle,
            );
            for part in boxes.iter().filter(|part| level(&me, part)) {
                let d = gap(&me, part);
                if d < worst {
                    worst = d;
                }
            }
        }
    }
    note("gap-mm", (1000.0 * worst) as i32);
    check("clear-of-scenery", worst > 0.1);
}

pub fn trajectory(ego: &Body, profile: Profile, chosen: bool, xs: &[Sample]) {
    note("profile", profile as i32);
    let (Some(first), Some(last)) = (xs.first(), xs.last()) else {
        return check("starts-at-the-car", false);
    };
    check(
        "starts-at-the-car",
        length(first.position.x - ego.x, first.position.y - ego.y) < 0.001
            && turn(first.heading.into(), ego.heading.into()).abs() < 0.0001,
    );
    let mut travelled: f64 = 0.0;
    for pair in xs.windows(2) {
        let (a, b) = (&pair[0], &pair[1]);
        let dt = f64::from(b.time - a.time);
        let step = f64::from(length(b.position.x - a.position.x, b.position.y - a.position.y));
        travelled += step;
        let speed = f64::from((b.speed + a.speed).abs() / 2.0);
        check("speed-matches-travel", dt > 0.0 && (step / dt - speed).abs() < 1.5);
        let one_pedal = b.gas == 0.0 || b.brake == 0.0;
        check("legal-controls", crate::sim::legal(b.steer.into(), b.gas.into(), b.brake.into()) && one_pedal);
    }
    check("distance-is-travel", (travelled - f64::from(last.distance)).abs() < 0.05 * (1.0 + travelled));
    if profile == Profile::EmergencyStop {
        let initial = if first.speed > 0.0 { first.speed } else { 0.0 };
        check("emergency-stop-slows", last.speed <= initial + 0.3);
    } else if chosen && profile != Profile::ComfortStop && length(ego.vx, ego.vy) < 0.1 {
        check("driving-plan-moves", last.distance > 0.1);
    }
}

pub fn path(ego: &Body, family: Family, xs: &[Point]) {
    note("family", family as i32);
    let (Some(first), Some(last)) = (xs.first(), xs.last()) else {
        return check("path-from-the-car", false);
    };
    check(
        "path-from-the-car",
        length(first.position.x - ego.x, first.position.y - ego.y) < 0.01
            && turn(first.heading.into(), ego.heading.into()).abs() < 0.001,
    );
    if last.distance < 0.1 {
        return;
    }
    // steeringLockRad and wheelbaseM in planner.rs
    #[allow(clippy::approx_constant)]
    const LOCK: f64 = 0.523599;
    let limit = sin64(LOCK) / cos64(LOCK) / 3.47896 + 0.001;
    for pair in xs.windows(2) {
        let (a, b) = (&pair[0], &pair[1]);
        let ds = f64::from(b.distance - a.distance);
        check("stations-increase", ds > 0.0);
        check("within-steering-lock", f64::from(b.curvature).abs() < limit);
        if ds < 0.1 {
            continue;
        }
        let dx = f64::from(b.position.x - a.position.x);
        let dy = f64::from(b.position.y - a.position.y);
        let dz = f64::from(b.position.z - a.position.z);
        let heading = f64::from(a.heading);
        let delta = turn(b.heading.into(), heading);
        let bend = f64::from((b.curvature + a.curvature) / 2.0);
        check("station-length", ((dx * dx + dy * dy + dz * dz).sqrt() - ds).abs() < 0.03);
        check("heading-follows-path", turn(angle64(-dx, dy), heading + delta / 2.0).abs() < 0.02);
        check("curvature-is-turn-rate", (delta / ds - bend).abs() < 0.02);
    }
}

pub fn forecast(flags: Flags, xs: &[Pose]) {
    note("turning", flags.turning.into());
    for pair in xs.windows(2) {
        let (a, b) = (&pair[0], &pair[1]);
        let speed = f64::from(if b.speed > a.speed { b.speed } else { a.speed });
        let dt = b.time - a.time;
        let moved = f64::from(length(b.position.x - a.position.x, b.position.y - a.position.y) / dt);
        check("forecast-speed", dt > 0.0 && moved <= speed + 0.1);
        check("no-sudden-speed", b.speed <= xs[0].speed + 0.6);
        check("doubt-grows", b.along >= a.along && b.across >= a.across);
    }
}
