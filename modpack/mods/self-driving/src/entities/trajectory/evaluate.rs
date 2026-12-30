//! Checks trajectories against scenery and forecast traffic, scores them and picks one.
use super::plan::{Candidate, Plan, Report, violation};
use super::score::{self, Guide, Score};
use super::{Profile, Sample, Settings, Trajectory};
use crate::entities::road::elevation::{Elevation, Track};
use crate::entities::scenery::Part;
use crate::entities::scenery::footprint::{FALSE_OVERLAP, Footprint, Placement, allowed_gap, swept_conflict};
use crate::entities::traffic::forecast::{Actor, Pose};
use crate::entities::world::World;
use crate::shared::math::{Vec2, Vec3, exp, vec2, wrap_angle};
use crate::shared::pool;
use alloc::vec::Vec;

/// The space the candidates need, relative to the car.
#[derive(Clone, Copy, Default)]
struct Reach {
    lo: Vec3,
    hi: Vec3,
    step: f32,
}

/// Scenery that could matter, relative to the car. `climb` is how high a step it drives over.
pub fn static_boxes(
    world: &World, range: f32, candidates: &[Trajectory], car: &Part, buffer: f32, climb: f32,
) -> Vec<Footprint> {
    let origin = world.ego.position();
    let mut space = Reach::default();
    for c in candidates {
        for (i, sample) in c.samples.iter().enumerate() {
            let p = sample.position;
            if i > 0 {
                let d = p - c.samples[i - 1].position;
                space.step = space.step.max(d.x.abs() + d.y.abs());
            }
            space.lo = space.lo.min(p - origin);
            space.hi = space.hi.max(p - origin);
        }
    }
    let Reach { mut lo, mut hi, step } = space;
    let reach = car.half.x + car.half.y + car.center.x.abs() + car.center.y.abs() + buffer + step + 1.0;
    lo.z += car.center.z - car.half.z;
    hi.z += car.center.z + car.half.z + 0.01;
    let start = Footprint::new(car, Vec2::ZERO, world.ego.motion.pose.heading, 0.0);
    let mut out = Vec::new();
    for object in &world.objects {
        let velocity = object.velocity.map_or(Vec2::ZERO, |v| v.xy());
        for part in object.solids() {
            let solid = part.upright(&object.pose, origin);
            let p = solid.center;
            let pad = part.half.x + part.half.y + part.half.z;
            if p.x.abs() > range + pad || p.y.abs() > range + pad {
                continue;
            }
            let r = reach + solid.half.x + solid.half.y + velocity.length();
            if solid.top < lo.z
                || solid.bottom > hi.z
                || p.x < lo.x - r
                || p.x > hi.x + r
                || p.y < lo.y - r
                || p.y > hi.y + r
            {
                continue;
            }
            let pass = part.pass_height(solid.top, climb);
            let solid = Footprint { velocity, ..Footprint::of(solid, pass) };
            if !(solid.is_level_with(&start) && start.gap(&solid) < FALSE_OVERLAP) {
                out.push(solid);
            }
        }
    }
    out
}

/// Never hand malformed samples to collision geometry or the follower: comparisons with NaN would pass the checks.
fn is_valid(t: &Trajectory) -> bool {
    let finite = |s: &Sample| {
        let numbers = [s.time, s.heading, s.speed, s.accel, s.curvature, s.steer, s.gas, s.brake, s.distance];
        s.position.is_finite() && numbers.iter().all(|v| v.is_finite())
    };
    t.samples.len() >= 2
        && [t.tracking_error, t.target_speed, t.offset, t.clear].iter().all(|v| v.is_finite())
        && t.samples[0].time >= 0.0
        && t.samples.iter().all(finite)
        && t.samples.windows(2).all(|pair| pair[0].time < pair[1].time)
}

/// The car between two samples, relative to its start.
struct Step<'a> {
    now: &'a Sample,
    before: &'a Sample,
    at: Placement,
    from: Placement,
    travel: f32,
    car: Footprint,
}

