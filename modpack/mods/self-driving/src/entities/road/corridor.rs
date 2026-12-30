//! The lanes ahead, relative to the car to keep precision far from the map origin.
use super::{Lane, Road};
use crate::shared::math::{Vec2, Vec3};
use alloc::vec::Vec;

#[derive(Clone, Copy, Debug, Default)]
pub struct Knot {
    pub p: Vec2,
    pub tangent: Vec2,
    pub z: f32,
    pub curvature: f32,
    pub station: f32,
}

impl Knot {
    pub fn is_finite(&self) -> bool {
        self.p.is_finite() && self.tangent.is_finite() && self.z.is_finite() && self.curvature.is_finite()
    }

    /// Metres to the right of this knot.
    pub fn offset(&self, p: Vec2) -> f32 {
        (p - self.p).dot(self.tangent.right())
    }
}

#[derive(Clone, Debug)]
pub struct Segment {
    /// Along the route, zero beside the car.
    pub start: f32,
    pub end: f32,
    pub origin: Vec2,
    pub axis: Vec2,
    z0: f32,
    z1: f32,
    /// Never empty.
    pub lanes: Vec<Lane>,
    pub oncoming: Vec<Lane>,
}

impl Segment {
    pub fn height(&self, along: f32) -> f32 {
        self.z0 + (self.z1 - self.z0) * along / (self.end - self.start)
    }

    fn is_finite(&self) -> bool {
        let numbers = [self.start, self.end, self.z0, self.z1];
        self.origin.is_finite()
            && self.axis.is_finite()
            && numbers.iter().all(|v| v.is_finite())
            && self.end > self.start
    }
}

/// The route as links with known lanes. Never empty.
#[derive(Clone, Debug)]
pub struct Corridor {
    pub segments: Vec<Segment>,
}

impl Corridor {
    pub fn new(road: &Road, origin: Vec3, preview: f32) -> Option<Corridor> {
        let matched = road.matched?;
        let mut segments = Vec::new();
        let mut start = 0.0;
        for (i, pair) in road.nodes.windows(2).enumerate() {
            let (a, b) = (&pair[0], &pair[1]);
            let Some(lanes) = a.lanes.as_ref().filter(|_| start < preview) else { break };
            let delta = b.position.xy() - a.position.xy();
            let length = delta.norm();
            // No continuation through unknown or oncoming-only links.
            if !(length > 0.01) || lanes.iter().all(|lane| lane.oncoming) {
                break;
            }
            if i == 0 {
                start = -matched.fraction * length;
            }
            let end = start + length;
            let side = |oncoming: bool| {
                let local = |lane: &Lane| Lane { anchor: lane.anchor - origin.xy(), ..*lane };
                let mut side: Vec<_> = lanes.iter().filter(|lane| lane.oncoming == oncoming).map(local).collect();
                side.sort_by_key(|lane| lane.index);
                side
            };
            if end > 0.0 {
                segments.push(Segment {
                    start,
                    end,
                    origin: a.position.xy() - origin.xy(),
                    axis: delta * (1.0 / length),
                    z0: a.position.z - matched.projected.z,
                    z1: b.position.z - matched.projected.z,
                    lanes: side(false),
                    oncoming: side(true),
                });
            }
            start = end;
        }
        (!segments.is_empty()).then_some(Corridor { segments })
    }

    pub fn is_finite(&self) -> bool {
        self.segments.iter().all(Segment::is_finite)
    }

    pub fn first(&self) -> &Segment {
        &self.segments[0]
    }

    pub fn end(&self) -> f32 {
        self.segments[self.segments.len() - 1].end
    }

    pub fn segment_at(&self, station: f32) -> &Segment {
        self.segments.iter().find(|s| station <= s.end).unwrap_or(&self.segments[self.segments.len() - 1])
    }

    pub fn height(&self, station: f32) -> f32 {
        let s = self.segment_at(station);
        s.height(station - s.start)
    }

    pub fn guide(&self, lane: usize) -> Guide<'_> {
        Guide { corridor: self, lane }
    }

    /// The centre line of the lane the car is closest to.
    pub fn home(&self) -> Guide<'_> {
        let away = |lane: usize| self.guide(lane).at(0.0).norm();
        let home =
            (1..self.first().lanes.len()).fold(0, |home, lane| if away(lane) < away(home) { lane } else { home });
        self.guide(home)
    }

    /// Metres from the car to the centre of its lane, positive to the right.
    pub fn home_offset(&self) -> f32 {
        self.home().at(0.0).dot(self.first().axis.right())
    }
}

/// One lane's centre line. Adjacent offset links need not meet at the GPS node, so their lane midpoints are joined to
/// avoid a discontinuity moving through the sampling window.
#[derive(Clone, Copy)]
pub struct Guide<'a> {
    corridor: &'a Corridor,
    pub lane: usize,
}

impl Guide<'_> {
    fn on_link(&self, s: &Segment, station: f32) -> Vec2 {
        let anchor = s.lanes[self.lane.min(s.lanes.len() - 1)].anchor;
        let right = s.axis.right();
        s.origin + s.axis * (station - s.start) + right * (anchor - s.origin).dot(right)
    }

    pub fn at(&self, station: f32) -> Vec2 {
        let mut previous: Option<&Segment> = None;
        for s in &self.corridor.segments {
            let end = (s.start + s.end) * 0.5;
            if station <= end {
                let Some(previous) = previous else { return self.on_link(s, station) };
                let begin = (previous.start + previous.end) * 0.5;
                let p = self.on_link(previous, begin);
                return p + (self.on_link(s, end) - p) * ((station - begin) / (end - begin));
            }
            previous = Some(s);
        }
        self.on_link(&self.corridor.segments[self.corridor.segments.len() - 1], station)
    }

    /// Smooth position and derivatives over five guide samples.
    pub fn knot(&self, station: f32) -> Knot {
        let [a, b, c, d, e] = [-4.0, -2.0, 0.0, 2.0, 4.0].map(|offset| self.at(station + offset));
        let first = ((e - a) * 2.0 + (d - b)) * (1.0 / 20.0);
        let speed = first.norm();
        let tangent = if speed > 0.001 { first * (1.0 / speed) } else { self.corridor.first().axis };
        let second = ((a + e) * 2.0 - (b + d) - c * 2.0) * (1.0 / 28.0);
        Knot {
            p: (a + e + (b + d) * 2.0 + c * 3.0) * (1.0 / 9.0),
            tangent,
            z: self.corridor.height(station),
            curvature: tangent.left().dot(second) / first.dot(first).max(0.25),
            station,
        }
    }
}
