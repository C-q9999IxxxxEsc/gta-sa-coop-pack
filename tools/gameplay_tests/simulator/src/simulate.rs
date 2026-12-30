//! Closed loop: the planner drives the car model through a recording, with raw or yielding traffic. ride_sim.py
use crate::Result;
use crate::clock::{Clock, Moment, Route};
use crate::config::{model, schedule};
use crate::contact::{gap, outline};
use crate::packet::{Reader, Writer};
use crate::traffic::{Ego, Yielding, actors_at, scenery_gap};
use self_driving::app::driver::{Driver, Output};
use self_driving::entities::road::corridor::Corridor;
use self_driving::entities::road::{Node, Road, project};
use self_driving::entities::scenery::footprint::Footprint;
use self_driving::entities::scenery::{CLIMB, Object, Part};
use self_driving::entities::trajectory::Sample;
use self_driving::entities::vehicle::physics::{AxleState, Controls, Physics};
use self_driving::entities::vehicle::{Bounds, Motion, Pose, Vehicle};
use self_driving::entities::world::World;
use self_driving::shared::math::{Vec2, Vec3, atan, atan2, heading_dir, sin, vec2, vec3, wrap_angle};
use std::time::Instant;

struct RecordedRoute {
    nodes: Vec<Node>,
    revision: u32,
    target: Vec2,
    reach: f32,
}

impl RecordedRoute {
    /// The part ahead of the car, with the direction and slope of the road there.
    fn ahead(&self, car: Vec3, nodes: usize) -> (Road, Option<(Vec2, f32)>) {
        let mut road = Road { revision: self.revision, target: self.target, ..Road::default() };
        road.matched = project(car, self.nodes.iter().map(|node| node.position));
        let Some(matched) = road.matched else { return (road, None) };
        let end = self.nodes.len().min(matched.segment + nodes + 1);
        road.nodes = self.nodes[matched.segment..end].to_vec();
        road.truncated = end < self.nodes.len() || self.reach < 0.999;
        let (a, b) = (road.nodes[0].position, road.nodes[1].position);
        let along = b.xy() - a.xy();
        let length = along.length().max(0.01);
        let first = (b.xy() - matched.projected.xy()).length();
        let rest = road.nodes[1..].windows(2).map(|pair| (pair[1].position.xy() - pair[0].position.xy()).length());
        road.available = Some(rest.fold(first, |sum, length| sum + length));
        let slope = ((b.z - a.z) / length).clamp(-0.35, 0.35);
        (road, Some((vec2(along.x / length, along.y / length), slope)))
    }

    fn length(&self) -> f32 {
        self.nodes.windows(2).map(|pair| (pair[1].position.xy() - pair[0].position.xy()).length()).sum()
    }
}

struct Scenery {
    object: Object,
    parts: Vec<Footprint>,
    radius: f32,
}

impl Scenery {
    fn new(object: Object) -> Scenery {
        let footprint = |part: Part| {
            let solid = part.upright(&object.pose, Vec3::default());
            Footprint::of(solid, part.pass_height(solid.top, CLIMB))
        };
        let parts: Vec<_> = object.solids().map(footprint).collect();
        let at = object.pose.position.xy();
        let radius = parts.iter().map(|p| (p.center - at).length() + p.half.x + p.half.y).fold(0.0, f32::max);
        Scenery { object, parts, radius }
    }

    fn is_near(&self, p: Vec2, range: f32) -> bool {
        let d = self.object.pose.position.xy() - p;
        let r = range + self.radius;
        d.dot(d) <= r * r
    }
}

/// What the car touches.
mod collision {
    pub const SCENERY: u8 = 1;
    pub const ACTOR: u8 = 2;
    /// A replayed car behind us that never saw us.
    pub const REAR: u8 = 4;
}

struct Audit {
    flags: u8,
    static_gap: f32,
    traffic_gap: f32,
}

