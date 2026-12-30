//! Open loop: what the planner decides at each recorded pose. ride_trajectories.py
use crate::Result;
use crate::config::{model, schedule};
use crate::packet::{Reader, Writer};
use self_driving::app::driver::Driver;
use self_driving::entities::trajectory::Sample;
use self_driving::entities::trajectory::plan::Candidate;

fn candidate(out: &mut Writer, c: &Candidate) {
    let (t, r, s) = (&c.trajectory, &c.report, &c.score);
    out.int(t.id.family as i32);
    out.int(t.id.variant);
    out.byte(t.profile as u8);
    out.floats(&[t.offset, t.target_speed, t.tracking_error]);
    out.count(t.skidding_steps as usize);
    out.count(r.violations as usize);
    out.floats(&[r.static_gap, r.traffic_gap, r.spread_gap]);
    out.floats(&[r.static_hit, r.traffic_hit].map(|time| time.unwrap_or(-1.0)));
    out.int(r.hit_handle);
    out.flag(r.hit_person);
    out.floats(&[r.brake_margin, s.progress, s.speed, s.lane, s.comfort, s.scenery, s.traffic, s.total]);
    out.count(t.samples.len());
    for &Sample { time, position, heading, speed, accel, curvature, steer, gas, brake, distance } in &t.samples {
        out.floats(&[time]);
        out.vec3(position);
        out.floats(&[heading, speed, accel, curvature, steer, gas, brake, distance]);
    }
}

pub fn answer(r: &mut Reader) -> Result<Writer> {
    r.version(4)?;
    let model = model(r.byte()?)?;
    let desired_speed = r.float()?; // zero keeps the shipped speed
    let keep_plan = r.flag()?;
    let stride = r.count()?.max(1) as usize;
    let frames = r.count()? as usize;
    let mut schedule = schedule(r, model)?;
    for change in &mut schedule {
        if desired_speed > 0.0 {
            change.settings.driving.desired_speed = desired_speed;
        }
        change.settings.replan_interval = 0;
    }
    let mut driver = Driver::default();
    let mut out = Writer::default();
    for i in 0..frames {
        let settings = &schedule[schedule.partition_point(|change| change.from <= i) - 1].settings;
        let world = r.world()?;
        let (frame, ms, ego, route) = (world.frame, world.ms, world.ego.clone(), world.road.revision);
        driver.step(&ego, |_| world, route, settings, ms, !keep_plan);
        // Only limits the output. Skipping observations would change the driver's state.
        let Some(planned) = driver.planned.as_ref().filter(|_| i % stride == 0) else { continue };
        let plan = &planned.plan;
        out.count(frame as usize);
        out.floats(&[driver.timing.forecast, driver.timing.plan]);
        out.byte(driver.supervisor.mode() as u8);
        out.byte(plan.best().map_or(2, |c| u8::from(!c.report.is_feasible())));
        out.int(plan.selected.map_or(-1, |i| i as i32));
        out.count(plan.candidates.len());
        plan.candidates.iter().for_each(|c| candidate(&mut out, c));
    }
    Ok(out)
}
