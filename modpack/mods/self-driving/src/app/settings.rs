//! The only place that builds a driving configuration. The game, simulator, viewer and tests share it.
use crate::entities::traffic::forecast;
use crate::entities::trajectory::{self, path};
use crate::features::follow;
use crate::features::manoeuvre::Search;

/// PlannerSettings in planner.h: what the INI can change. The defaults reproduce the shipped one.
#[repr(C)]
#[derive(Clone, Debug, PartialEq)]
pub struct Tunables {
    pub reject_forecast_hits: bool,
    pub reject_scenery_hits: bool,
    pub reject_tracking_error: bool,
    pub tail_penalty: f32,
    pub lane_weight: f32,
    pub oncoming_weight: f32,
    pub traffic_buffer: f32,
    pub traffic_weight: f32,
    pub comfort_weight: f32,
    pub speed_weight: f32,
    pub progress_weight: f32,
    pub static_weight: f32,
    pub replan_interval: u32,
    pub horizon: f32,
    pub prediction_range: f32,
    pub normal_speed: f32,
    pub hurry_speed: f32,
    pub cornering_grip: f32,
    pub max_accel: f32,
    pub roadside: f32,
    pub roadside_offset: f32,
    pub vehicle_margin: f32,
    pub person_margin: f32,
    pub cross_track_gain: f32,
    pub heading_gain: f32,
    pub speed_gain: f32,
}

impl Default for Tunables {
    fn default() -> Self {
        Tunables {
            reject_forecast_hits: false,
            reject_scenery_hits: true,
            reject_tracking_error: true,
            tail_penalty: 0.03,
            lane_weight: 0.25,
            oncoming_weight: 3.0,
            traffic_buffer: 0.55,
            traffic_weight: 4.5,
            comfort_weight: 0.025,
            speed_weight: 4.0,
            progress_weight: 12.0,
            static_weight: 1.0,
            replan_interval: 75,
            horizon: 1.85,
            prediction_range: 100.0,
            normal_speed: 25.0,
            hurry_speed: 45.0,
            cornering_grip: 0.70,
            max_accel: 9.0,
            roadside: 6.5,
            roadside_offset: 2.0,
            vehicle_margin: 0.15,
            person_margin: 0.40,
            cross_track_gain: 0.80,
            heading_gain: 1.05,
            speed_gain: 3.8,
        }
    }
}

#[derive(Clone, Debug)]
pub struct Settings {
    pub hurry: bool,
    pub paths: path::Settings,
    pub forecast: forecast::Settings,
    pub driving: trajectory::Settings,
    pub follow: follow::Settings,
    /// Milliseconds.
    pub replan_interval: u32,
    pub search: Search,
}

impl Settings {
    pub fn new(t: &Tunables, hurry: bool) -> Settings {
        let driving = trajectory::Settings::default();
        Settings {
            hurry,
            replan_interval: t.replan_interval,
            search: Search::Inline,
            paths: path::Settings {
                preview: t.horizon,
                roadside: t.roadside,
                roadside_offset: t.roadside_offset,
                ..path::Settings::default()
            },
            forecast: forecast::Settings {
                horizon: t.horizon.max(3.0),
                range: t.prediction_range,
                ..forecast::Settings::default()
            },
            driving: trajectory::Settings {
                horizon: t.horizon,
                desired_speed: if hurry { t.hurry_speed } else { t.normal_speed },
                cornering_grip: t.cornering_grip,
                max_accel: t.max_accel,
                vehicle_margin: t.vehicle_margin,
                person_margin: t.person_margin,
                allow_reverse: t.reject_scenery_hits,
                reject_forecast_hits: t.reject_forecast_hits,
                reject_scenery_hits: t.reject_scenery_hits,
                reject_tracking_error: t.reject_tracking_error,
                tail_penalty: t.tail_penalty,
                lane_weight: t.lane_weight,
                oncoming_weight: t.oncoming_weight,
                traffic_buffer: t.traffic_buffer,
                traffic_weight: t.traffic_weight,
                comfort_weight: t.comfort_weight,
                speed_weight: t.speed_weight,
                static_weight: t.static_weight,
                progress_weight: t.progress_weight,
                ..driving
            },
            follow: follow::Settings {
                cross_track_gain: t.cross_track_gain,
                heading_gain: t.heading_gain,
                speed_gain: t.speed_gain,
                ..follow::Settings::default()
            },
        }
    }
}
