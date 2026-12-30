//! Heights along the route, for comparing vehicles on slopes. Each forecast starts at its measured origin and owns a
//! copy of its track.
use super::Road;
use crate::entities::vehicle::Pose;
use crate::shared::math::{Float, Vec2, Vec3};
use alloc::vec::Vec;

const LINKS_PER_GROUP: usize = 4;
/// The third lane of a two-way road is 13.5 m from its centre line. Traffic that far out can be on another road.
const REACH: f32 = 12.6;
const EGO_REACH: f32 = 17.0;

struct Link {
    start: Vec2,
    tangent: Vec2,
    length: f32,
    station: f32,
    z: f32,
    grade: f32,
}

#[derive(Default)]
pub struct Elevation {
    links: Vec<Link>,
    /// Bounds of each group of links and everything after it: most queries are near the start.
    groups: Vec<(Vec2, Vec2)>,
    matched_z: f32,
    car_above: f32,
}

#[derive(Clone, Copy, Default)]
struct Projection {
    tangent: Vec2,
    station: f32,
    z: f32,
    overshoot: f32,
}

/// One vehicle's height as it moves.
#[derive(Clone, Copy, Debug, Default)]
pub struct Track {
    xy: Vec2,
    forward: Vec2,
    pub z: f32,
    grade: f32,
    station: f32,
    road_z: f32,
    offset: f32,
    ego: bool,
    /// It is on the route's road.
    pub trusted: bool,
}

impl Elevation {
    pub fn new(road: &Road) -> Elevation {
        let Some(matched) = road.matched else { return Elevation::default() };
        let mut out =
            Elevation { matched_z: matched.projected.z, car_above: matched.elevation, ..Elevation::default() };
        let mut station = 0.0;
        for pair in road.nodes.windows(2) {
            let (a, b) = (pair[0].position, pair[1].position);
            let delta = b.xy() - a.xy();
            let length = delta.length();
            if !(length >= 0.1) {
                continue;
            }
            if out.links.len().is_multiple_of(LINKS_PER_GROUP) {
                out.groups.push((a.xy(), a.xy()));
            }
            if let Some((lo, hi)) = out.groups.last_mut() {
                *lo = lo.min(a.xy()).min(b.xy());
                *hi = hi.max(a.xy()).max(b.xy());
            }
            let grade = (b.z - a.z) / length;
            out.links.push(Link { start: a.xy(), tangent: delta * (1.0 / length), length, station, z: a.z, grade });
            station += length;
        }
        for i in (1..out.groups.len()).rev() {
            let (lo, hi) = out.groups[i];
            let group = &mut out.groups[i - 1];
            *group = (group.0.min(lo), group.1.max(hi));
        }
        out
    }

    fn project(&self, xy: Vec2, reach: f32) -> Option<Projection> {
        let mut best = None;
        let mut limit = reach * reach;
        // Keep the first tie, including at a shared endpoint.
        for (links, (lo, hi)) in self.links.chunks(LINKS_PER_GROUP).zip(&self.groups) {
            let dx = (lo.x - xy.x).max(xy.x - hi.x).max(0.0);
            let dy = (lo.y - xy.y).max(xy.y - hi.y).max(0.0);
            if dx * dx + dy * dy > limit {
                break;
            }
            for link in links {
                let delta = xy - link.start;
                let raw = delta.dot(link.tangent);
                let along = raw.clamp(0.0, link.length);
                let gap = delta - link.tangent * along;
                let d2 = gap.dot(gap);
                if d2 < limit || (best.is_none() && d2 == limit) {
                    limit = d2;
                    best = Some(Projection {
                        tangent: link.tangent,
                        station: link.station + along,
                        z: link.z + along * link.grade,
                        overshoot: (raw - along).abs(),
                    });
                }
            }
        }
        best
    }

    fn on_link(p: &Projection) -> bool {
        p.overshoot <= 1.0
    }

    /// The car the planner drives.
    pub fn ego(&self, position: Vec3) -> Track {
        let found = self.project(position.xy(), EGO_REACH);
        let p = found.unwrap_or_default();
        Track {
            xy: position.xy(),
            z: position.z,
            station: p.station,
            road_z: p.z,
            offset: position.z - p.z,
            ego: true,
            trusted: found.as_ref().is_some_and(Self::on_link) && (p.z - self.matched_z).abs() <= 0.01,
            ..Track::default()
        }
    }

    pub fn traffic(&self, pose: &Pose) -> Track {
        let xy = pose.position.xy();
        let found = self.project(xy, REACH);
        let p = found.unwrap_or_default();
        let (z, pitch) = (pose.position.z, pose.forward.z);
        let level = pose.forward.xy();
        let length = level.length();
        let forward = if length > 1e-4 { level * (1.0 / length) } else { Vec2::ZERO };
        let grade =
            if pitch.is_finite() { (pitch / (1.0 - pitch * pitch).max(0.01).sqrt()).clamp(-0.35, 0.35) } else { 0.0 };
        Track {
            xy,
            forward,
            z,
            grade,
            station: p.station,
            road_z: p.z,
            offset: z - p.z,
            ego: false,
            trusted: found.as_ref().is_some_and(Self::on_link)
                && (z - p.z - self.car_above).abs() <= 3.0
                && forward.dot(p.tangent).abs() >= 0.70,
        }
    }

    /// Move the track to `point` and return its height there.
    pub fn advance(&self, track: &mut Track, point: Vec3) -> f32 {
        let step = point.xy() - track.xy;
        if track.trusted {
            if step == Vec2::ZERO {
                return track.z;
            }
            let distance = step.norm();
            let follows = |p: &Projection| {
                let aligned = if track.ego {
                    distance < 0.05 || step.dot(p.tangent).abs() >= 0.70 * distance
                } else {
                    track.forward.dot(p.tangent).abs() >= 0.70
                };
                aligned
                    && (p.station - track.station).abs() <= 2.0 * distance + 1.0
                    && (p.z - track.road_z).abs() <= 0.35 * distance + 0.25
            };
            let reach = if track.ego { EGO_REACH } else { REACH };
            if let Some(p) = self.project(point.xy(), reach).filter(Self::on_link).filter(follows) {
                track.xy = point.xy();
                track.station = p.station;
                track.road_z = p.z;
                track.z = track.offset + p.z;
                return track.z;
            }
            track.trusted = false;
        }
        // Keep the last reliable anchor. The cap applies to the total displacement beyond it, including signed reverse
        // travel, not to individual steps.
        if track.ego {
            return point.z;
        }
        track.z + (track.grade * step.dot(track.forward)).clamp(-3.0, 3.0)
    }
}

/// Heights along a path, whose points may be asked for in any order. Keeps the track at each vertex and finishes the
/// partial segment on a copy.
pub struct PathElevation<'a> {
    elevation: &'a Elevation,
    start: Track,
    vertices: Vec<Track>,
}

impl<'a> PathElevation<'a> {
    pub fn new(elevation: &'a Elevation, start: Track) -> Self {
        PathElevation { elevation, start, vertices: Vec::new() }
    }

    pub fn at(&mut self, segment: usize, point: Vec3, vertex: impl Fn(usize) -> Vec3) -> f32 {
        while self.vertices.len() <= segment {
            let mut track = *self.vertices.last().unwrap_or(&self.start);
            self.elevation.advance(&mut track, vertex(self.vertices.len()));
            self.vertices.push(track);
        }
        self.elevation.advance(&mut self.vertices[segment].clone(), point)
    }
}
