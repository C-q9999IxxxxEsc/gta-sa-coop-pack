//! What a trajectory costs apart from collisions, which `evaluate` adds.
use super::plan::{Report, violation};
use super::{Profile, Settings, Trajectory};
use crate::entities::road::Road;
use crate::entities::road::corridor::Corridor;
use crate::shared::math::{Float, Vec2, Vec3};
use alloc::vec::Vec;

#[derive(Clone, Copy, Debug, Default)]
pub struct Score {
    pub progress: f32,
    pub speed: f32,
    pub lane: f32,
    pub comfort: f32,
    pub scenery: f32,
    pub traffic: f32,
    /// Peak error and time spent skidding.
    pub tracking: f32,
    pub tail: f32,
    pub total: f32,
}

struct Leg {
    start: Vec2,
    axis: Vec2,
    length: f32,
    from: f32,
    to: f32,
    /// Of this leg and everything after it, even when the route doubles back at a junction.
    lo: Vec2,
    hi: Vec2,
}

/// The rounded centre line of the preferred lane, relative to the car.
#[derive(Default)]
pub struct Guide {
    legs: Vec<Leg>,
    /// Further left than this is the oncoming side.
    left: f32,
}

impl Guide {
    pub fn none() -> Guide {
        Guide { legs: Vec::new(), left: -2.7 }
    }

    pub fn new(road: &Road, origin: Vec3, range: f32) -> Guide {
        let mut out = Guide::none();
        let Some(corridor) = Corridor::new(road, origin, range) else { return out };
        let guide = corridor.home();
        let first = corridor.first();
        for lane in &first.lanes {
            let offset = lane.anchor - first.lanes[guide.lane].anchor;
            out.left = out.left.min(offset.dot(first.axis.right()) - 2.7);
        }
        let (start, end) = (first.start.max(-10.0), corridor.end());
        let count = (((end - start) / 2.0).ceil() as usize).max(1);
        let mut a = guide.at(start);
        for i in 0..count {
            let from = start + i as f32 * 2.0;
            let to = end.min(from + 2.0);
            let b = guide.at(to);
            let delta = b - a;
            let length = delta.length();
            if length >= 0.05 {
                let axis = delta * (1.0 / length);
                out.legs.push(Leg { start: a, axis, length, from, to, lo: a.min(b), hi: a.max(b) });
            }
            a = b;
        }
        for i in (1..out.legs.len()).rev() {
            let (lo, hi) = (out.legs[i].lo, out.legs[i].hi);
            let leg = &mut out.legs[i - 1];
            (leg.lo, leg.hi) = (leg.lo.min(lo), leg.hi.max(hi));
        }
        out
    }

    /// Station and offset, positive to the right.
    fn project(&self, p: Vec2) -> (f32, f32) {
        let mut distance: f32 = 1000000000.0;
        let mut found = (0.0, 0.0);
        for (i, leg) in self.legs.iter().enumerate() {
            let r = distance + 0.002;
            if p.x < leg.lo.x - r || p.x > leg.hi.x + r || p.y < leg.lo.y - r || p.y > leg.hi.y + r {
                break;
            }
            let from = p - leg.start;
            let raw = from.dot(leg.axis);
            let t = raw.clamp(0.0, leg.length);
            let e = p - (leg.start + leg.axis * t);
            if e.dot(e) > distance * distance * 1.0001 {
                continue;
            }
            let d = e.length();
            if d >= distance {
                continue;
            }
            distance = d;
            let side = from.dot(leg.axis.right());
            found = if i + 1 == self.legs.len() && raw > leg.length {
                (leg.to + (raw - leg.length), side)
            } else {
                let offset = if side < -0.05 {
                    -d.max(-side)
                } else if side > 0.05 {
                    d.max(side)
                } else {
                    d
                };
                (leg.from + (t / leg.length) * (leg.to - leg.from), offset)
            };
        }
        found
    }

    fn lane_cost(&self, offset: f32, s: &Settings) -> f32 {
        const DELTA: f32 = 1.5; // where the cost turns from quadratic to linear
        let r = offset / DELTA;
        let mut cost = s.lane_weight * (DELTA * ((1.0 + r * r).sqrt() - 1.0) / DELTA);
        if offset < self.left {
            cost += s.oncoming_weight * ((self.left - offset) / 2.7);
        }
        cost
    }
}

