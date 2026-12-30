//! Scenery the car has seen, kept after it leaves the 60 m view. A way out of a dead end is often longer.
use super::Object;
use crate::entities::world::World;
use crate::shared::math::{Vec2, Vec3, vec2};
use alloc::collections::{BTreeMap, BTreeSet};
use alloc::vec;
use alloc::vec::Vec;

const KEEP: f32 = 100.0;

/// The model and its exact position.
type Key = (i32, [u32; 3]);

fn key(model: i32, position: Vec3) -> Key {
    (model, [position.x, position.y, position.z].map(f32::to_bits))
}

pub struct Entry {
    pub object: Object,
    /// Of its parts, in world coordinates.
    pub center: Vec2,
    pub radius: f32,
    /// Parts whose sides were looked up.
    pub measured: Vec<bool>,
}

#[derive(Default)]
pub struct SceneryMemory {
    entries: BTreeMap<Key, Entry>,
    trail: Vec<Vec3>,
}

impl SceneryMemory {
    pub fn get(&self, model: i32, position: Vec3) -> Option<&Entry> {
        self.entries.get(&key(model, position))
    }

    pub fn get_mut(&mut self, object: &Object) -> Option<&mut Entry> {
        self.entries.get_mut(&key(object.model, object.pose.position))
    }

    /// Where the car has been, every 2 m: the ground there was good enough to drive on.
    pub fn trail(&self) -> &[Vec3] {
        &self.trail
    }

    pub fn objects(&self) -> impl ExactSizeIterator<Item = &Object> {
        self.entries.values().map(|entry| &entry.object)
    }

    pub fn observe(&mut self, world: &World) {
        let ego = world.ego.position();
        self.trail.retain(|p| (p.xy() - ego.xy()).norm() <= KEEP);
        if self.trail.last().is_none_or(|last| (last.xy() - ego.xy()).norm() > 2.0) {
            self.trail.push(ego);
        }
        if self.trail.len() > 400 {
            self.trail.remove(0);
        }
        let mut seen = BTreeSet::new();
        for object in &world.objects {
            let Some(parts) = &object.parts else { continue };
            let key = key(object.model, object.pose.position);
            seen.insert(key);
            if let Some(entry) = self.entries.get_mut(&key).filter(|entry| entry.measured.len() == parts.len()) {
                entry.object.clone_from(object);
                continue;
            }
            let start = (vec2(1e9, 1e9), vec2(-1e9, -1e9));
            let (lo, hi) = if parts.is_empty() {
                (object.pose.position.xy(), object.pose.position.xy())
            } else {
                parts.iter().fold(start, |(lo, hi), part| {
                    let solid = part.upright(&object.pose, Vec3::default());
                    let r = solid.half.norm();
                    (lo.min(solid.center - vec2(r, r)), hi.max(solid.center + vec2(r, r)))
                })
            };
            let measured = vec![false; parts.len()];
            let (center, radius) = ((lo + hi) * 0.5, (hi - lo).norm() * 0.5);
            self.entries.insert(key, Entry { object: object.clone(), center, radius, measured });
        }
        // Anything missing well inside the view has moved, broken or been switched off.
        let view = if world.coverage.objects_full { 0.0 } else { world.coverage.objects - 10.0 };
        self.entries.retain(|key, entry| {
            let away = (entry.center - ego.xy()).norm();
            let gone = !seen.contains(key)
                && away + entry.radius < view
                && (entry.object.pose.position.z - ego.z).abs() < view;
            !gone && away - entry.radius <= KEEP
        });
    }
}
