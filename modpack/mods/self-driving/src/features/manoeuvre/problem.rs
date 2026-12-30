//! What a search needs to know about the world.
use super::search::{Gear, Goal, Problem, REACH};
use crate::entities::scenery::footprint::{FALSE_OVERLAP, Footprint};
use crate::entities::scenery::memory::SceneryMemory;
use crate::entities::scenery::{BOX_BELOW_ROAD, CLIMB, Object, Part, STEP, STEP_HEIGHT};
use crate::entities::vehicle::physics::Physics;
use crate::entities::world::World;
use crate::shared::math::{Float, Vec2, Vec3, double, heading_dir, vec3};
use alloc::vec::Vec;

const CREEP_SPEED: f32 = 3.0;
const CREEP_BRAKE: f32 = 2.0;
/// What a metre less of the route is worth.
const ROUTE_SPEED: f32 = 12.0;

/// Height of the ground, from where the car has been, the route and the car's own plane.
struct Ground<'a> {
    world: &'a World,
    scenery: &'a SceneryMemory,
    /// The car's origin above it.
    below: f32,
}

impl Ground<'_> {
    fn at(&self, p: Vec2) -> f32 {
        let pose = &self.world.ego.motion.pose;
        let d = p - pose.position.xy();
        let pitch = pose.forward.z;
        let flat = (1.0 - pitch * pitch).max(0.01).sqrt();
        let ahead = d.dot(heading_dir(pose.heading)).clamp(-15.0, 15.0);
        let own = ((d.length() - 10.0).max(0.0), pose.position.z - self.below + ahead * pitch / flat);
        let trail = self.scenery.trail().iter().map(|at| ((p - at.xy()).length(), at.z - self.below));
        let route = self.world.road.nodes.windows(2).map(|pair| {
            let (a, b) = (pair[0].position, pair[1].position);
            let along = b.xy() - a.xy();
            let t = ((p - a.xy()).dot(along) / along.dot(along).max(0.01)).clamp(0.0, 1.0);
            ((p - a.xy() - along * t).length(), a.z + t * (b.z - a.z))
        });
        trail.chain(route).fold(own, |best, other| if other.0 < best.0 { other } else { best }).1
    }
}

/// Whether a car on the ground beside the part runs into it. A step counts from both sides: the car must not drop off
/// it.
fn blocks(part: &Part, bottom: f32, top: f32, ground: f32) -> bool {
    match part.sides {
        Some(s) if s.low <= STEP => false,
        Some(s) => (top - s.low - ground).abs().min((top - s.high - ground).abs()) < 2.5,
        None => top > ground + STEP_HEIGHT && bottom < ground + 1.7,
    }
}

impl Problem {
    pub fn new(world: &World, scenery: &SceneryMemory, physics: &Physics, blocked: Option<Gear>) -> Problem {
        let pose = &world.ego.motion.pose;
        let origin = pose.position.xy();
        let car = world.ego.part();
        let outline = Footprint::new(&car, Vec2::ZERO, pose.heading, 0.0);
        let ground = Ground { world, scenery, below: car.half.z - car.center.z - BOX_BELOW_ROAD };
        let (mut solids, mut steps) = (Vec::new(), Vec::new());
        let mut add = |object: &Object| {
            if object.speed() > 0.25 {
                return;
            }
            for part in object.solids() {
                let solid = part.upright(&object.pose, origin.at_height(0.0));
                let size = solid.half.length();
                if solid.center.length() > REACH + 5.0 + size {
                    continue;
                }
                // A long wall can be at another height where it is nearest to the car.
                let beside = |axis: Vec2, half: f32| axis * (-solid.center.dot(axis)).clamp(-half, half);
                let nearest = solid.center + beside(solid.right, solid.half.x) + beside(solid.forward, solid.half.y);
                let blocks = |p: Vec2| blocks(&part, solid.bottom, solid.top, ground.at(origin + p));
                if !blocks(nearest) && (size < 3.0 || !blocks(solid.center)) {
                    continue;
                }
                // Solid if it is not known to be a step.
                let is_step = part.sides.is_some_and(|s| s.low <= CLIMB);
                let solid = Footprint::of(solid, solid.top);
                if outline.gap(&solid) >= FALSE_OVERLAP {
                    if is_step { &mut steps } else { &mut solids }.push(solid);
                }
            }
        };
        world.objects.iter().for_each(&mut add);
        let is_seen = |object: &Object| {
            world.objects.iter().any(|o| o.model == object.model && o.pose.position == object.pose.position)
        };
        scenery.objects().filter(|object| !is_seen(object)).for_each(&mut add);

        // Someone standing or creeping up now can still be there when the car comes by. Whoever drives is left to the
        // checks on the way.
        let near = |at: Vec3| (at.z - pose.position.z).abs() <= 3.0;
        for other in world.vehicles.iter().filter(|v| near(v.position())) {
            let speed = other.motion.speed();
            if speed > CREEP_SPEED {
                continue;
            }
            let mut solid =
                Footprint::new(&other.part(), other.position().xy() - origin, other.motion.pose.heading, 0.0);
            let stops_in = 0.5 * speed * speed / CREEP_BRAKE;
            solid.center = solid.center + solid.forward * (0.5 * stops_in);
            solid.half.y += 0.5 * stops_in;
            if speed < 0.5 || outline.gap(&solid) > 0.0 {
                solids.push(solid);
            }
        }
        for person in world.pedestrians.iter().filter(|p| near(p.motion.pose.position) && p.motion.speed() <= 0.3) {
            let at = &person.motion.pose;
            let part = Part { half: vec3(0.6, 0.6, 1.0), ..Part::default() };
            let solid = Footprint::new(&part, at.position.xy() - origin, at.heading, 0.0);
            if outline.gap(&solid) > 0.0 {
                solids.push(solid);
            }
        }
        Problem {
            heading: pose.heading,
            car,
            rear_axle: physics.rear_axle as f32,
            // Keep some lock to correct with.
            max_curvature: (double::tan(0.92 * physics.steering_lock) / physics.wheelbase) as f32,
            solids,
            steps,
            goals: goals(world),
            blocked,
        }
    }
}

/// The lanes of the route ahead.
fn goals(world: &World) -> Vec<Goal> {
    let car = world.ego.position();
    let mut out: Vec<Goal> = Vec::new();
    let (mut station, mut end) = (0.0, 0.0);
    for (i, pair) in world.road.nodes.windows(2).enumerate() {
        if station >= REACH + 60.0 {
            break;
        }
        let (a, b) = (pair[0].position, pair[1].position);
        let along = b.xy() - a.xy();
        let length = along.length();
        if length < 0.1 {
            continue;
        }
        let axis = along * (1.0 / length);
        // The snapshot's route starts with the part beside the car. The way out may join it a little earlier.
        let before = if i == 0 { 15.0 } else { 0.0 };
        let is_level = (a.z - car.z).abs().min((b.z - car.z).abs()) < 8.0;
        // A link against a one-way road has no lanes, so nothing may end there.
        for lane in pair[0].lanes.iter().flatten().filter(|lane| is_level && !lane.oncoming) {
            end = station + length;
            out.push(Goal {
                start: a.xy() - car.xy() + axis.right() * lane.offset - axis * before,
                axis,
                length: length + before,
                cost: before - station,
                seconds: (length + before) / ROUTE_SPEED,
            });
        }
        station += length;
    }
    for goal in &mut out {
        goal.cost = (end + goal.cost) / ROUTE_SPEED;
    }
    out
}
