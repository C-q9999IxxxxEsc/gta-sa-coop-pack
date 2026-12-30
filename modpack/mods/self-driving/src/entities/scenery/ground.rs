//! Looks up how high walls and curbs stand above the ground beside them. ride_ground.py in the co-op pack does the same
//! for old recordings.
use super::memory::SceneryMemory;
use super::{ObjectKind, Part, STEP, Sides};
use crate::entities::vehicle::Pose;
use crate::entities::world::World;
use crate::shared::math::{Vec2, Vec3};
use crate::shared::stopwatch::Stopwatch;
use alloc::vec::Vec;

const RANGE: f32 = 60.0;
const PARTS_PER_REPLAN: usize = 60;
/// Microseconds. Six lookups take about 100.
const TIME_PER_REPLAN: f32 = 1000.0;

/// The highest surface below a point, or None if there is none.
pub type Ground<'a> = dyn FnMut(Vec3) -> Option<f32> + 'a;

pub fn measure_sides(part: &Part, pose: &Pose, ground: &mut Ground) -> Option<Sides> {
    let solid = part.upright(pose, Vec3::default());
    let mut sides = Sides { low: 0.0, high: 1e6 };
    let mut look = |out: Vec2, depth: f32, along: Vec2, half: f32| -> Option<()> {
        let spots: &[f32] = if half < 0.5 { &[0.0] } else { &[0.0, -0.7, 0.7] };
        let mut found: Vec<f32> = spots
            .iter()
            .filter_map(|at| {
                let p = solid.center + out * (depth + 0.2) + along * (at * half);
                ground(p.at_height(solid.top + STEP)).map(|z| (solid.top - z).max(0.0))
            })
            .collect();
        found.sort_by(f32::total_cmp);
        // A short piece on a steep street is as high as at its upper end. A long wall can run on under a road.
        let height = *found.get(if half < 1.5 { 0 } else { found.len() / 2 })?;
        sides = Sides { low: sides.low.max(height), high: sides.high.min(height) };
        Some(())
    };
    let half = solid.half;
    let wide = half.x.min(half.y) > 0.3; // not a face: a car can come from any side
    if wide || half.x < half.y {
        look(solid.right, half.x, solid.forward, half.y)?;
        look(-solid.right, half.x, solid.forward, half.y)?;
    }
    if wide || half.x >= half.y {
        look(solid.forward, half.y, solid.right, half.x)?;
        look(-solid.forward, half.y, solid.right, half.x)?;
    }
    Some(sides)
}

/// Measure a few parts per replan, first where the car will be soon. Loose objects can move, so they keep the rule for
/// unmeasured parts.
pub fn measure(world: &mut World, scenery: &mut SceneryMemory, ground: &mut Ground) {
    let ego = world.ego.position();
    let ahead = world.ego.motion.velocity.xy();
    let mut jobs = Vec::new();
    for (index, object) in world.objects.iter().enumerate() {
        let Some(parts) = object.parts.as_ref().filter(|_| object.kind == ObjectKind::Building) else { continue };
        // New ones wait for the next replan.
        let Some(entry) = scenery.get(object.model, object.pose.position) else { continue };
        if entry.measured.len() != parts.len() {
            continue;
        }
        for (i, part) in parts.iter().enumerate().filter(|&(i, _)| !entry.measured[i]) {
            let solid = part.upright(&object.pose, ego);
            let size = solid.half.length();
            let away = solid.center.length() - size;
            // Leave out roofs and foundations that no street within reach can touch.
            let rise = 3.0 + 0.3 * away.max(0.0);
            if away < RANGE && solid.bottom < rise && solid.top > -rise {
                jobs.push(((solid.center - ahead).length() - size, index, i));
            }
        }
    }
    jobs.sort_by(|a, b| a.0.total_cmp(&b.0));
    let start = Stopwatch::start();
    for &(_, index, i) in jobs.iter().take(PARTS_PER_REPLAN) {
        if start.elapsed() >= TIME_PER_REPLAN {
            break;
        }
        let object = &mut world.objects[index];
        let Some(entry) = scenery.get_mut(object) else { continue };
        entry.measured[i] = true;
        if let Some(part) = object.parts.as_mut().and_then(|parts| parts.get_mut(i)) {
            part.sides = measure_sides(part, &object.pose, ground).or(part.sides);
        }
    }
}
