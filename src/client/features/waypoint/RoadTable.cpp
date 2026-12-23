#include "features/waypoint/RoadTable.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <queue>
#include <string>

namespace coop::gps::logic {
namespace {

constexpr float kNoRoute = 1e30f;
constexpr float kUTurnSeconds = 12.0f;
constexpr float kClosedSeconds = 10000.0f;  // longer than any way round
constexpr float kFollowDistance = 25.0f;   // beyond it the car has left the road it was on
constexpr float kFollowAhead = 150.0f;     // more than a car drives between two searches
constexpr float kNearestDistance = 100.0f;
constexpr float kSameRoad = 3.0f;          // both directions, and lanes modelled as separate roads
constexpr float kCell = 100.0f;

template <class T>
bool Get(const std::vector<uint8_t>& data, size_t offset, T& out) {
    if (offset > data.size() || data.size() - offset < sizeof(T)) return false;
    std::memcpy(&out, data.data() + offset, sizeof(T));
    return true;
}

// nodes*.dat, as gta_sa.exe 1.0 US keeps it in memory too (see ThePathsGraph in Gps.cpp).
struct AreaFile {
    std::vector<uint8_t> data;
    uint32_t nodes = 0, vehicles = 0, navis = 0, links = 0;
    size_t naviAt = 0, linkAt = 0, naviLinkAt = 0, lengthAt = 0;

