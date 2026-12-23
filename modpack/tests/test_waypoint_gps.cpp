#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "GpsLogic.h"
#include "NativeCases.h"
#include "RoadTable.h"

using namespace coop::gps::logic;
using game::CRGBA;
using game::CVector;
using game::CVector2D;

namespace {

int MakeHandle(int idx, uint16_t counter) { return (int)((uint32_t)counter << 16 | (uint32_t)(idx & 0xFFFF)); }

TraceSample MakeCoordTrace(int idx, uint16_t counter, CVector2D pos, uint8_t sprite = 0, uint8_t flags25 = 2,
                           uint8_t display = 3, uint8_t blipType = 4) {
    uint8_t bits26 = (uint8_t)(((blipType & 0xF) << 2) | (display & 3));
    return {idx, counter, flags25, bits26, sprite, pos};
}

constexpr uint32_t MakeFlags(uint32_t links, uint32_t trafficLevel = 1u, uint32_t extra = 0u, uint32_t beh = 0u) {
    return (links & node_flags::kNumLinksMask) |
           ((trafficLevel & node_flags::kTrafficLevelMask) << node_flags::kTrafficLevelShift) |
           ((beh & node_flags::kBehaviourMask) << node_flags::kBehaviourShift) | extra;
}

constexpr uint32_t MakeAddr(uint16_t area, uint16_t id) {
    return static_cast<uint32_t>(area) | (static_cast<uint32_t>(id) << 16);
}

class MockRoadGraph final : public IRoadGraph {
public:
    struct Entry {
        RoadNodeInfo info;
        std::vector<RoadLink> links;
    };

    void AddNode(uint16_t area, uint16_t id, CVector pos, uint32_t flags,
                 uint8_t floodFill = node_flags::kMainRoadFloodFill) {
        uint32_t addr = MakeAddr(area, id);
        nodes_[addr] = {{addr, pos, floodFill, flags}, {}};
        order_.push_back(addr);
    }

    void Connect(uint32_t a, uint32_t b, uint8_t len = 20, uint8_t fwd = 1, uint8_t opp = 1, uint8_t width = 0) {
        nodes_[a].links.push_back({b, len, fwd, opp, width});
        nodes_[b].links.push_back({a, len, opp, fwd, width});
    }

    bool HasEdge(uint32_t a, uint32_t b) const {
        auto it = nodes_.find(a);
        if (it == nodes_.end()) return false;
        for (const auto& l : it->second.links)
            if (l.to == b) return true;
        return false;
    }

    bool GetNode(uint32_t addr, RoadNodeInfo& out) const override {
        auto it = nodes_.find(addr);
        if (it == nodes_.end()) return false;
        out = it->second.info;
        return true;
    }

    size_t GetLinks(uint32_t addr, RoadLink* out, size_t cap) const override {
        auto it = nodes_.find(addr);
        if (it == nodes_.end()) return 0u;
        size_t n = std::min(cap, it->second.links.size());
        for (size_t i = 0; i < n; ++i) out[i] = it->second.links[i];
        return n;
    }

    void ForEachLoadedNode(void (*cb)(const RoadNodeInfo& node, void* ctx), void* ctx) const override {
        for (uint32_t addr : order_) {
            const auto& info = nodes_.at(addr).info;
            if ((addr & 0xFFFFu) < node_flags::kExteriorAreaCount) cb(info, ctx);
        }
    }

private:
    std::unordered_map<uint32_t, Entry> nodes_;
    std::vector<uint32_t> order_;
};

// Roads for RoadNetwork: nodes by number in area 1, joined in both directions.
struct Roads {
    struct Node {
        CVector pos;
        std::vector<RoadLink> links;
        uint32_t extra = 0u;
    };
    std::vector<Node> nodes;