fn audit(world: &World, ego: &Ego, scenery: &[Scenery]) -> Audit {
    const OVERLAP: f32 = -0.05;
    let at = world.ego.position().xy();
    let near = scenery.iter().filter(|s| s.is_near(at, 12.0));
    let static_gap = near.fold(999.0, |best, s| scenery_gap(&ego.outline, &s.parts, best));
    let mut out = Audit { flags: 0, static_gap, traffic_gap: 999.0 };
    if static_gap < OVERLAP {
        out.flags |= collision::SCENERY;
    }
    let is_near = |p: Vec3, range: f32| {
        let d = p.xy() - at;
        (p.z - ego.z).abs() <= 3.0 && d.dot(d) <= range * range
    };
    let forward = heading_dir(world.ego.motion.pose.heading);
    for car in world.vehicles.iter().filter(|car| is_near(car.position(), 15.0)) {
        let gap = gap(&ego.outline, &outline(car));
        out.traffic_gap = out.traffic_gap.min(gap);
        if gap < OVERLAP {
            let behind = (car.position().xy() - at).dot(forward) < -1.2;
            let faster = car.motion.velocity.xy().dot(forward) > ego.speed as f32 + 1.0;
            out.flags |= if behind && faster { collision::REAR } else { collision::ACTOR };
        }
    }
    const PERSON: Bounds = Bounds { min: vec3(-0.35, -0.35, -1.0), max: vec3(0.35, 0.35, 1.0) };
    for person in world.pedestrians.iter().filter(|p| is_near(p.motion.pose.position, 10.0)) {
        let Pose { position: p, heading, .. } = person.motion.pose;
        let place = Footprint::new(&person.bounds.unwrap_or(PERSON).part(), p.xy(), heading, p.z);
        let gap = gap(&ego.outline, &place);
        out.traffic_gap = out.traffic_gap.min(gap);
        if gap < OVERLAP {
            out.flags |= collision::ACTOR;
        }
    }
    out
}

/// The car as the game would show it.
fn ego(template: &Vehicle, a: &AxleState, z: f32, grade: f32, controls: &Controls, steer: f32) -> Vehicle {
    let heading = a.heading as f32;
    let forward = heading_dir(heading);
    let (c, s) = (f64::from(forward.y), f64::from(-forward.x));
    Vehicle {
        gear: a.gear,
        gas: controls.gas as f32,
        steer,
        inertia_ratio: a.inertia_ratio as f32,
        inertia_smooth: a.inertia_smooth as f32,
        motion: Motion {
            pose: Pose {
                position: vec3(a.x as f32, a.y as f32, z),
                heading,
                right: forward.right().at_height(0.0),
                forward: forward.at_height(sin(atan(grade))),
                up: vec3(0.0, 0.0, 1.0),
            },
            velocity: vec3((a.side * c - a.speed * s) as f32, (a.side * s + a.speed * c) as f32, 0.0),
            spin: vec3(0.0, 0.0, a.yaw_rate as f32),
        },
        ..template.clone()
    }
}

/// What the viewer shows of one tick, in two parts.
struct Record {
    step: Writer,
    details: Writer,
}

fn record(
    world: &World, speed: f64, now: &Moment, out: &Output, driver: &Driver, audit: &Audit, elapsed: f32,
) -> Record {
    let (mut step, mut details) = (Writer::default(), Writer::default());
    let Pose { position, heading, .. } = world.ego.motion.pose;
    let plan = driver.planned.as_ref().map(|planned| &planned.plan).filter(|_| now.arrived.is_none());
    let best = plan.and_then(|plan| plan.best());
    let u = &out.controls;
    step.floats(&[now.time, position.x, position.y, position.z, heading]);
    step.floats(&[speed as f32, u.steer as f32, u.gas as f32, u.brake as f32]);
    step.flag(u.handbrake);
    step.byte(best.map_or(2, |c| u8::from(!c.report.is_feasible())));
    step.byte(best.map_or(0, |c| c.trajectory.profile as u8));
    step.byte(best.map_or(0, |c| c.trajectory.id.family as u8));
    step.byte(audit.flags);
    step.floats(&[out.lateral_error.abs(), driver.follower.disturbance(), audit.static_gap, audit.traffic_gap]);
    step.floats(&if out.replanned { [elapsed, 0.0] } else { [0.0, elapsed] });
    let samples = best.map_or(&[][..], |c| &c.trajectory.samples);
    step.short(samples.len() as u16);
    for Sample { position, heading, .. } in samples {
        step.floats(&[position.x, position.y, *heading]);
    }

    details.count(world.road.matched.map_or(0, |m| m.segment));
    details.count(best.map_or(0, |c| c.report.violations) as usize);
    let corridor = Corridor::new(&world.road, position, 10.0);
    details.floats(&[corridor.map_or(0.0, |c| -c.home_offset())]);
    details.count(now.route);
    details.flag(world.road.matched.is_some());
    let actor = |out: &mut Writer, model: i32, handle: i32, motion: &Motion| {
        out.int(model);
        out.int(handle);
        out.vec3(motion.pose.position);
        out.floats(&[motion.pose.heading, motion.velocity.x, motion.velocity.y]);
    };
    details.count(world.vehicles.len());
    world.vehicles.iter().for_each(|v| actor(&mut details, v.model, v.handle, &v.motion));
    details.count(world.pedestrians.len());
    world.pedestrians.iter().for_each(|p| actor(&mut details, p.model, p.handle, &p.motion));
    Record { step, details }
}