    bool Open() {
        if (!Get(data, 0, nodes) || !Get(data, 4, vehicles) || !Get(data, 12, navis) || !Get(data, 16, links)) return false;
        if (vehicles > nodes || nodes > 0xFFFFu || navis > 0xFFFFu || links > 0xFFFFFu) return false;
        constexpr size_t kSpareLinks = 192;  // room the game leaves for links to interiors
        naviAt = 20 + size_t{nodes} * 0x1C;
        linkAt = naviAt + size_t{navis} * 0x0E;
        naviLinkAt = linkAt + (links + kSpareLinks) * 4;
        lengthAt = naviLinkAt + (links + kSpareLinks) * 2;
        return lengthAt + links <= data.size();
    }
};

float Speed(uint32_t flags, bool switchedOff) {
    if (IsDeadEndNode(flags)) return 5.0f;
    if (switchedOff) return 8.0f;
    return ((flags >> node_flags::kTrafficLevelShift) & node_flags::kTrafficLevelMask) == node_flags::kTrafficLevelHighway
               ? 30.0f : 20.0f;
}

float BendSeconds(float cosine) {
    return cosine > 0.87f ? 0.0f : cosine > 0.0f ? 2.0f : cosine > -0.7f ? 4.0f : kUTurnSeconds;
}

int CellOf(float v) { return static_cast<int>(std::floor(v / kCell)); }
int CellKey(int x, int y) { return x * 4096 + y; }

}  // namespace

bool RoadMap::Read(std::istream& img, RoadMap& out) {
    out = {};
    char magic[4];
    uint32_t count = 0;
    if (!img.read(magic, 4) || std::memcmp(magic, "VER2", 4) != 0 || !img.read(reinterpret_cast<char*>(&count), 4) ||
        count > 100000u) return false;
    std::vector<uint8_t> directory(size_t{count} * 32);
    if (!img.read(reinterpret_cast<char*>(directory.data()), static_cast<std::streamsize>(directory.size()))) return false;

    std::array<AreaFile, node_flags::kExteriorAreaCount> files;
    for (size_t at = 0; at < directory.size(); at += 32) {
        std::string name(reinterpret_cast<const char*>(&directory[at + 8]), 24);
        name.resize(std::strlen(name.c_str()));
        for (char& c : name) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
        if (name.size() < 10 || name.size() > 11 || name.compare(0, 5, "nodes") != 0 ||
            name.compare(name.size() - 4, 4, ".dat") != 0) continue;
        uint32_t area = 0;
        bool digits = true;
        for (size_t i = 5; i + 4 < name.size(); ++i) {
            digits = digits && name[i] >= '0' && name[i] <= '9';
            area = area * 10 + static_cast<uint32_t>(name[i] - '0');
        }
        if (!digits || area >= files.size()) continue;
        uint32_t sector = 0;
        uint16_t size = 0, stored = 0;
        Get(directory, at, sector);
        Get(directory, at + 4, size);
        Get(directory, at + 6, stored);
        auto& data = files[area].data;
        data.resize(size_t{size ? size : stored} * 2048);
        if (!img.seekg(static_cast<std::streamoff>(sector) * 2048) ||
            !img.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()))) return false;
    }
    for (auto& file : files)
        if (!file.Open()) return false;

    for (uint32_t area = 0; area < files.size(); ++area) {
        const AreaFile& file = files[area];
        for (uint32_t id = 0; id < file.vehicles; ++id) {
            const size_t at = 20 + size_t{id} * 0x1C;
            RoadNodeInfo node{};
            int16_t x = 0, y = 0, z = 0, first = 0;
            Get(file.data, at + 0x08, x);
            Get(file.data, at + 0x0A, y);
            Get(file.data, at + 0x0C, z);
            Get(file.data, at + 0x10, first);
            Get(file.data, at + 0x17, node.floodFill);
            Get(file.data, at + 0x18, node.flags);
            node.addr = area | id << 16;
            node.pos = {x / 8.0f, y / 8.0f, z / 8.0f};
            std::vector<RoadLink> links;
            const uint32_t linkCount = first < 0 ? 0u : node.flags & node_flags::kNumLinksMask;
            if (first >= 0 && static_cast<uint32_t>(first) + linkCount > file.links) return false;
            for (uint32_t k = 0; k < linkCount; ++k) {
                const size_t index = static_cast<size_t>(first) + k;
                RoadLink link{};
                uint16_t packed = 0;
                Get(file.data, file.linkAt + index * 4, link.to);
                Get(file.data, file.lengthAt + index, link.length);
                Get(file.data, file.naviLinkAt + index * 2, packed);
                const uint32_t naviArea = packed >> 10, naviId = packed & 0x3FFu;
                if (naviArea < files.size() && naviId < files[naviArea].navis) {
                    const auto& data = files[naviArea].data;
                    const size_t navi = files[naviArea].naviAt + size_t{naviId} * 0x0E;
                    uint32_t owner = 0;
                    uint8_t lanes = 0, median = 0;
                    Get(data, navi + 0x04, owner);
                    Get(data, navi + 0x0A, median);
                    Get(data, navi + 0x0B, lanes);
                    const uint8_t left = lanes & 7u, right = (lanes >> 3) & 7u;
                    if (left != 0u || right != 0u) {
                        link.lanesForward = owner == node.addr ? right : left;
                        link.lanesOpposite = owner == node.addr ? left : right;
                        link.medianWidth = median;
                    }
                }
                links.push_back(link);
            }
            out.Add(node, links);
        }
    }
    return !out.nodes_.empty();
}

void RoadMap::Add(const RoadNodeInfo& node, const std::vector<RoadLink>& links) {
    const uint32_t area = node.addr & 0xFFFFu, id = node.addr >> 16;
    if (area >= areas_.size()) return;
    auto& ids = areas_[area];
    if (ids.size() <= id) ids.resize(size_t{id} + 1, -1);
    ids[id] = static_cast<int>(nodes_.size());
    nodes_.push_back({node, static_cast<uint32_t>(links_.size()), static_cast<uint32_t>(links.size())});
    links_.insert(links_.end(), links.begin(), links.end());
}

int RoadMap::Index(uint32_t addr) const {
    const uint32_t area = addr & 0xFFFFu, id = addr >> 16;
    return area < areas_.size() && id < areas_[area].size() ? areas_[area][id] : -1;
}

bool RoadMap::GetNode(uint32_t addr, RoadNodeInfo& out) const {
    const int i = Index(addr);
    if (i < 0) return false;
    out = nodes_[static_cast<size_t>(i)].info;
    return true;
}

size_t RoadMap::GetLinks(uint32_t addr, RoadLink* out, size_t cap) const {
    const int i = Index(addr);
    if (i < 0) return 0u;
    const Node& node = nodes_[static_cast<size_t>(i)];
    size_t written = 0;
    for (uint32_t k = 0; k < node.count && written < cap; ++k)
        if (Index(links_[node.first + k].to) >= 0) out[written++] = links_[node.first + k];
    return written;
}

