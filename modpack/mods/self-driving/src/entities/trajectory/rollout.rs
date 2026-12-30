//! Drives a path with the car model, so that every candidate is something the car can do.
use super::path::{self, Ceiling, Family, Path, Point};
use super::{Profile, Sample, Settings, Trajectory};
use crate::entities::vehicle::Vehicle;
use crate::entities::vehicle::physics::{AxleState, Controls, Physics, grade_resistance};
use crate::entities::world::World;
use crate::shared::math::{Float, Lerp, atan, heading_dir, vec3, wrap_angle};
use alloc::vec;
use alloc::vec::Vec;

/// How to drive a path.
#[derive(Clone, Copy, Debug)]
pub struct Pace {
    pub profile: Profile,
    pub speed: f32,
    pub brake: f32,
    /// Distance along the path.
    pub stop: Option<f32>,
}

/// GTA's physics never take longer steps.
pub fn substeps(step: f32) -> usize {
    ((step / 0.05).ceil() as usize).max(1)
}

pub(super) struct Clock {
    pub step: f32,
    pub steps: usize,
}

impl Clock {
    pub fn new(settings: &Settings) -> Clock {
        let step = settings.step.clamp(0.02, 0.5);
        Clock { step, steps: ((settings.horizon / step).round() as usize).max(1) }
    }
}

pub(super) fn first_sample(ego: &Vehicle, state: &AxleState, curvature: f32, steer: f32) -> Sample {
    Sample {
        time: 0.0,
        position: ego.position(),
        heading: state.heading as f32,
        speed: state.speed as f32,
        accel: 0.0,
        curvature,
        steer,
        gas: ego.gas,
        brake: ego.brake,
        distance: 0.0,
    }
}

/// Backward braking pass, using normal braking: a stronger corrective brake must never move the planned braking point
/// closer to the turn. Also bounds each remaining suffix for `path::project`. Unlike a fixed search radius, this cannot
/// skip a returning hairpin.
fn ceilings(points: &[Point], pace: &Pace, settings: &Settings, physics: &Physics) -> Vec<Ceiling> {
    let grip = physics.grip as f32;
    let cornering = settings.cornering_grip * grip;
    let tyres = physics.brake_gain.min(physics.brake_limit).min(physics.grip) as f32;
    let brake = pace.brake.min(tyres);
    let end = points[points.len() - 1].position.xy();
    let mut out = vec![Ceiling { speed: 0.0, corner: 0.0, lo: end, hi: end }; points.len()];
    for i in (0..points.len()).rev() {
        let p = &points[i];
        let next = points.get(i + 1).map(|q| (q, out[i + 1]));
        let (lo, hi) = next.map_or((end, end), |(_, after)| (after.lo, after.hi));
        let mut cap =
            Ceiling { speed: 0.0, corner: 1000000.0, lo: lo.min(p.position.xy()), hi: hi.max(p.position.xy()) };
        if pace.stop.is_none_or(|stop| p.distance < stop) {
            let bend = p.curvature.abs();
            if bend > 0.0001 {
                cap.corner = (cornering / bend).sqrt();
            }
            cap.speed = pace.speed.max(0.0).min(cap.corner);
            if let Some((q, after)) = next {
                let ds = 2.0 * (q.distance - p.distance).max(0.01);
                let dz = q.position.z - p.position.z;
                let grade = if dz == 0.0 {
                    0.0
                } else {
                    f64::from((dz / (q.position.xy() - p.position.xy()).length().max(0.1)).clamp(-0.35, 0.35))
                };
                let slope = grade_resistance(grade, physics.gravity) as f32;
                // Brake no harder than the grip left over from the bend allows.
                let approach = |limit: f32, exit: f32| {
                    let exit2 = exit * exit;
                    let entry2 = (limit * limit).min(exit2 + ds * (brake + slope));
                    let ratio = (bend * entry2).max(q.curvature.abs() * exit2) / grip.max(0.01);
                    let available = brake * (1.0 - ratio * ratio).max(0.0).sqrt() + slope;
                    limit.min((exit2 + ds * available).max(0.0).sqrt())
                };
                cap.speed = approach(cap.speed, after.speed);
                cap.corner = approach(cap.corner, after.corner);
            }
        }
        out[i] = cap;
    }
    out
}

