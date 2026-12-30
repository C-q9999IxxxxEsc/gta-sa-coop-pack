use crate::entities::world::World;
use crate::shared::math::{Vec2, cos};
use alloc::collections::BTreeMap;
use alloc::collections::btree_map::Entry;

struct Stay {
    anchor: Vec2,
    since: u32,
    seen: u32,
}

/// Remembers how long each vehicle has stood.
#[derive(Default)]
pub struct Tracker {
    stays: BTreeMap<i32, Stay>,
}

impl Tracker {
    /// Tag the snapshot before prediction and path generation.
    pub fn observe(&mut self, world: &mut World) {
        let now = world.ms;
        let heading = world.ego.motion.pose.heading;
        for car in &mut world.vehicles {
            let anchor = car.position().xy();
            let start = Stay { anchor, since: now, seen: now };
            let stay = match self.stays.entry(car.handle) {
                Entry::Vacant(entry) => entry.insert(start),
                Entry::Occupied(entry) => {
                    let stay = entry.into_mut();
                    if now < stay.seen || (anchor - stay.anchor).length() > 0.5 {
                        *stay = start;
                    }
                    stay
                }
            };
            stay.seen = now;
            // Traffic facing our way is probably queueing, so give it longer to move off.
            let patience = if cos(car.motion.pose.heading - heading) > 0.7 { 5000 } else { 1500 };
            car.standing = if car.has_driver { now - stay.since > patience } else { car.motion.speed() < 0.25 };
        }
        self.stays.retain(|_, stay| stay.seen == now);
    }
}
