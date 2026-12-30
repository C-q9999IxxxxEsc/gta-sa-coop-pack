//! Ways to drive each path: several speeds, behind the vehicle ahead, and stops.
use super::path::{self, Family, Path, PathId, Point};
use super::rollout::{Clock, Pace, first_sample, rollout, substeps};
use super::{Profile, Sample, Settings, Situation, Trajectory};
use crate::entities::road::elevation::{Elevation, PathElevation, Track};
use crate::entities::traffic::forecast::{Actor, Pose};
use crate::entities::vehicle::physics::{AxleState, Controls, Physics};
use crate::entities::world::World;
use crate::shared::math::{Float, heading_dir, vec2, vec3, wrap_angle};
use crate::shared::pool;
use alloc::vec;
use alloc::vec::Vec;

/// The vehicle or person ahead on a path.
enum Leader {
    Stopped { stop: f32 },
    Moving { speed: f32 },
}

const LOOK_AHEAD: [f32; 2] = [0.0, 1.5];

fn leader(
    path: &Path, world: &World, actors: &[(&Actor, [Pose; 2])], settings: &Settings, elevation: &Elevation,
    start: Track,
) -> Option<Leader> {
    let mut heights = PathElevation::new(elevation, start);
    let car = world.ego.part();
    let front = (car.center.y + car.half.y).max(0.5);
    let none = (vec2(1e9, 1e9), vec2(-1e9, -1e9));
    let (lo, hi) = path.points.iter().fold(none, |(lo, hi), p| (lo.min(p.position.xy()), hi.max(p.position.xy())));
    let mut nearest = 1e9;
    let mut leader = None;
    for (actor, poses) in actors {
        let part = actor.bounds.part();
        let reach = car.half.x + part.half.x + 0.35;
        for (pose, time) in poses.iter().zip(LOOK_AHEAD) {
            let p = pose.position;
            let pad = reach + 2.0;
            if p.x < lo.x - pad || p.x > hi.x + pad || p.y < lo.y - pad || p.y > hi.y + pad {
                continue;
            }
            let Some(at) = path::project(&path.points, &[], p.xy(), heading_dir(pose.heading)) else { continue };
            if at.station < 1.5 || at.distance > reach {
                continue;
            }
            // Compare against the road at the leader, including on steep approaches.
            let mut segment = at.segment;
            let local = path::at(&path.points, at.station, &mut segment).position;
            let z = if !actor.person && start.trusted {
                heights.at(segment, local, |i| path.points[i].position)
            } else {
                local.z
            };
            if (p.z - z).abs() > 3.0 || (pose.speed > 1.0 && at.alignment < 0.35) {
                continue;
            }
            // Where it would have to be now.
            let station = (at.station - pose.speed * time).max(1.0);
            if station < nearest {
                nearest = station;
                let rear = (part.half.y - part.center.y).max(0.3);
                let gap = front + rear + settings.follow_gap;
                leader = Some(if pose.speed < 0.4 {
                    Leader::Stopped { stop: (at.station - gap).max(0.5) }
                } else {
                    Leader::Moving { speed: settings.desired_speed.min(pose.speed) }
                });
            }
            break;
        }
    }
    leader
}

/// In deterministic tie-breaking order. The two stops also cover holding still. No emergency stop accelerates.
fn paces(path: &Path, end: Option<f32>, speed: f32, leader: Option<Leader>, settings: &Settings) -> Vec<Pace> {
    let cruise = settings.desired_speed.max(1.0);
    let length = path.length();
    let drive = |profile, speed, stop| Pace { profile, speed, brake: settings.comfort_brake, stop };
    let halt = |profile, speed: f32, brake: f32| Pace {
        profile,
        speed,
        brake,
        stop: Some(length.min(speed * speed / (2.0 * brake))),
    };
    if path.id.family == Family::Stop {
        return vec![
            drive(Profile::ComfortStop, speed.min(cruise), Some(length)),
            halt(Profile::EmergencyStop, speed, settings.emergency_brake),
        ];
    }
    let slow = 0.35 * cruise;
    let mut out = vec![
        drive(Profile::Cruise, cruise, end),
        drive(Profile::Moderate, 0.65 * cruise, end),
        // A faster cruise must not remove the low-speed option through a tight gap.
        drive(Profile::Slow, if slow > 10.0 { slow } else { slow.min(7.0) }, end),
    ];
    if slow > 10.0 {
        out.push(drive(Profile::Slow, (0.18 * cruise).min(8.0), end));
    }
    match leader {
        Some(Leader::Stopped { stop }) => {
            out.push(drive(Profile::Follow, cruise, Some(end.map_or(stop, |end| end.min(stop)))));
        }
        Some(Leader::Moving { speed }) if speed < 0.90 * cruise => out.push(drive(Profile::Follow, speed, end)),
        _ => {}
    }
    if path.id.family == Family::Follow {
        let speed = if speed < 0.8 { 0.0 } else { speed };
        out.push(halt(Profile::ComfortStop, speed, settings.comfort_brake));
        out.push(halt(Profile::EmergencyStop, speed, settings.emergency_brake));
    }
    out
}

