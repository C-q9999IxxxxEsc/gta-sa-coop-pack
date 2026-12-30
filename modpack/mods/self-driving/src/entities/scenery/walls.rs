//! Upright boxes for the steep triangles of a collision model. Level road and ground triangles are deliberately not
//! obstacles. ride_assets.solid_parts in the co-op pack does the same for recordings.
use super::Part;
use crate::shared::math::{Float, Vec2, Vec3, atan2, vec3};
use alloc::vec;
use alloc::vec::Vec;

/// Keeps the part of a polygon where `side` is not negative.
fn clip(polygon: &[Vec3], side: impl Fn(Vec3) -> f32) -> Vec<Vec3> {
    let mut out = Vec::new();
    for (i, &p) in polygon.iter().enumerate() {
        let q = polygon[(i + 1) % polygon.len()];
        let (dp, dq) = (side(p), side(q));
        if dp >= 0.0 {
            out.push(p);
        }
        if (dp > 0.0 && dq < 0.0) || (dp < 0.0 && dq > 0.0) {
            let t = dp / (dp - dq);
            out.push(p + (q - p) * t);
        }
    }
    out
}

struct Face {
    origin: Vec2,
    /// Along the contour lines.
    contour: Vec2,
    /// Along the contour, across it, and up.
    corners: Vec<Vec3>,
}

impl Face {
    fn bound(&self, polygon: &[Vec3], emit: &mut impl FnMut(Part)) {
        let Some(&first) = polygon.first() else { return };
        let (lo, hi) = polygon.iter().fold((first, first), |(lo, hi), &p| (lo.min(p), hi.max(p)));
        if hi.z - lo.z < 1e-4 {
            return;
        }
        let center = self.origin + self.contour * ((lo.x + hi.x) * 0.5) + self.contour.left() * ((lo.y + hi.y) * 0.5);
        emit(Part {
            center: center.at_height((lo.z + hi.z) * 0.5),
            half: vec3(((hi.x - lo.x) * 0.5).max(0.025), ((hi.y - lo.y) * 0.5).max(0.025), (hi.z - lo.z) * 0.5),
            yaw: atan2(self.contour.y, self.contour.x),
            sides: None,
        });
    }
}

pub fn wall_parts(triangle: [Vec3; 3], emit: &mut impl FnMut(Part)) {
    let low = triangle[0].z.min(triangle[1].z).min(triangle[2].z);
    let high = triangle[0].z.max(triangle[1].z).max(triangle[2].z);
    if high - low < 0.25 {
        return;
    }
    let edge = |i: usize| (triangle[(i + 1) % 3].xy() - triangle[i].xy()).norm();
    let longest = (1..3).fold(0, |longest, i| if edge(i) > edge(longest) { i } else { longest });
    let length = edge(longest);
    if length < 0.01 {
        return;
    }
    let (mut a, mut b, c) = (triangle[longest], triangle[(longest + 1) % 3], triangle[(longest + 2) % 3]);
    if (a.x, a.y) > (b.x, b.y) {
        core::mem::swap(&mut a, &mut b);
    }
    // Measure the face across its longest XY edge: a low curb can gain metres of elevation along an uphill street.
    let axis = (b.xy() - a.xy()) * (1.0 / length);
    let along = (c.xy() - a.xy()).dot(axis) / length;
    let rise = (c.z - a.z - along * (b.z - a.z)).abs();
    let side = (c.xy() - a.xy()).dot(axis.left());
    if rise < 0.25 || side.abs() > 0.6 * rise {
        return;
    }
    // Bound the face in the axes of its contour lines. Boxes along the longest edge of a big hillside triangle would
    // reach metres past the slope, onto the road beside it.
    let normal = (b - a).cross(c - a).xy();
    let mut contour = normal.left() * (1.0 / normal.norm().max(1e-6));
    if contour.dot(axis) < 0.0 {
        contour = contour * -1.0;
    }
    let local = |p: Vec3| {
        let d = p.xy() - a.xy();
        vec3(d.dot(contour), d.dot(contour.left()), p.z)
    };
    let face = Face { origin: a.xy(), contour, corners: vec![local(a), local(b), local(c)] };
    let corners = &face.corners;
    if high - low <= 2.0 {
        // Along a graded street one box would be as tall everywhere as at the high end.
        let count = (((high - low - rise - 0.01) / 0.1).ceil() as i32).clamp(1, 8);
        if count == 1 {
            return face.bound(corners, emit);
        }
        let first = corners[0].x.min(corners[1].x).min(corners[2].x);
        let last = corners[0].x.max(corners[1].x).max(corners[2].x);
        let cut = |i: i32| first + (last - first) * i as f32 / count as f32;
        for i in 0..count {
            let (from, to) = (cut(i), cut(i + 1));
            face.bound(&clip(&clip(corners, |p| p.x - from), |p| -(p.x - to)), emit);
        }
        return;
    }
    if side.abs() <= 0.5 {
        return face.bound(corners, emit);
    }
    // Bound each band of up to 2 m of a cliff separately: its foot can extend under the road. Refine the uppermost 2 m,
    // where the crest can still cover a long uphill stretch of pavement.
    let mut top = high;
    while top > low {
        let bottom = (top - if high - top < 2.0 { 0.5 } else { 2.0 }).max(low);
        face.bound(&clip(&clip(corners, |p| -(p.z - top)), |p| p.z - bottom), emit);
        top = bottom;
    }
}
