#pragma once
#include "path_generation.h"

#include <algorithm>
#include <numeric>

namespace selfdrive::planning::geometry {

inline Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
inline Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
inline Vec2 operator*(Vec2 a, float scale) { return {a.x * scale, a.y * scale}; }
inline Vec2 XY(Vec3 p) { return {p.x, p.y}; }
inline Vec2 Left(Vec2 v) { return {-v.y, v.x}; }
inline float Dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
inline float Length(Vec2 v) { return std::sqrt(Dot(v, v)); }
inline Vec2 Unit(Vec2 v, Vec2 fallback) {
    float length = Length(v);
    return length > .001f ? v * (1.f / length) : fallback;
}

// On a 10 cm opening, the two rounded 5 cm insets can cross by one ULP.
constexpr float GapEntryOffset(float start, float a, float b) {
    const float lo=a+.05f, hi=b-.05f;
    return lo<=hi ? std::clamp(start,lo,hi) : std::midpoint(a,b);
}

// Scenery can span a whole block. Cull by distance to the bounds, not part size.
inline bool ValidSolidPart(const SolidPart& part) {
    const auto& c = part.center;
    const auto& h = part.half;
    return std::isfinite(c.x) && std::isfinite(c.y) && std::isfinite(c.z) &&
           std::isfinite(h.x) && std::isfinite(h.y) && std::isfinite(h.z) &&
           h.x > 0.f && h.y > 0.f && h.z > 0.f && std::isfinite(part.yaw);
}

// Match ride_assets.solid_parts. Measure the face across its longest XY
// edge: a low curb can gain metres of elevation along an uphill street.
template<class Emit>
inline void WallParts(const std::array<Vec3,3>& pts, Emit emit) {
    const float low = std::min({pts[0].z, pts[1].z, pts[2].z});
    const float high = std::max({pts[0].z, pts[1].z, pts[2].z});
    if (high-low < .25f) return;
    int edge = 0;
    float length = 0;
    for (int i=0; i<3; ++i) {
        float len = Length(XY(pts[(i+1)%3])-XY(pts[i]));
        if (len>length) { edge=i; length=len; }
    }
    if (length<.01f) return;
    Vec3 a=pts[edge], b=pts[(edge+1)%3], c=pts[(edge+2)%3];
    if (a.x>b.x || (a.x==b.x && a.y>b.y)) std::swap(a,b);
    Vec2 axis=(XY(b)-XY(a))*(1.f/length);
    float along=Dot(XY(c)-XY(a),axis)/length;
    float rise=std::abs(c.z-a.z-along*(b.z-a.z));
    float side=Dot(XY(c)-XY(a),Left(axis));
    if (rise<.25f || std::abs(side)>.6f*rise) return;
    // Bound the face in the axes of its contour lines. Boxes along the longest edge of a big
    // hillside triangle would reach metres past the slope, onto the road beside it.
    const Vec3 u{b.x-a.x,b.y-a.y,b.z-a.z}, v{c.x-a.x,c.y-a.y,c.z-a.z};
    Vec2 normal{u.y*v.z-u.z*v.y,u.z*v.x-u.x*v.z};
    Vec2 contour=Left(normal)*(1.f/std::max(1e-6f,Length(normal)));
    if (Dot(contour,axis)<0.f) contour=contour*-1.f;
    const float yaw=std::atan2(contour.y,contour.x);
    std::vector<Vec3> face;
    for (Vec3 p : {a,b,c}) face.push_back({Dot(XY(p)-XY(a),contour),Dot(XY(p)-XY(a),Left(contour)),p.z});
    auto clip = [](const std::vector<Vec3>& in, float Vec3::*axis, float limit, float sign) {
        std::vector<Vec3> out;
        for (size_t i=0; i<in.size(); ++i) {
            const Vec3 p=in[i], q=in[(i+1)%in.size()];
            const float dp=sign*(p.*axis-limit), dq=sign*(q.*axis-limit);
            if (dp>=0.f) out.push_back(p);
            if ((dp>0.f && dq<0.f) || (dp<0.f && dq>0.f)) {
                const float t=dp/(dp-dq);
                out.push_back({p.x+(q.x-p.x)*t,p.y+(q.y-p.y)*t,p.z+(q.z-p.z)*t});
            }
        }
        return out;
    };
    auto box = [&](const std::vector<Vec3>& points) {
        if (points.empty()) return;
        Vec3 lo=points[0], hi=points[0];
        for (Vec3 p : points) {
            lo={std::min(lo.x,p.x),std::min(lo.y,p.y),std::min(lo.z,p.z)};
            hi={std::max(hi.x,p.x),std::max(hi.y,p.y),std::max(hi.z,p.z)};
        }
        if (hi.z-lo.z<1e-4f) return;
        const Vec2 center=XY(a)+contour*((lo.x+hi.x)*.5f)+Left(contour)*((lo.y+hi.y)*.5f);
        emit(SolidPart{{center.x,center.y,(lo.z+hi.z)*.5f},
                       {std::max(.025f,(hi.x-lo.x)*.5f),std::max(.025f,(hi.y-lo.y)*.5f),(hi.z-lo.z)*.5f},yaw});
    };
    if (high-low<=2.f) {
        // Along a graded street one box would be as tall everywhere as at the high end.
        const int count=std::clamp(int(std::ceil((high-low-rise-.01f)/.1f)),1,8);
        const auto [first,last]=std::minmax({face[0].x,face[1].x,face[2].x});
        for (int i=0; i<count; ++i) {
            const float from=first+(last-first)*i/count, to=first+(last-first)*(i+1)/count;
            box(count==1 ? face : clip(clip(face,&Vec3::x,from,1.f),&Vec3::x,to,-1.f));
        }
        return;
    }
    if (std::abs(side)<=.5f) return box(face);

    // Bound each <=2 m band of a cliff separately: its foot can extend under the road. Refine
    // the uppermost 2 m, where the crest can still cover a long uphill stretch of pavement.
    for (float top=high; top>low; ) {
        const float bottom=std::max(low,top-(high-top<2.f ? .5f : 2.f));
        box(clip(clip(face,&Vec3::z,top,-1.f),&Vec3::z,bottom,1.f));
        top=bottom;
    }
}

// Broad phase only. Transform the query point into the unmodified model
// basis so a distant origin does not hide a nearby edge of a terrain chunk.
inline bool BoundsInRange(const Pose& pose, const Bounds& bounds, Vec3 point, float range) {
    const Vec3 d{point.x-pose.position.x,point.y-pose.position.y,point.z-pose.position.z};
    auto distance = [&](Vec3 axis, float lo, float hi) {
        const float v=d.x*axis.x+d.y*axis.y+d.z*axis.z;
        return v-std::clamp(v,lo,hi);
    };
    const float x=distance(pose.right,bounds.min.x,bounds.max.x);
    const float y=distance(pose.forward,bounds.min.y,bounds.max.y);
    const float z=distance(pose.up,bounds.min.z,bounds.max.z);
    return x*x+y*y+z*z<=range*range;
}

// Enclose a tilted COL part in an upright box, preserving its local yaw.
// The lattice, trajectory evaluator and independent simulator audit must
// agree on all three axes, including the height of sloped road furniture.
struct UprightBox {
    Vec2 center, right, forward, half;
    float bottom, top;
};

inline UprightBox Upright(const Pose& pose, const SolidPart& part, Vec3 origin) {
    Vec3 c = part.center, h = part.half;
    Vec2 p = XY(pose.position)-XY(origin) + XY(pose.right)*c.x + XY(pose.forward)*c.y + XY(pose.up)*c.z;
    float z = pose.position.z-origin.z + pose.right.z*c.x + pose.forward.z*c.y + pose.up.z*c.z;
    float co = std::cos(part.yaw), si = std::sin(part.yaw);
    Vec2 x = XY(pose.right)*co + XY(pose.forward)*si, y = XY(pose.forward)*co - XY(pose.right)*si;
    Vec2 right = Unit(x, {1,0}), forward = Left(right);
    auto extent = [&](Vec2 axis) {
        return std::abs(Dot(axis,x))*h.x + std::abs(Dot(axis,y))*h.y + std::abs(Dot(axis,XY(pose.up)))*h.z;
    };
    float height = std::abs(pose.right.z*co + pose.forward.z*si)*h.x +
                   std::abs(pose.forward.z*co - pose.right.z*si)*h.y + std::abs(pose.up.z)*h.z;
    return {p, right, forward, {extent(right),extent(forward)}, z-height, z+height};
}

// Work relative to the vehicle to preserve precision far from the map origin.
struct Knot {
    Vec2 p, tangent;
    float z{}, curvature{};
    float station{};
};

struct Segment {
    float start, end; // distance along the GPS polyline, zero at ego projection
    Vec2 origin, axis;
    float z0, z1;
    std::vector<Lane> lanes;
    std::vector<Lane> opposingLanes;
};

inline std::vector<Segment> Corridor(const RoadAhead& road, Vec3 origin, float preview) {
    std::vector<Segment> result;
    if (!road.match) return result;
    const auto& nodes = road.waypoints;
    float start = 0.f;
    for (size_t i = 0; i + 1 < nodes.size() && start < preview; ++i) {
        const auto& a = nodes[i];
        const auto& b = nodes[i + 1];
        auto* link = a.LinkTo(b.nodeId);
        if (!link || !link->lanes) break;
        Vec2 delta = XY(b.position) - XY(a.position);
        float length = Length(delta);
        if (!(length > .01f)) break;
        if (i == 0) start = -road.match->fraction * length;
        Vec2 axis = delta * (1.f / length);
        Segment seg{start, start + length, XY(a.position) - XY(origin), axis,
                    a.position.z - road.match->projected.z, b.position.z - road.match->projected.z, {}};
        for (auto lane : *link->lanes) {
            lane.anchor = lane.anchor - XY(origin);
            if (lane.direction == -1) seg.opposingLanes.push_back(lane);
            if (lane.direction != 1) continue;
            seg.lanes.push_back(lane);
        }
        if (seg.lanes.empty()) break; // no continuation through unknown or opposing-only links
        std::sort(seg.lanes.begin(), seg.lanes.end(), [](const Lane& l, const Lane& r) {
            return l.index < r.index;
        });
        std::sort(seg.opposingLanes.begin(), seg.opposingLanes.end(), [](const Lane& l, const Lane& r) {
            return l.index < r.index;
        });
        start = seg.end;
        if (start > 0) result.push_back(std::move(seg));
    }
    return result;
}

// Height of the road nearest to a point. The station range keeps a ramp from taking the height
// of the road it crosses.
inline float RoadHeight(const std::vector<Segment>& segments, Vec2 p, float from = -1e6f, float to = 1e6f) {
    float best = 1e12f, z = 0.f;
    for (const auto& s : segments) {
        if (s.end < from || s.start > to) continue;
        const float along = std::clamp(Dot(p - s.origin, s.axis), 0.f, s.end - s.start);
        const Vec2 aside = p - s.origin - s.axis * along;
        const float d2 = Dot(aside, aside);
        if (d2 >= best) continue;
        best = d2;
        z = s.z0 + (s.z1 - s.z0) * along / (s.end - s.start);
    }
    return z;
}

// The nearest link changes suddenly inside a bend, but the road has no step there.
inline float FollowHeight(float before, float road, float distance) {
    constexpr float kMaxGrade = .35f;
    return before + std::clamp(road - before, -kMaxGrade * distance, kMaxGrade * distance);
}

// Adjacent offset links need not meet at the GPS node. Join their lane
// midpoints to avoid a discontinuity moving through the sampling window.
struct Guide {
    const std::vector<Segment>& segments;
    size_t lane;
    float bias;