/// The rest of the last chosen trajectory. Its old poses alone are not reachable after a tracking error, so this
/// replays the remaining controls from the measured state.
fn previous_tail(
    world: &World, old: &Previous, settings: &Settings, physics: &Physics, elevation: &Elevation, mut height: Track,
) -> Option<Trajectory> {
    let ego = &world.ego;
    let pose = &ego.motion.pose;
    let shift = world.ms.checked_sub(old.ms)? as f32 * 1e-3;
    let old = old.trajectory;
    if old.samples.len() < 2 || shift > old.end().time - 0.5 {
        return None;
    }
    let start = old.extended(shift);
    let error = (start.position.xy() - pose.position.xy()).length();
    if error > 1.5 || wrap_angle(start.heading - pose.heading).abs() > 0.45 {
        return None; // too far from the previous plan
    }
    let mut out = Trajectory {
        offset: old.offset,
        tracking_error: error,
        clear: old.clear,
        ..Trajectory::new(old.id, Profile::PreviousTail, old.target_speed)
    };
    let clock = Clock::new(settings);
    let mut a = AxleState::of(ego);
    let mut steer = ego.steer;
    out.samples.push(Sample { accel: start.accel, ..first_sample(ego, &a, start.curvature, steer) });
    let parts = substeps(clock.step);
    let h = clock.step / parts as f32;
    let mut distance = 0.0_f32;
    let (mut last_z, mut last_distance) = (pose.position.z, 0.0);
    for k in 1..=clock.steps {
        let time = k as f32 * clock.step;
        let wanted = old.extended(shift + time);
        // The old plan knows no road beyond its end. Kept again and again, the tail would run on level.
        let at = wanted.position;
        let z = elevation.advance(&mut height, vec3(at.x, at.y, at.z + pose.position.z - start.position.z));
        let along = wanted.distance - start.distance;
        let grade = ((z - last_z) / (along - last_distance).max(0.1)).clamp(-0.35, 0.35);
        (last_z, last_distance) = (z, along);
        let before = a.speed;
        let controls = |steer: f32| Controls {
            steer: steer.into(),
            gas: wanted.gas.into(),
            brake: wanted.brake.into(),
            grade: grade.into(),
            handbrake: wanted.brake >= 1.0 && wanted.speed == 0.0,
            steering_cut: false,
        };
        for _ in 0..parts {
            let turn = settings.steer_rate * h;
            steer += (wanted.steer - steer).clamp(-turn, turn);
            let from = a;
            a = physics.simulate(&a, &controls(steer), h.into());
            let (dx, dy) = (a.x - from.x, a.y - from.y);
            distance += (dx * dx + dy * dy).sqrt() as f32;
            out.skidding_steps += u32::from(a.is_skidding());
        }
        let position = vec3(a.x as f32, a.y as f32, z);
        out.tracking_error = out.tracking_error.max((position.xy() - at.xy()).length());
        out.samples.push(Sample {
            time,
            position,
            heading: a.heading as f32,
            speed: a.speed as f32,
            accel: ((a.speed - before) / f64::from(clock.step)) as f32,
            curvature: a.curvature(0.5).unwrap_or(0.0),
            steer,
            distance,
            ..wanted
        });
    }
    out.clear -= (distance + start.distance - old.end().distance).max(0.0);
    Some(out)
}

/// The trajectory the car has been following, and when it was planned.
#[derive(Clone, Copy)]
pub struct Previous<'a> {
    pub ms: u32,
    pub trajectory: &'a Trajectory,
}

/// Only ways to stand still: along the first path, or straight ahead.
pub fn stop(now: Situation, first: Option<&Path>, settings: &Settings) -> Trajectory {
    let Situation { world, physics, .. } = now;
    let speed = world.ego.motion.forward_speed().max(0.0);
    let brake = settings.emergency_brake;
    let distance = (speed * speed) / (2.0 * brake);
    let straight = || {
        let pose = &world.ego.motion.pose;
        let forward = heading_dir(pose.heading);
        let length = (distance + 1.0).max(2.0);
        let points = (0..=10).map(|i| {
            let d = length * i as f32 / 10.0;
            let position = vec3(pose.position.x + forward.x * d, pose.position.y + forward.y * d, pose.position.z);
            Point { position, heading: pose.heading, curvature: 0.0, distance: d }
        });
        Path { id: PathId { family: Family::Stop, variant: 0 }, points: points.collect(), ..Path::default() }
    };
    let creeping = speed < 0.8;
    let speed = if creeping { 0.0 } else { speed };
    let pace = |distance: f32| Pace {
        profile: Profile::EmergencyStop,
        speed,
        brake,
        stop: Some(if creeping { 0.0 } else { distance }),
    };
    match first.filter(|path| path.is_drivable()) {
        Some(path) => rollout(path, pace(path.length().min(distance)), world, settings, physics),
        None => rollout(&straight(), pace(distance), world, settings, physics),
    }
}

/// Always includes a way to stop.
pub fn generate(now: Situation, paths: &[Path], settings: &Settings, previous: Option<Previous>) -> Vec<Trajectory> {
    let Situation { world, actors, physics } = now;
    let speed = world.ego.motion.forward_speed().max(0.0);
    let elevation = Elevation::new(&world.road);
    let start = elevation.ego(world.ego.position());
    let actors: Vec<_> = actors.iter().map(|actor| (actor, LOOK_AHEAD.map(|time| actor.at(time)))).collect();
    let by_path = pool::map(paths.len(), 2, |i| {
        let path = &paths[i];
        if !path.is_drivable() {
            return Vec::new();
        }
        let ahead = if path.id.family == Family::Stop {
            None
        } else {
            leader(path, world, &actors, settings, &elevation, start)
        };
        // Every moving profile, including Follow, must respect the real end of the route.
        let end = world.road.ends_within(path.length() + 4.0).map(|_| (path.length() - 1.0).max(0.0));
        let paces = paces(path, end, speed, ahead, settings);
        paces.into_iter().map(|pace| rollout(path, pace, world, settings, physics)).collect()
    });
    let mut out = by_path.concat();
    if !out.iter().any(|t| t.profile == Profile::EmergencyStop) {
        out.push(stop(now, paths.first(), settings));
    }
    out.extend(previous.and_then(|old| previous_tail(world, &old, settings, physics, &elevation, start)));
    out
}
