//! Planner settings by the names that recorded rides and `ride_tune` use. ride_planner.py reads this table too.
use crate::Result;
use crate::packet::Reader;
use self_driving::app::settings::{Settings, Tunables};
use self_driving::entities::traffic::forecast::Model;

enum Field {
    Number(fn(&mut Settings) -> &mut f32),
    Flag(fn(&mut Settings) -> &mut bool),
}
use Field::{Flag, Number};

#[rustfmt::skip]
const FIELDS: &[(&str, Field)] = &[
    ("path.previewSeconds", Number(|s| &mut s.paths.preview)),
    ("path.minPreviewM", Number(|s| &mut s.paths.min_preview)),
    ("path.maxPreviewM", Number(|s| &mut s.paths.max_preview)),
    ("path.localPreviewM", Number(|s| &mut s.paths.local_preview)),
    ("path.spacingM", Number(|s| &mut s.paths.spacing)),
    ("path.steerRateRadS", Number(|s| &mut s.paths.steer_rate)),
    ("path.clearanceM", Number(|s| &mut s.paths.clearance)),
    ("path.roadsideM", Number(|s| &mut s.paths.roadside)),
    ("path.roadsideCandidateOffsetM", Number(|s| &mut s.paths.roadside_offset)),
    ("prediction.horizonSec", Number(|s| &mut s.forecast.horizon)),
    ("prediction.dtSec", Number(|s| &mut s.forecast.step)),
    ("prediction.maxRangeM", Number(|s| &mut s.forecast.range)),
    ("trajectory.horizonSec", Number(|s| &mut s.driving.horizon)),
    ("trajectory.dtSec", Number(|s| &mut s.driving.step)),
    ("trajectory.desiredSpeedMps", Number(|s| &mut s.driving.desired_speed)),
    ("trajectory.corneringGrip", Number(|s| &mut s.driving.cornering_grip)),
    ("trajectory.comfortBrakeMps2", Number(|s| &mut s.driving.comfort_brake)),
    ("trajectory.cornerBrakeMps2", Number(|s| &mut s.driving.corner_brake)),
    ("trajectory.emergencyBrakeMps2", Number(|s| &mut s.driving.emergency_brake)),
    ("trajectory.maxAccelMps2", Number(|s| &mut s.driving.max_accel)),
    ("trajectory.steerRateRadS", Number(|s| &mut s.driving.steer_rate)),
    ("trajectory.followStandstillGapM", Number(|s| &mut s.driving.follow_gap)),
    ("trajectory.hardStaticMarginM", Number(|s| &mut s.driving.static_margin)),
    ("trajectory.stepM", Number(|s| &mut s.driving.climb)),
    ("trajectory.hardVehicleMarginM", Number(|s| &mut s.driving.vehicle_margin)),
    ("trajectory.hardPedMarginM", Number(|s| &mut s.driving.person_margin)),
    ("trajectory.hardUncSigmaScale", Number(|s| &mut s.driving.hard_spread)),
    ("trajectory.hardPedUncertaintyScale", Number(|s| &mut s.driving.hard_person_spread)),
    ("trajectory.maxTrackingErrorM", Number(|s| &mut s.driving.max_tracking_error)),
    ("trajectory.hardPredictedCollisions", Flag(|s| &mut s.driving.reject_forecast_hits)),
    ("trajectory.hardParkedVehicles", Flag(|s| &mut s.driving.reject_parked_hits)),
    ("trajectory.hardPeople", Flag(|s| &mut s.driving.reject_people_hits)),
    ("trajectory.hardStaticObstacles", Flag(|s| &mut s.driving.reject_scenery_hits)),
    ("trajectory.hardTrackingCutoff", Flag(|s| &mut s.driving.reject_tracking_error)),
    ("trajectory.reverseOnStaticStall", Flag(|s| &mut s.driving.allow_reverse)),
    ("trajectory.softStaticBufferM", Number(|s| &mut s.driving.static_buffer)),
    ("trajectory.softDynamicBufferM", Number(|s| &mut s.driving.traffic_buffer)),
    ("trajectory.wProgress", Number(|s| &mut s.driving.progress_weight)),
    ("trajectory.wSpeed", Number(|s| &mut s.driving.speed_weight)),
    ("trajectory.wStuck", Number(|s| &mut s.driving.stuck_weight)),
    ("trajectory.wLane", Number(|s| &mut s.driving.lane_weight)),
    ("trajectory.wOpposingLane", Number(|s| &mut s.driving.oncoming_weight)),
    ("trajectory.wComfort", Number(|s| &mut s.driving.comfort_weight)),
    ("trajectory.wTracking", Number(|s| &mut s.driving.tracking_weight)),
    ("trajectory.wSkid", Number(|s| &mut s.driving.skid_weight)),
    ("trajectory.wStaticBuffer", Number(|s| &mut s.driving.static_weight)),
    ("trajectory.wDynamicRisk", Number(|s| &mut s.driving.traffic_weight)),
    ("trajectory.previousTailPenalty", Number(|s| &mut s.driving.tail_penalty)),
    ("trajectory.dynamicContactPenalty", Number(|s| &mut s.driving.contact_penalty)),
    ("follow.crossTrackGain", Number(|s| &mut s.follow.cross_track_gain)),
    ("follow.headingGain", Number(|s| &mut s.follow.heading_gain)),
    ("follow.steerRateRadS", Number(|s| &mut s.follow.steer_rate)),
    ("follow.speedKp", Number(|s| &mut s.follow.speed_gain)),
    ("follow.disturbanceKi", Number(|s| &mut s.follow.disturbance_gain)),
    ("follow.maxDisturbanceMps2", Number(|s| &mut s.follow.max_disturbance)),
    ("follow.maxBrakeMps2", Number(|s| &mut s.follow.max_brake)),
    ("follow.stopSpeedEpsMps", Number(|s| &mut s.follow.stop_speed)),
    ("follow.steerThrottleAtten", Number(|s| &mut s.follow.steer_throttle)),
    ("follow.expiredGraceSec", Number(|s| &mut s.follow.grace)),
];