impl<'a> Step<'a> {
    fn new(samples: &'a [Sample], k: usize, car: &Part, origin: Vec3) -> Step<'a> {
        let place = |s: &Sample| Placement {
            position: s.position.xy() - origin.xy(),
            heading: s.heading,
            z: s.position.z - origin.z,
        };
        let (now, before) = (&samples[k], &samples[k.saturating_sub(1)]);
        let (at, from) = (place(now), place(before));
        let travel = (at.position - from.position).length();
        Step { now, before, at, from, travel, car: Footprint::new(car, at.position, at.heading, at.z) }
    }
}

/// Scenery near one trajectory, with the gap it owes to each box. A car already touching one may move away, but the
/// normal margin applies again once it has escaped.
fn nearby<'a>(boxes: &'a [Footprint], t: &Trajectory, evaluator: &Evaluator) -> Vec<(&'a Footprint, f32)> {
    if boxes.is_empty() {
        return Vec::new();
    }
    let (car, origin, s) = (&evaluator.car, evaluator.origin, evaluator.settings);
    let first = &t.samples[0];
    let start = first.position.xy() - origin.xy();
    let body = Footprint::new(car, start, first.heading, first.position.z - origin.z);
    let (mut lo, mut hi, mut longest, mut previous) = (vec2(1e9, 1e9), vec2(-1e9, -1e9), 0.0_f32, start);
    for sample in &t.samples {
        let p = sample.position.xy() - origin.xy();
        (lo, hi) = (lo.min(p), hi.max(p));
        longest = longest.max((p - previous).length());
        previous = p;
    }
    let reach = car.center.x.abs()
        + car.center.y.abs()
        + car.half.x
        + car.half.y
        + s.static_buffer.max(s.static_margin)
        + 0.51
        + longest;
    let near = |b: &&Footprint| {
        let r = reach + b.half.x + b.half.y + b.velocity.length();
        !(b.center.x < lo.x - r || b.center.x > hi.x + r || b.center.y < lo.y - r || b.center.y > hi.y + r)
    };
    let owed = |b: &'a Footprint| {
        let touching = b.is_level_with(&body);
        (b, if touching { allowed_gap(body.gap(b), s.static_margin) } else { s.static_margin })
    };
    boxes.iter().filter(near).map(owed).collect()
}

fn check_scenery(nearby: &mut [(&Footprint, f32)], step: &Step, car: &Part, s: &Settings, report: &mut Report) {
    let mut hit = false;
    for (solid, allowed) in nearby {
        let climb = step.from.z - step.at.z;
        if solid.bottom > step.car.top + climb.max(0.0) || step.car.bottom + climb.min(0.0) > solid.pass {
            continue;
        }
        // Sweep in the object's moving frame. Its motion matters to the broad phase too: a sliding object can pass
        // right through the car.
        let drift = solid.drift(step.now.time);
        let change = drift - solid.drift(step.before.time);
        let solid = Footprint { center: solid.center + drift, ..**solid };
        let d = solid.center - step.car.center;
        let r = solid.half.x
            + solid.half.y
            + car.half.x
            + car.half.y
            + s.static_buffer.max(s.static_margin)
            + 0.5
            + step.travel;
        if d.x.abs() > r + change.x.abs() || d.y.abs() > r + change.y.abs() {
            *allowed = s.static_margin;
            continue;
        }
        let gap = step.car.gap(&solid);
        if solid.is_level_with(&step.car) {
            report.static_gap = report.static_gap.min(gap);
            hit |= gap < *allowed;
        }
        let from = Placement { position: step.from.position + change, ..step.from };
        hit = hit || swept_conflict(car, &solid, *allowed, from, step.at, 0);
        if gap >= s.static_margin {
            *allowed = s.static_margin;
        }
    }
    if hit {
        if s.reject_scenery_hits {
            report.violations |= violation::STATIC;
        }
        report.static_hit.get_or_insert(step.now.time);
    }
}