/// Speed and corner limits at a station, looking from segment `cursor`.
fn limits_at(points: &[Point], ceilings: &[Ceiling], cursor: usize, station: f32) -> (f32, f32) {
    let last = points.len() - 1;
    let limits = |i: usize| (ceilings[i].speed, ceilings[i].corner);
    if station <= points[0].distance {
        return limits(0);
    }
    if station >= points[last].distance {
        return limits(last);
    }
    let mut i = cursor.min(last - 1);
    // The projected station can jump back, including at the end of a path.
    while i > 0 && points[i].distance >= station {
        i -= 1;
    }
    while i + 1 < last && points[i + 1].distance < station {
        i += 1;
    }
    let ds = points[i + 1].distance - points[i].distance;
    let t = if ds > 0.00001 { (station - points[i].distance) / ds } else { 0.0 };
    let (a, b) = (limits(i), limits(i + 1));
    (a.0.lerp(b.0, t), a.1.lerp(b.1, t))
}

/// The acceleration to ask of the engine or brakes, and whether to hold the car stopped. A stop must not turn into
/// propulsion on a downhill or a fresh replan.
fn demand(
    limits: (f32, f32), pace: &Pace, settings: &Settings, physics: &Physics, at: f32, v: f32, grade: f32,
) -> (f32, bool) {
    let speed = v.max(0.0);
    let past = pace.stop.is_some_and(|stop| at >= stop - 0.5);
    let target = if past { 0.0 } else { limits.0 };
    // A stronger corrective brake is for overspeed at a bend, not cruising.
    let corrects = matches!(pace.profile, Profile::Cruise | Profile::Moderate | Profile::Slow);
    let correction = settings.corner_brake.min((speed - limits.1) / 0.25);
    let brake = if corrects { pace.brake.max(correction) } else { pace.brake };
    let accel = settings.max_accel.min((target - v) / 0.25).max(-brake);
    let drag = physics.drag as f32 * speed * speed;
    let mut net = accel + grade_resistance(grade.into(), physics.powered_gravity) as f32 + drag;
    if net < 0.0 {
        net = (accel + grade_resistance(grade.into(), physics.gravity) as f32 + drag).min(0.0);
    }
    (net, past || (pace.stop.is_some_and(|stop| at >= stop - 1.0) && target < 0.3))
}