fn square(x: f32) -> f64 {
    f64::from(x * x)
}

fn rms(sum: f64, inverse_count: f32, scale: f32) -> f32 {
    ((sum * f64::from(inverse_count)) as f32).sqrt() / scale
}

/// Fills in the rest of the score and report, and returns the rank: lower is better, whatever it costs. Violations do
/// not depend on the weights.
pub fn finish(t: &Trajectory, guide: &Guide, origin: Vec2, s: &Settings, report: &mut Report, cost: &mut Score) -> u32 {
    let xs = &t.samples[..];
    let last = xs.len() - 1;
    let end = &xs[last];
    let goal = s.desired_speed.max(1.0);
    let parts = super::rollout::substeps(xs[1].time - xs[0].time);
    let skidding = t.skidding_steps as f32 / (last as f32 * parts as f32);
    let error = t.tracking_error.min(s.max_tracking_error);
    cost.tracking = s.tracking_weight * error * error + s.skid_weight * skidding.min(1.0);
    if t.tracking_error > s.max_tracking_error {
        if s.reject_tracking_error {
            report.violations |= violation::TRACKING;
        } else {
            cost.tracking += 0.1 * (t.tracking_error - s.max_tracking_error);
        }
    }
    let on_road = !guide.legs.is_empty();
    let start = if on_road { guide.project(xs[0].position.xy() - origin) } else { (0.0, 0.0) };
    let start_offset = start.1.abs();
    let mut progress = end.distance;
    let mut peak = if on_road { 0.0 } else { t.offset.abs() };
    let mut lane = 0.0;
    let (mut speed, mut accel, mut lateral, mut jerk, mut steer) = (0.0, 0.0, 0.0, 0.0, 0.0);
    for (i, x) in xs.iter().enumerate() {
        speed += square((goal - x.speed).max(0.0) / goal);
        accel += square(x.accel);
        lateral += square(x.speed * x.speed * x.curvature.abs());
        if i == 0 {
            continue;
        }
        let before = &xs[i - 1];
        let dt = (x.time - before.time).max(0.01);
        jerk += square((x.accel - before.accel) / dt);
        steer += square((x.steer - before.steer) / dt);
        if on_road && (i % 2 == 1 || i == last) {
            let (station, offset) = guide.project(x.position.xy() - origin);
            peak = peak.max(offset.abs());
            if i == last {
                progress = (station - start.0).max(0.0);
            }
            if i % 2 == 1 {
                lane += guide.lane_cost(offset, s);
            }
        }
    }
    let inverse = 1.0 / xs.len() as f32;
    let transitions = 1.0 / last as f32;
    let final_speed = end.speed.max(0.0);
    report.brake_margin = t.clear - final_speed * final_speed / (2.0 * (s.emergency_brake * 0.75).max(2.0));
    if t.profile == Profile::PreviousTail {
        cost.tail = s.tail_penalty;
        if on_road && peak > 6.5 {
            report.violations |= violation::TRACKING;
        }
    }
    cost.progress = -s.progress_weight * (progress / (goal * s.horizon).max(5.0));
    cost.speed = s.speed_weight * (speed * f64::from(inverse)) as f32
        + s.stuck_weight * (1.0 - final_speed / goal.min(8.0)).max(0.0);
    cost.lane = if on_road { lane / (xs.len() / 2) as f32 } else { guide.lane_cost(t.offset, s) };
    let a = rms(accel, inverse, 5.0);
    let j = rms(jerk, transitions, 8.0);
    let l = rms(lateral, inverse, 6.5);
    let r = rms(steer, transitions, 3.0);
    cost.comfort = s.comfort_weight * (a * a + 0.5 * j * j + l * l + 0.5 * r * r);
    cost.total =
        cost.progress + cost.speed + cost.lane + cost.comfort + cost.scenery + cost.traffic + cost.tracking + cost.tail;
    report.lane_drift = peak - start_offset;
    let in_lane = peak <= (start_offset + 0.5).max(2.7);
    match report {
        Report { blocked: true, .. } => 3,
        Report { people_hit: 1.., .. } => {
            if in_lane {
                1
            } else {
                3
            }
        }
        _ if end.speed > 0.5 => 0,
        _ => 2,
    }
}
