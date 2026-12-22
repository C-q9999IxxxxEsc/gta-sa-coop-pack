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
    const float yaw=std::atan2(axis.y,axis.x);
    if (high-low<=2.f || std::abs(side)<=.5f) {
        Vec2 center=(XY(a)+XY(b)+Left(axis)*side)*.5f;
        emit(SolidPart{{center.x,center.y,(low+high)*.5f},
                       {length*.5f,std::max(.025f,std::abs(side)*.5f),(high-low)*.5f},yaw});
        return;
    }

    // A cliff's foot can extend under the road. Bound each <=2 m band
    // independently in the face's XY axes. The extrema are all on edges.
    const Vec3 local[]={{0,0,a.z},{length,0,b.z},{along*length,side,c.z}};
    // At the crest even a 2 m band can cover a long uphill stretch of
    // pavement. Refine just the uppermost 2 m to half-metre intervals.
    for (float top=high; top>low; ) {
        const float bottom=std::max(low,top-(high-top<2.f ? .5f : 2.f));
        float xmin=length, xmax=0, ymin=std::max(0.f,side), ymax=std::min(0.f,side);
        for (int j=0; j<3; ++j) {
            Vec3 u=local[j], v=local[(j+1)%3];
            if (u.z>v.z) std::swap(u,v);
            if (u.z>top || v.z<bottom || u.z==v.z) continue;
            for (float z : {std::max(bottom,u.z),std::min(top,v.z)}) {
                Vec2 p=XY(u)+(XY(v)-XY(u))*((z-u.z)/(v.z-u.z));
                xmin=std::min(xmin,p.x); xmax=std::max(xmax,p.x);
                ymin=std::min(ymin,p.y); ymax=std::max(ymax,p.y);
            }
        }
        Vec2 center=XY(a)+axis*((xmin+xmax)*.5f)+Left(axis)*((ymin+ymax)*.5f);
        emit(SolidPart{{center.x,center.y,(bottom+top)*.5f},
                       {std::max(.025f,(xmax-xmin)*.5f),std::max(.025f,(ymax-ymin)*.5f),
                        (top-bottom)*.5f},yaw});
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
                Dot(Left(tangent), second) / speedSq};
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
    Vec3 origin;
    float spacing;
    CandidatePath path;
    float distance{}, next{};

    bool Append(const Knot& from, const Knot& to, bool last) {
        float chord = Length(to.p - from.p);
        if (!(chord > .01f && chord < 500.f)) return false;
        Quintic curve(from, to, chord);
        int steps = std::max(12, static_cast<int>(std::ceil(3.f * chord / spacing)));
        Vec2 prev = from.p;
        float dz = (to.z - from.z) / steps;
        for (int i = 1; i <= steps; ++i) {
            float t = float(i) / steps;
            Vec2 point = curve.Position(t);
            Vec2 delta = point - prev;
            float ds = std::sqrt(Dot(delta, delta) + dz * dz);
            float end = distance + ds;
            if (!std::isfinite(end) || end > 1000.f) return false;
            while (next <= end || (last && i == steps && end - path.LengthM() > .001f)) {
                float at = std::min(next, end);
                float u = ds > 0 ? (i - 1 + (at - distance) / ds) / steps : t;
                Vec2 v = curve.Velocity(u);
                float speed = Length(v);
                if (!(speed > .0001f)) return false;
                float curvature = Dot(Left(v), curve.Acceleration(u)) / (speed * speed * speed);
                Vec2 xy = curve.Position(u) + XY(origin);
                float z = origin.z + from.z + (to.z - from.z) * u;
                path.points.push_back({{xy.x, xy.y, z}, std::atan2(-v.x, v.y), curvature, at});
                path.maxAbsCurvaturePerM = std::max(path.maxAbsCurvaturePerM, std::abs(curvature));
                next += spacing;
            }
            distance = end;
            prev = point;
        }
        return true;
    }
};

} // namespace selfdrive::planning::geometry