pub fn answer(r: &mut Reader) -> Result<Writer> {
    r.version(5)?;
    let flags = r.byte()?;
    // Recorded before version 11, when GTA narrowed the steering of a player.
    let (incident, steering_cut) = (flags & 1 != 0, flags & 2 != 0);
    let (model, yields) = (model(r.byte()?)?, r.byte()? == 1);
    let replan = r.count()?;
    let fixed = r.float()?;
    let (seconds, arrival_radius) = (r.float()?, r.float()?);
    if !(0.01..=0.10).contains(&fixed) || !(seconds > 0.0 && seconds <= 3600.0) {
        return Err("invalid simulation step or duration".into());
    }
    let (grip, thrust, brakes) = (r.float()?, r.float()?, r.float()?);
    let ticks = r.list(Reader::count)?;
    let schedule = schedule(r, model)?;
    let template = r.car()?;
    let mut starts = Vec::new();
    let routes = r.list(|r| {
        starts.push(r.count()? as usize);
        Ok(RecordedRoute { revision: r.count()?, target: r.vec2()?, reach: r.float()?, nodes: r.nodes()? })
    })?;
    let is_still = |object: &Object| object.speed() <= 0.25;
    let scenery: Vec<_> = r.objects()?.into_iter().filter(is_still).map(Scenery::new).collect();
    let recording = r.list(Reader::traffic)?;
    let (Some(first), Some(&last_route)) = (recording.first(), starts.last()) else {
        return Err("no recording or route".into());
    };
    if starts[0] != 0
        || !starts.is_sorted_by(|a, b| a < b)
        || last_route >= recording.len()
        || routes[0].nodes.len() < 2
    {
        return Err("invalid route timeline".into());
    }
    // Clock::advance sweeps forward, subtracting adjacent timestamps as unsigned milliseconds.
    if !recording.is_sorted_by(|a, b| a.elapsed < b.elapsed)
        || schedule.last().is_some_and(|s| s.from >= recording.len())
    {
        return Err("invalid observation timeline".into());
    }
    if ticks.first().is_some_and(|&t| t != 0) || !ticks.is_sorted_by(|a, b| a < b) {
        return Err("invalid tick timeline".into());
    }
    let last = if !ticks.is_empty() {
        ticks.len() - 1
    } else if incident {
        ((seconds / fixed + 0.0001) as usize).max(1)
    } else {
        ((seconds / fixed).ceil() as usize).max(1)
    };
    let clock = Clock {
        fixed,
        ticks,
        times: recording.iter().map(|t| (t.elapsed - first.elapsed) as f32 * 1e-3).collect(),
        routes: starts
            .iter()
            .zip(&routes)
            .map(|(&from, r)| Route { from, revision: r.revision, target: r.target })
            .collect(),
        settings: schedule.iter().map(|change| change.from).collect(),
        arrival_radius,
        interval: if replan > 0 { replan } else { schedule[0].settings.replan_interval },
        incident,
        last,
    };

    let mut physics = Physics::from(&template.handling);
    physics.grip *= f64::from(grip);
    physics.brake_gain *= f64::from(brakes);
    physics.scale_thrust(thrust.into());
    let mut state = AxleState::of(&template);
    state.heading = wrap_angle(template.motion.pose.heading).into();
    let mut z = template.motion.pose.position.z;
    let mut grade = 0.0;
    let (mut steer, mut controls) = (template.steer, Controls { gas: template.gas.into(), ..Controls::default() });
    let mut traffic = Yielding::new(&clock.times, &recording);
    let mut driver = Driver::default();
    let mut now = Moment::default();
    let mut records = Vec::new();
    for step in 0..=last {
        clock.advance(&mut now, step, vec2(state.x as f32, state.y as f32), state.speed);
        let route = &routes[now.route];
        let position = vec3(state.x as f32, state.y as f32, z);
        let (road, slope) = route.ahead(position, if incident { 95 } else { 20 });
        grade = slope.map_or(0.0, |(along, slope)| {
            let under = (heading_dir(state.heading as f32).dot(along) * slope).clamp(-0.30, 0.30);
            grade + (1.0 - 0.75_f32.powf(now.dt / 0.04)) * (under - grade)
        });
        let car = ego(&template, &state, z, grade, &controls, steer);
        let place = Ego { outline: outline(&car), speed: state.speed, z };
        let (lo, hi) = (&recording[now.lo], &recording[now.hi]);
        let mut world = World {
            frame: step as u32,
            ms: first.ms.wrapping_add(now.elapsed),
            ego: car,
            road,
            coverage: if now.fraction < 0.5 { lo } else { hi }.coverage,
            ..World::default()
        };
        if now.time <= clock.times[clock.times.len() - 1] {
            let span = clock.times[now.hi] - clock.times[now.lo];
            world.pedestrians = actors_at(&lo.pedestrians, &hi.pedestrians, &now, span);
            world.vehicles = if yields {
                traffic.advance(&place, &now, step == 0)
            } else {
                actors_at(&lo.vehicles, &hi.vehicles, &now, span)
            };
        }
        let audit = audit(&world, &place, &scenery);

        let start = Instant::now();
        let out = if now.arrived.is_some() {
            driver.change_route();
            let controls = Controls {
                brake: 1.0,
                handbrake: state.speed.abs() < 0.25,
                grade: grade.into(),
                ..Controls::default()
            };
            Output { controls, ..Output::default() }
        } else {
            let mut settings = schedule[now.settings].settings.clone();
            settings.replan_interval = now.interval;
            let sample = |_: &mut _| {
                let at = world.ego.position().xy();
                let objects = scenery.iter().filter(|s| s.is_near(at, 75.0)).map(|s| s.object.clone()).collect();
                World { objects, ..world.clone() }
            };
            driver.step(&world.ego, sample, route.revision, &settings, world.ms, false)
        };
        records.push(record(&world, state.speed, &now, &out, &driver, &audit, start.elapsed().as_secs_f32() * 1e6));
        controls = Controls { steering_cut, ..out.controls };
        steer = controls.steer as f32;
        if steering_cut {
            steer *= physics.player_steering(controls.steer, &state, controls.handbrake) as f32;
        }
        // The last reported pose and distance must be for the same tick.
        if now.done {
            break;
        }
        let next = physics.simulate(&state, &controls, now.dt.into());
        // Climb from the actual starting height. A new route on another deck must never move the car there.
        if let Some((along, slope)) = slope {
            z += ((next.x - state.x) * f64::from(along.x) + (next.y - state.y) * f64::from(along.y)) as f32 * slope;
        }
        state = next;
    }

    let left = vec2(state.x as f32, state.y as f32) - routes[now.route].target;
    let mut out = Writer::default();
    out.count(records.len());
    out.flag(now.arrived.is_some());
    out.floats(&[now.arrived.unwrap_or(-1.0), routes[0].length(), left.length()]);
    records.iter().for_each(|record| out.append(&record.step));
    out.count(traffic.deferred);
    records.iter().for_each(|record| out.append(&record.details));
    out.count(scenery.iter().map(|s| s.parts.len()).sum());
    for (s, part) in scenery.iter().flat_map(|s| s.parts.iter().map(move |part| (s, part))) {
        let yaw = atan2(part.right.y, part.right.x);
        out.floats(&[part.center.x, part.center.y, part.half.x, part.half.y, yaw, part.bottom, part.top]);
        out.int(s.object.model);
    }
    Ok(out)
}
