// The road routes on the radar in a car, as GTA V and the SA GPS mods draw them: red to the player's own waypoint (or to
// the other player's when there is none), in the colour of the player who set it when it chose one for its mark (10.11),
// and yellow to the mission's destination. Both routes coexist when both targets are active so placing a map waypoint does
// not override an active quest route. Routes are read out of a table of the time from every road of the map to the target
// (RoadTable.h), made once per target from the installed nodes*.dat, and again when a script opens or closes a road. A
// route that must go through a closed road ends in front of it and goes on in grey. Without those files, or when the game's loaded roads
// differ from them, they are planned via A* over ThePaths' loaded vehicle nodes instead, up to the furthest valid road
// when a target lies outside loaded areas. Waypoints' hook of CRadar::DrawBlips draws them first, under blips.
#include "Gps.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <future>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "GpsLogic.h"
#include "RoadTable.h"
#ifdef COOP_CLIENT
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"
#else
#include "game/host.h"
#define LOGI(...) selfdrive::host::Log(__VA_ARGS__)
#define LOGW(...) selfdrive::host::Log(__VA_ARGS__)
#define LOGD(...) ((void)0)
#endif

namespace coop {

namespace {
using namespace game;
using namespace gps::logic;
#ifndef COOP_CLIENT
uint64_t NowMs() { return GetTickCount64(); }
#endif

constexpr uintptr_t kPaths = 0x96F050;  // ThePaths

RouteSlot g_quest{"quest"}, g_waypoint{"waypoint"};
CVector2D g_partner;
CRGBA g_partnerColour = kRed;  // the other player's waypoint's (DrawRoute)
bool g_partnerOn = false, g_requested = false;
RequestRect g_rect{};          // our node request: min x, max x, min y, max y
uint64_t g_radarMs = 0;
uint32_t g_bothDrawnFrames = 0;

// A limit adjuster that moves ThePaths (and its layout, perhaps) moves the game's references to it as well: then there is
// no route rather than reads of the wrong memory. LOAD_PATH_NODES_IN_AREA's "mov ecx, offset ThePaths" at 0x491483.
bool PathsInPlace() {
    static const bool ok = [] {
        bool same = Ref<uint8_t>(0x491483) == 0xB9 && Ref<uint32_t>(0x491484) == kPaths;
        if (!same) LOGW("GPS: ThePaths is not at 0096F050 (a limit adjuster moved it?), no route on the radar");
        return same;
    }();
    return ok;
}

uint8_t* AreaNodes(uint32_t area) { return Ref<uint8_t*>(kPaths + 0x804 + area * 4); }          // m_pPathNodes
uint8_t* AreaNaviNodes(uint32_t area) { return Ref<uint8_t*>(kPaths + 0x924 + area * 4); }      // m_pNaviNodes (14 B each)
uint32_t* AreaLinks(uint32_t area) { return Ref<uint32_t*>(kPaths + 0xA44 + area * 4); }        // m_pPathLinks
uint8_t* AreaLinkLengths(uint32_t area) { return Ref<uint8_t*>(kPaths + 0xB64 + area * 4); }    // m_pLinkLengths
uint16_t* AreaNaviLinks(uint32_t area) { return Ref<uint16_t*>(kPaths + 0xDA4 + area * 4); }    // m_pNaviLinks
uint32_t AreaNumVehicleNodes(uint32_t area) { return Ref<uint32_t>(kPaths + 0x10C4 + area * 4); }  // m_anNumVehicleNodes

// Read-only view of GTA SA 1.0 US ThePaths loaded exterior vehicle nodes (areas 0..63).
class ThePathsGraph final : public IRoadGraph {
public:
    bool GetNode(uint32_t addr, RoadNodeInfo& out) const override {
        uint32_t area = addr & 0xFFFFu;
        uint32_t id = addr >> 16;
        if (area >= node_flags::kExteriorAreaCount) return false;
        const uint8_t* nodes = AreaNodes(area);
        if (!nodes || id >= AreaNumVehicleNodes(area)) return false;
        const uint8_t* n = nodes + id * 0x1C;
        out.addr = addr;
        out.pos = {Field<int16_t>(n, 0x08) / 8.0f, Field<int16_t>(n, 0x0A) / 8.0f, Field<int16_t>(n, 0x0C) / 8.0f};
        out.floodFill = n[0x17];
        out.flags = Field<uint32_t>(n, 0x18);
        return true;
    }