void RoadMap::ForEachLoadedNode(void (*cb)(const RoadNodeInfo& node, void* ctx), void* ctx) const {
    for (const Node& node : nodes_) cb(node.info, ctx);
}

RoadNetwork::RoadNetwork(RoadMap map) : map_(std::move(map)) {
    const auto& nodes = map_.nodes_;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const auto& a = nodes[i];
        if (!IsValidRoadNode(a.info.addr & 0xFFFFu, a.info.flags)) continue;
        for (uint32_t k = a.first; k < a.first + a.count; ++k) {
            const RoadLink& link = map_.links_[k];
            const int j = map_.Index(link.to);
            if (j < 0 || j == static_cast<int>(i)) continue;
            const auto& b = nodes[static_cast<size_t>(j)];
            if (!IsValidRoadNode(link.to & 0xFFFFu, b.info.flags) || b.info.floodFill != a.info.floodFill) continue;
            const float dx = b.info.pos.x - a.info.pos.x, dy = b.info.pos.y - a.info.pos.y;
            const float length = std::max(0.1f, std::hypot(dx, dy));
            const bool wrongWay = link.lanesForward == 0u && link.lanesOpposite > 0u;
            segments_.push_back({static_cast<int>(i), j, k, length, dx / length, dy / length, wrongWay});
            for (const ClosingLine& line : kClosingLines) {
                const float ex = line.bx - line.ax, ey = line.by - line.ay, det = dx * ey - dy * ex;
                if (std::fabs(det) < 1e-3f || (IsGate(line.closure) && det < 0.0f)) continue;
                const float ox = line.ax - a.info.pos.x, oy = line.ay - a.info.pos.y;
                const float t = (ox * ey - oy * ex) / det, u = (ox * dy - oy * dx) / det;
                const float z = a.info.pos.z + t * (b.info.pos.z - a.info.pos.z);
                if (t >= 0.0f && t <= 1.0f && u >= 0.0f && u <= 1.0f && std::fabs(z - line.z) < 5.0f)
                    crossings_.push_back({static_cast<int>(segments_.size()) - 1, t, line.closure});
            }
        }
    }
    inFirst_.assign(nodes.size() + 1, 0u);
    for (const Segment& s : segments_) ++inFirst_[static_cast<size_t>(s.b) + 1];
    for (size_t i = 0; i < nodes.size(); ++i) inFirst_[i + 1] += inFirst_[i];
    in_.resize(segments_.size());
    std::vector<uint32_t> fill(inFirst_.begin(), inFirst_.end() - 1);
    for (size_t i = 0; i < segments_.size(); ++i) {
        const Segment& s = segments_[i];
        in_[fill[static_cast<size_t>(s.b)]++] = static_cast<int>(i);
        const auto& a = nodes[static_cast<size_t>(s.a)].info.pos;
        const auto& b = nodes[static_cast<size_t>(s.b)].info.pos;
        for (int x = CellOf(std::min(a.x, b.x)); x <= CellOf(std::max(a.x, b.x)); ++x)
            for (int y = CellOf(std::min(a.y, b.y)); y <= CellOf(std::max(a.y, b.y)); ++y)
                grid_[CellKey(x, y)].push_back(static_cast<int>(i));
    }
}

float RoadNetwork::TurnSeconds(int from, int to) const {
    const Segment &f = segments_[static_cast<size_t>(from)], &t = segments_[static_cast<size_t>(to)];
    return f.a == t.b ? kUTurnSeconds : BendSeconds(f.ux * t.ux + f.uy * t.uy);
}