    uint32_t Add(CVector pos, uint32_t extra = 0u) {
        nodes.push_back({pos, {}, extra});
        return MakeAddr(1, (uint16_t)(nodes.size() - 1));
    }
    void Join(uint32_t a, uint32_t b, uint8_t fwd = 1, uint8_t opp = 1) {
        nodes[a >> 16].links.push_back({b, 20, fwd, opp, 0});
        nodes[b >> 16].links.push_back({a, 20, opp, fwd, 0});
    }
    RoadMap Map() const {
        RoadMap map;
        for (size_t i = 0; i < nodes.size(); ++i)
            map.Add({MakeAddr(1, (uint16_t)i), nodes[i].pos, 1, MakeFlags((uint32_t)nodes[i].links.size(), 1, nodes[i].extra)},
                    nodes[i].links);
        return map;
    }
    RoadNetwork Network() const { return RoadNetwork(Map()); }
};

constexpr float kNorth = 0.f, kEast = -1.5707963f, kSouth = 3.1415927f, kWest = 1.5707963f;

std::vector<uint32_t> TableRoute(const RoadNetwork& net, uint32_t goal, CVector from, float heading) {
    RouteTable table = net.Build(goal);
    RoadNodeInfo end{};
    net.Map().GetNode(goal, end);
    return net.Route(table, net.Locate(table, -1, from, heading), from, {end.pos.x, end.pos.y}).nodeAddrs;
}

// A minimal gta3.img: 64 areas, area 0 with a one-way pair of nodes.
std::string RoadArchive() {
    auto put = [](std::string& out, size_t at, auto value) { std::memcpy(&out[at], &value, sizeof value); };
    std::string img(8 + 64 * 32, '\0');
    std::memcpy(&img[0], "VER2", 4);
    put(img, 4, uint32_t(64));
    img.resize(4096, '\0');
    for (uint32_t area = 0; area < 64; ++area) {
        const uint32_t nodes = area ? 0 : 2;
        std::string file(4096, '\0');
        put(file, 0, nodes), put(file, 4, nodes), put(file, 12, nodes / 2), put(file, 16, nodes);
        if (!area) {
            for (uint32_t i = 0; i < 2; ++i) {
                const size_t at = 20 + i * 0x1C;
                put(file, at + 0x08, int16_t(i * 800)), put(file, at + 0x0C, int16_t(80)), put(file, at + 0x10, int16_t(i));
                put(file, at + 0x17, uint8_t(1)), put(file, at + 0x18, MakeFlags(1));
            }
            const size_t navi = 20 + 2 * 0x1C, links = navi + 0x0E, naviLinks = links + (2 + 192) * 4, lengths = naviLinks + (2 + 192) * 2;
            put(file, navi + 0x04, MakeAddr(0, 0));
            put(file, navi + 0x0B, uint8_t(2 << 3));  // two lanes out of node 0, none back
            put(file, links, MakeAddr(0, 1)), put(file, links + 4, MakeAddr(0, 0));
            put(file, lengths, uint8_t(100)), put(file, lengths + 1, uint8_t(100));
        }
        const size_t entry = 8 + area * 32;
        put(img, entry, uint32_t(img.size() / 2048)), put(img, entry + 4, uint16_t(2));
        std::snprintf(&img[entry + 8], 24, "NODES%u.DAT", area);
        img += file;
    }
    return img;
}

void PropertyQuestExcludesWaypointBlip(Property& p) {
    int wpIdx = p.Input("wp_idx", p.Pick(0, 174));
    uint16_t wpCounter = (uint16_t)p.Input("wp_counter", p.Pick(1, 500));
    int wpHandle = MakeHandle(wpIdx, wpCounter);
    int questIdx = (wpIdx + p.Pick(1, 174)) % 175;
    uint16_t questCounter = (uint16_t)p.Pick(1, 500);
    CVector2D player{(float)p.Pick(-1000, 1000), (float)p.Pick(-1000, 1000)};

    // Place the map waypoint CLOSER than the quest blip, with sprite stripped (worst case: a mod cleared sprite 41).
    CVector2D wpPos{player.x + (float)p.Input("wp_dx", p.Pick(40, 150)), player.y + 10.0f};
    CVector2D questPos{player.x + (float)p.Input("quest_dx", p.Pick(300, 900)), player.y - 50.0f};

    TraceSample traces[2] = {
        MakeCoordTrace(wpIdx, wpCounter, wpPos, /*sprite=*/0),
        MakeCoordTrace(questIdx, questCounter, questPos, /*sprite=*/0),
    };
    TargetChoice picked = SelectQuestTarget(traces, 2, wpHandle, player);
    p.Check("quest-found", 1, int(picked.active));
    int matchedQuest = Dist(picked.pos, questPos) < 0.5f ? 1 : 0;
    p.Check("quest-excludes-target-blip", 1, matchedQuest);
}

void PropertyEmptyRouteRetry(Property& p) {
    RouteSlot slot{"quest"};
    slot.on = true;
    slot.target = {(float)p.Pick(-1000, 1000), (float)p.Pick(-1000, 1000)};
    slot.colour = kYellow;
    slot.searchMs = (uint64_t)p.Input("search_ms", p.Pick(1000, 50000));
    int nodeCount = p.Input("nodes", p.Pick(0, 1));
    if (nodeCount == 1) slot.nodes.push_back({slot.target.x, slot.target.y, 0});

    uint64_t dt = (uint64_t)p.Input("dt", p.Pick(250, 999));
    bool urgent = IsRouteUrgent(slot, slot.target, slot.colour, {0.0f, 0.0f});
    bool due = ShouldSearchNow(slot, slot.target, slot.colour, {0.0f, 0.0f}, slot.searchMs + dt);
    p.Check("empty-route-urgent", 1, int(urgent));
    p.Check("empty-route-retries-at-250ms", 1, int(due));
}

void PropertyScriptRequestProtection(Property& p) {
    RequestRect ours{
        (float)p.Input("our_min_x", p.Pick(-1000, 0)),
        (float)p.Pick(1, 1000),
        (float)p.Pick(-1000, 0),
        (float)p.Pick(1, 1000),
    };
    RequestRect script{
        ours.minX + (float)p.Input("shift", p.Pick(5, 500)),
        ours.maxX + 100.0f,
        ours.minY - 50.0f,
        ours.maxY + 50.0f,
    };
    bool ourRequested = p.Input("our_flag", p.Pick(0, 1)) != 0;
    // Engine has a pending request whose rectangle belongs to a mission script (differs from ours).
    bool allowed = CanModifyNodeRequest(/*enginePending=*/true, ourRequested, script, ours);
    p.Check("preserve-script-request", 0, int(allowed));

    // When engine holds our exact request (or none), modification is allowed.
    p.Check("allow-own-request", 1, int(CanModifyNodeRequest(true, true, ours, ours)));
    p.Check("allow-idle-engine", 1, int(CanModifyNodeRequest(false, false, script, ours)));
}

void PropertyUnionRequestRect(Property& p) {
    CVector2D from{(float)p.Input("fx", p.Pick(-1500, 1500)), (float)p.Input("fy", p.Pick(-1500, 1500))};
    CVector2D t0{(float)p.Input("t0x", p.Pick(-2800, 2800)), (float)p.Input("t0y", p.Pick(-2800, 2800))};
    CVector2D t1{(float)p.Input("t1x", p.Pick(-2800, 2800)), (float)p.Input("t1y", p.Pick(-2800, 2800))};
    CVector2D targets[2] = {t0, t1};
    RequestRect r = ComputeRequestRect(from, targets, 2);

    int allCovered = 1;
    for (int i = 0; i < 2; ++i) {
        float cx = std::clamp(targets[i].x, from.x - kAhead, from.x + kAhead);
        float cy = std::clamp(targets[i].y, from.y - kAhead, from.y + kAhead);
        if (r.minX > cx - kMargin + 0.01f || r.maxX < cx + kMargin - 0.01f || r.minY > cy - kMargin + 0.01f ||
            r.maxY < cy + kMargin - 0.01f) {
            allCovered = 0;
        }
    }
    p.Check("covers-all-clamped-targets", 1, allCovered);

    // Must never exceed kAhead + kMargin beyond the player in any direction.
    int bounded = (r.minX >= from.x - kAhead - kMargin - 0.01f && r.maxX <= from.x + kAhead + kMargin + 0.01f &&
                   r.minY >= from.y - kAhead - kMargin - 0.01f && r.maxY <= from.y + kAhead + kMargin + 0.01f)
                      ? 1
                      : 0;
    p.Check("rect-clamped-to-ahead-margin", 1, bounded);
}

void PropertySchedulerFairness(Property& p) {
    RouteSlot quest{"quest"}, wp{"waypoint"};
    quest.on = wp.on = true;
    quest.colour = kYellow;
    wp.colour = kRed;
    drive::RoadPoint here{};
    CVector2D qPos{500.0f, 0.0f}, wPos{0.0f, 500.0f};
    quest.target = qPos;
    wp.target = wPos;
    quest.nodes = {here, {qPos.x, qPos.y, 0}};
    wp.nodes = {here, {wPos.x, wPos.y, 0}};

    uint64_t t = (uint64_t)p.Input("start_ms", p.Pick(2000, 20000));
    int ticks = p.Input("ticks", p.Pick(20, 80));
    int stepMs = p.Input("step_ms", p.Pick(100, 1200));
    int questRuns = 0, wpRuns = 0;

    // Continually move both targets by >5m so both routes stay due every urgent window.
    for (int i = 0; i < ticks; ++i) {
        t += (uint64_t)stepMs;
        qPos.x += 10.0f;
        wPos.y += 10.0f;
        SlotKind picked = PickSearchSlot(quest, true, qPos, kYellow, wp, true, wPos, kRed, here, t);
        if (picked == SlotKind::Quest) {
            quest.searchMs = t;
            quest.target = qPos;
            ++questRuns;
        } else if (picked == SlotKind::Waypoint) {
            wp.searchMs = t;
            wp.target = wPos;
            ++wpRuns;
        }
    }
    int balanced = (questRuns > 0 && wpRuns > 0 && std::abs(questRuns - wpRuns) <= 1) ? 1 : 0;
    p.Check("alternates-without-starvation", 1, balanced);
}

void PropertyDualDrawPlan(Property& p) {
    float base = (float)p.Input("base_tenths", p.Pick(10, 60)) / 10.0f;
    DrawPlan both = PlanDraw(true, true, base);
    p.Check("both-draw-quest", 1, int(both.drawQuest));
    p.Check("both-draw-waypoint", 1, int(both.drawWaypoint));
    p.Check("quest-wider-than-waypoint", 1, int(both.questWidth > both.waypointWidth + 0.1f));

    DrawPlan onlyQ = PlanDraw(true, false, base);
    p.Check("single-quest-exact-width", 1,
            int(onlyQ.drawQuest && !onlyQ.drawWaypoint && std::fabs(onlyQ.questWidth - base) < 0.001f));

    DrawPlan onlyW = PlanDraw(false, true, base);
    p.Check("single-wp-exact-width", 1,
            int(!onlyW.drawQuest && onlyW.drawWaypoint && std::fabs(onlyW.waypointWidth - base) < 0.001f));

    DrawPlan none = PlanDraw(false, false, base);
    p.Check("none-draws-nothing", 1, int(!none.drawQuest && !none.drawWaypoint));
}

void PropertyArrivalStationaryAndMode(Property& p) {
    CVector2D base{(float)p.Pick(-1000, 1000), (float)p.Pick(-1000, 1000)};
    bool inVehicle = p.Input("in_vehicle", p.Pick(0, 1)) != 0;
    float pinOffset = (float)p.Input("pin_offset", p.Pick(0, 9));
    uint64_t t0 = (uint64_t)p.Input("t0", p.Pick(1000, 50000));
    uint64_t idleMs = (uint64_t)p.Input("idle_ms", p.Pick(600, 10000));
    int handle = MakeHandle(p.Pick(1, 100), (uint16_t)p.Pick(1, 50));

    // Self-pin placed close while stationary must NOT auto-clear.
    ArrivalTracker tr{};
    CVector2D pinPos{base.x + pinOffset, base.y};
    ArrivalInput in{};
    in.hasLocalWaypoint = true;
    in.localBlipHandle = handle;
    in.wpPos = pinPos;
    in.playerPos = base;
    in.inVehicle = inVehicle;
    in.nowMs = t0;
    int clearedStationary = 0;
    if (StepWaypointArrival(tr, in)) clearedStationary = 1;
    in.nowMs = t0 + idleMs;
    if (StepWaypointArrival(tr, in)) clearedStationary = 1;
    p.Check("keep-stationary-self-pin", 0, clearedStationary);

    // Leaving past radius + rearm margin arms it; returning inside active radius clears it.
    float radius = inVehicle ? kDrivingArrivalRadius : kOnFootArrivalRadius;
    in.playerPos = {pinPos.x + radius + kRearmMargin + 5.0f, pinPos.y};
    in.nowMs = t0 + idleMs + 500u;
    int clearedWhileLeaving = StepWaypointArrival(tr, in) ? 1 : 0;
    p.Check("no-clear-while-leaving", 0, clearedWhileLeaving);

    // Pause menu / interior must suppress clearing even right on top of the waypoint.
    in.playerPos = pinPos;
    in.menuActive = true;
    in.nowMs = t0 + idleMs + 1000u;
    int clearedInMenu = StepWaypointArrival(tr, in) ? 1 : 0;
    p.Check("no-clear-in-menu", 0, clearedInMenu);

    in.menuActive = false;
    in.inInterior = true;
    in.nowMs = t0 + idleMs + 1500u;
    int clearedInInterior = StepWaypointArrival(tr, in) ? 1 : 0;
    p.Check("no-clear-in-interior", 0, clearedInInterior);

    // On-foot between 16m and 29m must NOT clear an armed waypoint (driving radius is 30m, on-foot is 15m).
    in.inInterior = false;
    in.inVehicle = false;
    float midDist = (float)p.Input("onfoot_mid_dist", p.Pick(16, 29));
    in.playerPos = {pinPos.x + midDist, pinPos.y};
    in.nowMs = t0 + idleMs + 2000u;
    int clearedOnFootTooFar = StepWaypointArrival(tr, in) ? 1 : 0;
    p.Check("onfoot-uses-tighter-radius", 0, clearedOnFootTooFar);

    // Moving inside active radius clears it cleanly.
    in.inVehicle = inVehicle;
    in.playerPos = {pinPos.x + radius - 2.0f, pinPos.y};
    in.nowMs = t0 + idleMs + 2500u;
    int clearedOnArrival = StepWaypointArrival(tr, in) ? 1 : 0;
    p.Check("clears-after-approach", 1, clearedOnArrival);
}

void PropertyNodeFilterRejectsInvalid(Property& p) {
    uint32_t area = (uint32_t)p.Input("area", p.Pick(0, 71));
    uint32_t links = (uint32_t)p.Input("links", p.Pick(0, 4));
    uint32_t tl = (uint32_t)p.Input("traffic_level", p.Pick(0, 2));
    uint32_t beh = (uint32_t)p.Input("behaviour", p.Pick(0, 3));
    uint32_t extra = 0u;
    if (p.Input("water", p.Pick(0, 1))) extra |= node_flags::kWaterNode;
    if (p.Input("search_mark", p.Pick(0, 1))) extra |= node_flags::kSearchMark;
    if (p.Input("roadblock", p.Pick(0, 1))) extra |= node_flags::kRoadBlock;
    if (p.Input("deadend", p.Pick(0, 1))) extra |= node_flags::kDeadEnd;
    if (p.Input("switchedoff", p.Pick(0, 1))) extra |= node_flags::kSwitchedOff;

    uint32_t flags = MakeFlags(links, tl, extra, beh);
    bool shouldBeValid = (area < 64u) && (links > 0u) && ((extra & node_flags::kWaterNode) == 0u) &&
                         ((extra & node_flags::kRoadBlock) == 0u) &&
                         (tl != 0u) && (beh != node_flags::kBehaviourParking);
    p.Check("matches-valid-road-rules", int(shouldBeValid), int(IsValidRoadNode(area, flags)));
}

void PropertyRouteStaysOnValidRoads(Property& p) {
    MockRoadGraph g;
    int cols = p.Input("cols", p.Pick(6, 12));
    int badKind = p.Input("bad_kind", p.Pick(0, 3));  // 0=water, 1=no traffic, 2=roadblock, 3=parking
    uint32_t badFlags = 0u;
    if (badKind == 0) badFlags = MakeFlags(2, 1, node_flags::kWaterNode);
    else if (badKind == 1) badFlags = MakeFlags(2, 0);
    else if (badKind == 2) badFlags = MakeFlags(2, 1, node_flags::kRoadBlock);
    else badFlags = MakeFlags(2, 1, 0u, node_flags::kBehaviourParking);

    // Top row (y=0) has an invalid obstacle in the middle; bottom row (y=40) is a clean drivable detour.
    int obstacleCol = p.Input("obstacle_col", p.Pick(2, cols - 3));
    for (int x = 0; x < cols; ++x) {
        uint32_t fTop = (x == obstacleCol) ? badFlags : MakeFlags(3, 1);
        g.AddNode(10, (uint16_t)(x * 2), {(float)(x * 50), 0.0f, 10.0f}, fTop);
        g.AddNode(10, (uint16_t)(x * 2 + 1), {(float)(x * 50), 40.0f, 10.0f}, MakeFlags(3, 1));
    }
    for (int x = 0; x < cols; ++x) {
        g.Connect(MakeAddr(10, (uint16_t)(x * 2)), MakeAddr(10, (uint16_t)(x * 2 + 1)), 40);
        if (x + 1 < cols) {
            g.Connect(MakeAddr(10, (uint16_t)(x * 2)), MakeAddr(10, (uint16_t)((x + 1) * 2)), 50);
            g.Connect(MakeAddr(10, (uint16_t)(x * 2 + 1)), MakeAddr(10, (uint16_t)((x + 1) * 2 + 1)), 50);
        }
    }

    // Target either at the end of the corridor or far past it (frontier fallback).
    bool farTarget = p.Input("far_target", p.Pick(0, 1)) != 0;
    float targetX = farTarget ? (float)(cols * 50 + 900) : (float)((cols - 1) * 50);
    PlannedRoute route = PlanRoadRoute(g, {0.0f, 0.0f, 10.0f}, {targetX, 0.0f});

    p.Check("route-found", 1, int(route.nodeAddrs.size() >= 2u));
    int allValid = 1, allConnected = 1;
    for (size_t i = 0; i < route.nodeAddrs.size(); ++i) {
        RoadNodeInfo info{};
        if (!g.GetNode(route.nodeAddrs[i], info) || !IsValidRoadNode(route.nodeAddrs[i] & 0xFFFFu, info.flags))
            allValid = 0;
        if (i + 1 < route.nodeAddrs.size() && !g.HasEdge(route.nodeAddrs[i], route.nodeAddrs[i + 1])) allConnected = 0;
    }
    p.Check("all-route-nodes-valid", 1, allValid);
    p.Check("all-route-edges-connected", 1, allConnected);
    int progressed =
        (route.positions.size() >= 2u && Dist(XY(route.positions.back()), {targetX, 0.0f}) < Dist({0.0f, 0.0f}, {targetX, 0.0f}))
            ? 1
            : 0;
    p.Check("makes-forward-progress", 1, progressed);
}

}  // namespace

