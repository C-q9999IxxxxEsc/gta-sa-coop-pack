//! Quintic curves between points of the road, sampled evenly.
use super::path::{Path, Point};
use crate::entities::road::corridor::{Corridor, Knot};
use crate::shared::math::{Float, Vec2, dir_heading};

/// Hermite interpolation. For a chord-scaled parameter, normal acceleration is signed curvature times tangent speed
/// squared, which gives joins without a jump in curvature.
struct Quintic {
    p: Vec2,
    v: Vec2,
    a: Vec2,
    b: Vec2,
    c: Vec2,
    d: Vec2,
}

impl Quintic {
    fn new(from: &Knot, to: &Knot, scale: f32) -> Quintic {
        let p = from.p;
        let v = from.tangent * scale;
        let a = from.tangent.left() * (0.5 * from.curvature * scale * scale);
        let dp = to.p - p - v - a;
        let dv = to.tangent * scale - v - a * 2.0;
        let da = to.tangent.left() * (to.curvature * scale * scale) - a * 2.0;
        Quintic {
            p,
            v,
            a,
            b: dp * 10.0 - dv * 4.0 + da * 0.5,
            c: dp * -15.0 + dv * 7.0 - da,
            d: dp * 6.0 - dv * 3.0 + da * 0.5,
        }
    }

    fn position(&self, t: f32) -> Vec2 {
        self.p + (self.v + (self.a + (self.b + (self.c + self.d * t) * t) * t) * t) * t
    }

    fn velocity(&self, t: f32) -> Vec2 {
        self.v + (self.a * 2.0 + (self.b * 3.0 + (self.c * 4.0 + self.d * (5.0 * t)) * t) * t) * t
    }

    fn acceleration(&self, t: f32) -> Vec2 {
        self.a * 2.0 + (self.b * 6.0 + (self.c * 12.0 + self.d * (20.0 * t)) * t) * t
    }
}

/// None if the curve folds or runs away.
pub fn connect(from: &Knot, to: &Knot, road: &Corridor, spacing: f32) -> Option<Path> {
    let mut path = Path::default();
    let heading = dir_heading(from.tangent);
    path.points.push(Point { position: from.p.at_height(from.z), heading, curvature: from.curvature, distance: 0.0 });
    let chord = (to.p - from.p).norm();
    if !(chord > 0.01 && chord < 500.0) {
        return None;
    }
    let curve = Quintic::new(from, to, chord);
    // Integrate the arc length on a finer grid than the output.
    let steps = ((3.0 * chord / spacing).ceil() as usize).max(12);
    let (mut distance, mut next) = (0.0, spacing);
    let (mut previous, mut previous_z) = (from.p, from.z);
    for i in 1..=steps {
        let t = i as f32 / steps as f32;
        let point = curve.position(t);
        let delta = point - previous;
        // A long curve can span a crest or a dip, so follow the road instead of a line between its ends.
        let z = road.height(from.station + (to.station - from.station) * t);
        let dz = z - previous_z;
        let ds = (delta.dot(delta) + dz * dz).sqrt();
        let end = distance + ds;
        if !end.is_finite() || end > 1000.0 {
            return None;
        }
        while next <= end || (i == steps && end - path.length() > 0.001) {
            let at = next.min(end);
            let part = if ds > 0.0 { (at - distance) / ds } else { 1.0 };
            let u = ((i - 1) as f32 + part) / steps as f32;
            let v = curve.velocity(u);
            let speed = v.norm();
            if !(speed > 0.0001) {
                return None;
            }
            let curvature = v.left().dot(curve.acceleration(u)) / (speed * speed * speed);
            let position = curve.position(u).at_height(previous_z + dz * part);
            path.points.push(Point { position, heading: dir_heading(v), curvature, distance: at });
            path.max_curvature = path.max_curvature.max(curvature.abs());
            next += spacing;
        }
        distance = end;
        previous = point;
        previous_z = z;
    }
    Some(path)
}
