//! Forecasts for every snapshot, to compare with what happened. ride_predict.py
use crate::Result;
use crate::config::model;
use crate::packet::{Reader, Writer};
use self_driving::entities::traffic::forecast::{Flags, Settings, forecast};
use self_driving::entities::world::World;
use std::time::Instant;

const HISTORY: usize = 5;

/// With the bits of recorded rides.
fn bits(flags: Flags) -> u8 {
    let Flags { parked, queued, turning, used_history } = flags;
    u8::from(parked) | u8::from(queued) << 1 | u8::from(turning) << 4 | u8::from(used_history) << 7
}

pub fn answer(r: &mut Reader) -> Result<Writer> {
    r.version(3)?;
    let models = (0..r.byte()?).map(|_| model(r.byte()?)).collect::<Result<Vec<_>>>()?;
    let settings = Settings { horizon: r.float()?, step: r.float()?, range: r.float()?, ..Settings::default() };
    let stride = r.count()?.max(1);
    let mut history: Vec<World> = Vec::new();
    let mut out = Writer::default();
    for i in 0..r.count()? {
        let world = r.actors()?;
        if i % stride == 0 {
            out.count(world.frame as usize);
            for &model in &models {
                let start = Instant::now();
                let actors = forecast(&world, &history, &Settings { model, ..settings });
                out.floats(&[start.elapsed().as_secs_f32() * 1e6]);
                out.count(actors.len());
                for actor in &actors {
                    out.flag(actor.person);
                    out.int(actor.handle);
                    out.int(actor.model);
                    out.byte(1);
                    out.floats(&[1.0]);
                    out.byte(bits(actor.flags));
                    out.count(actor.poses.len());
                    for p in &actor.poses {
                        out.floats(&[p.time]);
                        out.vec3(p.position);
                        out.floats(&[p.heading, p.speed, p.along, p.across, p.angle]);
                    }
                }
            }
        }
        if history.len() == HISTORY {
            history.remove(0);
        }
        history.push(world);
    }
    Ok(out)
}