    Vec2 OnLink(const Segment& s, float station) const {
        const auto& anchor = s.lanes[std::min(lane, s.lanes.size() - 1)].anchor;
        Vec2 right{s.axis.y, -s.axis.x};
        return s.origin + s.axis * (station - s.start) + right * (Dot(anchor - s.origin, right) + bias);
    }

    Vec2 At(float station) const {
        const Segment* prev = nullptr;
        for (const auto& seg : segments) {
            float end = (seg.start + seg.end) * .5f;
            if (station <= end) {
                if (!prev) return OnLink(seg, station);
                float begin = (prev->start + prev->end) * .5f;
                Vec2 p = OnLink(*prev, begin);
                return p + (OnLink(seg, end) - p) * ((station - begin) / (end - begin));
            }
            prev = &seg;
        }
        return OnLink(segments.back(), station);
    }

    Knot Target(float station) const {
        // Smooth position and estimate derivatives over five guide samples.
        // Both incident splines share the tangent and curvature at each knot.
        Vec2 a = At(station - 4), b = At(station - 2), c = At(station);
        Vec2 d = At(station + 2), e = At(station + 4);
        Vec2 first = ((e - a) * 2 + (d - b)) * (1.f / 20);
        Vec2 tangent = Unit(first, segments.front().axis);
        Vec2 p = (a + e + (b + d) * 2 + c * 3) * (1.f / 9);
        Vec2 second = ((a + e) * 2 - (b + d) - c * 2) * (1.f / 28);
        const Segment* s = &segments.back();
        for (const auto& seg : segments) {
            if (station <= seg.end) {
                s = &seg;
                break;
            }
        }
        float fraction = (station - s->start) / (s->end - s->start);
        float speedSq = std::max(0.25f, Dot(first, first));
        return {p, tangent, s->z0 + (s->z1 - s->z0) * fraction,
                Dot(Left(tangent), second) / speedSq, station};
    }
};

inline size_t HomeLane(const std::vector<Segment>& segments) {
    size_t home = 0;
    for (size_t i=1;i<segments.front().lanes.size();++i)
        if (Length(Guide{segments,i,0}.At(0)) < Length(Guide{segments,home,0}.At(0))) home=i;
    return home;
}

// Quintic Hermite interpolation. For a chord-scaled parameter, normal
// acceleration = signed curvature * tangent speed squared. This gives G2 joins.
struct Quintic {
    Vec2 p, v, a, b, c, d;