    size_t GetLinks(uint32_t addr, RoadLink* out, size_t cap) const override {
        uint32_t area = addr & 0xFFFFu;
        uint32_t id = addr >> 16;
        if (area >= node_flags::kExteriorAreaCount) return 0u;
        const uint8_t* nodes = AreaNodes(area);
        const uint32_t* links = AreaLinks(area);
        const uint8_t* lengths = AreaLinkLengths(area);
        const uint16_t* naviLinks = AreaNaviLinks(area);
        if (!nodes || !links || !lengths || id >= AreaNumVehicleNodes(area)) return 0u;
        const uint8_t* n = nodes + id * 0x1C;
        uint32_t flags = Field<uint32_t>(n, 0x18);
        uint32_t numLinks = flags & node_flags::kNumLinksMask;
        int16_t baseLink = Field<int16_t>(n, 0x10);
        if (baseLink < 0) return 0u;

        size_t written = 0u;
        for (uint32_t k = 0; k < numLinks && written < cap; ++k) {
            uint32_t linkIdx = static_cast<uint32_t>(baseLink) + k;
            uint32_t to = links[linkIdx];
            uint32_t toArea = to & 0xFFFFu;
            uint32_t toId = to >> 16;
            if (toArea >= node_flags::kExteriorAreaCount) continue;
            if (!AreaNodes(toArea) || toId >= AreaNumVehicleNodes(toArea)) continue;
            RoadLink rl{to, lengths[linkIdx], 1u, 1u, 0u};
            // Decode CCarPathLink lane counts & direction (verified against gta_sa.exe 0x450372..0x4503CE & nodes13.dat).
            if (naviLinks) {
                uint16_t packed = naviLinks[linkIdx];
                uint32_t naviArea = static_cast<uint32_t>(packed) >> 10;
                uint32_t naviId = static_cast<uint32_t>(packed) & 0x3FFu;
                if (naviArea < node_flags::kExteriorAreaCount && AreaNodes(naviArea)) {
                    if (const uint8_t* naviNodes = AreaNaviNodes(naviArea)) {
                        const uint8_t* cl = naviNodes + naviId * 0x0Eu;
                        uint32_t clAddr = static_cast<uint32_t>(Field<uint16_t>(cl, 0x04)) |
                                          (static_cast<uint32_t>(Field<uint16_t>(cl, 0x06)) << 16);
                        uint8_t laneByte = cl[0x0B];
                        uint8_t leftLanes = laneByte & 7u;
                        uint8_t rightLanes = (laneByte >> 3) & 7u;
                        if (leftLanes != 0u || rightLanes != 0u) {
                            bool fromMatches = (clAddr == addr);
                            rl.lanesForward = fromMatches ? rightLanes : leftLanes;
                            rl.lanesOpposite = fromMatches ? leftLanes : rightLanes;
                            rl.medianWidth = cl[0x0A];
                        }
                    }
                }
            }
            out[written++] = rl;
        }
        return written;
    }

