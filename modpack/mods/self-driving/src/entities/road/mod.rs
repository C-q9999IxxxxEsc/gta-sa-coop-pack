pub mod corridor;
pub mod elevation;

use crate::shared::math::{Lerp, Vec2, Vec3};
use alloc::vec::Vec;

/// Path nodes sit slightly below the vehicle origin. Allow for suspension, road camber and imperfect node placement,
/// but not another deck at an interchange. kDeckTolerance in drive/RoadGeometry.h.
const DECK_TOLERANCE: f32 = 3.5;
/// As far as the planner looks along the route.
const MAX_NODES: usize = 96;
const LANE_WIDTH: f32 = 4.2;

/// drive::RoadPoint, a node of the GPS route.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct RoutePoint {
    pub position: Vec3,
    /// Recommended right-hand lane centre, positive right of the node line.
    pub lane_offset: f32,
    /// Legal lanes in the travel direction; none against a one-way road.
    pub forward_lanes: u8,
    pub opposite_lanes: u8,
    pub pad: [u8; 2],
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Lane {
    pub index: i32,
    pub oncoming: bool,
    /// A point on its centre line.
    pub anchor: Vec2,
    pub offset: f32,
}

#[derive(Clone, Debug, Default)]
pub struct Node {
    pub position: Vec3,
    /// Of the link to the next node, if they are known.
    pub lanes: Option<Vec<Lane>>,
}

/// Where the car is on the route.
#[derive(Clone, Copy, Debug, Default)]
pub struct RoadMatch {
    pub segment: usize,
    pub projected: Vec3,
    pub fraction: f32,
    pub distance: f32,
    /// Of the car above the road.
    pub elevation: f32,
}

#[derive(Clone, Debug, Default)]
pub struct Road {
    /// Changes with the route, not when passed nodes are dropped.
    pub revision: u32,
    pub target: Vec2,
    pub matched: Option<RoadMatch>,
    /// The first one starts the matched segment.
    pub nodes: Vec<Node>,
    /// The route goes on beyond the last node.
    pub truncated: bool,
    pub available: Option<f32>,
}

/// The nearest point of a route. Penalizes other decks during selection, then rejects a winner on the wrong deck.
pub fn project(ego: Vec3, route: impl IntoIterator<Item = Vec3>) -> Option<RoadMatch> {
    let mut best = f32::MAX;
    let mut found = None;
    let mut route = route.into_iter();
    let mut a = route.next()?;
    for (segment, b) in route.enumerate() {
        let start = core::mem::replace(&mut a, b);
        let along = b.xy() - start.xy();
        let len2 = along.dot(along);
        if len2 < 0.01 {
            continue;
        }
        let fraction = ((ego.xy() - start.xy()).dot(along) / len2).clamp(0.0, 1.0);
        let projected = start.lerp(b, fraction);
        let distance = (ego.xy() - projected.xy()).length();
        let elevation = ego.z - projected.z;
        let score = distance + if elevation.abs() > DECK_TOLERANCE { 50.0 } else { 0.0 };
        if score < best {
            best = score;
            found = Some(RoadMatch { segment, projected, fraction, distance, elevation });
        }
    }
    found.filter(|m| m.elevation.abs() <= DECK_TOLERANCE)
}

impl Road {
    /// The part of the GPS route ahead of the car. `reach` is how much of the way to the target it covers.
    pub fn ahead(ego: Vec3, route: &[RoutePoint], reach: f32, revision: u32, target: Vec2) -> Road {
        let mut road = Road { revision, target, ..Road::default() };
        road.matched = project(ego, route.iter().map(|p| p.position));
        let Some(matched) = road.matched else { return road };
        let end = route.len().min(matched.segment + MAX_NODES);
        let mut available = 0.0;
        for (i, point) in route[..end].iter().enumerate().skip(matched.segment) {
            let start = point.position.xy();
            let along = route[..end].get(i + 1).map(|next| next.position.xy() - start);
            let link = along.map(|d| (d, d.length())).filter(|&(_, length)| length > 0.01);
            available += link.map_or(0.0, |(_, length)| length);
            let lanes = link.filter(|_| point.forward_lanes > 0).map(|(d, length)| {
                let (forward, opposite) =
                    (i32::from(point.forward_lanes.min(7)), i32::from(point.opposite_lanes.min(7)));
                // The offset of lane 0, except on one-way links, where it is that of the centre lane.
                let one_way = if opposite == 0 { (forward / 2) as f32 * LANE_WIDTH } else { 0.0 };
                let base = point.lane_offset - one_way;
                let right = Vec2 { x: d.y / length, y: -d.x / length };
                // Mirror the inner lane about the node line, including the median.
                let lane = |index: i32, oncoming: bool| {
                    let offset = if oncoming { -1.0 } else { 1.0 } * (base + index as f32 * LANE_WIDTH);
                    Lane { index, oncoming, anchor: start + right * offset, offset }
                };
                (0..forward).map(|i| lane(i, false)).chain((0..opposite).map(|i| lane(i, true))).collect()
            });
            road.nodes.push(Node { position: point.position, lanes });
        }
        if let [first, second, ..] = &road.nodes[..] {
            let length = (second.position.xy() - first.position.xy()).length();
            available = (available - matched.fraction * length).max(0.0);
        }
        road.available = Some(available.max(0.0));
        road.truncated = end < route.len() || reach < 0.999;
        road
    }

    /// Whether the route's real end is within reach of a path this long.
    pub fn ends_within(&self, length: f32) -> Option<f32> {
        self.available.filter(|&available| !self.truncated && available < length)
    }

    /// Traffic near the upcoming road deck counts even if it is much higher or lower than the car, as on a hill.
    pub fn is_near(&self, position: Vec3) -> bool {
        let Some(matched) = self.matched else { return false };
        // Compare at the same origin height as the lattice.
        let actor = position - Vec3 { z: matched.elevation, ..Vec3::default() };
        let away = |pair: &[Node]| {
            let (a, b) = (pair[0].position, pair[1].position);
            let along = b.xy() - a.xy();
            let len2 = along.dot(along);
            let t = if len2 > 1e-6 { ((actor.xy() - a.xy()).dot(along) / len2).clamp(0.0, 1.0) } else { 0.0 };
            let at = a.lerp(b, t);
            let other_deck = if (actor.z - at.z).abs() > DECK_TOLERANCE { 40.0 } else { 0.0 };
            (actor.xy() - at.xy()).length() + other_deck
        };
        self.nodes.windows(2).any(|pair| away(pair) <= 4.0 * LANE_WIDTH)
    }
}
