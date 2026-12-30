use super::clearance::{Clearance, Escape, Obstacle};
use super::layer::Node;
use super::{CURVATURE_TOLERANCE, MAX_LAYERS, Site, Status};
use crate::entities::road::corridor::Knot;
use crate::entities::trajectory::path::{Family, Path, PathId, Point};
use crate::entities::trajectory::spline::connect;
use crate::shared::math::{Lerp, heading_dir};
use alloc::vec;
use alloc::vec::Vec;

/// A cross-section of the road, with how far the car may be to its sides.
pub struct Section {
    pub middle: Knot,
    pub lo: f32,
    pub hi: f32,
}

/// A curve between two nodes.
pub struct Edge {
    pub from: usize,
    pub to: usize,
    pub curve: Path,
    pub status: Status,
    /// At each point as far as it was checked, or empty if nothing is near.
    gaps: Vec<Clearance>,
}

impl Edge {
    /// Checks the car's outline at every point. Traffic or a person in the way makes the connection conditional.
    pub fn connect(site: &Site, (from, a): (usize, &Node), (to, b): (usize, &Node)) -> Edge {
        let edge = |curve, status, gaps| Edge { from, to, curve, status, gaps };
        let curve = connect(&a.knot, &b.knot, &site.corridor, site.settings.spacing.min(0.5))
            .filter(|curve| curve.max_curvature <= site.limit + CURVATURE_TOLERANCE);
        let Some(curve) = curve else { return edge(Path::default(), Status::TooSharp, Vec::new()) };
        let near = near(&curve, site);
        if near.is_empty() {
            return edge(curve, Status::Open, Vec::new());
        }
        let mut gaps = Vec::with_capacity(curve.points.len());
        let mut escape = Escape::new(&site.margins, a.gap.fixed, from == 0);
        let last = curve.points.len() - 1;
        let mut all = Clearance::FREE;
        for (i, p) in curve.points.iter().enumerate() {
            let gap = gap_at(site, p, near.iter().copied());
            gaps.push(gap);
            // The end of a short curve also has to be clear.
            if escape.is_blocked(gap.fixed, if i == last { f32::MAX } else { p.distance }) {
                return edge(curve, Status::Solid, gaps);
            }
            all = all.and(gap);
        }
        let status = if all.traffic < site.margins.comfort { Status::Occupied } else { Status::Open };
        edge(curve, status, gaps)
    }

    /// Points behind the first blocked one were not checked yet.
    fn gap(&self, i: usize, site: &Site) -> Clearance {
        match self.gaps.get(i) {
            Some(gap) => *gap,
            None if self.gaps.is_empty() => Clearance::FREE,
            None => gap_at(site, &self.curve.points[i], &site.obstacles),
        }
    }
}

/// Of a point relative to the car.
fn gap_at<'a>(site: &Site, p: &Point, obstacles: impl IntoIterator<Item = &'a Obstacle>) -> Clearance {
    Clearance::of(&site.car, p.position.xy(), heading_dir(p.heading), p.position.z, obstacles)
}

/// What `Clearance` could count at some point of the path.
fn near<'a>(path: &Path, site: &'a Site) -> Vec<&'a Obstacle> {
    let first = path.points[0].position.xy();
    let (lo, hi) =
        path.points.iter().fold((first, first), |(lo, hi), p| (lo.min(p.position.xy()), hi.max(p.position.xy())));
    let car = &site.car;
    let reach = car.center.x.abs() + car.center.y.abs() + car.half.x + car.half.y + 4.01;
    let is_near = |o: &&Obstacle| {
        let r = reach + o.half.x + o.half.y;
        o.center.x >= lo.x - r && o.center.x <= hi.x + r && o.center.y >= lo.y - r && o.center.y <= hi.y + r
    };
    site.obstacles.iter().filter(is_near).collect()
}

