use crate::entities::surroundings::Senses;
use crate::features::push::Push;
use crate::shared::math::Vec2;

// Milliseconds.
const TOUCHING_JAM: u32 = 3000;
const JAM: u32 = 10000;
const LEG_TIME: u32 = 4000;

const LEGS: u32 = 4;
const LEG: f32 = 1.5;
const TOUCHING: f32 = 0.3;

/// Time spent within 3 m of one spot, and the push that ends it.
#[derive(Default)]
pub struct Jam {
    spot: Option<(Vec2, u32)>,
    pub push: Option<Push>,
}

impl Jam {
    /// Stop pushing and wait again.
    pub fn give_up(&mut self, ms: u32) {
        self.push = None;
        if let Some((_, since)) = &mut self.spot {
            *since = ms;
        }
    }

    /// `searching` is set during a manoeuvre, `hopeless` after one that found no way.
    pub fn watch(&mut self, senses: &Senses, ms: u32, searching: Option<bool>, may_push: bool, hopeless: bool) {
        let at = senses.position;
        let here = self.spot.filter(|(spot, _)| searching.is_none() && (at - *spot).length() <= 3.0);
        let Some((_, since)) = here else {
            // A search that finds nothing must not start the wait again.
            if searching != Some(true) || self.spot.is_none() {
                self.spot = Some((at, ms));
                self.push = None;
            }
            return;
        };
        let touching = senses.vehicle_gap < TOUCHING;
        if let Some(push) = self.push {
            let moved = (at - push.start).length() > LEG;
            if !moved && ms - push.since < LEG_TIME {
                return;
            }
            if (moved && !touching) || push.legs + 1 >= LEGS {
                self.give_up(ms);
            } else {
                self.push = Some(push.next(ms, at));
            }
        } else if may_push && ((touching && ms - since >= TOUCHING_JAM) || (hopeless && ms - since >= JAM)) {
            // Cars that box this one in without touching it are mostly queueing, so they get time to leave.
            self.push = Some(Push::new(ms, at));
        }
    }
}
