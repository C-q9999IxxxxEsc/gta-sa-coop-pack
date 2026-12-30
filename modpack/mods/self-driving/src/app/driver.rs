//! One control tick after another: plan when due, follow the plan, or hold the brakes without one. Contains all driving
//! decisions. The game and the simulator only supply the car and the world.
use super::settings::Settings;
use crate::entities::scenery::memory::SceneryMemory;
use crate::entities::traffic::forecast::{Actor, forecast};
use crate::entities::trajectory::Situation;
use crate::entities::trajectory::plan::{Direction, Plan};
use crate::entities::vehicle::Vehicle;
use crate::entities::vehicle::physics::{Controls, Physics};
use crate::entities::world::World;
use crate::features::follow::{Follower, Tick};
use crate::shared::math::grade_of;
use crate::shared::stopwatch::Stopwatch;
use crate::widgets::supervisor::{Supervisor, Tuning};
use alloc::collections::VecDeque;
use alloc::vec::Vec;

/// Past snapshots given to the forecast, one per plan.
const HISTORY: usize = 5;

/// The last plan, and what it was made for.
pub struct Planned {
    pub plan: Plan,
    /// The forecast it was made with.
    pub actors: Vec<Actor>,
    car: i32,
    pub ms: u32,
    route: u32,
    hurry: bool,
}

#[derive(Default)]
pub struct Driver {
    pub supervisor: Supervisor,
    pub planned: Option<Planned>,
    pub follower: Follower,
    history: VecDeque<World>,
    /// Survives a new route.
    scenery: SceneryMemory,
    last_tick: u32,
    pub timing: Timing,
}

/// Of the last plan, in microseconds.
#[derive(Clone, Copy, Debug, Default)]
pub struct Timing {
    pub forecast: f32,
    pub plan: f32,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Output {
    pub controls: Controls,
    pub target_speed: f32,
    pub lateral_error: f32,
    pub replanned: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Due {
    /// Without the last plan.
    Fresh,
    /// The next regular plan.
    Regular,
    /// Only if the supervisor wants to change something.
    OnChange,
}

/// The road's grade under the car.
fn grade(ego: &Vehicle, plan: &Plan) -> f32 {
    const STEEPEST: f32 = 0.35;
    // The car's pitch, even when the path is level.
    let pose = &ego.motion.pose;
    if pose.forward.z.abs() < 0.5 && pose.up.z > 0.8 {
        return grade_of(pose.forward.z).clamp(-STEEPEST, STEEPEST);
    }
    let Some([a, b, ..]) = plan.best().map(|c| &c.trajectory.samples[..]) else { return 0.0 };
    let run = (b.position.xy() - a.position.xy()).length();
    let forward = if plan.direction == Direction::Reverse { -run } else { run };
    if run > 0.001 { ((b.position.z - a.position.z) / forward).clamp(-STEEPEST, STEEPEST) } else { 0.0 }
}

impl Driver {
    /// Forget the plan. A manoeuvre under way still leads back to a lane.
    pub fn change_route(&mut self) {
        self.supervisor.change_route();
        *self = Driver {
            supervisor: core::mem::take(&mut self.supervisor),
            scenery: core::mem::take(&mut self.scenery),
            ..Driver::default()
        };
    }

    /// The car never got the last controls.
    pub fn was_ignored(&mut self) {
        self.follower.skip();
    }

    /// What the last plan was made for.
    pub fn last_world(&self) -> Option<&World> {
        self.history.back()
    }

    /// Another car or a clock that went back leaves nothing to keep. A new route keeps the manoeuvre.
    fn due(&mut self, ego: &Vehicle, route: u32, settings: &Settings, ms: u32, force: bool) -> Due {
        let Some(planned) = &self.planned else { return Due::Fresh };
        if ego.handle != planned.car || ms < self.last_tick || ms < planned.ms {
            *self = Driver::default();
            Due::Fresh
        } else if route != planned.route {
            self.change_route();
            Due::Fresh
        } else if force || settings.hurry != planned.hurry {
            Due::Fresh
        } else if ms - planned.ms >= settings.replan_interval {
            Due::Regular
        } else {
            Due::OnChange
        }
    }

    /// `sample` takes a snapshot of the world, only when a plan is due. `route` changes with the route.
    pub fn step(
        &mut self, ego: &Vehicle, sample: impl FnOnce(&mut SceneryMemory) -> World, route: u32, settings: &Settings,
        ms: u32, force: bool,
    ) -> Output {
        let due = self.due(ego, route, settings, ms, force);
        self.last_tick = ms;
        let physics = Physics::from(&ego.handling);
        let replan = due != Due::OnChange || self.supervisor.needs_replan(ego, ms, &settings.driving, &physics);
        if replan {
            if due == Due::Fresh {
                self.follower = Follower::default();
            }
            let world = sample(&mut self.scenery);
            let previous = self.planned.take().filter(|_| due != Due::Fresh);
            self.replan(ego, world, previous, route, settings, &physics);
        }
        let plan = self.planned.as_ref().map(|planned| &planned.plan);
        let followed =
            plan.and_then(|plan| self.follower.follow(ego, plan, ms, grade(ego, plan), &physics, &settings.follow));
        let Some(Tick { controls, target_speed, lateral_error, .. }) = followed else {
            self.follower = Follower::default();
            let steer = ego.steer.clamp(-0.65, 0.65).into();
            let handbrake = ego.motion.speed() < 0.25;
            let controls = Controls { steer, brake: 1.0, handbrake, ..Controls::default() };
            return Output { controls, replanned: replan, ..Output::default() };
        };
        Output { controls, target_speed, lateral_error, replanned: replan }
    }

    fn replan(
        &mut self, ego: &Vehicle, mut world: World, previous: Option<Planned>, route: u32, settings: &Settings,
        physics: &Physics,
    ) {
        self.supervisor.observe(&mut world);
        self.scenery.observe(&world);
        let start = Stopwatch::start();
        let actors = forecast(&world, self.history.make_contiguous(), &settings.forecast);
        self.timing.forecast = start.elapsed();
        let now = Situation { world: &world, actors: &actors, physics };
        let tuning = Tuning { paths: &settings.paths, driving: &settings.driving };
        let previous = previous.map(|planned| planned.plan);
        let plan = self.supervisor.plan(now, tuning, previous.as_ref(), &self.scenery, settings.search);
        self.timing.plan = start.elapsed() - self.timing.forecast;
        let (car, ms, hurry) = (ego.handle, self.last_tick, settings.hurry);
        self.planned = Some(Planned { plan, actors, car, ms, route, hurry });
        if self.history.len() == HISTORY {
            self.history.pop_front();
        }
        self.history.push_back(world);
    }
}