int main(int argc, char** argv) {
    NativeCases cases(argc, argv);

    if (cases("waypoint-precedence-local-over-partner")) {
        CRGBA blue{40, 120, 255, 255}, green{40, 220, 80, 255};
        auto c = SelectWaypointTarget(true, {100, 200}, blue, true, {300, 400}, green);
        assert(c.active && c.pos.x == 100 && c.pos.y == 200 && SameColour(c.colour, blue));

        auto p = SelectWaypointTarget(false, {}, blue, true, {300, 400}, green);
        assert(p.active && p.pos.x == 300 && p.pos.y == 400 && SameColour(p.colour, green));

        auto n = SelectWaypointTarget(false, {}, blue, false, {}, green);
        assert(!n.active);
    }

    if (cases("quest-filtering-ignores-sprites-shortrange-and-noncoord")) {
        CVector2D from{0.0f, 0.0f};
        TraceSample traces[] = {
            MakeCoordTrace(1, 1, {50, 0}, /*sprite=*/41),                      // map waypoint sprite
            MakeCoordTrace(2, 1, {60, 0}, /*sprite=*/0, /*flags25=*/6),        // short-range
            MakeCoordTrace(3, 1, {70, 0}, /*sprite=*/0, /*flags25=*/2, 1),     // marker only (not radar)
            MakeCoordTrace(4, 1, {80, 0}, /*sprite=*/0, /*flags25=*/2, 3, 1),  // BLIP_CAR (not BLIP_COORD)
            MakeCoordTrace(5, 1, {90, 0}, /*sprite=*/0, /*flags25=*/0),        // not in use
            MakeCoordTrace(6, 1, {250, 0}, /*sprite=*/0),                      // valid quest blip (farther)
            MakeCoordTrace(7, 1, {150, 0}, /*sprite=*/0),                      // valid quest blip (nearest)
        };
        auto q = SelectQuestTarget(traces, 7, 0, from);
        assert(q.active && q.pos.x == 150.0f && q.pos.y == 0.0f && SameColour(q.colour, kYellow));
    }

    if (cases("black-mark-colour-differs-from-unlogged")) {
        CRGBA unlogged{0, 0, 0, 0};
        CRGBA black{0, 0, 0, 255};
        assert(!SameColour(unlogged, black));
        assert(SameColour(black, CRGBA{0, 0, 0, 255}));
    }

    if (cases("urgent-triggers-on-offroute-move-colour-or-empty")) {
        RouteSlot s{"waypoint"};
        s.on = true;
        s.target = {500.0f, 0.0f};
        s.colour = kRed;
        s.nodes = {{0.0f, 0.0f}, {500.0f, 0.0f}};
        s.offAtSearch = 0.0f;
        assert(!IsRouteUrgent(s, {502.0f, 0.0f}, kRed, {100.0f, 10.0f}));
        assert(IsRouteUrgent(s, {510.0f, 0.0f}, kRed, {100.0f, 10.0f}));     // target moved > 5m
        assert(IsRouteUrgent(s, {500.0f, 0.0f}, kYellow, {100.0f, 10.0f}));  // colour changed
        assert(IsRouteUrgent(s, {500.0f, 0.0f}, kRed, {100.0f, 50.0f}));     // drifted off route > 40m
        s.nodes.clear();
        assert(IsRouteUrgent(s, {500.0f, 0.0f}, kRed, {100.0f, 0.0f}));      // empty nodes retry
    }

    if (cases("arrival-auto-clear-driving-and-onfoot")) {
        ArrivalTracker tr{};
        ArrivalInput in{};
        in.hasLocalWaypoint = true;
        in.localBlipHandle = MakeHandle(5, 1);
        in.wpPos = {200.0f, 0.0f};
        in.playerPos = {0.0f, 0.0f};
        in.inVehicle = true;
        in.nowMs = 1000u;
        assert(!StepWaypointArrival(tr, in));  // initial arming tick
        in.playerPos = {165.0f, 0.0f};
        in.nowMs = 2000u;
        assert(!StepWaypointArrival(tr, in));  // 35m > 30m driving radius
        in.playerPos = {175.0f, 0.0f};
        in.nowMs = 2500u;
        in.otherLevel = true;
        assert(!StepWaypointArrival(tr, in));  // under the marked bridge
        in.otherLevel = false;
        in.nowMs = 2700u;
        assert(StepWaypointArrival(tr, in));   // 25m <= 30m driving radius -> clear

        // On-foot uses tighter 15m radius
        in.localBlipHandle = MakeHandle(6, 2);
        in.wpPos = {100.0f, 0.0f};
        in.playerPos = {0.0f, 0.0f};
        in.inVehicle = false;
        in.nowMs = 3000u;
        assert(!StepWaypointArrival(tr, in));
        in.playerPos = {80.0f, 0.0f};
        in.nowMs = 4000u;
        assert(!StepWaypointArrival(tr, in));  // 20m > 15m on-foot radius
        in.playerPos = {88.0f, 0.0f};
        in.nowMs = 4500u;
        assert(StepWaypointArrival(tr, in));   // 12m <= 15m on-foot radius -> clear
    }

    if (cases("arrival-nearby-move-and-menu-reposition-guards")) {
        ArrivalTracker tr{};
        ArrivalInput in{};
        in.hasLocalWaypoint = true;
        in.localBlipHandle = MakeHandle(10, 1);
        in.wpPos = {22.0f, 0.0f};  // 22m away while driving (< 30m, > 10m self-pin)
        in.playerPos = {0.0f, 0.0f};
        in.inVehicle = true;
        in.nowMs = 1000u;
        assert(!StepWaypointArrival(tr, in));
        // Stationary after 5 seconds -> does not clear
        in.nowMs = 6000u;
        assert(!StepWaypointArrival(tr, in));
        // Deliberately drives 14m toward waypoint (now 8m away <= 11m) -> clears
        in.playerPos = {14.0f, 0.0f};
        in.nowMs = 7000u;
        in.otherLevel = true;
        assert(!StepWaypointArrival(tr, in));
        in.otherLevel = false;
        in.nowMs = 7200u;
        assert(StepWaypointArrival(tr, in));

        // Moving waypoint onto self while in pause menu resets tracking and won't auto-clear on unpause
        in.localBlipHandle = MakeHandle(11, 1);
        in.wpPos = {500.0f, 0.0f};
        in.playerPos = {0.0f, 0.0f};
        in.nowMs = 8000u;
        assert(!StepWaypointArrival(tr, in));
        in.menuActive = true;
        in.localBlipHandle = MakeHandle(11, 2);
        in.wpPos = {3.0f, 0.0f};
        in.nowMs = 9000u;
        assert(!StepWaypointArrival(tr, in));
        in.menuActive = false;
        in.nowMs = 9500u;
        assert(!StepWaypointArrival(tr, in));
        in.nowMs = 15000u;
        assert(!StepWaypointArrival(tr, in));
    }

    if (cases("node-flags-filter-and-cost-ranking")) {
        uint32_t street = MakeFlags(2, 1);
        uint32_t highway = MakeFlags(2, 2);
        uint32_t quiet = MakeFlags(2, 1, node_flags::kSwitchedOff);
        uint32_t deadEnd = MakeFlags(1, 1, node_flags::kDeadEnd);
        uint32_t water = MakeFlags(2, 1, node_flags::kWaterNode);
        uint32_t marked = MakeFlags(2, 1, node_flags::kSearchMark);
        uint32_t roadblock = MakeFlags(2, 1, node_flags::kRoadBlock);
        uint32_t parking = MakeFlags(1, 1, node_flags::kDeadEnd | node_flags::kSwitchedOff, node_flags::kBehaviourParking);
        uint32_t noLinks = MakeFlags(0, 1);
        uint32_t noTraffic = MakeFlags(2, 0);

        assert(IsValidRoadNode(10, street) && IsPreferredRoadNode(10, street));
        assert(IsValidRoadNode(10, highway) && IsPreferredRoadNode(10, highway));
        assert(IsValidRoadNode(10, quiet) && !IsPreferredRoadNode(10, quiet));
        assert(IsValidRoadNode(10, deadEnd) && !IsPreferredRoadNode(10, deadEnd));
        assert(!IsValidRoadNode(64, street));  // interior area
        assert(!IsValidRoadNode(10, water));
        assert(IsPreferredRoadNode(10, marked));
        assert(!IsValidRoadNode(10, roadblock));
        assert(!IsValidRoadNode(10, parking));
        assert(!IsValidRoadNode(10, noLinks));
        assert(!IsValidRoadNode(10, noTraffic));

        assert(RoadEdgeCostMultiplier(highway) < RoadEdgeCostMultiplier(street));
        assert(RoadEdgeCostMultiplier(street) < RoadEdgeCostMultiplier(quiet));
        assert(RoadEdgeCostMultiplier(quiet) < RoadEdgeCostMultiplier(deadEnd));
        assert(RoadEdgeCostMultiplier(deadEnd) < RoadEdgeCostMultiplier(parking));
    }

    if (cases("start-node-avoids-isolated-tarmac-and-invalid-nodes")) {
        MockRoadGraph g;
        // Very close parking & roadblock & isolated airport tarmac (flood=3) nodes
        g.AddNode(6, 0, {2.0f, 0.0f, 10.0f}, MakeFlags(1, 1, 0u, node_flags::kBehaviourParking), 1);
        g.AddNode(6, 1, {4.0f, 0.0f, 10.0f}, MakeFlags(2, 1, node_flags::kRoadBlock), 1);
        g.AddNode(6, 2, {5.0f, 0.0f, 10.0f}, MakeFlags(2, 1), /*floodFill=*/3);
        // Main road network (flood=1) 120m away
        g.AddNode(6, 3, {120.0f, 0.0f, 10.0f}, MakeFlags(2, 1), /*floodFill=*/1);
        uint32_t picked = SelectStartRoadNode(g, {0.0f, 0.0f, 10.0f});
        assert(picked == MakeAddr(6, 3));

        // GTA marks the nearest nodes while looking for spawn locations.
        // Don't start on the opposite carriageway or skip marked links.
        MockRoadGraph ramp;
        ramp.AddNode(14, 487, {1893.75f, -1500, 2.125f}, 0xf1202);
        ramp.AddNode(14, 486, {1878.625f, -1500, 2.125f}, 0xf1202);
        ramp.AddNode(14, 485, {1864.375f, -1500.375f, 2.25f}, 0xf1002);
        ramp.AddNode(14, 495, {1883.5f, -1516.375f, 2.125f}, 0xf1002);
        ramp.Connect(MakeAddr(14, 487), MakeAddr(14, 486));
        ramp.Connect(MakeAddr(14, 486), MakeAddr(14, 485));
        auto route = PlanRoadRoute(ramp, {1890, -1498, 3.2f}, {1864.375f, -1500.375f});
        assert(route.exactTarget && route.nodeAddrs.size() == 3 && route.nodeAddrs.front() == MakeAddr(14, 487));
    }

    if (cases("san-fierro-airport-stacked-roads")) {
        MockRoadGraph g;
        // 1.0 US nodes25.dat: a quiet ramp under the expressway. The two
        // roads share flood fill 1, but there is no turn at the crossing.
        g.AddNode(25, 745, {-1511.125f, -295.375f, 4.75f}, 0xf1122);
        g.AddNode(25, 746, {-1510.375f, -290.625f, 4.75f}, 0xf1122);
        g.AddNode(25, 747, {-1510.875f, -284.5f, 4.75f}, 0xf1122);
        g.AddNode(25, 408, {-1501.375f, -289.5f, 11.f}, 0xf1002);
        g.AddNode(25, 409, {-1514.75f, -291.125f, 11.f}, 0xf1002);
        g.Connect(MakeAddr(25, 745), MakeAddr(25, 746));
        g.Connect(MakeAddr(25, 746), MakeAddr(25, 747));
        g.Connect(MakeAddr(25, 408), MakeAddr(25, 409));
        auto lower = PlanRoadRoute(g, {-1510.4f, -290.6f, 5.9f}, {-1510.875f, -284.5f});
        assert(lower.exactTarget && lower.nodeAddrs.front() == MakeAddr(25, 746));
        assert(lower.nodeAddrs.back() == MakeAddr(25, 747) && lower.positions.front().z == 4.75f);
        auto upper = PlanRoadRoute(g, {-1510.4f, -290.6f, 12.f}, {-1501.375f, -289.5f});
        assert(upper.exactTarget && upper.nodeAddrs.front() == MakeAddr(25, 409));
        assert(upper.positions.back().z == 11.f);

        RouteSlot slot{"waypoint"};
        slot.on = true;
        slot.nodes = upper.positions;
        slot.nodeAddrs = upper.nodeAddrs;
        drive::RoadPoint below{-1510.4f, -290.6f, 5.9f};
        assert(IsRouteUrgent(slot, slot.target, slot.colour, below));
        assert(!TrimOnRoute(slot, below));
        // The same route returns above itself. Even when the upper segment is
        // closer in XY, keep the lower path until the vehicle climbs the ramp.
        slot.nodes = {{2,-25,5}, {2,25,5}, {30,25,8}, {30,0,12}, {-30,0,12}};
        slot.nodeAddrs = {1, 2, 3, 4, 5};
        assert(TrimOnRoute(slot, {0,0,6}) && slot.nodeAddrs.front() == 1);
        assert(TrimOnRoute(slot, {2,1,13}) && slot.nodeAddrs.front() == 4);
        assert(slot.nodes.size() == 2 && slot.nodes.front().z == 12);
    }

    if (cases("sloping-link-below-bridge")) {
        MockRoadGraph g;
        g.AddNode(1, 0, {-22,0,0}, MakeFlags(2));
        g.AddNode(1, 1, {18,0,8}, MakeFlags(2));
        g.AddNode(1, 2, {0,0,11}, MakeFlags(2));
        g.Connect(MakeAddr(1, 0), MakeAddr(1, 1), 40);
        // Both actual endpoints are further away than the bridge node.
        // The link is 4.4 m high where the car crosses the bridge's XY.
        assert(SelectStartRoadNode(g, {0,0,5.4f}) == MakeAddr(1, 1));
        assert(SelectStartRoadNode(g, {0,0,12}) == MakeAddr(1, 2));
    }

    if (cases("frontier-fallback-avoids-bay-midpoint-snap")) {
        MockRoadGraph g;
        // Coastal road curving north around a bay (y=0 -> y=200 -> y=200, x=400), target far east at (1800, 0).
        // Straight-line midpoint (900, 0) is empty ocean; a water node and parking node sit closer to (900, 0).
        uint32_t n0 = MakeAddr(1, 0), n1 = MakeAddr(1, 1), n2 = MakeAddr(1, 2), n3 = MakeAddr(1, 3);
        g.AddNode(1, 0, {0.0f, 0.0f, 10.0f}, MakeFlags(2, 1));
        g.AddNode(1, 1, {0.0f, 200.0f, 10.0f}, MakeFlags(2, 1));
        g.AddNode(1, 2, {200.0f, 200.0f, 10.0f}, MakeFlags(2, 1));
        g.AddNode(1, 3, {400.0f, 200.0f, 10.0f}, MakeFlags(2, 1));
        g.Connect(n0, n1, 200);
        g.Connect(n1, n2, 200);
        g.Connect(n2, n3, 200);
        // Invalid bait nodes in the bay closer to target (1800, 0)
        g.AddNode(1, 4, {900.0f, 0.0f, 0.0f}, MakeFlags(2, 1, node_flags::kWaterNode));
        g.AddNode(1, 5, {850.0f, 20.0f, 10.0f}, MakeFlags(1, 1, 0u, node_flags::kBehaviourParking));
        g.Connect(n3, MakeAddr(1, 5), 250);

        PlannedRoute r = PlanRoadRoute(g, {0.0f, 0.0f, 10.0f}, {1800.0f, 0.0f});
        assert(!r.exactTarget);
        assert(r.nodeAddrs.size() == 4u);
        assert(r.nodeAddrs.front() == n0 && r.nodeAddrs.back() == n3);
        assert(r.reach > 0.1f && r.reach < 1.0f);
    }

    if (cases("one-way-freeway-avoids-wrong-way-and-sets-lane-offset")) {
        // Verified against GTA SA 1.0 US CCarPathLink::OneWayLaneOffset (0x44DB00).
        assert(std::fabs(ComputeRoadLaneOffset(1, 0, 0) - 0.0f) < 0.05f);   // 1-way 1-lane ramp -> centerline
        assert(std::fabs(ComputeRoadLaneOffset(2, 0, 0) - 2.1f) < 0.05f);   // 1-way 2-lane freeway -> right lane
        assert(std::fabs(ComputeRoadLaneOffset(3, 0, 0) - 0.0f) < 0.05f);   // 1-way 3-lane freeway -> middle lane
        assert(std::fabs(ComputeRoadLaneOffset(1, 1, 0) - 2.1f) < 0.05f);   // 2-way 2-lane street -> +2.1 m right
        assert(ComputeRoadLaneOffset(2, 2, 32) > 3.2f);                     // 2-way boulevard with median -> wider right

        // Parallel divided freeway: wrong-way northbound link is shorter (40 m), legal carriageway is 120 m -> MUST pick legal!
        MockRoadGraph g;
        uint32_t s = MakeAddr(1, 0), w1 = MakeAddr(1, 1), goal = MakeAddr(1, 2);
        uint32_t l1 = MakeAddr(1, 3), l2 = MakeAddr(1, 4);
        g.AddNode(1, 0, {0.f, 0.f, 10.f}, MakeFlags(2, 2));
        g.AddNode(1, 1, {0.f, 20.f, 10.f}, MakeFlags(2, 2));
        g.AddNode(1, 2, {0.f, 40.f, 10.f}, MakeFlags(2, 2));
        g.AddNode(1, 3, {15.f, 20.f, 10.f}, MakeFlags(2, 2));
        g.AddNode(1, 4, {15.f, 40.f, 10.f}, MakeFlags(2, 2));
        g.Connect(s, w1, 20, 0, 2, 0);
        g.Connect(w1, goal, 20, 0, 2, 0);
        g.Connect(s, l1, 40, 2, 0, 0);
        g.Connect(l1, l2, 40, 2, 0, 0);
        g.Connect(l2, goal, 40, 2, 0, 0);

        PlannedRoute r = PlanRoadRoute(g, {0.f, 0.f, 10.f}, {0.f, 40.f});
        assert(r.exactTarget && r.nodeAddrs.size() == 4u);
        assert(r.nodeAddrs[1] == l1 && r.nodeAddrs[2] == l2);
        assert(r.positions[0].forwardLanes == 2u && r.positions[0].oppositeLanes == 0u);
    }

    if (cases("table-reads-road-files")) {
        const std::string img = RoadArchive();
        std::istringstream good(img);
        RoadMap map;
        assert(RoadMap::Read(good, map));
        assert(map.AreaSize(0) == 2 && map.AreaSize(1) == 0);
        RoadNodeInfo node{};
        assert(map.GetNode(MakeAddr(0, 1), node) && node.pos.x == 100.f && node.pos.z == 10.f && node.floodFill == 1);
        RoadLink link[4];
        assert(map.GetLinks(MakeAddr(0, 0), link, 4) == 1 && link[0].to == MakeAddr(0, 1) && link[0].length == 100);
        assert(link[0].lanesForward == 2 && link[0].lanesOpposite == 0);
        assert(map.GetLinks(MakeAddr(0, 1), link, 4) == 1 && link[0].lanesForward == 0 && link[0].lanesOpposite == 2);
        for (size_t size : {size_t(0), size_t(6), size_t(500), img.size() - 4000}) {
            std::istringstream cut(img.substr(0, size));
            assert(!RoadMap::Read(cut, map));
        }
        std::string wrong = img;
        wrong[4096 + 16] = 0;  // fewer links than the nodes name
        std::istringstream bad(wrong);
        assert(!RoadMap::Read(bad, map));
    }

    if (cases("table-finds-the-road-outside-the-rectangle")) {
        // Las Payasadas to Fort Carson: the pin is south, a street ends 100 m that way, and the connecting road first
        // leads 2 km away from the pin. A search over the roads between car and pin stopped in the dead end.
        Roads r;
        const uint32_t car = r.Add({0, 0, 10}), stub = r.Add({0, -100, 10});
        const uint32_t a = r.Add({0, 2000, 10}), b = r.Add({900, 2000, 10}), c = r.Add({900, -1500, 10});
        const uint32_t pin = r.Add({0, -1500, 10});
        r.Join(car, stub), r.Join(car, a), r.Join(a, b), r.Join(b, c), r.Join(c, pin);
        MockRoadGraph loaded;
        loaded.AddNode(1, 0, {0, 0, 10}, MakeFlags(2));
        loaded.AddNode(1, 1, {0, -100, 10}, MakeFlags(2));
        loaded.AddNode(1, 5, {0, -1500, 10}, MakeFlags(2));
        loaded.Connect(car, stub, 100);
        assert(PlanRoadRoute(loaded, {0, 0, 10}, {0, -1500}).nodeAddrs.back() == stub);

        const RoadNetwork net = r.Network();
        const RouteTable table = net.Build(pin);
        for (float heading : {kNorth, kSouth}) {
            const PlannedRoute route = net.Route(table, net.Locate(table, -1, {0, 50, 10}, heading), {0, 50, 10}, {0, -1500});
            assert((route.nodeAddrs == std::vector<uint32_t>{car, a, b, c, pin}));
            assert(route.exactTarget && route.reach == 1.f);
        }
    }

    if (cases("table-keeps-its-road")) {
        // Two ways round a block, the western one 40 m shorter.
        Roads r;
        const uint32_t south = r.Add({0, 0, 10}), fork = r.Add({0, 100, 10});
        const uint32_t w1 = r.Add({-200, 100, 10}), w2 = r.Add({-200, 500, 10});
        const uint32_t e1 = r.Add({220, 100, 10}), e2 = r.Add({220, 500, 10});
        const uint32_t join = r.Add({0, 500, 10}), pin = r.Add({0, 900, 10});
        r.Join(south, fork), r.Join(fork, w1), r.Join(w1, w2), r.Join(w2, join);
        r.Join(fork, e1), r.Join(e1, e2), r.Join(e2, join), r.Join(join, pin);
        const RoadNetwork net = r.Network();
        const RouteTable table = net.Build(pin);
        auto starts = [&](int segment) { return net.Route(table, segment, {}, {0, 900}).nodeAddrs.front(); };

        int at = net.Locate(table, -1, {0, 20, 10}, kNorth);
        assert(starts(at) == south);
        at = net.Locate(table, at, {-60, 103, 10}, kWest);
        assert(starts(at) == fork);
        // Weaving, sliding sideways and backing up a little leave it alone.
        const int before = at;
        for (CVector car : {CVector{-90, 112, 10}, CVector{-90, 88, 10}, CVector{-80, 100, 10}})
            for (float heading : {kWest, kNorth, kSouth}) assert(net.Locate(table, at, car, heading) == before);
        // The driver takes the other way instead: from there it is the faster one.
        at = net.Locate(table, at, {215, 200, 10}, kNorth);
        assert(starts(at) == e1);
    }

    if (cases("table-turnaround-ends-at-its-tip")) {
        // One dead-straight road, the pin behind the car: out and back on the same segment.
        Roads r;
        const uint32_t pin = r.Add({0, 0, 10}), mid = r.Add({0, 100, 10}), next = r.Add({0, 200, 10}), far = r.Add({0, 2000, 10});
        r.Join(pin, mid), r.Join(mid, next), r.Join(next, far);
        const RoadNetwork net = r.Network();
        const RouteTable table = net.Build(pin);
        // Driving on for 1.8 km costs more than turning here.
        assert((net.Route(table, net.Locate(table, -1, {0, 210, 10}, kNorth), {}, {0, 0}).nodeAddrs ==
                std::vector<uint32_t>{far, next, mid, pin}));
        // Held on the way out, the route goes on with the way back once the tip is reached, whatever the car faces.
        int out = net.Locate(table, -1, {0, 195, 10}, kNorth);
        for (float heading : {kNorth, kEast, kSouth}) {
            const auto route = net.Route(table, net.Locate(table, out, {0, 200, 10}, heading), {}, {0, 0}).nodeAddrs;
            assert(route[route.size() - 2] == mid && route.back() == pin);
            assert(std::count(route.begin(), route.end(), next) == 1);
        }
    }

    if (cases("table-respects-decks-and-one-way-roads")) {
        Roads r;
        const uint32_t low1 = r.Add({-50, 0, 5}), low2 = r.Add({50, 0, 5}), high1 = r.Add({0, -50, 11}), high2 = r.Add({0, 50, 11});
        const uint32_t ramp = r.Add({400, 0, 8});
        r.Join(low1, low2), r.Join(high1, high2), r.Join(low2, ramp), r.Join(high2, ramp);
        const RoadNetwork decks = r.Network();
        assert(TableRoute(decks, ramp, {0, 0, 5.9f}, kEast).front() == low1);
        assert(TableRoute(decks, ramp, {0, 0, 12}, kNorth).front() == high1);

        Roads oneWay;  // 40 m against the traffic or 200 m round with it
        const uint32_t s = oneWay.Add({0, 0, 10}), goal = oneWay.Add({0, 40, 10});
        const uint32_t l1 = oneWay.Add({80, 0, 10}), l2 = oneWay.Add({80, 40, 10}), entry = oneWay.Add({-50, 0, 10});
        oneWay.Join(entry, s), oneWay.Join(goal, s, 2, 0), oneWay.Join(s, l1, 2, 0), oneWay.Join(l1, l2, 2, 0), oneWay.Join(l2, goal, 2, 0);
        const RoadNetwork legal = oneWay.Network();
        assert((TableRoute(legal, goal, {-30, 0, 10}, kEast) == std::vector<uint32_t>{entry, s, l1, l2, goal}));
        const auto table = legal.Build(goal);
        const auto route = legal.Route(table, legal.Locate(table, -1, {40, 0, 10}, kEast), {40, 0, 10}, {0, 40});
        assert(route.positions[0].forwardLanes == 2 && route.positions[0].oppositeLanes == 0);
    }

    if (cases("table-from-off-road-and-without-a-goal")) {
        Roads r;
        const uint32_t a = r.Add({0, 0, 10}), b = r.Add({0, 300, 10}), water = r.Add({0, 600, 0}, node_flags::kWaterNode);
        r.Join(a, b), r.Join(b, water);
        const RoadNetwork net = r.Network();
        assert((TableRoute(net, b, {900, 100, 40}, kWest) == std::vector<uint32_t>{a, b}));  // 900 m off, in the hills
        assert(TableRoute(net, water, {0, 0, 10}, kNorth).empty());
        assert(net.Locate(net.Build(kNoNode), -1, {0, 0, 10}, kNorth) == -1);
        assert(net.Locate(RouteTable{}, 0, {0, 0, 10}, kNorth) == -1);
        // A pin far from any road: the route ends at the nearest one and says so.
        const RouteTable table = net.Build(b);
        const auto far = net.Route(table, net.Locate(table, -1, {0, 0, 10}, kNorth), {0, 0, 10}, {0, 900});
        assert(!far.exactTarget && far.reach > .3f && far.reach < .4f);
    }

    if (cases("table-closed-road")) {
        // North along x -2676 through the roadblock at y 1541, 20 m of which the car keeps clear.
        const float z = 60;
        Roads r;
        const uint32_t south = r.Add({-2676, 1000, z}), a = r.Add({-2676, 1510, z}), b = r.Add({-2676, 1530, z});
        const uint32_t c = r.Add({-2676, 1600, z}), pin = r.Add({-2676, 2000, z});
        r.Join(south, a), r.Join(a, b), r.Join(b, c), r.Join(c, pin);
        RoadState shut;
        shut[Closure::Barriers2] = true;
        const CVector car{-2676, 1010, z};
        const CVector2D to{-2676, 2000};
        auto plan = [&](const RoadNetwork& net, const RoadState& state, CVector from, float heading, uint32_t goal, CVector2D end) {
            const RouteTable table = net.Build(goal, state);
            return net.Route(table, net.Locate(table, -1, from, heading), from, end);
        };
        const RoadNetwork net = r.Network();
        const PlannedRoute open = plan(net, {}, car, kNorth, pin, to);
        assert(open.closed.empty() && open.exactTarget && (open.nodeAddrs == std::vector<uint32_t>{south, a, b, c, pin}));

        // No other road: up to the roadblock, the stop two legs before the line, then the closed part to the pin.
        const PlannedRoute cut = plan(net, shut, car, kNorth, pin, to);
        assert((cut.nodeAddrs == std::vector<uint32_t>{south, a, kNoNode}) && cut.positions.size() == 3);
        assert(std::fabs(cut.positions.back().y - 1521) < .1f && cut.closed.size() == 4);
        assert(cut.closed.front().y == cut.positions.back().y && cut.closed.back().y == 2000);
        assert(!cut.exactTarget && cut.reach > .5f && cut.reach < .6f);
        // Standing there, and even closer: the end lies behind the car, not on the other side.
        for (float y : {1521.f, 1529.f, 1538.f}) {
            const PlannedRoute at = plan(net, shut, {-2676, y, z}, kNorth, pin, to);
            assert(at.positions.size() >= 2 && !at.closed.empty() && at.positions.back().y < 1541);
        }
        // Behind the line it is no obstacle, in front of it on the way back it is.
        assert(plan(net, shut, {-2676, 1560, z}, kNorth, pin, to).closed.empty());
        const PlannedRoute back = plan(net, shut, {-2676, 1900, z}, kSouth, south, {-2676, 1000});
        assert(std::fabs(back.positions.back().y - 1561) < .1f && !back.closed.empty());

        // A 6 km way round is better than a closed road, and other closures do not matter.
        const uint32_t w1 = r.Add({-5600, 1000, z}), w2 = r.Add({-5600, 2000, z});
        r.Join(south, w1), r.Join(w1, w2), r.Join(w2, pin);
        const RoadNetwork round = r.Network();
        const PlannedRoute way = plan(round, shut, car, kNorth, pin, to);
        assert(way.closed.empty() && (way.nodeAddrs == std::vector<uint32_t>{a, south, w1, w2, pin}));
        RoadState other;
        other[Closure::Barriers1] = other[Closure::AirportGates] = other[Closure::SanFierroGate] = true;
        assert(plan(round, other, car, kNorth, pin, to).nodeAddrs == open.nodeAddrs);
    }

    if (cases("table-airport-gates-open-from-inside")) {
        // A straight road through each gate; `in` as main.scm's gate headings have it.
        struct Gate {
            Closure closure;
            CVector at;
            CVector2D in;
        };
        for (const Gate& gate : {Gate{Closure::SanFierroGate, {-1545.5f, -430.5f, 5}, {.71f, .71f}},
                                 Gate{Closure::AirportGates, {-1223, 54, 13}, {.71f, -.71f}},
                                 Gate{Closure::AirportGates, {-1218, 69, 12}, {.71f, -.71f}},
                                 Gate{Closure::AirportGates, {1705.5f, 1607.5f, 9}, {-.96f, .29f}}}) {
            auto along = [&](float m) { return CVector{gate.at.x + gate.in.x * m, gate.at.y + gate.in.y * m, gate.at.z}; };
            Roads r;
            const uint32_t town = r.Add(along(-60)), field = r.Add(along(60));
            r.Join(town, field);
            const RoadNetwork net = r.Network();
            const float inward = std::atan2(-gate.in.x, gate.in.y);
            auto closed = [&](const RoadState& state, bool in) {
                const CVector from = along(in ? -40.f : 40.f), end = along(in ? 60.f : -60.f);
                const RouteTable table = net.Build(in ? field : town, state);
                const int at = net.Locate(table, -1, from, in ? inward : inward + 3.1415927f);
                return !net.Route(table, at, from, {end.x, end.y}).closed.empty();
            };
            RoadState shut, other;
            shut[gate.closure] = true;
            other[gate.closure == Closure::AirportGates ? Closure::SanFierroGate : Closure::AirportGates] = true;
            assert(closed(shut, true) && !closed(shut, false));
            assert(!closed({}, true) && !closed(other, true));
        }
    }

    if (cases("moving-target-keeps-its-route-until-the-next")) {
        RouteSlot s{"quest"};
        s.target = {500, 0};
        assert(!KeepWhilePending(s, {500, 0}));
        s.on = true;
        s.nodes = {{0, 0, 0}, {500, 0, 0}};
        assert(KeepWhilePending(s, {500, 0}) && KeepWhilePending(s, {530, 0}));
        assert(!KeepWhilePending(s, {700, 0}));  // another target
        // Its target stays the old one meanwhile, so the next search is due at once.
        assert(ShouldSearchNow(s, {530, 0}, s.colour, {100, 0, 0}, 1000));
        s.nodes.clear();
        assert(!KeepWhilePending(s, {500, 0}));
    }

    if (cases("table-route-is-not-kept-by-the-loaded-search")) {
        // A road mod's area loads: the route over the archive's roads must not outlive the table.
        RouteSlot s{"waypoint"};
        s.nodes = {{0, 0, 0}, {100, 0, 0}, {200, 0, 0}};
        s.nodeAddrs = {1, 2, 3};
        s.segment = 7;
        assert(!TrimOnRoute(s, {110, 0, 0}) && s.nodes.size() == 3);
        s.segment = -1;
        assert(TrimOnRoute(s, {110, 0, 0}) && s.nodes.size() == 2);
    }

    if (cases("table-script-switches")) {
        // Two ways round a block. A script switches the shorter off: the box holds one node, the switch runs on along the
        // road but leaves the junctions, as in the game.
        Roads r;
        const uint32_t south = r.Add({0, 0, 10}), fork = r.Add({0, 100, 10});
        const uint32_t w1 = r.Add({-200, 100, 10}), w2 = r.Add({-200, 300, 10}), w3 = r.Add({-200, 500, 10});
        const uint32_t e1 = r.Add({220, 100, 10}), e2 = r.Add({220, 500, 10}, node_flags::kSwitchedOff);
        const uint32_t join = r.Add({0, 500, 10}), pin = r.Add({0, 900, 10});
        r.Join(south, fork), r.Join(fork, w1), r.Join(w1, w2), r.Join(w2, w3), r.Join(w3, join);
        r.Join(fork, e1), r.Join(e1, e2), r.Join(e2, join), r.Join(join, pin);
        const RoadNetwork net = r.Network();
        auto passes = [&](const RoadState& state, uint32_t node) {
            const RouteTable table = net.Build(pin, state);
            const auto route = net.Route(table, net.Locate(table, -1, {0, 20, 10}, kNorth), {0, 20, 10}, {0, 900});
            assert(route.closed.empty() && route.exactTarget);
            return std::count(route.nodeAddrs.begin(), route.nodeAddrs.end(), node) == 1;
        };
        const RoadSwitch west{-210, -190, 290, 310, 0, 20, true}, east{210, 230, 490, 510, 0, 20, false};
        const auto off = net.SwitchedOff({{west}, {}});
        assert(off[w1 >> 16] && off[w2 >> 16] && off[w3 >> 16] && !off[fork >> 16] && !off[join >> 16]);
        assert(!off[south >> 16] && !off[pin >> 16] && !off[e1 >> 16] && off[e2 >> 16]);
        assert(passes({}, w2));
        assert(passes({{west, east}, {}}, e2));
        // The last switch counts.
        RoadSwitch westOn = west;
        westOn.off = false;
        assert(passes({{west, westOn}, {}}, w2));
        // Only as slow as a quiet road: still used when it is the only one.
        const RoadSwitch all{-300, 300, -50, 950, 0, 20, true};
        assert(passes({{all}, {}}, w2));
    }

    cases.Generate("property-quest-excludes-waypoint-blip", PropertyQuestExcludesWaypointBlip);
    cases.Generate("property-empty-route-retry", PropertyEmptyRouteRetry);
    cases.Generate("property-script-request-protection", PropertyScriptRequestProtection);
    cases.Generate("property-union-request-rect", PropertyUnionRequestRect);
    cases.Generate("property-scheduler-fairness", PropertySchedulerFairness);
    cases.Generate("property-dual-draw-plan", PropertyDualDrawPlan);
    cases.Generate("property-arrival-stationary-and-mode", PropertyArrivalStationaryAndMode);
    cases.Generate("property-node-filter-rejects-invalid", PropertyNodeFilterRejectsInvalid);
    cases.Generate("property-route-stays-on-valid-roads", PropertyRouteStaysOnValidRoads);

    return cases.Result();
}