// CPathFind::SwitchRoadsOffInAreaForOneRegion and SwitchOffNodeAndNeighbours (1.0 US 0x452820, 0x15646A0): the nodes in
// the box, and from each the road on to both sides, without the junctions at its ends. gta-reversed counts the links of
// the wrong node there and includes the junctions.
std::vector<uint8_t> RoadNetwork::SwitchedOff(const RoadState& state) const {
    const auto& nodes = map_.nodes_;
    std::vector<uint8_t> off(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i) off[i] = IsSwitchedOffNode(nodes[i].info.flags);
    auto switchable = [&](int i) {
        const uint32_t behaviour =
            nodes[static_cast<size_t>(i)].info.flags >> node_flags::kBehaviourShift & node_flags::kBehaviourMask;
        return behaviour != 1u && behaviour != node_flags::kBehaviourParking;
    };
    auto junction = [&](int i) {
        const auto& node = nodes[static_cast<size_t>(i)];
        size_t neighbours = 0;
        for (uint32_t k = node.first; k < node.first + node.count; ++k) {
            const int j = map_.Index(map_.links_[k].to);
            neighbours += j >= 0 && switchable(j);
        }
        return neighbours > 2;
    };
    for (const RoadSwitch& s : state.switches) {
        auto turn = [&](int i) {  // the neighbours it goes on to
            const auto& node = nodes[static_cast<size_t>(i)];
            off[static_cast<size_t>(i)] = s.off;
            std::array<int, 2> ways{-1, -1};
            if (junction(i)) return ways;
            size_t found = 0;
            for (uint32_t k = node.first; k < node.first + node.count; ++k) {
                const int j = map_.Index(map_.links_[k].to);
                if (j >= 0 && switchable(j) && (off[static_cast<size_t>(j)] != 0) != s.off && !junction(j)) ways[found++] = j;
            }
            return ways;
        };
        for (size_t i = 0; i < nodes.size(); ++i) {
            const auto& p = nodes[i].info.pos;
            if (p.x < s.minX || p.x > s.maxX || p.y < s.minY || p.y > s.maxY || p.z < s.minZ || p.z > s.maxZ) continue;
            if (!switchable(static_cast<int>(i)) || (off[i] != 0) == s.off) continue;
            for (int way : turn(static_cast<int>(i)))
                while (way >= 0) way = turn(way)[0];
        }
    }
    return off;
}

// From a share of the segment to the goal. A closed line behind the car is no obstacle.
float RoadNetwork::SecondsFrom(const RouteTable& table, int segment, float t) const {
    const auto s = static_cast<size_t>(segment);
    const int c = table.crossing[s];
    const bool passed = c >= 0 && t > crossings_[static_cast<size_t>(c)].t;
    return table.seconds[s] - t * table.cost[s] - (passed ? kClosedSeconds : 0.0f);
}

RouteTable RoadNetwork::Build(uint32_t goal, const RoadState& state) const {
    RouteTable out;
    out.goal = goal;
    out.seconds.assign(segments_.size(), kNoRoute);
    out.next.assign(segments_.size(), -1);
    out.cost.resize(segments_.size());
    out.crossing.assign(segments_.size(), -1);
    const int g = map_.Index(goal);
    if (g < 0) return out;
    const std::vector<uint8_t> off = SwitchedOff(state);
    auto speed = [&](int node) {
        return Speed(map_.nodes_[static_cast<size_t>(node)].info.flags, off[static_cast<size_t>(node)] != 0);
    };
    for (size_t i = 0; i < segments_.size(); ++i) {
        const Segment& s = segments_[i];
        out.cost[i] = s.length / std::min(speed(s.a), speed(s.b)) * (s.wrongWay ? 16.0f : 1.0f);
    }
    for (size_t i = 0; i < crossings_.size(); ++i)
        if (state[crossings_[i].closure]) out.crossing[static_cast<size_t>(crossings_[i].segment)] = static_cast<int>(i);
    auto whole = [&](int s) {
        return out.cost[static_cast<size_t>(s)] + (out.crossing[static_cast<size_t>(s)] >= 0 ? kClosedSeconds : 0.0f);
    };
    using Item = std::pair<float, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
    for (uint32_t k = inFirst_[static_cast<size_t>(g)]; k < inFirst_[static_cast<size_t>(g) + 1]; ++k) {
        const int s = in_[k];
        open.push({out.seconds[static_cast<size_t>(s)] = whole(s), s});
    }
    while (!open.empty()) {
        const auto [seconds, s] = open.top();
        open.pop();
        if (seconds > out.seconds[static_cast<size_t>(s)]) continue;
        const auto node = static_cast<size_t>(segments_[static_cast<size_t>(s)].a);
        for (uint32_t k = inFirst_[node]; k < inFirst_[node + 1]; ++k) {
            const int before = in_[k];
            const float total = seconds + whole(before) + TurnSeconds(before, s);
            float& known = out.seconds[static_cast<size_t>(before)];
            if (total >= known) continue;
            known = total;
            out.next[static_cast<size_t>(before)] = s;
            open.push({total, before});
        }
    }
    return out;
}