pub fn model(number: u8) -> Result<Model> {
    let models = [Model::Still, Model::Velocity, Model::PastPositions, Model::CorrectedVelocity, Model::Turning];
    models.get(usize::from(number)).copied().ok_or_else(|| "unknown prediction model".into())
}

fn apply(settings: &mut Settings, name: &str, value: f32) -> Result<()> {
    let (_, field) = FIELDS.iter().find(|(key, _)| *key == name).ok_or_else(|| format!("unknown setting {name}"))?;
    match field {
        _ if !value.is_finite() => return Err(format!("{name} is not finite")),
        Number(field) => *field(settings) = value,
        Flag(field) if value == 0.0 || value == 1.0 => *field(settings) = value == 1.0,
        Flag(_) => return Err(format!("{name} must be 0 or 1")),
    }
    Ok(())
}

/// Settings from one observation of a recording on.
pub struct Change {
    pub from: usize,
    pub settings: Settings,
}

pub fn schedule(r: &mut Reader, model: Model) -> Result<Vec<Change>> {
    let changes = r.list(|r| {
        let from = r.count()? as usize;
        let mut settings = Settings::new(&Tunables::default(), r.flag()?);
        settings.forecast.model = model;
        for (name, value) in r.list(|r| Ok((r.text()?, r.float()?)))? {
            apply(&mut settings, &name, value)?;
        }
        Ok(Change { from, settings })
    })?;
    if changes.first().is_none_or(|first| first.from != 0) {
        return Err("missing initial planner settings".into());
    }
    if !changes.is_sorted_by(|a, b| a.from < b.from) {
        return Err("out-of-order planner settings".into());
    }
    Ok(changes)
}