/// An actor and the margins that apply to it.
struct Other<'a> {
    actor: &'a Actor,
    part: Part,
    margin: f32,
    spread: f32,
    hard: bool,
    parked: bool,
}

/// Where an actor is at one moment, relative to the car's start, with its margins.
struct Place {
    pose: Pose,
    outline: Footprint,
    hard: Vec2,
    soft: Vec2,
    reach: f32,
    /// How far it moved since the moment before.
    motion: f32,
    scale: f32,
}

/// The gap to an actor's rectangle as it is, with its hard and with its soft margins. They share their centre and axes,
/// so the four projections are computed once.
struct Gaps {
    plain: f32,
    hard: f32,
    soft: f32,
}

enum Encounter {
    Apart,
    OtherDeck,
    Near(Gaps),
}

impl Place {
    fn encounter(&self, step: &Step, height: f32) -> Encounter {
        let (ego, other) = (&step.car, &self.outline);
        if (self.pose.position.z - height).abs() > 3.0 {
            return Encounter::OtherDeck;
        }
        let d = other.center - ego.center;
        if d.x.abs().max(d.y.abs()) > self.reach + (step.travel + self.motion) {
            return Encounter::Apart;
        }
        let scale = ego.right.dot(ego.right);
        let cosine = ego.right.dot(other.right).abs();
        let sine = (ego.right.x * other.right.y - ego.right.y * other.right.x).abs();
        let norm = other.right.dot(other.right);
        let cross = |axis: Vec2| (d.y * axis.x - d.x * axis.y).abs();
        let a = d.dot(ego.right).abs() - scale * ego.half.x;
        let b = cross(ego.right) - scale * ego.half.y;
        let c = d.dot(other.right).abs() - (cosine * ego.half.x + sine * ego.half.y);
        let e = cross(other.right) - (sine * ego.half.x + cosine * ego.half.y);
        let gap = |half: Vec2| {
            let across = a - (cosine * half.x + sine * half.y);
            let along = b - (sine * half.x + cosine * half.y);
            across.max(along).max((c - norm * half.x).max(e - norm * half.y))
        };
        Encounter::Near(Gaps { plain: gap(other.half), hard: gap(self.hard), soft: gap(self.soft) })
    }
}

/// One moment of the trajectories' clock.
struct Slice {
    discount: f32,
    places: Vec<Place>,
}

struct Evaluator<'a> {
    settings: &'a Settings,
    origin: Vec3,
    car: Part,
    others: Vec<Other<'a>>,
    elevation: Elevation,
    height: Track,
    guide: Guide,
}

/// How long the cost of a risk lasts.
const RISK_DECAY: f32 = 2.0;
/// Share of the forecast's spread that counts for the soft costs.
const SOFT_SPREAD: f32 = 0.50;

/// One actor's story during a trajectory.
struct Contact {
    /// The gap it may come down to, less than its margin if the car starts closer.
    allowed: f32,
    initial: f32,
    cost: Option<f32>,
}

