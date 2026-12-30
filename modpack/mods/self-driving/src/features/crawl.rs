//! Creep through a tight place.
use crate::entities::road::corridor::Corridor;
use crate::entities::surroundings::Surroundings;
use crate::entities::trajectory::evaluate::evaluate;
use crate::entities::trajectory::path::{self, Family, Path};
use crate::entities::trajectory::plan::Plan;
use crate::entities::trajectory::rollout::{Pace, rollout};
use crate::entities::trajectory::{Profile, Settings, Situation, generate, lattice, steering};
use alloc::vec;

const SPEED: f32 = 5.0;
const NUDGE_SPEED: f32 = 2.0;
/// What a metre of open road beyond a nudge is worth.
const OPEN_ROAD: f32 = 0.65;

struct Crawl<'a> {
    now: Situation<'a>,
    settings: Settings,
}

fn tuned(now: Situation, settings: &Settings) -> Settings {
    let s = settings;
    // At crawl speed a detour across the lane boundary should beat holding still. The hard checks and the predicted
    // traffic cost still apply. Further out, the full cost steers the car back.
    let corridor = Corridor::new(&now.world.road, now.world.ego.position(), 10.0);
    let near_lane = corridor.is_none_or(|c| c.home_offset().abs() < 5.0);
    let (lane, oncoming) = if near_lane {
        (s.lane_weight.min(0.15), s.oncoming_weight.min(0.8))
    } else {
        // On the right no oncoming cost leads back, and the usual lane weight loses to progress: the car would follow
        // the route from afar.
        (s.lane_weight.max(1.0), s.oncoming_weight)
    };
    Settings {
        desired_speed: s.desired_speed.min(SPEED),
        horizon: s.horizon.min(2.0),
        vehicle_margin: 0.12,
        reject_parked_hits: true,
        lane_weight: lane,
        oncoming_weight: oncoming,
        progress_weight: s.progress_weight.max(5.0),
        ..s.clone()
    }
}

/// Whether the car gets anywhere.
fn moves(plan: &Plan) -> bool {
    plan.chosen().is_some_and(|c| c.trajectory.profile != Profile::EmergencyStop)
}

impl Crawl<'_> {
    fn evaluate<'p>(&self, paces: impl Iterator<Item = (&'p Path, Pace)>) -> Plan {
        let Situation { world, actors, physics } = self.now;
        let mut trials = vec![generate::stop(self.now, None, &self.settings)];
        trials.extend(paces.map(|(path, pace)| rollout(path, pace, world, &self.settings, physics)));
        evaluate(world, actors, trials, &self.settings)
    }

    fn pace(&self, speed: f32, stop: Option<f32>) -> Pace {
        Pace { profile: Profile::Slow, speed, brake: self.settings.comfort_brake, stop }
    }

    /// One speed for each path, and a stop.
    fn along(&self, paths: &[Path]) -> Plan {
        let moving = paths.iter().filter(|path| path.id.family != Family::Stop && path.is_drivable());
        self.evaluate(moving.map(|path| {
            let end = self.now.world.road.ends_within(path.length() + 4.0).map(|end| (end - 1.0).max(0.0));
            (path, self.pace(self.settings.desired_speed, end))
        }))
    }

    /// With no room for a full crawl, use what there is: drive each path up to the obstacle and stop. What is too tight
    /// for that is left to a planned manoeuvre.
    fn nudge(&self, paths: &[Path], blocked: &Plan, surroundings: &Surroundings) -> Plan {
        let room = |path: &Path| {
            let same = blocked.candidates.iter().filter(|c| c.trajectory.id == path.id);
            same.filter_map(|c| {
                let hit = c.report.first_hit();
                c.trajectory.samples.iter().find(|s| s.time >= hit).map(|s| s.distance)
            })
            .fold(1e6, f32::min)
        };
        let short = paths.iter().map(|path| (path, room(path) - 0.35));
        let mut plan = self.evaluate(
            short
                .filter(|(path, stop)| (0.3..=6.0).contains(stop) && path.is_drivable())
                .map(|(path, stop)| (path, self.pace(NUDGE_SPEED, Some(stop)))),
        );
        // Holding still would score about the same and never end.
        let mut best = 1e6;
        for (i, c) in plan.candidates.iter_mut().enumerate().skip(1) {
            // These moves are too short to differ in progress. Turn the nose towards open road.
            let end = c.trajectory.end();
            let open = OPEN_ROAD * surroundings.open_road(end.position, end.heading);
            c.score.progress -= open;
            c.score.total -= open;
            let hits = c.report.blocked || c.report.people_hit > 0;
            if c.report.is_feasible() && !hits && end.distance >= 0.2 && c.score.total < best {
                best = c.score.total;
                plan.selected = Some(i);
            }
        }
        plan
    }
}

pub fn plan(now: Situation, paths: &path::Settings, settings: &Settings, surroundings: &Surroundings) -> Plan {
    let paths = path::Settings { clearance: 0.12, local_preview: 14.0, min_preview: 12.0, ..paths.clone() };
    let crawl = Crawl { now, settings: tuned(now, settings) };
    let mut plan = Plan::default();
    let along = lattice::build(now.world, &paths).paths;
    if along.iter().any(|path| path.id.family != Family::Stop) {
        plan = crawl.along(&along);
    }
    // Rejected ways round also leave no way forward. Try turns off the route before declaring a jam.
    if !moves(&plan) {
        let fan = steering::fan(now.world, &paths);
        plan = crawl.along(&fan);
        if !moves(&plan) && now.world.ego.motion.speed() < 2.5 {
            let nudge = crawl.nudge(&fan, &plan, surroundings);
            if nudge.chosen().is_some() {
                plan = nudge;
            }
        }
    }
    plan.speed_cap = SPEED;
    plan
}