/// Where a long curve crosses the sections it skips, to compare it with shorter ones. None if it leaves the road.
pub fn crossings(path: &Path, sections: &[Section]) -> Option<[f32; MAX_LAYERS]> {
    let mut offsets = [0.0; MAX_LAYERS];
    let mut i = 1;
    for (offset, Section { middle, lo, hi }) in offsets.iter_mut().zip(sections) {
        let along = |j: usize| (path.points[j].position.xy() - middle.p).dot(middle.tangent);
        while i < path.points.len() && along(i) < 0.0 {
            i += 1;
        }
        if i == path.points.len() || along(i - 1) > 0.0 {
            return None;
        }
        let (a, b) = (path.points[i - 1].position, path.points[i].position);
        let before = along(i - 1);
        let t = -before / (along(i) - before).max(0.0001);
        let d = middle.offset(a.lerp(b, t).xy());
        if !(d >= *lo && d <= *hi) || (a.z.lerp(b.z, t) - middle.z).abs() > 1.5 {
            return None;
        }
        *offset = d;
    }
    Some(offsets)
}

/// Curves from the car to the last layer.
#[derive(Clone, Default)]
pub struct Branch {
    pub edges: Vec<usize>,
    /// On every layer, also those that a long edge skips.
    pub offsets: [f32; MAX_LAYERS],
    /// The largest one.
    excursion: f32,
    variation: f32,
    max_curvature: f32,
    occupied: bool,
}

impl Branch {
    pub fn skipping(offsets: [f32; MAX_LAYERS]) -> Branch {
        Branch { offsets, ..Branch::default() }
    }

    pub fn extended(mut self, index: usize, edge: &Edge, nodes: &[Node], level: usize) -> Branch {
        self.edges.push(index);
        self.occupied |= edge.status == Status::Occupied;
        self.max_curvature = self.max_curvature.max(edge.curve.max_curvature);
        self.offsets[level] = nodes[edge.to].offset;
        let mut previous = nodes[edge.from].offset;
        // An edge from the car also passes the layers before.
        for &d in &self.offsets[if edge.from == 0 { 0 } else { level }..=level] {
            self.variation += (d - previous).abs();
            if d.abs() > self.excursion.abs() {
                self.excursion = d;
            }
            previous = d;
        }
        self
    }

    /// The points up to the first blocked one, whether there was one, and the smallest gaps.
    fn trace(&self, site: &Site, edges: &[Edge], waits: bool) -> (Path, bool, Clearance) {
        let mut path = Path { offset: self.excursion, ..Path::default() };
        let mut escape = Escape::new(&site.margins, site.margins.start, true);
        let mut all = Clearance::FREE;
        for &index in &self.edges {
            let edge = &edges[index];
            let base = path.length();
            for (i, p) in edge.curve.points.iter().enumerate() {
                if p.distance == 0.0 && !path.points.is_empty() {
                    continue;
                }
                // Whether the car can pass depends on the way so far. The gaps do not.
                let gap = edge.gap(i, site);
                let next = all.and(gap);
                let distance = base + p.distance;
                if escape.is_blocked(gap.fixed, distance) || (waits && next.traffic < site.margins.comfort) {
                    return (path, true, all);
                }
                all = next;
                path.points.push(Point { position: p.position + site.origin, distance, ..*p });
                path.max_curvature = path.max_curvature.max(p.curvature.abs());
            }
        }
        (path, false, all)
    }

    fn measured(path: Path, gap: Clearance, site: &Site) -> Option<Path> {
        path.is_drivable().then(|| Path {
            static_gap: (gap.fixed <= 4.0).then_some(gap.fixed),
            traffic_gap: (gap.traffic <= 4.0).then_some(gap.traffic.max(0.0)),
            occupied: gap.traffic < site.margins.comfort,
            ..path
        })
    }

    pub fn path(&self, site: &Site, edges: &[Edge], id: PathId) -> Option<Path> {
        let (path, blocked, gap) = self.trace(site, edges, false);
        if blocked { None } else { Self::measured(Path { id, ..path }, gap, site) }
    }

