use crate::shared::math::{Lerp, Vec2, Vec3, heading_dir, lerp_angle};
use alloc::vec::Vec;

/// How far to look for paths, and how far off the lanes.
#[derive(Clone, Debug, PartialEq)]
pub struct Settings {
    /// How many seconds ahead, between a shortest and a longest distance.
    pub preview: f32,
    pub min_preview: f32,
    pub max_preview: f32,
    /// The same for paths along the route.
    pub local_preview: f32,
    pub spacing: f32,
    pub steer_rate: f32,
    pub clearance: f32,
    /// How far beyond the outer lanes to look for a way round.
    pub roadside: f32,
    /// Always try this far beyond the outer lanes.
    pub roadside_offset: f32,
}

impl Default for Settings {
    fn default() -> Self {
        Settings {
            preview: 1.85,
            min_preview: 42.0,
            max_preview: 120.0,
            local_preview: 56.0,
            spacing: 0.5,
            steer_rate: 4.2,
            clearance: 0.18,
            roadside: 6.5,
            roadside_offset: 2.0,
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Point {
    pub position: Vec3,
    pub heading: f32,
    pub curvature: f32,
    pub distance: f32,
}

/// With the numbers of recorded rides.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Family {
    #[default]
    Lane = 0,
    Straighten = 1,
    Turn = 2,
    /// Not from a generator: a push or a manoeuvre.
    Avoid = 4,
    Follow = 5,
    Bypass = 6,
    Stop = 7,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PathId {
    pub family: Family,
    /// Counts from one, positive to the left. Zero is straight on.
    pub variant: i32,
}

#[derive(Clone, Debug, Default)]
pub struct Path {
    pub id: PathId,
    pub offset: f32,
    pub max_curvature: f32,
    pub points: Vec<Point>,
    /// The smallest sampled gaps, if anything is near.
    pub static_gap: Option<f32>,
    pub traffic_gap: Option<f32>,
    /// Occupied now, but maybe not when the car gets there.
    pub occupied: bool,
}

impl Path {
    pub fn length(&self) -> f32 {
        self.points.last().map_or(0.0, |p| p.distance)
    }

    pub fn is_drivable(&self) -> bool {
        self.points.len() >= 2
    }
}

pub struct At {
    pub position: Vec3,
    pub heading: f32,
    pub curvature: f32,
    pub grade: f32,
}

/// Where a point is beside a path.
#[derive(Clone, Copy, Debug)]
pub struct Projection {
    pub station: f32,
    pub distance: f32,
    /// Cosine between the direction asked for and the path's.
    pub alignment: f32,
    pub segment: usize,
}

/// The highest speeds that still fit the rest of a path, and the bounds of what is left of it.
#[derive(Clone, Copy, Debug, Default)]
pub struct Ceiling {
    pub speed: f32,
    /// Without the target speed.
    pub corner: f32,
    pub lo: Vec2,
    pub hi: Vec2,
}

fn grade(a: &Point, b: &Point) -> f32 {
    let run = (b.position.xy() - a.position.xy()).length().max(0.1);
    ((b.position.z - a.position.z) / run).clamp(-0.35, 0.35)
}

/// The path at a station, going straight on beyond its end. `cursor` is a segment to look from, and is updated. The path
/// needs two points.
pub fn at(points: &[Point], station: f32, cursor: &mut usize) -> At {
    let last = points.len() - 1;
    let (first, end) = (&points[0], &points[last]);
    if station <= first.distance {
        *cursor = 0;
        let Point { position, heading, curvature, .. } = *first;
        return At { position, heading, curvature, grade: grade(first, &points[1]) };
    }
    if station >= end.distance {
        *cursor = last - 1;
        let grade = grade(&points[last - 1], end);
        let extra = station - end.distance;
        let forward = heading_dir(end.heading);
        let position = Vec3 {
            x: end.position.x + forward.x * extra,
            y: end.position.y + forward.y * extra,
            z: end.position.z + grade * extra,
        };
        return At { position, heading: end.heading, curvature: 0.0, grade };
    }
    if *cursor >= last || points[*cursor].distance > station {
        *cursor = points.partition_point(|p| p.distance < station).max(1) - 1;
    }
    while *cursor + 1 < last && points[*cursor + 1].distance < station {
        *cursor += 1;
    }
    let (a, b) = (&points[*cursor], &points[*cursor + 1]);
    let ds = b.distance - a.distance;
    let f = if ds > 1e-5 { (station - a.distance) / ds } else { 0.0 };
    At {
        position: a.position.lerp(b.position, f),
        heading: lerp_angle(a.heading, b.heading, f),
        curvature: a.curvature.lerp(b.curvature, f),
        grade: grade(a, b),
    }
}

/// Exact distances settle close ties, so the earliest leg wins at a junction. `ceilings` may be empty; otherwise their
/// bounds end the search early.
pub fn project(points: &[Point], ceilings: &[Ceiling], p: Vec2, direction: Vec2) -> Option<Projection> {
    let mut winner = None;
    let mut distance: f32 = 1000000000.0;
    for (i, leg) in points.windows(2).enumerate() {
        if let Some(Ceiling { lo, hi, .. }) = ceilings.get(i) {
            // Include roundoff in reconstructed segment endpoints.
            let r = distance + 0.002;
            if p.x < lo.x - r || p.x > hi.x + r || p.y < lo.y - r || p.y > hi.y + r {
                break;
            }
        }
        let a = leg[0].position.xy();
        let along = leg[1].position.xy() - a;
        let norm = along.dot(along);
        if norm < 0.000001 {
            continue;
        }
        let t = ((p - a).dot(along) / norm).clamp(0.0, 1.0);
        let e = p - (a + along * t);
        if e.dot(e) > distance * distance * 1.0001 {
            continue;
        }
        let d = e.length();
        if d < distance {
            distance = d;
            winner = Some((i, t));
        }
    }
    let (segment, fraction) = winner?;
    let (a, b) = (&points[segment], &points[segment + 1]);
    let along = b.position.xy() - a.position.xy();
    let unit = along * (1.0 / along.norm());
    let station = a.distance.lerp(b.distance, fraction);
    Some(Projection { station, distance, alignment: direction.dot(unit), segment })
}