impl Evaluator<'_> {
    fn slices(&self, samples: &[Sample]) -> Vec<Slice> {
        let s = self.settings;
        let mut out: Vec<Slice> = Vec::with_capacity(samples.len());
        if self.others.is_empty() {
            return out;
        }
        for (k, sample) in samples.iter().enumerate() {
            let place = |(i, other): (usize, &Other)| {
                let pose = other.actor.at(sample.time);
                let outline = Footprint::new(
                    &other.part,
                    pose.position.xy() - self.origin.xy(),
                    pose.heading,
                    pose.position.z - self.origin.z,
                );
                let half = outline.half;
                let lateral = (SOFT_SPREAD * pose.across).min(2.0);
                let along = (SOFT_SPREAD * pose.along).min(6.0);
                let hard = vec2(
                    half.x + (other.spread * pose.across).min(0.55),
                    half.y + (other.spread * pose.along).min(1.40),
                );
                let soft = vec2(half.x + (lateral + s.traffic_buffer), half.y + (along + s.traffic_buffer));
                let widest = (soft.x + soft.y)
                    .max(hard.x + hard.y + other.margin)
                    .max(half.x + half.y + lateral + along + s.traffic_buffer + 1.0);
                let motion = k.checked_sub(1).map_or(0.0, |before| {
                    let moved = (outline.center - out[before].places[i].outline.center).length();
                    moved.max(pose.speed.abs() * (sample.time - samples[before].time))
                });
                Place {
                    pose,
                    outline,
                    hard,
                    soft,
                    reach: self.car.half.x + self.car.half.y + widest,
                    motion,
                    scale: (s.traffic_buffer + 0.5 * (lateral + along)).max(0.5),
                }
            };
            let places = self.others.iter().enumerate().map(place).collect();
            out.push(Slice { discount: exp(-sample.time / RISK_DECAY), places });
        }
        out
    }

    /// Clips corners between forecasts. For coarse, fast crossings also tests the closest approach, which five uniform
    /// probes can miss.
    fn gap_between(&self, i: usize, step: &Step, slices: &[Slice], k: usize, mut gap: f32) -> f32 {
        let other = &self.others[i];
        let relative =
            |k: usize, at: &Placement| slices[k].places[i].pose.position.xy() - self.origin.xy() - at.position;
        let before = relative(k - 1, &step.from);
        let change = relative(k, &step.at) - before;
        let turn = wrap_angle(step.at.heading - step.from.heading);
        let mut probe = |t: f32| {
            let then = other.actor.at(step.before.time + t * (step.now.time - step.before.time));
            let position = step.from.position + (step.at.position - step.from.position) * t;
            let us = Footprint::new(&self.car, position, step.from.heading + t * turn, step.at.z);
            let them = Footprint::new(&other.part, then.position.xy() - self.origin.xy(), then.heading, 0.0);
            gap = gap.min(us.gap(&them));
        };
        for j in 1..6 {
            probe(j as f32 / 6.0);
        }
        let square = change.dot(change);
        if square > 36.0 {
            let t = -before.dot(change) / square;
            if t > 0.0 && t < 1.0 {
                probe(t);
            }
        }
        gap
    }

    /// The soft cost of being close to traffic at one moment.
    fn check_traffic(
        &self, slices: &[Slice], k: usize, step: &Step, height: f32, contacts: &mut [Contact], report: &mut Report,
    ) -> f32 {
        let slice = &slices[k];
        let mut risk = 0.0_f32;
        for (i, (other, contact)) in self.others.iter().zip(contacts).enumerate() {
            let place = &slice.places[i];
            let height = if other.actor.person { step.now.position.z } else { height };
            let mut gaps = match place.encounter(step, height) {
                Encounter::Near(gaps) => gaps,
                Encounter::Apart => {
                    contact.allowed = other.margin;
                    continue;
                }
                Encounter::OtherDeck => continue,
            };
            if k == 0 {
                contact.allowed = allowed_gap(gaps.plain, other.margin);
                contact.initial = gaps.plain.min(0.0);
            } else {
                if gaps.plain > 0.0 && gaps.plain < step.travel + place.motion {
                    gaps.plain = self.gap_between(i, step, slices, k, gaps.plain);
                }
                report.traffic_gap = report.traffic_gap.min(gaps.plain);
                report.spread_gap = report.spread_gap.min(gaps.hard);
                let moving = step.now.speed.abs() > 0.35 || place.pose.speed.abs() > 0.35;
                let doubtful = contact.allowed >= other.margin
                    && !other.parked
                    && other.margin >= 0.0
                    && moving
                    && gaps.hard < other.margin * 0.5;
                if gaps.plain < contact.allowed || doubtful {
                    if other.hard {
                        report.violations |= violation::DYNAMIC;
                    }
                    if report.traffic_hit.is_none() {
                        report.traffic_hit = Some(step.now.time);
                        report.hit_handle = other.actor.handle;
                        report.hit_person = other.actor.person;
                    }
                }
                if gaps.plain >= other.margin {
                    contact.allowed = other.margin;
                }
            }
            if gaps.soft < 0.0 {
                let penalty = (-gaps.soft / place.scale).min(3.0);
                risk = risk.max(penalty * penalty);
            }
            if k > 0 && gaps.plain < contact.initial - if contact.initial < 0.0 { 0.02 } else { 0.0 } {
                let closing = step.car.forward * step.now.speed - place.outline.forward * place.pose.speed;
                let depth = 1.0 + (-gaps.plain).min(1.0);
                let cost = slice.discount * depth * (0.5 + closing.length() / 15.0);
                contact.cost = Some(contact.cost.map_or(cost, |worst| worst.max(cost)));
            }
        }
        slice.discount * risk
    }

    fn evaluate(&self, trajectory: Trajectory, slices: &[Slice], boxes: &[Footprint]) -> (Candidate, Choice) {
        let s = self.settings;
        let mut report = Report::default();
        let mut score = Score::default();
        let samples = &trajectory.samples;
        let mut nearby = nearby(boxes, &trajectory, self);
        let mut contacts: Vec<_> =
            self.others.iter().map(|other| Contact { allowed: other.margin, initial: 0.0, cost: None }).collect();
        let mut height = self.height;
        let mut risk = 0.0;
        if !nearby.is_empty() || !self.others.is_empty() {
            for (k, sample) in samples.iter().enumerate() {
                let step = Step::new(samples, k, &self.car, self.origin);
                if k > 0 {
                    check_scenery(&mut nearby, &step, &self.car, s, &mut report);
                }
                if !self.others.is_empty() {
                    let z = if height.trusted {
                        self.elevation.advance(&mut height, sample.position)
                    } else {
                        sample.position.z
                    };
                    risk += self.check_traffic(slices, k, &step, z, &mut contacts, &mut report);
                }
            }
        }
        if report.static_gap < s.static_buffer {
            let share = (s.static_buffer - report.static_gap.max(0.0)) / s.static_buffer.max(0.1);
            score.scenery = s.static_weight * (share * share);
        }
        let mut contact = 0.0;
        for (other, cost) in self.others.iter().zip(&contacts).filter_map(|(other, c)| Some((other, c.cost?))) {
            contact += cost;
            if other.actor.person && !other.actor.player {
                report.people_hit += 1;
            } else {
                report.blocked = true;
            }
        }
        score.traffic = s.traffic_weight * (risk * (1.0 / samples.len() as f32) + s.contact_penalty * contact);
        let rank = score::finish(&trajectory, &self.guide, self.origin.xy(), s, &mut report, &mut score);
        if !score.total.is_finite() {
            report.violations |= violation::EMPTY;
        }
        let brakes = trajectory.profile == Profile::EmergencyStop;
        let choice = Choice {
            rank,
            violations: report.violations,
            cost: score.total,
            gap: report.static_gap.min(report.traffic_gap),
            time: trajectory.end().time.min(report.first_hit()),
            brakes,
            holds: brakes && samples[0].speed == 0.0,
        };
        (Candidate { trajectory, report, score }, choice)
    }
}