    /// Up to the first thing in the way, whether or not the car can still brake for it. None if the way is free.
    pub fn stop(&self, site: &Site, edges: &[Edge]) -> Option<Path> {
        let (mut path, blocked, _) = self.trace(site, edges, true);
        if !blocked {
            return None;
        }
        path.id = PathId { family: Family::Stop, variant: 0 };
        let end = (path.length() - 1.0).max(0.0);
        while path.points.len() > 2 && path.length() > end {
            path.points.pop();
        }
        if !path.is_drivable() {
            let heading = edges[*self.edges.first()?].curve.points[0].heading;
            path.points = vec![Point { position: site.origin, heading, curvature: 0.0, distance: 0.0 }; 2];
        }
        path.max_curvature = path.points.iter().fold(0.0, |max, p| max.max(p.curvature.abs()));
        let gap = path.points.iter().fold(Clearance::FREE, |all, p| {
            all.and(gap_at(site, &Point { position: p.position - site.origin, ..*p }, &site.obstacles))
        });
        Self::measured(path, gap, site)
    }

    /// The first layer where it has left the car's own line.
    fn departure(&self, start: f32, layers: usize) -> usize {
        self.offsets[..layers].iter().position(|d| (d - start).abs() >= 0.4).unwrap_or(layers)
    }
}

const PER_SIDE: usize = 5;

/// Different ways round on both sides, with their path variant: positive on the left. Clear ones come before occupied
/// ones, then the smoothest.
pub fn choose(branches: &mut [Branch], start: f32, layers: usize, blocker: Option<usize>) -> Vec<(&Branch, i32)> {
    branches.sort_by(|a, b| {
        a.occupied
            .cmp(&b.occupied)
            .then(a.max_curvature.total_cmp(&b.max_curvature))
            .then(a.variation.total_cmp(&b.variation))
            .then_with(|| a.departure(start, layers).cmp(&b.departure(start, layers)))
    });
    let mut out = Vec::new();
    for sign in [1, -1] {
        let mut kept: Vec<&Branch> = Vec::new();
        for occupied in [false, true] {
            let mut take =
                |slots: usize, matches: &dyn Fn(&Branch) -> bool, is_like: &dyn Fn(&Branch, &Branch) -> bool| {
                    let mut taken = 0;
                    for b in branches.iter() {
                        if kept.len() >= PER_SIDE || taken == slots {
                            break;
                        }
                        // Only the zero excursion duplicates Follow. A shift below 0.4 m can be the sole clear path past a
                        // blocked home knot.
                        let fits = b.occupied == occupied && sign as f32 * b.excursion < 0.0 && matches(b);
                        if fits && !kept.iter().any(|other| is_like(b, other)) {
                            kept.push(b);
                            taken += 1;
                        }
                    }
                };
            let all_layers =
                |a: &Branch, b: &Branch| a.offsets[..layers].iter().zip(&b.offsets).all(|(a, b)| (a - b).abs() < 0.85);
            // Reserve different smooth, immediate and returning alternatives before filling by cost. A nearby line that
            // starts late or stays out cannot substitute for a missing dodge or return.
            let immediate = |b: &Branch| b.departure(start, layers) == 0;
            let returns = |b: &Branch| {
                let end = b.offsets[layers - 1].abs();
                end < 0.8 && b.excursion.abs() > end
            };
            take(1, &|_| true, &all_layers);
            take(1, &immediate, &|a, b| immediate(b) && all_layers(a, b));
            take(1, &returns, &|a, b| returns(b) && all_layers(a, b));
            // Spend spare places on different lines past the first obstruction before considering paths that differ only
            // after passing it.
            if let Some(blocker) = blocker {
                take(PER_SIDE, &|_| true, &|a, b| (a.offsets[blocker] - b.offsets[blocker]).abs() < 0.85);
            }
            take(PER_SIDE, &|_| true, &all_layers);
        }
        out.extend(kept.into_iter().zip(1..).map(|(branch, i)| (branch, sign * i)));
    }
    out
}
