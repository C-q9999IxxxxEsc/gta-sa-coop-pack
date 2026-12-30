//! Where the car could be on one cross-section of the road.
use super::branch::Section;
use super::clearance::Clearance;
use super::{CURVATURE_TOLERANCE, Site, Status};
use crate::entities::road::corridor::Knot;
use crate::shared::math::Vec2;
use alloc::vec::Vec;

const MAX_NODES: usize = 10;

#[derive(Clone, Copy)]
pub struct Node {
    pub knot: Knot,
    /// Positive to the right of the home lane.
    pub offset: f32,
    pub gap: Clearance,
    pub status: Status,
}

pub struct Layer {
    /// The first one is in the home lane.
    pub nodes: Vec<Node>,
    pub section: Section,
    /// Something is in the way between the car and the lanes.
    pub obstructed: bool,
}

struct Builder<'a> {
    site: &'a Site<'a>,
    middle: Knot,
    nodes: Vec<Node>,
    lo: f32,
    hi: f32,
}

impl Builder<'_> {
    fn add(&mut self, knot: Knot, offset: f32) {
        let gap = self.site.clearance(knot.p, knot.tangent, knot.z);
        let node = Node { knot, offset, gap, status: gap.status(self.site.margins.comfort) };
        // Follow and Stop need the original home knot. Keep a better squeeze beside it, still checking for other nearby
        // samples.
        for (i, old) in self.nodes.iter_mut().enumerate() {
            if (old.offset - offset).abs() >= 0.4 || (i == 0 && node.status < old.status) {
                continue;
            }
            let better = node.status < old.status || (node.status == old.status && gap.smallest() > old.gap.smallest());
            if i > 0 && better {
                *old = node;
            }
            return;
        }
        if self.nodes.len() < MAX_NODES {
            self.nodes.push(node);
            return;
        }
        // Prefer clear samples over traffic and traffic over solids, preserving earlier choices on ties.
        if let Some(worst) =
            self.nodes[1..].iter_mut().max_by_key(|old| old.status).filter(|old| node.status < old.status)
        {
            *worst = node;
        }
    }

    fn add_offset(&mut self, d: f32) {
        let mid = self.middle;
        let roadside = self.site.settings.roadside;
        if !d.is_finite() || d < self.lo - roadside || d > self.hi + roadside {
            return;
        }
        // Positive d is right, positive curvature turns left. A nonpositive arc-length factor means a cusp or a folded
        // offset. Check the steering lock before dividing, so that a near-cusp cannot take a node's place.
        let scale = 1.0 + mid.curvature * d;
        if !(scale > 0.0) || mid.curvature.abs() > (self.site.limit + CURVATURE_TOLERANCE) * scale {
            return;
        }
        let knot = Knot { p: mid.p + mid.tangent.right() * d, curvature: mid.curvature / scale, ..mid };
        if knot.is_finite() {
            self.add(knot, d);
        }
    }

    /// Where obstacles near this cross-section keep the car out.
    fn blocked(&self, step: f32) -> Vec<(f32, f32)> {
        let (site, mid) = (self.site, &self.middle);
        let (car, right) = (&site.car, mid.tangent.right());
        let (bottom, top) = (mid.z + car.center.z - car.half.z, mid.z + car.center.z + car.half.z);
        let (lo, hi) = (self.lo - site.settings.roadside, self.hi + site.settings.roadside);
        let side = |o: &super::Obstacle| {
            let delta: Vec2 = o.center - mid.p;
            if bottom > o.pass || o.bottom > top || delta.dot(mid.tangent).abs() > step * 0.62 + o.radius(mid.tangent) {
                return None;
            }
            let d = delta.dot(right);
            let width = o.radius(right) + car.half.x + site.margins.comfort;
            let (a, b) = (d - width, d + width);
            (a.is_finite() && b.is_finite() && b >= lo && a <= hi).then_some((a, b))
        };
        let mut out: Vec<_> = site.obstacles.iter().filter_map(side).collect();
        out.sort_by(|a, b| a.0.total_cmp(&b.0).then(a.1.total_cmp(&b.1)));
        out
    }

    /// The openings between them, nearest first.
    fn openings(&self, blocked: &[(f32, f32)]) -> Vec<(f32, f32)> {
        let roadside = self.site.settings.roadside;
        let mut cursor = self.lo - roadside;
        let mut out = Vec::new();
        for &(a, b) in blocked.iter().chain(&[(self.hi + roadside, f32::MAX)]) {
            if a - cursor >= 0.1 {
                out.push((cursor, a));
            }
            cursor = cursor.max(b);
        }
        let away = |g: &(f32, f32)| (g.0.midpoint(g.1) - self.site.start_offset).abs();
        out.sort_by(|a, b| away(a).total_cmp(&away(b)));
        out
    }
}

/// As close to where the car is now as an opening allows. On a 10 cm opening, the two rounded 5 cm insets can cross by
/// one ULP.
pub fn entry(start: f32, (a, b): (f32, f32)) -> f32 {
    let (lo, hi) = (a + 0.05, b - 0.05);
    if lo <= hi { start.clamp(lo, hi) } else { a.midpoint(b) }
}

impl Layer {
    /// None if the road is broken there. `approach` is the direction the car comes from, `step` the distance between
    /// layers.
    pub fn build(site: &Site, station: f32, step: f32, approach: Vec2) -> Option<Layer> {
        let home = site.corridor.home();
        let middle = home.knot(station);
        if !middle.is_finite() {
            return None;
        }
        let mut b = Builder { site, middle, nodes: Vec::with_capacity(MAX_NODES), lo: 0.0, hi: 0.0 };
        b.add(middle, 0.0);
        let segment = site.corridor.segment_at(station);
        for lane in 0..segment.lanes.len() {
            let knot = site.corridor.guide(lane).knot(station);
            let d = middle.offset(knot.p);
            if knot.is_finite() && d.is_finite() {
                b.lo = b.lo.min(d);
                b.hi = b.hi.max(d);
                b.add(knot, d);
            }
        }
        let anchor = segment.lanes[home.lane.min(segment.lanes.len() - 1)].anchor;
        for lane in &segment.oncoming {
            b.add_offset((lane.anchor - anchor).dot(middle.tangent.right()));
        }
        let blocked = b.blocked(step);
        let (from, to) = (b.lo.min(site.start_offset), b.hi.max(site.start_offset));
        let obstructed = blocked.iter().any(|&(lo, hi)| hi >= from && lo <= to);
        let openings = if obstructed { b.openings(&blocked) } else { Vec::new() };
        // Give each opening a centre before spending places on extra samples.
        for &(lo, hi) in &openings {
            b.add_offset(lo.midpoint(hi));
        }
        let beside = site.settings.roadside_offset;
        if beside > 0.0 {
            b.add_offset(b.lo - beside);
            b.add_offset(b.hi + beside);
        }
        if approach.dot(middle.tangent) < 0.94 {
            b.add_offset(-1.1);
            b.add_offset(1.1);
        }
        for &opening in &openings {
            b.add_offset(entry(site.start_offset, opening));
        }
        for &(lo, hi) in &openings {
            b.add_offset(if lo < 0.0 { lo } else { hi });
        }
        let roadside = site.settings.roadside;
        let section = Section { middle, lo: b.lo - roadside, hi: b.hi + roadside };
        Some(Layer { nodes: b.nodes, section, obstructed })
    }
}
