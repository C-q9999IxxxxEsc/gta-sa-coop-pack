#include "path_geometry.h"

namespace selfdrive::planning {
namespace {
using namespace geometry;
constexpr float kHardMargin = .05f;
constexpr float kInitialEscapeWindowM = 3.f;
constexpr float kCurvatureTolerance = .0001f;

bool Finite(Vec2 v) { return std::isfinite(v.x) && std::isfinite(v.y); }
bool Finite(Vec3 v) { return Finite(XY(v)) && std::isfinite(v.z); }
bool Finite(const Knot& k) {
    return Finite(k.p) && Finite(k.tangent) && std::isfinite(k.z) && std::isfinite(k.curvature);
}
bool ValidPart(const SolidPart& part) {
    const auto h=part.half;
    return Finite(part.center) && Finite(h) && std::isfinite(part.yaw) &&
           h.x>=0 && h.y>=0 && h.z>=0;
}

struct Box {
    Vec2 center, right, forward, half;
    float bottom, top;
    bool dynamic;
    float pass; // a car whose bottom is higher drives over it

    float Radius(Vec2 axis) const {
        return std::abs(Dot(right, axis))*half.x + std::abs(Dot(forward, axis))*half.y;
    }
    float Gap(const Box& other) const {
        Vec2 d = other.center - center;
        float gap = -1e6f;
        for (auto axis : {right, forward, other.right, other.forward})
            gap = std::max(gap, std::abs(Dot(d, axis)) - Radius(axis) - other.Radius(axis));
        return gap;
    }
};

SolidPart Part(Bounds b) {
    return {{(b.min.x+b.max.x)/2, (b.min.y+b.max.y)/2, (b.min.z+b.max.z)/2},
            {(b.max.x-b.min.x)/2, (b.max.y-b.min.y)/2, (b.max.z-b.min.z)/2}, 0};
}

Box Footprint(SolidPart part, Vec2 p, Vec2 tangent, float z, bool dynamic) {
    Vec2 right{tangent.y, -tangent.x};
    Vec2 center = p + right*part.center.x + tangent*part.center.y;
    return {center, right, tangent, XY(part.half), z+part.center.z-part.half.z, z+part.center.z+part.half.z, dynamic,
            z+part.center.z+part.half.z-kStepHeightM};
}

// Obstacle coordinates are relative to the starting pose, on north-up axes.
// Collapse the recorded 3D orientation to an enclosing upright box.
std::vector<Box> Obstacles(const WorldSnapshot& w, const std::vector<Segment>& segments,
                           float horizon, float width, Lattice& lattice) {
    Vec3 origin = w.ego.motion.pose.position;
    std::vector<Box> boxes;
    auto add = [&](const Pose& pose, SolidPart part, bool dynamic) {
        if (!ValidPart(part)) return;
        auto [p,right,forward,half,bottom,top] = Upright(pose,part,origin);
        // A corrupt transform must not enter clearance reductions or the interval sort.
        if (!Finite(p) || !Finite(right) || !Finite(half) ||
            !std::isfinite(bottom) || !std::isfinite(top)) return;
        Vec3 h = part.half;
        float pad = h.x+h.y+h.z;
        if (std::abs(p.x)>horizon+width+pad || std::abs(p.y)>horizon+width+pad) return;
        Box b{p, right, forward, half, bottom, top, dynamic, PassHeight(part,top)};
        for (const auto& seg : segments) {
            float t = std::clamp(Dot(p-seg.origin,seg.axis), 0.f, seg.end-seg.start);
            float deck = seg.z0 + (seg.z1-seg.z0)*t/(seg.end-seg.start);
            if (b.bottom > deck+2 || b.top < deck-1.5f ||
                Length(p-seg.origin-seg.axis*t) > width+b.half.x+b.half.y) continue;
            boxes.push_back(b);
            if (!dynamic && b.bottom < deck+1 && b.top > deck-.65f)
                lattice.obstacles.push_back({{p.x,p.y,(bottom+top)/2},{half.x,half.y,(top-bottom)/2},std::atan2(right.y,right.x)});
            break;
        }
    };
    // A parked car cannot vacate a Follow path during the tight-margin retry.
    for (const auto& car : w.vehicles)
        if (car.profile.bounds) add(car.motion.pose, Part(*car.profile.bounds), !car.IsParked());
    for (const auto& ped : w.pedestrians)
        add(ped.motion.pose, {{}, {.4f,.4f,1}, 0}, true);
    for (const auto& o : w.objects) {
        if (!o.collisionEnabled) continue;
        bool moving = o.velocityMps && Length(XY(*o.velocityMps)) > .2f;
        if (o.solids) {
            for (auto part : *o.solids) add(o.pose, part, moving);
        } else if (o.model.bounds) {
            add(o.pose, Part(*o.model.bounds), moving);
        }
    }
    return boxes;
}

struct Clearance {
    float fixed = 1e6f, traffic = 1e6f;
    void Check(const Box& car, const std::vector<Box>& boxes) {
        for (const auto& b : boxes) {
            if (b.bottom > car.top || car.bottom > b.pass) continue;
            Vec2 delta = b.center-car.center;
            float range = b.half.x+b.half.y+car.half.x+car.half.y+4;
            if (std::abs(delta.x)>range || std::abs(delta.y)>range) continue;
            auto& gap = b.dynamic ? traffic : fixed;
            gap = std::min(gap,car.Gap(b));
        }
    }
    void Add(const Clearance& other) {
        fixed = std::min(fixed,other.fixed);
        traffic = std::min(traffic,other.traffic);
    }
    int Status(float margin) const { return fixed < margin ? 2 : traffic < margin ? 1 : 0; }
};

// Boxes that Clearance::Check could count at some point of the path, in the same order.
void Nearby(const CandidatePath& path, const std::vector<Box>& boxes, SolidPart ego, std::vector<Box>& out) {
    out.clear();
    Vec2 lo=XY(path.points.front().position), hi=lo;
    for (const auto& p : path.points) {
        lo={std::min(lo.x,p.position.x),std::min(lo.y,p.position.y)};
        hi={std::max(hi.x,p.position.x),std::max(hi.y,p.position.y)};
    }
    const float reach=std::abs(ego.center.x)+std::abs(ego.center.y)+ego.half.x+ego.half.y+4.01f;
    for (const auto& b : boxes) {
        const float range=reach+b.half.x+b.half.y;
        if (b.center.x>=lo.x-range && b.center.x<=hi.x+range &&
            b.center.y>=lo.y-range && b.center.y<=hi.y+range) out.push_back(b);
    }
}

struct Node {
    Knot knot;
    float offset;
    float clearance{};
    float fixedClearance{1e6f};
};
struct Edge {
    int from, to;
    CandidatePath curve;
    int status;
    std::vector<Clearance> gaps; // one per checked sample, shared by branches using this edge
};
constexpr int kMaxLayers=4;
struct Branch {
    std::vector<int> edges;
    std::array<float,kMaxLayers> offsets{}; // one per layer, including skipped layers
    float excursion{}, variation{}, peakCurvature{};
    bool occupied{};
};

struct Section {
    Knot mid;
    float lo, hi;
};

bool StaticBlocked(float prevFixed, float currFixed, float activeMargin, float hardMargin) {
    if (currFixed < hardMargin) return true;
    return currFixed < activeMargin && currFixed < prevFixed - .005f;
}

// Locate crossings in route order. A long chord must still pass through the
// skipped road sections, and its offsets must be comparable to shorter edges.
bool CrossSections(const CandidatePath& path, const std::array<Section,kMaxLayers>& sections,
                   int count, Branch& branch) {
    size_t i=1;
    for (int layer=0;layer<count;++layer) {
        const auto& [mid,lo,hi]=sections[layer];
        auto along = [&](size_t j) { return Dot(XY(path.points[j].position)-mid.p,mid.tangent); };
        while (i<path.points.size() && along(i)<0) ++i;
        if (i==path.points.size() || along(i-1)>0) return false;
        const Vec3 a=path.points[i-1].position, b=path.points[i].position;
        const float before=along(i-1);
        const float t=-before/std::max(.0001f,along(i)-before);
        const Vec2 delta=XY(a)+(XY(b)-XY(a))*t-mid.p;
        const float d=Dot(delta,{mid.tangent.y,-mid.tangent.x});
        if (!std::isfinite(d) || d<lo || d>hi || std::abs(a.z+(b.z-a.z)*t-mid.z)>1.5f) return false;
        branch.offsets[layer]=d;
    }
    return true;
}

// Sample the oriented footprint at small intervals, including both endpoints. A
// moving or queued vehicle or a pedestrian makes the connection conditional.
Edge Connect(int from, int to, const std::vector<Node>& nodes, const std::vector<Box>& boxes,
             SolidPart ego, float spacing, float limit, float startFixed,
             float activeMargin, float hardMargin, const std::vector<Segment>& road) {
    const Knot& a = nodes[from].knot;
    const Knot& b = nodes[to].knot;
    Sampler sample{road,spacing};
    sample.path.points.push_back({{a.p.x,a.p.y,a.z},std::atan2(-a.tangent.x,a.tangent.y),a.curvature,0});
    sample.next = spacing;
    if (!sample.Append(a,b,true) || sample.path.maxAbsCurvaturePerM > limit+kCurvatureTolerance)
        return {from,to,{},3};
    static thread_local std::vector<Box> nearby;
    if (!boxes.empty()) Nearby(sample.path,boxes,ego,nearby);
    if (boxes.empty() || nearby.empty()) return {from,to,std::move(sample.path),0};
    std::vector<Clearance> gaps;
    gaps.reserve(sample.path.points.size());
    Clearance gap;
    const bool escapeWindow = from == 0 && startFixed > hardMargin && startFixed < activeMargin;
    bool clearedMargin = !escapeWindow;
    float prevFixed = startFixed;
    float statusFixed = escapeWindow ? 1e6f : startFixed;
    for (size_t i = 0; i < sample.path.points.size(); ++i) {
        const auto& p = sample.path.points[i];
        Vec2 tangent{-std::sin(p.headingRad),std::cos(p.headingRad)};
        const Box footprint = Footprint(ego,XY(p.position),tangent,p.position.z,false);
        Clearance pointGap;
        pointGap.Check(footprint,nearby);
        gaps.push_back(pointGap);
        gap.Add(pointGap);
        const float pointFixed = pointGap.fixed;
        const bool passedEscapeWindow = p.distanceM > kInitialEscapeWindowM ||
            (i + 1 == sample.path.points.size());
        if (StaticBlocked(prevFixed,pointFixed,activeMargin,hardMargin) ||
            (clearedMargin && pointFixed < activeMargin) ||
            (escapeWindow && !clearedMargin && pointFixed < activeMargin && passedEscapeWindow)) {
            return {from,to,std::move(sample.path),2,std::move(gaps)};
        }
        if (escapeWindow && pointFixed >= activeMargin) clearedMargin = true;
        if (clearedMargin) statusFixed = std::min(statusFixed,pointFixed);
        prevFixed = pointFixed;
    }
    const int status = statusFixed < activeMargin ? 2 : gap.traffic < activeMargin ? 1 : 0;
    return {from,to,std::move(sample.path),status,std::move(gaps)};
}

void Materialize(Lattice& lattice, const Branch& branch, const std::vector<Edge>& edges,
                 const std::vector<Box>& boxes, Vec3 origin, SolidPart ego, PathId id,
                 float initialFixed, float activeMargin, float hardMargin) {
    CandidatePath path;
    path.id = id;
    path.lateralOffsetM = branch.excursion;
    Clearance gap;
    bool blocked = false;
    const bool escapeWindow = initialFixed > hardMargin && initialFixed < activeMargin;
    bool clearedMargin = !escapeWindow;
    float prevFixed = initialFixed;
    size_t count = 0;
    for (int index : branch.edges) count += edges[index].curve.points.size();
    path.points.reserve(count);
    for (int index : branch.edges) {
        const auto& edge = edges[index];
        float base = path.LengthM();
        for (size_t i = 0; i < edge.curve.points.size(); ++i) {
            auto point = edge.curve.points[i];
            if (point.distanceM==0 && !path.points.empty()) continue;
            // Escape and stop rules depend on the branch prefix; the actual
            // footprint gaps don't. A blocked direct edge can have an unchecked tail.
            Clearance pointGap;
            if (i < edge.gaps.size()) pointGap = edge.gaps[i];
            else if (!edge.gaps.empty()) {
                Vec2 tangent{-std::sin(point.headingRad),std::cos(point.headingRad)};
                pointGap.Check(Footprint(ego,XY(point.position),tangent,point.position.z,false),boxes);
            }
            Clearance next = gap;
            next.Add(pointGap);
            const float distanceM = base + point.distanceM;
            const float pointFixed = pointGap.fixed;
            const bool passedEscapeWindow = distanceM > kInitialEscapeWindowM;
            if (StaticBlocked(prevFixed,pointFixed,activeMargin,hardMargin) ||
                (clearedMargin && pointFixed < activeMargin) ||
                (escapeWindow && !clearedMargin && pointFixed < activeMargin && passedEscapeWindow) ||
                (id.family == PathFamily::Stop && next.traffic < activeMargin)) {
                blocked = true;
                break;
            }
            if (escapeWindow && pointFixed >= activeMargin) clearedMargin = true;
            prevFixed = pointFixed;
            gap = next;
            point.position.x += origin.x;
            point.position.y += origin.y;
            point.position.z += origin.z;
            point.distanceM = distanceM;
            path.points.push_back(point);
            path.maxAbsCurvaturePerM = std::max(path.maxAbsCurvaturePerM,std::abs(point.curvaturePerM));
        }
        if (blocked) break;
    }
    if (id.family == PathFamily::Stop) {
        if (!blocked) return;
        // A stopping location only. Whether braking can reach it is a timing question.
        float end = std::max(0.f,path.LengthM() - 1.f);
        while (path.points.size() > 2 && path.LengthM() > end) path.points.pop_back();
        if (path.points.size() < 2) {
            float heading = 0.f;
            if (!branch.edges.empty() && !edges[branch.edges.front()].curve.points.empty())
                heading = edges[branch.edges.front()].curve.points.front().headingRad;
            const PathPoint here{origin,heading,0.f,0.f};
            path.points.assign(2,here);
        }
        gap = {};
        path.maxAbsCurvaturePerM = 0;
        for (const auto& p : path.points) {
            Vec2 t{-std::sin(p.headingRad),std::cos(p.headingRad)};
            gap.Check(Footprint(ego,XY(p.position)-XY(origin),t,p.position.z-origin.z,false),boxes);
            path.maxAbsCurvaturePerM = std::max(path.maxAbsCurvaturePerM,std::abs(p.curvaturePerM));
        }
    } else if (blocked) return;
    if (path.points.size()<2) return;
    path.staticGapM = gap.fixed>4 ? -1 : gap.fixed;
    path.trafficGapM = gap.traffic>4 ? -1 : std::max(0.f,gap.traffic);
    path.trafficOverlap = gap.traffic < activeMargin;
    lattice.paths.push_back(std::move(path));
}
} // namespace

namespace {
Lattice BuildLatticePass(const WorldSnapshot& w, const GenerationConfig& cfg, float activeMargin) {
    using namespace geometry;
    Lattice out;
    const auto& car = w.ego;
    const auto& pose = car.motion.pose;
    float base = car.profile.wheelbaseM.value_or(0), lock = car.profile.steeringLockRad.value_or(0);
    if (!w.road.match || !car.profile.bounds || !std::isfinite(base) ||
        !(base>.1f && lock>0 && lock<1.57f) || !Finite(pose.position) ||
        !std::isfinite(pose.headingRad) || !std::isfinite(car.steerRad) ||
        !std::isfinite(w.road.match->fraction) || !std::isfinite(w.road.match->projected.z)) return out;
    SolidPart ego = Part(*car.profile.bounds);
    const float preview=car.motion.SpeedMps()*cfg.previewSeconds;
    if (!ValidPart(ego) || !std::isfinite(preview)) return out;
    float horizon = std::min({cfg.localPreviewM, 60.f, std::clamp(preview,cfg.minPreviewM,cfg.maxPreviewM)});
    auto segments = Corridor(w.road,pose.position,horizon+4);
    if (segments.empty()) return out;
    for (const auto& seg : segments) {
        if (!Finite(seg.origin) || !Finite(seg.axis) || !std::isfinite(seg.start) ||
            !std::isfinite(seg.end) || !(seg.end>seg.start) ||
            !std::isfinite(seg.z0) || !std::isfinite(seg.z1)) return out;
    }
    horizon = std::min(horizon,segments.back().end);
    if (horizon<1) return out;
    float limit = std::tan(lock)/base;
    float spacing = std::min(.5f,cfg.spacingM);
    auto boxes = Obstacles(w,segments,horizon,10+cfg.roadsideM,out);
    Knot start{{},{-std::sin(pose.headingRad),std::cos(pose.headingRad)},0,
               std::tan(std::clamp(car.steerRad,-lock,lock))/base};
    size_t home = HomeLane(segments);
    Guide guide{segments,home,0};
    const Knot here = guide.Target(0);
    const float startOffset = Dot(start.p-here.p,{here.tangent.y,-here.tangent.x});
    if (!Finite(here) || !std::isfinite(startOffset)) return out;
    Clearance initial;
    initial.Check(Footprint(ego,{},start.tangent,0,false),boxes);
    std::vector<Node> nodes{{start,startOffset,
                             std::min(initial.fixed,initial.traffic),initial.fixed}};
    out.nodes.push_back({{},initial.Status(activeMargin)});
    std::vector<Edge> edges;
    std::vector<Branch> branches(1);
    Branch direct;
    int prevBegin=0, prevEnd=1, directStart=0;
    bool directValid=true;
    std::array<Section,kMaxLayers> sections{};
    int layers = std::clamp(int(std::round(horizon/13.f)),1,kMaxLayers);
    int firstBlocker=-1;
    // Finish a close dodge sooner, leaving room for a lane-width quintic
    // (peak curvature about 6 * lateral shift / length²) at steering lock.
    const float first = std::min(horizon/layers,std::max(10.f,std::sqrt(6.f*3.8f/limit)));
    const float step = layers>1 ? (horizon-first)/(layers-1) : horizon;
    for (int level=1;level<=layers;++level) {
        float station = level==layers ? horizon : first+(level-1)*step;
        Knot mid = guide.Target(station);
        if (!Finite(mid)) return {};
        Vec2 right{mid.tangent.y,-mid.tangent.x};
        int begin = int(nodes.size());
        auto add = [&](Knot k, float offset) {
            Clearance gap;
            gap.Check(Footprint(ego,k.p,k.tangent,k.z,false),boxes);
            const Node node{k,offset,std::min(gap.fixed,gap.traffic),gap.fixed};
            const LatticeNode view{k.p,gap.Status(activeMargin)};
            for (int i=begin;i<int(nodes.size());++i) {
                if (std::abs(nodes[i].offset-offset)>=.4f) continue;
                const int status=out.nodes[i].status;
                // Follow and Stop need the original home knot. Keep a better
                // squeeze beside it, still checking for other nearby samples.
                if (i==begin && view.status<status) continue;
                if (i!=begin && (view.status<status ||
                    (view.status==status && node.clearance>nodes[i].clearance))) {
                    nodes[i]=node;
                    out.nodes[i]=view;
                }
                return;
            }
            if (int(nodes.size())-begin>=10) {
                // Keep home for Follow/Stop. Prefer clear samples over traffic
                // and traffic over solids, preserving earlier choices on ties.
                int worst=begin+1;
                for (int i=worst+1;i<int(nodes.size());++i)
                    if (out.nodes[i].status>=out.nodes[worst].status) worst=i;
                if (view.status<out.nodes[worst].status) {
                    nodes[worst]=node;
                    out.nodes[worst]=view;
                }
                return;
            }
            out.nodes.push_back(view);
            nodes.push_back(node);
        };
        add(mid,0);
        float lo=0, hi=0;
        auto addOffset = [&](float d) {
            if (!std::isfinite(d) || d<lo-cfg.roadsideM || d>hi+cfg.roadsideM) return;
            // Positive d is right, positive curvature turns left. A nonpositive
            // arc-length factor means a cusp or a folded offset. Check steering
            // lock before dividing so a near-cusp cannot consume a node slot.
            const float scale = 1.f + mid.curvature*d;
            if (!std::isfinite(scale) || !(scale>0.f) ||
                std::abs(mid.curvature) > (limit+kCurvatureTolerance)*scale) return;
            const Knot k{mid.p+right*d,mid.tangent,mid.z,mid.curvature/scale,station};
            if (Finite(k)) add(k,d);
        };
        for (const auto& seg : segments) {
            if (seg.end<station) continue;
            for (size_t lane=0;lane<seg.lanes.size();++lane) {
                Knot k = Guide{segments,lane,0}.Target(station);
                float d = Dot(k.p-mid.p,right);
                if (!Finite(k) || !std::isfinite(d)) continue;
                lo=std::min(lo,d);hi=std::max(hi,d);
                add(k,d);
            }
            const auto& homeAnchor = seg.lanes[std::min(home, seg.lanes.size()-1)].anchor;
            for (const auto& lane : seg.opposingLanes)
                addOffset(Dot(lane.anchor-homeAnchor,right));
            break;
        }
        sections[level-1]={mid,lo-cfg.roadsideM,hi+cfg.roadsideM};
        // Project blockers into this road cross-section. The open intervals
        // between expanded bounds are possible centers for the car.
        std::vector<std::pair<float,float>> intervals;
        bool obstructed=false;
        for (const auto& b : boxes) {
            if (mid.z+ego.center.z-ego.half.z>b.pass || b.bottom>mid.z+ego.center.z+ego.half.z) continue;
            Vec2 delta = b.center-mid.p;
            if (std::abs(Dot(delta,mid.tangent))>step*.62f+b.Radius(mid.tangent)) continue;
            float d=Dot(delta,right), width=b.Radius(right)+ego.half.x+activeMargin;
            if (!std::isfinite(d-width) || !std::isfinite(d+width)) continue;
            if (d+width<lo-cfg.roadsideM || d-width>hi+cfg.roadsideM) continue;
            intervals.emplace_back(d-width,d+width);
            if (d+width>=std::min(lo,startOffset) && d-width<=std::max(hi,startOffset)) obstructed=true;
        }
        std::vector<std::pair<float,float>> gaps;
        if (obstructed) {
            if (firstBlocker<0) firstBlocker=level-1;
            std::sort(intervals.begin(),intervals.end());
            float cursor=lo-cfg.roadsideM;
            for (auto [a,b] : intervals) {
                if (a-cursor>=.1f) gaps.emplace_back(cursor,a);
                cursor=std::max(cursor,b);
            }
            if (hi+cfg.roadsideM-cursor>=.1f) gaps.emplace_back(cursor,hi+cfg.roadsideM);
            // Give each opening a center before spending slots on extra samples.
            auto distance = [&](auto g) { return std::abs(std::midpoint(g.first,g.second)-startOffset); };
            std::stable_sort(gaps.begin(),gaps.end(),[&](auto a,auto b){return distance(a)<distance(b);});
            for (auto [a,b] : gaps) addOffset(std::midpoint(a,b));
        }
        if (cfg.roadsideCandidateOffsetM > 0.f) {
            addOffset(lo-cfg.roadsideCandidateOffsetM);
            addOffset(hi+cfg.roadsideCandidateOffsetM);
        }
        Vec2 approach = level==1 ? start.tangent : nodes[prevBegin].knot.tangent;
        if (Dot(approach,mid.tangent)<.94f) {
            addOffset(-1.1f);
            addOffset(1.1f);
        }
        for (auto [a,b] : gaps) addOffset(GapEntryOffset(startOffset,a,b));
        for (auto [a,b] : gaps) addOffset(a<0?a:b);
        int end=int(nodes.size());
        int edgeBegin=int(edges.size());
        for (int i=prevBegin;i<prevEnd;++i) {
            for (int j=begin;j<end;++j) {
                const float startFixed = i == 0 ? initial.fixed : nodes[i].fixedClearance;
                auto e=Connect(i,j,nodes,boxes,ego,spacing,limit,startFixed,
                               activeMargin,kHardMargin,segments);
                out.edges.push_back({i,j,e.status});
                if (directValid && i==directStart && j==begin) {
                    if (e.status!=3) direct.edges.push_back(int(edges.size()));
                    if (e.status>=2) directValid=false;
                }
                edges.push_back(std::move(e));
            }
        }
        directStart=begin;
        std::vector<Branch> next;
        auto extend = [&](Branch candidate, int index) {
            const auto& edge=edges[index];
            candidate.edges.push_back(index);
            candidate.occupied |= edge.status==1;
            candidate.peakCurvature=std::max(candidate.peakCurvature,edge.curve.maxAbsCurvaturePerM);
            candidate.offsets[level-1]=nodes[edge.to].offset;
            // Edges from ego include every crossing populated by CrossSections.
            // Later edges only add the adjacent layer.
            float previous=nodes[edge.from].offset;
            for (int i=edge.from==0 ? 0 : level-1; i<level; ++i) {
                const float d=candidate.offsets[i];
                candidate.variation+=std::abs(d-previous);
                if (std::abs(d)>std::abs(candidate.excursion)) candidate.excursion=d;
                previous=d;
            }
            next.push_back(std::move(candidate));
        };
        for (const auto& b : branches) {
            int i=b.edges.empty()?0:edges[b.edges.back()].to;
            for (int j=begin;j<end;++j) {
                int index=edgeBegin+(i-prevBegin)*(end-begin)+j-begin;
                if (edges[index].status<2) extend(b,index);
            }
        }
        // A single quintic from ego can spread the shift over the entire
        // available distance. Subsequent edges still join adjacent layers.
        if (level>1) {
            for (int j=begin;j<end;++j) {
                auto edge=Connect(0,j,nodes,boxes,ego,spacing,limit,initial.fixed,
                                  activeMargin,kHardMargin,segments);
                Branch skip;
                if (edge.status<2 && !CrossSections(edge.curve,sections,level-1,skip)) continue;
                out.edges.push_back({0,j,edge.status});
                edges.push_back(std::move(edge));
                if (edges.back().status<2) extend(std::move(skip),int(edges.size())-1);
            }
        }
        branches=std::move(next);
        prevBegin=begin;
        prevEnd=end;
    }
    auto emit = [&](const Branch& branch, PathFamily family, int variant) {
        Materialize(out,branch,edges,boxes,pose.position,ego,
                    {.family=family,.maneuver=variant},initial.fixed,activeMargin,kHardMargin);
    };
    if (directValid) emit(direct,PathFamily::Follow,0);
    emit(direct,PathFamily::Stop,0);
    auto departure = [&](const Branch& b) {
        for (int i=0;i<layers;++i)
            if (std::abs(b.offsets[i]-startOffset)>=.4f) return i;
        return layers;
    };
    std::stable_sort(branches.begin(),branches.end(),[&](const Branch& a,const Branch& b){
        if (a.occupied!=b.occupied) return !a.occupied;
        if (a.peakCurvature!=b.peakCurvature) return a.peakCurvature<b.peakCurvature;
        if (a.variation!=b.variation) return a.variation<b.variation;
        return departure(a)<departure(b);
    });
    constexpr int perSide=5;
    for (int sign : {1,-1}) { // maneuver IDs are positive on the left
        std::vector<const Branch*> kept;
        for (bool occupied : {false,true}) {
            if (occupied && !cfg.allowOccupiedBypass) break;
            auto take = [&](auto matches, int slots=1, bool distinctApproach=false) {
                for (const auto& b : branches) {
                    if (int(kept.size())>=perSide) break;
                    // Only the zero excursion duplicates Follow. A sub-0.4 m
                    // shift can be the sole clear path past a blocked home knot.
                    if (b.occupied!=occupied || sign*b.excursion>=0 || !matches(b)) continue;
                    auto similar = [&](const Branch* other) {
                        if (distinctApproach)
                            return std::abs(b.offsets[firstBlocker]-other->offsets[firstBlocker])<.85f;
                        // A nearby line that starts late or stays out cannot
                        // substitute for a missing dodge or return.
                        if (!matches(*other)) return false;
                        for (int i=0;i<layers;++i)
                            if (std::abs(b.offsets[i]-other->offsets[i])>=.85f) return false;
                        return true;
                    };
                    if (std::any_of(kept.begin(),kept.end(),similar)) continue;
                    kept.push_back(&b);
                    emit(b,PathFamily::Bypass,sign*int(kept.size()));
                    if (--slots==0) break;
                }
            };
            // Reserve distinct smooth, immediate and returning alternatives
            // before filling by cost. Clear paths always get first choice.
            auto any = [](const Branch&) { return true; };
            take(any);
            take([&](const Branch& b) { return departure(b)==0; });
            take([&](const Branch& b) {
                const float end=std::abs(b.offsets[layers-1]);
                return end<.8f && std::abs(b.excursion)>end;
            });
            // Spend spare slots on different lines past the first obstruction
            // before considering paths that differ only after passing it.
            if (firstBlocker>=0) take(any,perSide,true);
            take(any,perSide);
        }
    }
    return out;
}
} // namespace

Lattice BuildLattice(const WorldSnapshot& w, const GenerationConfig& cfg) {
    // Validate before taking the maximum or running either clearance pass.
    if (!(cfg.spacingM>=.05f && cfg.spacingM<=5 && cfg.minPreviewM>0 &&
          cfg.maxPreviewM>=cfg.minPreviewM && std::isfinite(cfg.maxPreviewM) &&
          cfg.localPreviewM>0 && std::isfinite(cfg.localPreviewM) &&
          cfg.previewSeconds>0 && std::isfinite(cfg.previewSeconds) &&
          cfg.clearanceM>=0 && std::isfinite(cfg.clearanceM) &&
          cfg.roadsideM>=0 && std::isfinite(cfg.roadsideM) &&
          std::isfinite(cfg.roadsideCandidateOffsetM))) return {};
    constexpr float hardMargin = kHardMargin;
    const float comfortMargin = std::max(hardMargin,cfg.clearanceM);
    Lattice lattice = BuildLatticePass(w,cfg,comfortMargin);
    const bool hasMovingPath = std::any_of(lattice.paths.begin(),lattice.paths.end(),[](const auto& path) {
        return path.id.family == PathFamily::Follow || path.id.family == PathFamily::Bypass;
    });
    if (hasMovingPath || comfortMargin <= hardMargin) return lattice;

    Lattice tight = BuildLatticePass(w,cfg,hardMargin);
    for (auto& path : tight.paths) {
        if (path.id.family == PathFamily::Follow || path.id.family == PathFamily::Bypass)
            lattice.paths.push_back(std::move(path));
    }
    return lattice;
}

CandidatePaths GenerateLocalPaths(const WorldSnapshot& w, const GenerationConfig& cfg) {
    return BuildLattice(w,cfg).paths;
}
} // namespace selfdrive::planning