    Quintic(const Knot& from, const Knot& to, float scale) {
        p = from.p;
        v = from.tangent * scale;
        a = Left(from.tangent) * (.5f * from.curvature * scale * scale);
        Vec2 dp = to.p - p - v - a;
        Vec2 dv = to.tangent * scale - v - a * 2;
        Vec2 da = Left(to.tangent) * (to.curvature * scale * scale) - a * 2;
        b = dp * 10 - dv * 4 + da * .5f;
        c = dp * -15 + dv * 7 - da;
        d = dp * 6 - dv * 3 + da * .5f;
    }

    Vec2 Position(float t) const { return p + (v + (a + (b + (c + d * t) * t) * t) * t) * t; }
    Vec2 Velocity(float t) const { return v + (a * 2 + (b * 3 + (c * 4 + d * (5*t)) * t) * t) * t; }
    Vec2 Acceleration(float t) const { return a * 2 + (b * 6 + (c * 12 + d * (20*t)) * t) * t; }
};

// Local builder only; no buffers or state survive the call. Integrate arc length
// on a finer grid, then evaluate the polynomial at the requested spacing.
struct Sampler {
    const std::vector<Segment>& road;
    float spacing;
    CandidatePath path;
    float distance{}, next{};

    bool Append(const Knot& from, const Knot& to, bool last) {
        float chord = Length(to.p - from.p);
        if (!(chord > .01f && chord < 500.f)) return false;
        Quintic curve(from, to, chord);
        int steps = std::max(12, static_cast<int>(std::ceil(3.f * chord / spacing)));
        Vec2 prev = from.p;
        float prevZ = from.z;
        for (int i = 1; i <= steps; ++i) {
            float t = float(i) / steps;
            Vec2 point = curve.Position(t);
            Vec2 delta = point - prev;
            // A long curve can span a crest or a dip, so follow the road instead of a line between its ends.
            const float z = FollowHeight(prevZ, RoadHeight(road, point, from.station - 1.f, to.station + 1.f), Length(delta));
            const float dz = z - prevZ;
            float ds = std::sqrt(Dot(delta, delta) + dz * dz);
            float end = distance + ds;
            if (!std::isfinite(end) || end > 1000.f) return false;
            while (next <= end || (last && i == steps && end - path.LengthM() > .001f)) {
                float at = std::min(next, end);
                const float part = ds > 0 ? (at - distance) / ds : 1.f;
                float u = (i - 1 + part) / steps;
                Vec2 v = curve.Velocity(u);
                float speed = Length(v);
                if (!(speed > .0001f)) return false;
                float curvature = Dot(Left(v), curve.Acceleration(u)) / (speed * speed * speed);
                Vec2 xy = curve.Position(u);
                path.points.push_back({{xy.x, xy.y, prevZ + dz * part}, std::atan2(-v.x, v.y), curvature, at});
                path.maxAbsCurvaturePerM = std::max(path.maxAbsCurvaturePerM, std::abs(curvature));
                next += spacing;
            }
            distance = end;
            prev = point;
            prevZ = z;
        }
        return true;
    }
};

} // namespace selfdrive::planning::geometry