RoadNetwork::At RoadNetwork::Project(int segment, const game::CVector& from) const {
    const Segment& s = segments_[static_cast<size_t>(segment)];
    const auto& a = map_.nodes_[static_cast<size_t>(s.a)].info.pos;
    const auto& b = map_.nodes_[static_cast<size_t>(s.b)].info.pos;
    const float t = std::clamp(((from.x - a.x) * s.ux + (from.y - a.y) * s.uy) / s.length, 0.0f, 1.0f);
    const float dz = std::fabs(a.z + t * (b.z - a.z) - from.z);
    const float xy = std::hypot(a.x + t * (b.x - a.x) - from.x, a.y + t * (b.y - a.y) - from.y);
    return {t, xy + (dz > drive::kDeckTolerance ? 40.0f + dz : 0.0f)};
}

int RoadNetwork::Nearest(const RouteTable& table, const game::CVector& from, float headingRad, float* seconds) const {
    struct Hit {
        int segment;
        At at;
    };
    std::vector<Hit> hits;
    float nearest = kNoRoute;
    auto look = [&](int s) {
        if (table.seconds[static_cast<size_t>(s)] >= kNoRoute) return;
        const At at = Project(s, from);
        if (at.off > nearest + kSameRoad) return;
        nearest = std::min(nearest, at.off);
        hits.push_back({s, at});
    };
    for (int dx = -1; dx <= 1; ++dx)
        for (int dy = -1; dy <= 1; ++dy) {
            const auto cell = grid_.find(CellKey(CellOf(from.x) + dx, CellOf(from.y) + dy));
            if (cell == grid_.end()) continue;
            for (int s : cell->second) look(s);
        }
    if (nearest > kNearestDistance) {  // off the roads: the nearest one of the whole map
        hits.clear();
        nearest = kNoRoute;
        for (size_t s = 0; s < segments_.size(); ++s) look(static_cast<int>(s));
    }
    const float fx = -std::sin(headingRad), fy = std::cos(headingRad);
    int best = -1;
    *seconds = kNoRoute;
    for (const Hit& hit : hits) {
        if (hit.at.off > nearest + kSameRoad) continue;
        const Segment& s = segments_[static_cast<size_t>(hit.segment)];
        const float total = SecondsFrom(table, hit.segment, hit.at.t) + BendSeconds(fx * s.ux + fy * s.uy);
        if (total < *seconds) *seconds = total, best = hit.segment;
    }
    return best;
}

int RoadNetwork::Locate(const RouteTable& table, int segment, const game::CVector& from, float headingRad) const {
    if (table.seconds.size() != segments_.size()) return -1;
    const float fx = -std::sin(headingRad), fy = std::cos(headingRad);
    int kept = -1;
    float keptSeconds = kNoRoute, keptOff = kFollowDistance, ahead = 0.0f;
    if (segment >= static_cast<int>(segments_.size())) segment = -1;
    for (int s = segment; s >= 0 && ahead < kFollowAhead; s = table.next[static_cast<size_t>(s)]) {
        const Segment& at = segments_[static_cast<size_t>(s)];
        const At p = Project(s, from);
        ahead += at.length;
        // Half a metre closer, or past the end of the one before: the two legs of a turnaround lie on each other.
        if (p.off >= keptOff - 0.5f) continue;
        kept = s;
        keptOff = p.off;
        keptSeconds = SecondsFrom(table, s, p.t) + (fx * at.ux + fy * at.uy < -0.7f ? kUTurnSeconds : 0.0f);
    }
    float seconds = kNoRoute;
    const int best = Nearest(table, from, headingRad, &seconds);
    int out = kept < 0 || (best >= 0 && seconds + kSwitchSeconds < keptSeconds) ? best : kept;
    while (out >= 0 && table.next[static_cast<size_t>(out)] >= 0 && Project(out, from).t >= 0.999f)
        out = table.next[static_cast<size_t>(out)];
    return out;
}

