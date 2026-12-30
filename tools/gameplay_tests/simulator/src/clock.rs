//! An observation can change the route and settings at once. Consume all due observations before choosing the command,
//! even when a fixed tick spans two.
use self_driving::shared::math::Vec2;

/// The planner keeps its plan until the next observation.
pub const NEVER: u32 = u32::MAX;

/// A route from one observation on.
pub struct Route {
    pub from: usize,
    pub revision: u32,
    pub target: Vec2,
}

pub struct Clock {
    /// Seconds between ticks without recorded ones.
    pub fixed: f32,
    /// Milliseconds of the recorded ticks.
    pub ticks: Vec<u32>,
    /// Seconds of the observations.
    pub times: Vec<f32>,
    pub routes: Vec<Route>,
    /// The first observation of each group of settings.
    pub settings: Vec<usize>,
    pub arrival_radius: f32,
    /// Milliseconds between plans, unless they are at the recorded observations.
    pub interval: u32,
    pub incident: bool,
    pub last: usize,
}

#[derive(Clone, Copy, Default)]
pub struct Moment {
    next: usize,
    pub route: usize,
    pub settings: usize,
    /// Milliseconds between plans now.
    pub interval: u32,
    /// Milliseconds and seconds since the start.
    pub elapsed: u32,
    pub time: f32,
    pub dt: f32,
    /// Between these observations, `fraction` of the way.
    pub lo: usize,
    pub hi: usize,
    pub fraction: f32,
    pub arrived: Option<f32>,
    pub done: bool,
}

impl Clock {
    /// On to the next tick.
    pub fn advance(&self, now: &mut Moment, step: usize, position: Vec2, speed: f64) {
        now.dt = self.fixed;
        let through = if self.ticks.is_empty() {
            now.time = step as f32 * self.fixed;
            now.elapsed = (now.time * 1000.0).round() as u32;
            now.time + 0.5 * self.fixed
        } else {
            now.elapsed = self.ticks[step];
            now.time = now.elapsed as f32 * 0.001;
            if step < self.last {
                now.dt = (self.ticks[step + 1] - now.elapsed) as f32 * 0.001;
            }
            now.time
        };
        let before = now.next;
        while self.times.get(now.next).is_some_and(|&time| time <= through) {
            if self.settings.get(now.settings + 1) == Some(&now.next) {
                now.settings += 1;
            }
            if let Some(route) = self.routes.get(now.route + 1).filter(|route| route.from == now.next) {
                if route.revision != self.routes[now.route].revision {
                    now.arrived = None;
                }
                now.route += 1;
            }
            now.next += 1;
        }
        now.interval = match () {
            _ if !self.incident => self.interval,
            _ if now.next != before => 0,
            _ if now.time <= self.times[self.times.len() - 1] => NEVER,
            _ => self.interval,
        };
        // Monotone sweep rather than a binary search at every tick.
        while now.hi + 1 < self.times.len() && self.times[now.hi] < now.time {
            now.hi += 1;
        }
        now.lo = now.hi.saturating_sub(1);
        let (lo, hi) = (self.times[now.lo], self.times[now.hi]);
        now.fraction = if hi > lo { ((now.time - lo) / (hi - lo)).clamp(0.0, 1.0) } else { 0.0 };
        if now.arrived.is_none() && (position - self.routes[now.route].target).length() <= self.arrival_radius {
            now.arrived = Some(now.time);
        }
        let stands = now.arrived.is_some() && speed.abs() < 0.2 && now.route + 1 == self.routes.len();
        now.done = step == self.last || stands;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use self_driving::shared::math::vec2;

    #[test]
    fn a_later_revision_releases_arrival_and_the_final_pose_is_never_advanced() {
        let route = |from, revision, x| Route { from, revision, target: vec2(x, 0.0) };
        let clock = Clock {
            fixed: 0.04,
            ticks: vec![0, 25, 80],
            times: vec![0.0, 0.08],
            routes: vec![route(0, 1, 0.0), route(1, 2, 10.0)],
            settings: vec![0, 1],
            arrival_radius: 2.0,
            interval: 75,
            incident: true,
            last: 2,
        };
        let mut now = Moment::default();
        clock.advance(&mut now, 0, Vec2::ZERO, 0.0);
        assert!(now.arrived.is_some() && !now.done && now.interval == 0);
        clock.advance(&mut now, 1, Vec2::ZERO, 0.0);
        assert!(now.interval == NEVER && now.hi == 1 && now.lo == 0 && (now.dt - 0.055).abs() < 0.00001);
        clock.advance(&mut now, 2, Vec2::ZERO, 0.0);
        assert!(now.arrived.is_none() && now.done && now.route == 1 && now.settings == 1);
    }

    #[test]
    fn recorded_clock_consumes_each_observation_once_even_across_hitches() {
        for mid in 2..=200 {
            for (split, gap) in [(1, 2), (mid / 2, 40), (mid - 1, 250)] {
                let end = mid + gap;
                let clock = Clock {
                    fixed: 0.04,
                    ticks: vec![0, split, mid, end, end + 40],
                    times: vec![0.0, mid as f32 * 0.001, end as f32 * 0.001],
                    routes: vec![Route { from: 0, revision: 1, target: vec2(100.0, 0.0) }],
                    settings: vec![0, 1, 2],
                    arrival_radius: 2.0,
                    interval: 75,
                    incident: true,
                    last: 4,
                };
                let mut now = Moment::default();
                for (i, (interval, consumed)) in [(0, 1), (NEVER, 1), (0, 2), (0, 3), (75, 3)].into_iter().enumerate() {
                    clock.advance(&mut now, i, Vec2::ZERO, 0.0);
                    assert_eq!((now.elapsed, now.next, now.interval), (clock.ticks[i], consumed, interval));
                    assert_eq!(now.settings + 1, now.next);
                    assert!((0.0..=1.0).contains(&now.fraction) && now.done == (i == 4));
                }
            }
        }
    }
}
