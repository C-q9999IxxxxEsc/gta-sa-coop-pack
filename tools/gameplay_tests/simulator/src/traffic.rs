//! Where recorded actors were, and how recorded drivers would have yielded to a car that drives differently.
use crate::clock::Moment;
use crate::contact::{gap, outline, passes};
use crate::packet::Traffic;
use self_driving::entities::scenery::footprint::Footprint;
use self_driving::entities::vehicle::{Motion, Pedestrian, Pose, Vehicle};
use self_driving::shared::math::{Lerp, Vec3, heading_dir, lerp_angle};
use std::collections::BTreeMap;

pub trait Actor: Clone {
    fn handle(&self) -> i32;
    /// The nearer of the two, with everything that changes smoothly in between.
    fn between(a: &Self, b: &Self, f: f32) -> Self;
}

fn motion_between(a: &Motion, b: &Motion, f: f32) -> Motion {
    let nearer = if f < 0.5 { a } else { b };
    Motion {
        pose: Pose {
            position: a.pose.position.lerp(b.pose.position, f),
            heading: lerp_angle(a.pose.heading, b.pose.heading, f),
            ..nearer.pose
        },
        velocity: a.velocity.lerp(b.velocity, f),
        spin: nearer.spin,
    }
}

impl Actor for Vehicle {
    fn handle(&self) -> i32 {
        self.handle
    }

    fn between(a: &Vehicle, b: &Vehicle, f: f32) -> Vehicle {
        let mut motion = motion_between(&a.motion, &b.motion, f);
        let forward = heading_dir(motion.pose.heading);
        motion.pose.right = forward.right().at_height(0.0);
        motion.pose.forward = forward.at_height(0.0);
        motion.pose.up = Vec3 { x: 0.0, y: 0.0, z: 1.0 };
        let nearer = if f < 0.5 { a } else { b };
        Vehicle { motion, steer: a.steer.lerp(b.steer, f), ..nearer.clone() }
    }
}

impl Actor for Pedestrian {
    fn handle(&self) -> i32 {
        self.handle
    }

    fn between(a: &Pedestrian, b: &Pedestrian, f: f32) -> Pedestrian {
        let nearer = if f < 0.5 { a } else { b };
        Pedestrian { motion: motion_between(&a.motion, &b.motion, f), ..nearer.clone() }
    }
}

/// Everyone in the nearer observation, in between if they are in both. So nobody appears late.
pub fn actors_at<T: Actor>(lo: &[T], hi: &[T], now: &Moment, span: f32) -> Vec<T> {
    let later = now.fraction >= 0.5;
    let (near, far) = if later { (hi, lo) } else { (lo, hi) };
    if span <= 0.0 || span > 0.30 {
        return near.to_vec();
    }
    let far: BTreeMap<_, _> = far.iter().map(|actor| (actor.handle(), actor)).collect();
    let place = |actor: &T| match far.get(&actor.handle()) {
        None => actor.clone(),
        Some(other) if later => T::between(other, actor, now.fraction),
        Some(other) => T::between(actor, other, now.fraction),
    };
    near.iter().map(place).collect()
}

/// One recorded vehicle.
struct Track<'a> {
    samples: Vec<(f32, &'a Vehicle)>,
    /// How far along it is, and how fast compared with the recording. None until it appears.
    replay: Option<Replay>,
}

struct Replay {
    time: f32,
    rate: f32,
    /// Waits until our car has left its place.
    queued: bool,
}

impl Track<'_> {
    /// None outside the recording, or in a gap where it had left.
    fn at(&self, time: f32) -> Option<Vehicle> {
        let (first, last) = (self.samples[0], self.samples[self.samples.len() - 1]);
        if time < first.0 - 0.05 || time > last.0 + 0.05 {
            return None;
        }
        if time <= first.0 {
            return Some(first.1.clone());
        }
        if time >= last.0 {
            return Some(last.1.clone());
        }
        let i = self.samples.partition_point(|&(t, _)| t < time);
        let ((from, a), (to, b)) = (self.samples[i - 1], self.samples[i]);
        let f = if to > from { (time - from) / (to - from) } else { 0.0 };
        (to - from <= 0.35).then(|| Vehicle::between(a, b, f))
    }
}

/// Recorded vehicles that brake for our car. Only the rate at which they advance along their track changes.
pub struct Yielding<'a> {
    tracks: BTreeMap<i32, Track<'a>>,
    /// Vehicles that had to wait for a free place to appear.
    pub deferred: usize,
}

/// Our car, for the drivers around it.
pub struct Ego {
    pub outline: Footprint,
    pub speed: f64,
    pub z: f32,
}