/// The path needs two points.
pub fn rollout(path: &Path, pace: Pace, world: &World, settings: &Settings, physics: &Physics) -> Trajectory {
    let ego = &world.ego;
    let mut out = Trajectory { offset: path.offset, ..Trajectory::new(path.id, pace.profile, pace.speed) };
    let clock = Clock::new(settings);
    out.samples.reserve(clock.steps + 1);
    let mut a = AxleState::of(ego);
    a.heading = wrap_angle(ego.motion.pose.heading).into();

    let points = &path.points[..];
    let ceilings = ceilings(points, &pace, settings, physics);
    let (wheelbase, rear) = (physics.wheelbase as f32, physics.rear_axle as f32);
    let lock = physics.steering_lock as f32;
    let length = path.length();
    let mut steer = ego.steer.clamp(-lock, lock);
    out.samples.push(first_sample(ego, &a, points[0].curvature, steer));

    // Follow the path from the segment the car was on, but look at all of it if that fails.
    let project = |a: &AxleState, cursor: usize| {
        let (position, forward) = (vec3(a.x as f32, a.y as f32, 0.0).xy(), heading_dir(a.heading as f32));
        let lo = cursor.saturating_sub(2).min(points.len() - 2);
        let hi = (cursor + 24).min(points.len() - 2) + 2;
        path::project(&points[lo..hi], &ceilings[lo..hi], position, forward)
            .map(|p| path::Projection { segment: p.segment + lo, ..p })
    };
    let parts = substeps(clock.step);
    let h = clock.step / parts as f32;
    let mut cursor = 0;
    let mut z = ego.position().z;
    let mut distance = 0.0_f32;
    for k in 1..=clock.steps {
        let before = a.speed as f32;
        let mut sample = Sample::default();
        for part in 1..=parts {
            let position = vec3(a.x as f32, a.y as f32, 0.0).xy();
            let forward = heading_dir(a.heading as f32);
            let found = project(&a, cursor).or_else(|| path::project(points, &[], position, forward));
            if let Some(p) = found {
                cursor = p.segment;
                if p.station < length - 0.5 {
                    out.tracking_error = out.tracking_error.max(p.distance);
                }
            }
            let station = found.map(|p| p.station).filter(|&s| s < length - 0.1).unwrap_or(distance);
            let mut here = cursor;
            let at = path::at(points, station, &mut here);

            // Pure pursuit at the rear axle, looking further ahead when faster, with the path's own curvature.
            let speed = (a.speed as f32).max(0.0);
            let look = (3.6 + 0.38 * speed).clamp(3.6, 13.5);
            let aim = path::at(points, station + look, &mut here.clone());
            let to_aim = aim.position.xy() - (position + forward * rear);
            let left = -to_aim.dot(forward.right());
            let pursuit = 2.0 * left / to_aim.dot(to_aim).max(1.0);
            let wanted = atan(wheelbase * (0.35 * at.curvature + 0.65 * pursuit)).clamp(-lock, lock);
            let turn = settings.steer_rate * h;
            steer = (steer + (wanted - steer).clamp(-turn, turn)).clamp(-lock, lock);

            let limits = limits_at(points, &ceilings, here, station + 0.20 * (a.speed as f32).max(0.0));
            let (net, hold) = demand(limits, &pace, settings, physics, station, a.speed as f32, at.grade);
            let (mut gas, mut brake, mut handbrake) = (0.0, 0.0, false);
            if hold && speed < 0.45 {
                (brake, handbrake) = (1.0, true);
            } else if net > 0.12 && !hold {
                let thrust = (physics.full_throttle(&a, false) as f32).max(1.5);
                let ratio = steer.abs() / lock.max(0.1);
                gas = ((net / thrust) * (1.0 - 0.35 * ratio * ratio)).clamp(0.0, 1.0);
            } else if net < -0.15 || hold {
                // The model limits the combined force at each contact. A second grip cap based on yaw alone could
                // release the brakes in a skid.
                let gain = physics.brake_gain as f32;
                brake = if gain > 0.0 { (-net / gain).clamp(0.0, 1.0) } else { 0.0 };
                if hold {
                    brake = brake.max(0.35);
                }
            }

            let controls = Controls {
                steer: steer.into(),
                gas: gas.into(),
                brake: brake.into(),
                grade: at.grade.into(),
                handbrake,
                steering_cut: false,
            };
            let from = a;
            a = physics.simulate(&a, &controls, h.into());
            let (dx, dy) = (a.x - from.x, a.y - from.y);
            if part == parts {
                // The height at the same instant as the position.
                let tangent = heading_dir(at.heading);
                let along = (dx * f64::from(tangent.x) + dy * f64::from(tangent.y)) as f32;
                z = path::at(points, station + along, &mut here).position.z;
            }
            distance += (dx * dx + dy * dy).sqrt() as f32;
            out.skidding_steps += u32::from(a.is_skidding());
            sample.gas = gas;
            sample.brake = brake;
            sample.curvature = if speed > 0.5 { (a.yaw_rate / f64::from(speed)) as f32 } else { at.curvature };
        }
        out.samples.push(Sample {
            time: k as f32 * clock.step,
            position: vec3(a.x as f32, a.y as f32, z),
            heading: a.heading as f32,
            speed: a.speed as f32,
            accel: (a.speed as f32 - before) / clock.step,
            steer,
            distance,
            ..sample
        });
    }
    let ends =
        pace.profile.is_stop() || path.id.family == Family::Stop || world.road.ends_within(length + 4.0).is_some();
    if ends {
        let end = project(&a, cursor).map_or(distance, |p| p.station);
        out.clear = (length - end).max(0.0);
    }
    out
}