    void ForEachLoadedNode(void (*cb)(const RoadNodeInfo& node, void* ctx), void* ctx) const override {
        for (uint32_t area = 0; area < node_flags::kExteriorAreaCount; ++area) {
            const uint8_t* nodes = AreaNodes(area);
            if (!nodes) continue;
            uint32_t count = AreaNumVehicleNodes(area);
            for (uint32_t i = 0; i < count; ++i) {
                const uint8_t* n = nodes + i * 0x1C;
                RoadNodeInfo info{};
                info.addr = area | (i << 16);
                info.pos = {Field<int16_t>(n, 0x08) / 8.0f, Field<int16_t>(n, 0x0A) / 8.0f,
                            Field<int16_t>(n, 0x0C) / 8.0f};
                info.floodFill = n[0x17];
                info.flags = Field<uint32_t>(n, 0x18);
                cb(info, ctx);
            }
        }
    }
};

using NetworkPtr = std::shared_ptr<const RoadNetwork>;
using TablePtr = std::shared_ptr<const RouteTable>;

// On its own thread, detached: one still running when the game exits must not hold the exit up.
template <class Work>
auto Background(Work work) {
    auto task = std::make_shared<std::packaged_task<decltype(work())()>>(std::move(work));
    auto result = task->get_future().share();
    try {
        std::thread([task] { (*task)(); }).detach();
    } catch (const std::system_error&) {
        (*task)();
    }
    return result;
}

template <class T>
bool Ready(const std::shared_future<T>& f) {
    return f.valid() && f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

NetworkPtr ReadNetwork() {
    try {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring path(exe);
        path = path.substr(0, path.find_last_of(L"\\/") + 1) + L"models\\gta3.img";
        std::ifstream img(path.c_str(), std::ios::binary);
        RoadMap map;
        if (img && RoadMap::Read(img, map)) {
            auto network = std::make_shared<const RoadNetwork>(std::move(map));
            LOGI("GPS: the whole road map, %u segments", (unsigned)network->Segments());
            return network;
        }
    } catch (const std::exception&) {
    }
    LOGW("GPS: no road files in models\\gta3.img, routes over the loaded roads only");
    return nullptr;
}

std::shared_future<NetworkPtr> g_networkRead;
bool g_networkRefused = false;               // the game's own roads differ from the files
uint8_t* g_areasChecked[node_flags::kExteriorAreaCount] = {};

// Road mods may give the game other roads than the archive holds (modloader): then its loaded ones are right.
bool MatchesLoadedRoads(const RoadMap& map) {
    ThePathsGraph live;
    for (uint32_t area = 0; area < node_flags::kExteriorAreaCount; ++area) {
        uint8_t* nodes = AreaNodes(area);
        if (nodes == g_areasChecked[area]) continue;
        g_areasChecked[area] = nodes;
        if (!nodes) continue;
        const uint32_t count = AreaNumVehicleNodes(area);
        bool same = count == map.AreaSize(area);
        for (uint32_t id = 0; same && id < count; ++id) {
            RoadNodeInfo a, b;
            same = live.GetNode(area | id << 16, a) && map.GetNode(area | id << 16, b) && a.pos.x == b.pos.x &&
                   a.pos.y == b.pos.y && a.pos.z == b.pos.z && a.floodFill == b.floodFill &&
                   (a.flags & node_flags::kNumLinksMask) == (b.flags & node_flags::kNumLinksMask);
        }
        if (same) continue;
        LOGW("GPS: the game's roads of area %u are not those of models\\gta3.img, routes over the loaded roads only", area);
        return false;
    }
    return true;
}

// Null while the files are being read (`loading`), and when they cannot be used.
NetworkPtr Network(bool* loading = nullptr) {
    if (loading) *loading = false;
    if (g_networkRefused) return nullptr;
    if (!g_networkRead.valid()) g_networkRead = Background(ReadNetwork);
    if (!Ready(g_networkRead)) {
        if (loading) *loading = true;
        return nullptr;
    }
    NetworkPtr network = g_networkRead.get();
    if (!network || !MatchesLoadedRoads(network->Map())) {
        g_networkRefused = true;
        g_networkRead = {};
        return nullptr;
    }
    return network;
}

// CStats::GetStatValue (0x558E40) and CIplStore's pool (FindIplSlot 0x404AC0, LoadIpl 0x406179 sets the loaded byte).
bool IplLoaded(const char* name) {
    const int slot = Call<0x404AC0, int>(name);
    return slot >= 0 && Ref<uint8_t>(Ref<uintptr_t>(Ref<uintptr_t>(0x8E3FB0)) + (uintptr_t)slot * 0x34 + 0x2D) != 0;
}

RoadState ReadRoadState() {
    constexpr uint32_t kMaxSwitches = 64;
    constexpr int kFlyingSkill = 223, kAirportSkill = 180;  // main.scm's APGATE
    constexpr uint32_t kGateOpenGlobal = 7200;               // "Mike Toreno" sets it: APCHECK opens the main gate then
    RoadState out;
    const uint32_t count = std::min(Ref<uint32_t>(kPaths + 0x3568), kMaxSwitches);  // m_nNumNodeSwitches
    for (uint32_t i = 0; i < count; ++i) {
        const uintptr_t s = kPaths + 0x356C + i * 0x1C;
        if (!Ref<uint8_t>(s + 0x19)) continue;  // for people
        out.switches.push_back({Ref<float>(s), Ref<float>(s + 4), Ref<float>(s + 8), Ref<float>(s + 12), Ref<float>(s + 16),
                                Ref<float>(s + 20), Ref<uint8_t>(s + 0x18) != 0});
    }
    out[Closure::AirportGates] = Ref<int32_t>(0xB78E20 + kFlyingSkill * 4) < kAirportSkill;
    out[Closure::SanFierroGate] = out[Closure::AirportGates] && Ref<int32_t>(addr::ScriptSpace + kGateOpenGlobal) != 1;
    out[Closure::Barriers1] = IplLoaded("BARRIERS1");
    out[Closure::Barriers2] = IplLoaded("BARRIERS2");
    return out;
}

std::shared_ptr<const RoadState> g_roadState;

const std::shared_ptr<const RoadState>& CurrentRoadState() {
    RoadState now = ReadRoadState();
    if (!g_roadState || !(*g_roadState == now)) {
        LOGI("GPS: San Fierro's airport gate %s, the other ones %s, roadblocks %s and %s, %u road switches",
             now[Closure::SanFierroGate] ? "shut" : "open", now[Closure::AirportGates] ? "shut" : "open",
             now[Closure::Barriers1] ? "up" : "gone", now[Closure::Barriers2] ? "up" : "gone", (unsigned)now.switches.size());
        g_roadState = std::make_shared<const RoadState>(std::move(now));
    }
    return g_roadState;
}

// The last few targets' tables: the quest's, the waypoint's and a ride's are asked for in turn.
struct TableEntry {
    uint32_t goal = kNoNode;
    uint64_t usedMs = 0;
    std::shared_ptr<const RoadState> state;
    std::shared_future<TablePtr> table;
};
TableEntry g_tables[4];

const std::shared_future<TablePtr>& Table(const NetworkPtr& network, uint32_t goal) {
    const auto& state = CurrentRoadState();
    TableEntry* entry = &g_tables[0];
    for (TableEntry& e : g_tables) {
        if (e.goal == goal && e.state == state && e.table.valid()) {
            entry = &e;
            break;
        }
        if (e.usedMs < entry->usedMs) entry = &e;
    }
    if (entry->goal != goal || entry->state != state || !entry->table.valid()) {
        entry->goal = goal;
        entry->state = state;
        entry->table = Background([network, goal, state = state]() -> TablePtr {
            try {
                return std::make_shared<const RouteTable>(network->Build(goal, *state));
            } catch (const std::exception&) {
                return nullptr;
            }
        });
    }
    entry->usedMs = NowMs();
    return entry->table;
}

struct GoalChoice {
    CVector2D target{1e9f, 1e9f};
    uint32_t goal = kNoNode;  // kNoNode: choose again
    uint32_t made = kNoNode;  // the one the segment belongs to
};

enum class Lookup { Done, Pending, Unavailable };

// The route from the table. `wait` for a caller that has no later try: about 10 ms, once per target and road change.
Lookup ReadRoute(GoalChoice& choice, int& segment, const CVector& from, float headingRad, CVector2D to, bool wait,
                 PlannedRoute& out) {
    bool loading = false;
    const NetworkPtr network = Network(&loading);
    if (!network) return loading ? Lookup::Pending : Lookup::Unavailable;
    if (choice.goal == kNoNode || Dist(choice.target, to) > .5f) {
        RoadNodeInfo start{};
        network->Map().GetNode(SelectStartRoadNode(network->Map(), from), start);
        const uint32_t goal = SelectTargetRoadNode(network->Map(), to, start.floodFill);
        if (goal != choice.made) segment = -1;
        choice = {to, goal, goal};
    }
    const auto& future = Table(network, choice.goal);
    if (!wait && !Ready(future)) return Lookup::Pending;
    const TablePtr table = future.get();
    if (!table) return Lookup::Unavailable;
    segment = network->Locate(*table, segment, from, headingRad);
    out = network->Route(*table, segment, from, to);
    // Far from every road that leads there: perhaps on another network now (an airfield's), with its own nearest goal.
    if (drive::MatchRoad({from.x, from.y, from.z}, out.positions, 0, 2).distance > 30.f) choice.goal = kNoNode;
    return Lookup::Done;
}

GoalChoice g_questGoal, g_waypointGoal, g_driveGoal;
int g_driveSegment = -1;

void SetRoute(RouteSlot& r, PlannedRoute&& planned, CVector2D to) {
    r.nodes = std::move(planned.positions);
    r.nodeAddrs = std::move(planned.nodeAddrs);
    if (r.closed.empty() != planned.closed.empty()) {
        if (planned.closed.empty()) LOGI("GPS (%s): an open road leads to %.0f, %.0f", r.name, to.x, to.y);
        else LOGI("GPS (%s): the road to %.0f, %.0f is closed after %.0f, %.0f", r.name, to.x, to.y,
                  planned.closed.front().x, planned.closed.front().y);
    }
    r.closed = std::move(planned.closed);
    float reach = r.nodes.size() >= 2 ? planned.reach : -1.0f;
    if (r.nodes.size() < 2) {
        r.nodes.clear();
        r.nodeAddrs.clear();
        r.closed.clear();
    }
    if (std::fabs(reach - r.reach) > 0.05f || (reach < 0) != (r.reach < 0)) {
        if (reach < 0) LOGD("GPS (%s): no route to %.0f, %.0f", r.name, to.x, to.y);
        else LOGD("GPS (%s): %u nodes, %.0f%% of the way to %.0f, %.0f", r.name, (unsigned)r.nodes.size(),
                  reach * 100.0f, to.x, to.y);
    }
    r.reach = reach;
}

void SearchLoaded(RouteSlot& r, const CVector& from, CVector2D to, bool sameTarget) {
    // Keep the active route stable while still on-route so 1 Hz A* tie-breaks, corner-cutting,
    // or brief overtaking / reversing maneuvers never make the radar GPS flicker onto another street.
    bool locked = sameTarget && TrimOnRoute(r, {from.x, from.y, from.z});
    float endDist = locked ? Dist(XY(r.nodes.back()), to) : 0.f;
    if (locked && endDist <= 30.f && r.reach >= 1.f) return;
    ThePathsGraph graph;
    PlannedRoute planned = PlanRoadRoute(graph, from, to);
    if (locked && (planned.positions.empty() ||
                   (Dist(XY(planned.positions.back()), to) + 15.f >= endDist && planned.reach <= r.reach + .05f &&
                    !(planned.exactTarget && r.reach < 1.f)))) return;
    SetRoute(r, std::move(planned), to);
    r.segment = -1;
}

// False while the table is being made: try again at once.
bool Search(RouteSlot& r, GoalChoice& goal, const CVector& from, float headingRad, CVector2D to, bool sameTarget) {
    PlannedRoute planned;
    switch (ReadRoute(goal, r.segment, from, headingRad, to, false, planned)) {
        case Lookup::Pending:
            if (!KeepWhilePending(r, to)) r.nodes.clear(), r.nodeAddrs.clear(), r.closed.clear();
            return false;
        case Lookup::Unavailable: SearchLoaded(r, from, to, sameTarget); return true;
        case Lookup::Done: break;
    }
    SetRoute(r, std::move(planned), to);
    return true;
}

RequestRect EngineRequestRect() {
    RequestRect r{};
    memcpy(&r, &Ref<float>(kPaths + 0x3C70), sizeof r);
    return r;
}

// The path node areas between the player and the active targets (up to 1.5 km ahead), loaded the way
// LOAD_PATH_NODES_IN_AREA has them loaded: the game keeps only those within 350 m of the player. Scripts use the same
// single request, and a script's is never overwritten: it lasts until its RELEASE_PATH_NODES or the mission's cleanup.
bool OurRequest() {  // m_loadAreaRequestPending and its rectangle
    return g_requested && Ref<uint8_t>(kPaths + 0x3C6C) != 0 && RectEqual(EngineRequestRect(), g_rect);
}
void ReleaseRequest() {
    if (OurRequest()) CallMethod<0x44DD00>((void*)kPaths);  // CPathFind::ReleaseRequestedNodes
    g_requested = false;
}
void Request(const CVector& from, const CVector2D* targets, size_t count) {
    if (count == 0 || Network()) {  // the whole map needs none loaded
        ReleaseRequest();
        return;
    }
    bool pending = Ref<uint8_t>(kPaths + 0x3C6C) != 0;
    if (!CanModifyNodeRequest(pending, g_requested, EngineRequestRect(), g_rect)) {
        g_requested = false;
        return;
    }
    RequestRect next = ComputeRequestRect({from.x, from.y}, targets, count);
    if (OurRequest() && !RectMoved(next, g_rect)) return;
    g_rect = next;
    g_requested = true;
    CallMethod<0x450D70>((void*)kPaths, g_rect.minX, g_rect.maxX, g_rect.minY, g_rect.maxY);  // MakeRequestForNodesToBeLoaded
}
void DropAll() {
    ReleaseRequest();
    g_quest.Clear();
    g_waypoint.Clear();
}

TargetChoice ReadWaypointTarget(CRGBA localColour) {
    int h = Ref<int32_t>(addr::MenuManager + 0x2C);  // FrontEndMenuManager.m_nTargetBlipIndex
    uint32_t i = h & 0xFFFF;
    uintptr_t t = 0xBA86F0 + i * 0x28;  // CRadar::ms_RadarTrace[175]
    bool localOn = h && i < 175 && (Ref<uint8_t>(t + 0x25) & 2) && Ref<uint16_t>(t + 0x14) == (uint16_t)(h >> 16);
    CVector2D localPos = localOn ? CVector2D{Ref<float>(t + 0x08), Ref<float>(t + 0x0C)} : CVector2D{};
    return SelectWaypointTarget(localOn, localPos, localColour, g_partnerOn, g_partner, g_partnerColour);
}

TargetChoice ReadQuestTarget(CVector2D from) {
    int target = Ref<int32_t>(addr::MenuManager + 0x2C);
    TraceSample traces[175];
    size_t count = 0;
    for (int k = 0; k < 175; ++k) {
        uintptr_t b = 0xBA86F0 + (uintptr_t)k * 0x28;
        uint8_t flags25 = Ref<uint8_t>(b + 0x25);
        if (!(flags25 & 2)) continue;
        CVector at = Ref<CVector>(b + 0x08);
        // Same entrance mapping as CRadar::DrawCoordBlip (0x586E5A -> 0x43EA00): an interior quest blip
        // routes to its outside street door instead of raw interior skybox coordinates.
        if (void* enex = Ref<void*>(b + 0x20)) CallMethod<0x43EA00>(enex, &at);
        traces[count++] = {k, Ref<uint16_t>(b + 0x14), flags25, Ref<uint8_t>(b + 0x26), Ref<uint8_t>(b + 0x24),
                           {at.x, at.y}};
    }
    return SelectQuestTarget(traces, count, target, from);
}

CVector2D ToRadar(CVector2D world) {
    CVector2D r;
    Call<0x583530>(&r, &world);  // CRadar::TransformRealWorldPointToRadarSpace
    return r;
}

// a..b of radar space inside the radar's circle (the unit one: LimitRadarPoint's limit, the map's mask) as a band w pixels
// to each side. Its ends inside go on by w, so that the next band covers the notch at a bend.
void Band(CVector2D a, CVector2D b, float w, const CRGBA& c) {
    float dx = b.x - a.x, dy = b.y - a.y, l = dx * dx + dy * dy, k = a.x * dx + a.y * dy;
    float d = k * k - l * (a.x * a.x + a.y * a.y - 1.0f);  // |a + t (b - a)| = 1
    if (l < 1e-12f || d <= 0) return;
    float t0 = (-k - std::sqrt(d)) / l, t1 = (-k + std::sqrt(d)) / l;
    if (t1 <= 0 || t0 >= 1) return;
    CVector2D from{a.x + dx * std::max(t0, 0.0f), a.y + dy * std::max(t0, 0.0f)};
    CVector2D to{a.x + dx * std::min(t1, 1.0f), a.y + dy * std::min(t1, 1.0f)};
    CVector2D p, q;
    Call<0x583480>(&p, &from);  // CRadar::TransformRadarPointToScreenSpace
    Call<0x583480>(&q, &to);
    float ex = q.x - p.x, ey = q.y - p.y, len = std::sqrt(ex * ex + ey * ey);
    if (len < 0.01f) return;
    ex *= w / len;
    ey *= w / len;
    if (t0 <= 0) p.x -= ex, p.y -= ey;
    if (t1 >= 1) q.x += ex, q.y += ey;
    // CSprite2d::Draw2DPolygon: a fan of its corners 3, 4, 2, 1
    Call<0x7285B0>(p.x + ey, p.y - ex, q.x + ey, q.y - ex, p.x - ey, p.y + ex, q.x - ey, q.y + ex, &c);
}

void DrawPath(const RouteSlot& r, drive::RoadPoint origin, float w) {
    if (r.nodes.size() < 2) return;
    auto match = drive::MatchRoad(origin, r.nodes, 0, 16);
    size_t i = match.segment;
    for (CVector2D a = ToRadar(XY(match.point)); i + 1 < r.nodes.size(); ++i) {
        CVector2D b = ToRadar(XY(r.nodes[i + 1]));
        Band(a, b, w, r.colour);
        a = b;
    }
    for (i = 0; i + 1 < r.closed.size(); ++i) Band(ToRadar(XY(r.closed[i])), ToRadar(XY(r.closed[i + 1])), w, kClosedGrey);
}

} // namespace

void gps::Reset() {
    DropAll();
    g_partnerOn = false;
    for (auto& nodes : g_areasChecked) nodes = nullptr; // another game's areas may load at the same address
}

void gps::Process(bool ready, bool enabled, game::CRGBA localColour) {
    if (!g_networkRead.valid() && !g_networkRefused) Network(); // read long before the first route
    CPlayerPed* me = ready ? FindPlayerPed(0) : nullptr;
    CVehicle* car = me ? me->VehicleIfIn() : nullptr;
    int type = car ? car->VehicleSubClass() : -1;
    CVector from = car ? car->GetPosition() : CVector{};
    CVector2D here{from.x, from.y};
    // in a car, a quad, a bike or a bicycle (no boat, plane, helicopter or train), at its wheel or beside the driver
    // (28.10: the passenger looked for the route too), outside, out of a cutscene (CCutsceneMgr::ms_running)
    bool canRoute = enabled && car &&
                    ((type >= 0 && type <= VEHICLE_TYPE_QUAD) || type == VEHICLE_TYPE_BIKE || type == VEHICLE_TYPE_BMX) &&
                    !me->AreaCode() && !Ref<int32_t>(0xB72914) && !Ref<uint8_t>(0xB5F851) && PathsInPlace();
    if (!canRoute) {
        DropAll();
        return;
    }

    TargetChoice quest = ReadQuestTarget(here);
    TargetChoice wp = ReadWaypointTarget(localColour);
    bool hasQuest = quest.active && Dist(here, quest.pos) >= kArrivalRadius;
    bool hasWp = wp.active && (Dist(here, wp.pos) >= kArrivalRadius || gps::WaypointOnOtherLevel(from, wp.pos));
    if (!hasQuest && !hasWp) {
        DropAll();
        return;
    }

    bool cleared = false;
    if (!hasQuest && g_quest.on) g_quest.Clear(), cleared = true;
    if (!hasWp && g_waypoint.on) g_waypoint.Clear(), cleared = true;

    uint64_t now = NowMs();
    if (now - g_radarMs > 1000) return; // the radar's map is not drawn (the HUD is off, a scene): nothing to show

    CVector2D activeTargets[2];
    size_t activeCount = 0;
    if (hasQuest) activeTargets[activeCount++] = quest.pos;
    if (hasWp) activeTargets[activeCount++] = wp.pos;
    if (cleared) Request(from, activeTargets, activeCount);

    drive::RoadPoint position{from.x, from.y, from.z};
    SlotKind slot =
        PickSearchSlot(g_quest, hasQuest, quest.pos, quest.colour, g_waypoint, hasWp, wp.pos, wp.colour, position, now);
    if (slot == SlotKind::None) return;

    RouteSlot& r = slot == SlotKind::Quest ? g_quest : g_waypoint;
    const TargetChoice& target = slot == SlotKind::Quest ? quest : wp;
    if (!SameColour(r.logged, target.colour))
        r.logged = target.colour, LOGI("GPS (%s): the route to %.0f, %.0f in %02X%02X%02X", r.name, target.pos.x,
                                       target.pos.y, target.colour.r, target.colour.g, target.colour.b);
    bool sameTarget = r.on && r.nodes.size() >= 2 && Dist(r.target, target.pos) <= kTargetMoveThreshold;
    r.searchMs = now;
    r.on = true;
    r.colour = target.colour;
    Request(from, activeTargets, activeCount);
    if (!Search(r, slot == SlotKind::Quest ? g_questGoal : g_waypointGoal, from, car->GetHeading(), target.pos,
                sameTarget)) {
        if (!sameTarget) r.searchMs = 0;
        if (r.nodes.empty()) r.target = target.pos; // else the target of the route still shown
        return;
    }
    r.target = target.pos;
    r.offAtSearch = r.nodes.size() >= 2 ? drive::MatchRoad(position, r.nodes, 0, 16).distance : 0.f;
}

#ifdef COOP_CLIENT
namespace {
class Gps final : public Module {
  public:
    Gps() { core::RegisterModule(this); }
    const char* Name() const override { return "Gps"; }
    void OnGameShutdown() override { gps::Reset(); }
    void OnPostProcess() override {
        gps::Process(core::IsPlayerReady(), Cfg().gps,
                     MarkColourChosen(Cfg().markColour) ? MarkRgba(Cfg().markColour) : kRed);
    }
} g_gps;
} // namespace
#endif

void gps::DrawRoute(const game::CVector2D* remote, const game::CRGBA* remoteColour) {
    using namespace game;
    g_partnerOn = remote != nullptr;
    if (g_partnerOn) g_partner = *remote;
    g_partnerColour = remoteColour ? *remoteColour : kRed;
    // where CRadar::DrawMap draws the radar's map: not the menu's (m_bDrawingMap), not the radar of blips only
    // (m_nRadarMode 1), not inside (CGame::currArea)
    if (Ref<uint8_t>(addr::MenuManager + 0x59) || Ref<int32_t>(addr::MenuManager + 0x24) == 1 || Ref<int32_t>(0xB72914))
        return;
    g_radarMs = NowMs();
    const CVector2D& radar = Ref<CVector2D>(0xBAA248);
    auto* player = FindPlayerPed(0);
    auto* car = player ? player->VehicleIfIn() : nullptr;
    if (!car) return;
    drive::RoadPoint origin{radar.x, radar.y, car->GetPosition().z};
    float w = ScreenHeight() / 448.0f * 1.2f;            // 5-6 pixels across at 1080p
    DrawPlan plan = PlanDraw(g_quest.nodes.size() >= 2, g_waypoint.nodes.size() >= 2, w);
    if (plan.drawQuest) {
        DrawPath(g_quest, origin, plan.questWidth);
        ++g_quest.drawnFrames;
    }
    if (plan.drawWaypoint) {
        DrawPath(g_waypoint, origin, plan.waypointWidth);
        ++g_waypoint.drawnFrames;
    }
    if (plan.drawQuest && plan.drawWaypoint) ++g_bothDrawnFrames;
}

gps::State gps::DebugState() {
    auto snap = [](const RouteSlot& r) {
        return gps::RouteState{r.on, r.nodes.size(), r.target, r.colour, r.drawnFrames, r.reach, r.closed.size()};
    };
    return gps::State{snap(g_quest), snap(g_waypoint), g_bothDrawnFrames};
}

std::vector<uint32_t> gps::DebugRouteAddrs(bool quest) {
    return quest ? g_quest.nodeAddrs : g_waypoint.nodeAddrs;
}

bool gps::WaypointOnOtherLevel(game::CVector from, game::CVector2D target) {
    if (!g_waypoint.on || g_waypoint.nodes.empty() || Dist(target, g_waypoint.target) > kTargetMoveThreshold)
        return false;
    auto end = g_waypoint.nodes.back();
    return Dist(XY(end), target) <= 10.f && std::fabs(end.z - from.z) > drive::kDeckTolerance;
}

uint32_t gps::CopyWaypointRoute(drive::RoadPoint* outPoints, uint32_t capacity, drive::RouteMeta* outMeta) {
    const bool ready = g_waypoint.on && g_waypoint.nodes.size() >= 2;
    if (outMeta) {
        outMeta->active = ready ? 1u : 0u;
        outMeta->targetX = g_waypoint.target.x;
        outMeta->targetY = g_waypoint.target.y;
        outMeta->reach = !ready ? -1.0f : g_waypoint.closed.empty() ? g_waypoint.reach : drive::kRoadClosed;
    }
    if (!ready || !outPoints || capacity == 0) return 0u;
    uint32_t count = static_cast<uint32_t>(std::min<size_t>(g_waypoint.nodes.size(), capacity));
    std::copy_n(g_waypoint.nodes.begin(), count, outPoints);
    return count;
}

static uint32_t CopyPlanned(const PlannedRoute& planned, drive::RoadPoint* outPoints, uint32_t capacity, float* outReach) {
    if (planned.positions.size() < 2) return 0u;
    if (outReach) *outReach = planned.closed.empty() ? planned.reach : drive::kRoadClosed;
    uint32_t count = static_cast<uint32_t>(std::min<size_t>(planned.positions.size(), capacity));
    std::copy_n(planned.positions.begin(), count, outPoints);
    return count;
}

uint32_t gps::PlanRoadRouteNow(float fromX, float fromY, float fromZ, float toX, float toY, drive::RoadPoint* outPoints,
                               uint32_t capacity, float* outReach) {
    if (outReach) *outReach = -1.0f;
    if (!PathsInPlace() || !outPoints || capacity == 0) return 0u;

    CVector from{fromX, fromY, fromZ};
    CVector2D target{toX, toY};
    PlannedRoute planned;
    // The callers drive the car the player sits in; the API does not pass its heading.
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* car = me ? me->VehicleIfIn() : nullptr;
    if (car && (car->GetPosition() - from).Length() < 10.f &&
        ReadRoute(g_driveGoal, g_driveSegment, from, car->GetHeading(), target, true, planned) == Lookup::Done)
        return CopyPlanned(planned, outPoints, capacity, outReach);
    Request(from, &target, 1);

    ThePathsGraph graph;
    return CopyPlanned(PlanRoadRoute(graph, from, target), outPoints, capacity, outReach);
}

int gps::FindNearestRoadPoint(float x, float y, float z, float* outX, float* outY, float* outZ, float* outHeadingRad) {
    if (!PathsInPlace()) return 0;

    ThePathsGraph graph;
    uint32_t addr = SelectStartRoadNode(graph, CVector{x, y, z});
    if (addr == kNoNode) return 0;

    RoadNodeInfo node{};
    if (!graph.GetNode(addr, node)) return 0;

    if (outX) *outX = node.pos.x;
    if (outY) *outY = node.pos.y;
    if (outZ) *outZ = node.pos.z;

    if (outHeadingRad) {
        float heading = 0.0f;
        bool foundLegal = false;
        RoadLink links[16];
        size_t nLinks = graph.GetLinks(node.addr, links, 16);
        for (size_t i = 0; i < nLinks; ++i) {
            RoadNodeInfo next{};
            if (!graph.GetNode(links[i].to, next)) continue;
            if (!IsValidRoadNode(next.addr & 0xFFFFu, next.flags)) continue;
            float dx = next.pos.x - node.pos.x;
            float dy = next.pos.y - node.pos.y;
            if (dx * dx + dy * dy > 1.0f) {
                float cand = std::atan2(-dx, dy);
                if (links[i].lanesForward > 0u) {
                    heading = cand;
                    foundLegal = true;
                    break;
                }
                if (!foundLegal) heading = cand;
            }
        }
        *outHeadingRad = heading;
    }
    return 1;
}

#ifdef COOP_CLIENT
namespace {

uint32_t __cdecl DriveApiCopyWaypointRoute(drive::RoadPoint* outPoints, uint32_t capacity, drive::RouteMeta* outMeta) {
    return gps::CopyWaypointRoute(outPoints, capacity, outMeta);
}

uint32_t __cdecl DriveApiPlanRoadRoute(float fromX, float fromY, float fromZ, float toX, float toY,
                                       drive::RoadPoint* outPoints, uint32_t capacity, float* outReach) {
    return gps::PlanRoadRouteNow(fromX, fromY, fromZ, toX, toY, outPoints, capacity, outReach);
}

int __cdecl DriveApiNearestRoadPoint(float x, float y, float z, float* outX, float* outY, float* outZ,
                                     float* outHeadingRad) {
    return gps::FindNearestRoadPoint(x, y, z, outX, outY, outZ, outHeadingRad);
}

int __cdecl DriveApiSetControlOverride(int32_t vehHandle, const drive::ControlOverride* ctrl) {
    return SetDriveControlOverride(vehHandle, ctrl);
}

int __cdecl DriveApiSetPlayerControl(int32_t vehHandle, const drive::ControlOverride* ctrl) {
    return SetDriveControlOverride(vehHandle, ctrl, true);
}

void __cdecl DriveApiClearControlOverride(int32_t vehHandle) { ClearDriveControlOverride(vehHandle); }

const drive::Api g_driveApi = {
    sizeof(drive::Api),
    drive::Version,
    sizeof(drive::RoadPoint),
    &DriveApiCopyWaypointRoute,
    &DriveApiPlanRoadRoute,
    &DriveApiNearestRoadPoint,
    &DriveApiSetControlOverride,
    &DriveApiClearControlOverride,
};

const drive::Api g_playerDriveApi = [] {
    auto api = g_driveApi;
    api.setControlOverride = &DriveApiSetPlayerControl;
    return api;
}();

}  // namespace

}  // namespace coop

extern "C" __declspec(dllexport) const drive::Api* __cdecl CoopGetVehicleDriveApiV1(uint32_t size, uint32_t version) {
    if (size != sizeof(drive::Api) || version != drive::Version) return nullptr;
    return &coop::g_driveApi;
}

extern "C" __declspec(dllexport) const drive::Api* __cdecl CoopGetPlayerDriveApiV1(uint32_t size, uint32_t version) {
    if (size != sizeof(drive::Api) || version != drive::Version) return nullptr;
    return &coop::g_playerDriveApi;
}
#else
}  // namespace coop
#endif