impl<'a> Yielding<'a> {
    pub fn new(times: &[f32], recording: &'a [Traffic]) -> Yielding<'a> {
        let mut tracks: BTreeMap<_, Track> = BTreeMap::new();
        for (&time, frame) in times.iter().zip(recording) {
            for car in &frame.vehicles {
                let track = tracks.entry(car.handle).or_insert(Track { samples: Vec::new(), replay: None });
                track.samples.push((time, car));
            }
        }
        Yielding { tracks, deferred: 0 }
    }

    pub fn advance(&mut self, ego: &Ego, now: &Moment, first: bool) -> Vec<Vehicle> {
        let mut out = Vec::new();
        for track in self.tracks.values_mut() {
            let (begin, car) = track.samples[0];
            if now.time < begin {
                continue;
            }
            if track.replay.is_none() {
                // GTA spawned this car relative to the original driver. If its place is occupied in this run, it waits
                // there.
                let queued = !first && is_occupied(&ego.outline, &outline(car));
                self.deferred += usize::from(queued);
                let (time, rate) = if queued { (begin, 0.0) } else { (now.time, 1.0) };
                track.replay = Some(Replay { time, rate, queued });
            }
            let end = track.samples[track.samples.len() - 1].0;
            let Some(time) = track.replay.as_ref().map(|r| r.time).filter(|&time| time <= end + 0.02) else { continue };
            let car = track.at(time);
            let Some(replay) = &mut track.replay else { continue };
            let Some(mut car) = car else {
                replay.time = replay.time.max(now.time);
                continue;
            };
            let place = outline(&car);
            if replay.queued && is_occupied(&ego.outline, &place) {
                continue;
            }
            replay.queued = false;
            replay.rate = rate(ego, &place, &car, now.dt, replay.rate);
            car.motion.velocity = car.motion.velocity * replay.rate;
            replay.time += now.dt * replay.rate;
            out.push(car);
        }
        out
    }
}

fn is_occupied(ego: &Footprint, car: &Footprint) -> bool {
    car.bottom <= ego.top && car.top >= ego.bottom && gap(ego, car) < 0.3
}

/// Cross traffic keeps its right of way except at manoeuvring speed (GTA 1.0 US 0x42D0E0).
fn rate(ego: &Ego, place: &Footprint, car: &Vehicle, dt: f32, current: f32) -> f32 {
    let us = &ego.outline;
    let speed = car.motion.speed();
    let d = us.center - place.center;
    let (forward, lateral) = (d.dot(place.forward), d.dot(place.right).abs());
    let alignment = us.forward.dot(place.forward);
    let crossing = us.forward.dot(place.right).abs();
    let reach = |axis| us.right.dot(axis).abs() * us.half.x + us.forward.dot(axis).abs() * us.half.y;
    let mut wanted = 1.0;
    if car.has_driver
        && speed > 0.0
        && (ego.z - car.motion.pose.position.z).abs() < 3.0
        && forward > 0.0
        && (ego.speed.abs() < 7.0 || alignment > crossing)
        && lateral < place.half.x + reach(place.right) + 0.3
    {
        // v*T + v²/(2b) <= usable gap + lead stopping distance.
        let usable = (forward - place.half.y - reach(place.forward) - 3.0).max(0.0);
        let lead = (ego.speed as f32 * alignment).max(0.0);
        let bt = 6.0_f32 * 0.9;
        wanted = (((bt * bt + 12.0 * usable + lead * lead).sqrt() - bt) / speed).clamp(0.0, 1.0);
    }
    (current + 6.0 * dt / speed.max(0.1)).min(wanted)
}

/// The smallest gap to the scenery that the car does not pass over or under, or `best`.
pub fn scenery_gap(ego: &Footprint, parts: &[Footprint], best: f32) -> f32 {
    parts.iter().filter(|part| !passes(ego, part)).map(|part| gap(ego, part)).fold(best, f32::min)
}

#[cfg(test)]
mod tests {
    use super::*;
    use self_driving::entities::vehicle::Bounds;
    use self_driving::shared::math::vec3;

    const BOX: Bounds = Bounds { min: vec3(-1.0, -2.0, 0.0), max: vec3(1.0, 2.0, 0.0) };

    fn car(y: f32, z: f32, speed: f32) -> Vehicle {
        let mut car = Vehicle { bounds: Some(BOX), has_driver: true, ..Vehicle::default() };
        car.motion.pose.position = vec3(0.0, y, z);
        car.motion.velocity.y = speed;
        car
    }

    fn standing() -> Ego {
        Ego { outline: outline(&car(0.0, 0.0, 0.0)), speed: 0.0, z: 0.0 }
    }

    #[test]
    fn a_stopped_leader_holds_a_follower_but_an_occupied_overpass_does_not() {
        let ego = standing();
        let (behind, above) = (car(-4.1, 0.0, 8.0), car(-4.1, 5.0, 8.0));
        let place = outline(&behind);
        assert!(is_occupied(&ego.outline, &place) && rate(&ego, &place, &behind, 0.04, 1.0) == 0.0);
        let place = outline(&above);
        assert!(!is_occupied(&ego.outline, &place) && rate(&ego, &place, &above, 0.04, 1.0) == 1.0);
        assert_eq!(scenery_gap(&ego.outline, &[place], 99.0), 99.0);
    }

    #[test]
    fn following_cannot_speed_up_faster_than_six_metres_per_second_squared() {
        let ego = standing();
        for tenths in 1..=1000 {
            let y = -0.1 * tenths as f32;
            for (speed, current, dt) in [(1.0, 0.0, 0.1), (8.0, 0.5, 0.04), (20.0, 1.0, 0.001), (35.0, 0.2, 0.033)] {
                let car = car(y, 0.0, speed);
                let next = rate(&ego, &outline(&car), &car, dt, current);
                assert!((0.0..=1.0).contains(&next));
                assert!((next - current) * speed <= 6.0 * dt + 0.00001);
                assert!(y < -7.0 || next == 0.0);
            }
        }
    }
}