/// What decides between two candidates.
#[derive(Clone, Copy, Debug, Default)]
pub struct Choice {
    pub rank: u32,
    pub violations: u32,
    pub cost: f32,
    pub gap: f32,
    pub time: f32,
    pub brakes: bool,
    pub holds: bool,
}

/// The first of the lowest rank and cost. If nothing passes, a fallback that is only shown: hold first, then physical
/// separation, then time to collision.
pub fn select(choices: &[Choice]) -> Option<usize> {
    // Hitting someone is only better than standing still if there is no way round, so then standing competes again.
    let person = choices.iter().any(|c| c.violations == 0 && c.rank == 1);
    let mut best: Option<(usize, u32, f32)> = None;
    for (i, c) in choices.iter().enumerate().filter(|(_, c)| c.violations == 0) {
        let rank = if c.rank == 2 && !person { 0 } else { c.rank };
        if best.is_none_or(|(_, lowest, cost)| rank < lowest || (rank == lowest && c.cost < cost)) {
            best = Some((i, rank, c.cost));
        }
    }
    if best.is_none() {
        for (i, c) in choices.iter().enumerate().filter(|(_, c)| c.violations & violation::EMPTY == 0) {
            let apart = c.gap >= 0.0 && c.violations & violation::STATIC == 0;
            let level = 2 * u32::from(c.holds) + u32::from(apart);
            let brakes = f32::from(u8::from(c.brakes));
            let merit = 10.0 * c.time + 2.0 * c.gap.clamp(-5.0, 5.0) + 0.5 * brakes - 0.05 * c.cost;
            if best.is_none_or(|(_, highest, most)| level > highest || (level == highest && merit > most)) {
                best = Some((i, level, merit));
            }
        }
    }
    best.map(|(i, ..)| i)
}