PlannedRoute RoadNetwork::Route(const RouteTable& table, int segment, const game::CVector& from, game::CVector2D to) const {
    PlannedRoute out{};
    if (segment < 0 || static_cast<size_t>(segment) >= segments_.size() || table.next.size() != segments_.size()) return out;
    auto put = [&](int node) {
        const auto& info = map_.nodes_[static_cast<size_t>(node)].info;
        out.nodeAddrs.push_back(info.addr);
        out.positions.push_back({info.pos.x, info.pos.y, info.pos.z});
    };
    put(segments_[static_cast<size_t>(segment)].a);
    bool complete = false;
    int crossing = -1;    // the first closed line ahead
    size_t closedLeg = 0;  // and the leg of the route it crosses
    for (int s = segment; out.positions.size() < kMaxRouteNodes; s = table.next[static_cast<size_t>(s)]) {
        const Segment& at = segments_[static_cast<size_t>(s)];
        const RoadLink& link = map_.links_[at.link];
        const int c = table.crossing[static_cast<size_t>(s)];
        if (crossing < 0 && c >= 0 && (s != segment || Project(s, from).t <= crossings_[static_cast<size_t>(c)].t)) {
            crossing = c;
            closedLeg = out.positions.size() - 1;
        }
        auto& start = out.positions.back();
        start.laneOffset = ComputeRoadLaneOffset(link.lanesForward, link.lanesOpposite, link.medianWidth);
        start.forwardLanes = link.lanesForward;
        start.oppositeLanes = link.lanesOpposite;
        const auto lanes = start;
        put(at.b);
        auto& end = out.positions.back();
        end.laneOffset = lanes.laneOffset;
        end.forwardLanes = lanes.forwardLanes;
        end.oppositeLanes = lanes.oppositeLanes;
        if (table.next[static_cast<size_t>(s)] < 0) {
            complete = true;
            break;
        }
    }
    RoadNodeInfo goal{};
    if (!map_.GetNode(table.goal, goal)) return {};
    if (crossing >= 0) {
        // The car stops short of the line, which may be some legs back, but not before the route begins.
        const Crossing& line = crossings_[static_cast<size_t>(crossing)];
        auto& all = out.positions;
        size_t leg = closedLeg;
        auto length = [&] { return std::max(0.1f, Dist(XY(all[leg]), XY(all[leg + 1]))); };
        const float back = StopBefore(line.closure);
        float along = line.t * length();
        for (; along < back && leg > 0; along += length()) --leg;
        const float t = std::max(along - back, std::min(1.0f, length() / 2.0f)) / length();
        drive::RoadPoint stop = all[leg];
        stop.x += t * (all[leg + 1].x - stop.x);
        stop.y += t * (all[leg + 1].y - stop.y);
        stop.z += t * (all[leg + 1].z - stop.z);
        out.closed.assign(all.begin() + static_cast<std::ptrdiff_t>(leg), all.end());
        out.closed.front() = stop;
        all.resize(leg + 1);
        all.push_back(stop);
        out.nodeAddrs.resize(leg + 1);
        out.nodeAddrs.push_back(kNoNode);
        out.reach = std::clamp(1.0f - Dist(XY(stop), to) / std::max(Dist({from.x, from.y}, to), 1.0f), 0.0f, 1.0f);
        return out;
    }
    const float snap = Dist({goal.pos.x, goal.pos.y}, to);
    out.exactTarget = snap <= kExactGoalSnapLimit;
    // A route cut at kMaxRouteNodes still leads there: its end comes into reach as the car goes on.
    const float end = complete ? snap : Dist(XY(out.positions.back()), to);
    out.reach = out.exactTarget ? 1.0f : std::clamp(1.0f - end / std::max(Dist({from.x, from.y}, to), 1.0f), 0.0f, 1.0f);
    return out;
}

}  // namespace coop::gps::logic