pub fn evaluate(world: &World, actors: &[Actor], trajectories: Vec<Trajectory>, settings: &Settings) -> Plan {
    let s = settings;
    let mut plan = Plan::brake(world);
    let origin = world.ego.position();
    let car = world.ego.part();
    let range = (s.desired_speed * s.horizon + 20.0).max(55.0);
    let wants_lane = s.progress_weight != 0.0 || s.lane_weight != 0.0 || s.oncoming_weight != 0.0;
    let guided = wants_lane || trajectories.iter().any(|t| t.profile == Profile::PreviousTail);
    let others: Vec<_> = actors
        .iter()
        .map(|actor| {
            let parked = actor.flags.parked && s.reject_parked_hits;
            let (margin, spread) = if actor.person {
                (s.person_margin, s.hard_spread * s.hard_person_spread)
            } else {
                (s.vehicle_margin, s.hard_spread)
            };
            let people = s.reject_people_hits && (actor.person || actor.player);
            let hard = s.reject_forecast_hits || people || parked;
            Other { actor, part: actor.bounds.part(), margin, spread, hard, parked }
        })
        .collect();
    let elevation = Elevation::new(&world.road);
    let evaluator = Evaluator {
        settings,
        origin,
        car,
        height: if others.is_empty() { Track::default() } else { elevation.ego(origin) },
        others,
        elevation,
        guide: if guided { Guide::new(&world.road, origin, range + 30.0) } else { Guide::none() },
    };
    // Broken trajectories keep their place, without samples.
    let valid: Vec<_> = trajectories
        .into_iter()
        .map(|t| if is_valid(&t) { t } else { Trajectory { samples: Vec::new(), ..t } })
        .collect();
    let boxes = static_boxes(world, range, &valid, &car, s.static_buffer.max(s.static_margin), s.climb);
    let mut choices = Vec::with_capacity(valid.len());
    plan.candidates.reserve(valid.len());
    // Trajectories on the same clock share their forecast. Tails and crawls can have another one.
    let same_clock = |a: &Trajectory, b: &Trajectory| {
        a.samples.is_empty() == b.samples.is_empty()
            && a.samples.len() == b.samples.len()
            && a.samples.iter().zip(&b.samples).all(|(a, b)| a.time == b.time)
    };
    let grain = if evaluator.others.is_empty() && boxes.is_empty() { 32 } else { 6 };
    for group in valid.chunk_by(same_clock) {
        if group[0].samples.is_empty() {
            let report = Report { violations: violation::EMPTY, ..Report::default() };
            let empty =
                |t: &Trajectory| Candidate { trajectory: t.clone(), report: report.clone(), ..Candidate::default() };
            plan.candidates.extend(group.iter().map(empty));
            choices.extend(group.iter().map(|_| Choice { rank: 3, violations: violation::EMPTY, ..Choice::default() }));
            continue;
        }
        let slices = evaluator.slices(&group[0].samples);
        let results = pool::map(group.len(), grain, |i| evaluator.evaluate(group[i].clone(), &slices, &boxes));
        for (candidate, choice) in results {
            plan.candidates.push(candidate);
            choices.push(choice);
        }
    }
    plan.selected = select(&choices);
    plan
}
