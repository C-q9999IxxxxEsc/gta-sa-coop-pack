// The road routes on the radar in a car, as GTA V and the SA GPS mods draw them: red to the player's own waypoint (or to
// the other player's when there is none), in the colour of the player who set it when it chose one for its mark (10.11),
// and yellow to the mission's destination. Both routes coexist when both targets are active so placing a map waypoint does
// not override an active quest route. The game's car path finder (CPathFind::DoPathSearch) finds them about once a second;
// Waypoints' hook of CRadar::DrawBlips draws them first, under the blips.
#include "features/waypoint/Gps.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "features/waypoint/GpsLogic.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"

namespace coop {

namespace {
using namespace game;
using namespace gps::logic;

constexpr uintptr_t kPaths = 0x96F050;    // ThePaths
constexpr uint32_t kNoNode = 0xFFFFFFFF;  // CNodeAddress: the area in the low word, the node in the high one
constexpr int kMaxNodes = 1000;

RouteSlot g_quest{"quest"}, g_waypoint{"waypoint"};
uint32_t g_found[kMaxNodes];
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

uint8_t* AreaNodes(uint32_t area) { return Ref<uint8_t*>(kPaths + 0x804 + area * 4); }  // CPathFind::m_pPathNodes
// a node of a loaded area (CPathNode, 0x1C bytes), or null
const uint8_t* Node(uint32_t a) {
    uint32_t area = a & 0xFFFF, id = a >> 16;
    if (area >= 72 || !AreaNodes(area) || id >= Ref<uint32_t>(kPaths + 0xFA4 + area * 4)) return nullptr;  // m_anNumNodes
    return AreaNodes(area) + id * 0x1C;
}
CVector2D NodePos(const uint8_t* n) { return {Field<int16_t>(n, 0x08) / 8.0f, Field<int16_t>(n, 0x0A) / 8.0f}; }

// The car node of the player's road network (flood fill) nearest to p on the map. A waypoint has no height (0), and the
// game's own pick weighs the height three times: on a hill it would take a road below.
uint32_t Nearest(CVector2D p, uint8_t fill) {
    uint32_t best = kNoNode;
    float bestD = 1e30f;
    for (uint32_t area = 0; area < 64; ++area) {
        const uint8_t* nodes = AreaNodes(area);
        uint32_t n = nodes ? Ref<uint32_t>(kPaths + 0x10C4 + area * 4) : 0;  // m_anNumVehicleNodes: they come first
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t* node = nodes + i * 0x1C;
            if (node[0x17] != fill || (node[0x18] & 0x80)) continue;  // m_nFloodFill, m_bWaterNode
            CVector2D q = NodePos(node);
            float d = (q.x - p.x) * (q.x - p.x) + (q.y - p.y) * (q.y - p.y);
            if (d < bestD) bestD = d, best = area | i << 16;
        }
    }
    return best;
}

// The route from the car to the target, else to a point halfway there, a quarter of the way...: the game's search gives
// up past 4950 nodes (aNodesToBeCleared), a long way through a city. A target in areas not loaded yet gives the route
// to the nearest loaded road, and the next search goes on from there.
void Search(RouteSlot& r, const CVector& from, CVector2D to) {
    r.nodes.clear();
    uint32_t start = kNoNode, last = kNoNode;
    // CPathFind::FindNodeClosestToCoors(car nodes, any distance): the height helps here (a bridge over a road)
    CallMethod<0x44F460>((void*)kPaths, &start, from.x, from.y, from.z, 0, 999999.0f, 0, 0, 0, 0, 0);
    const uint8_t* s = Node(start);
    float reach = -1.0f;
    for (float t = 1.0f; s && t > 0.1f && reach < 0; t *= 0.5f) {
        CVector2D p{from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t};
        uint32_t end = Nearest(p, s[0x17]);
        if (end == kNoNode || end == start) break;
        if (end == last) continue;
        last = end;
        int16_t count = 0;
        float distance = 0.0f;
        // CPathFind::DoPathSearch(car nodes, origin and its node, target, out nodes, out count, room, out distance, max
        // distance, the target's node, max depth, keep to the lane, a node to avoid, water links, boats)
        CallMethod<0x4515D0>((void*)kPaths, 0, from.x, from.y, from.z, start, p.x, p.y, 0.0f, g_found, &count, kMaxNodes,
                             &distance, 999999.0f, &end, 999999.0f, 0, kNoNode, 0, 0);
        for (int i = 0; i < count && i < kMaxNodes; ++i) {
            const uint8_t* n = Node(g_found[i]);
            if (!n) break;
            r.nodes.push_back(NodePos(n));
        }
        if (r.nodes.size() >= 2) reach = t;
        else r.nodes.clear();
    }
    if (reach != r.reach) {
        if (reach < 0) LOGD("GPS (%s): no route to %.0f, %.0f", r.name, to.x, to.y);
        else LOGD("GPS (%s): %u nodes, %.0f%% of the way to %.0f, %.0f", r.name, (unsigned)r.nodes.size(), reach * 100.0f, to.x, to.y);
        r.reach = reach;
    }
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
    if (count == 0) {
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

TargetChoice ReadWaypointTarget() {
    int h = Ref<int32_t>(addr::MenuManager + 0x2C);  // FrontEndMenuManager.m_nTargetBlipIndex
    uint32_t i = h & 0xFFFF;
    uintptr_t t = 0xBA86F0 + i * 0x28;  // CRadar::ms_RadarTrace[175]
    bool localOn = h && i < 175 && (Ref<uint8_t>(t + 0x25) & 2) && Ref<uint16_t>(t + 0x14) == (uint16_t)(h >> 16);
    CVector2D localPos = localOn ? CVector2D{Ref<float>(t + 0x08), Ref<float>(t + 0x0C)} : CVector2D{};
    CRGBA localColour = localOn && MarkColourChosen(Cfg().markColour) ? MarkRgba(Cfg().markColour) : kRed;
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

void DrawPath(const RouteSlot& r, const CVector2D& origin, float w) {
    if (r.nodes.size() < 2) return;
    CVector2D at;
    size_t i = Beside(r.nodes, origin, at);
    for (CVector2D a = ToRadar(at); i + 1 < r.nodes.size(); ++i) {
        CVector2D b = ToRadar(r.nodes[i + 1]);
        Band(a, b, w, r.colour);
        a = b;
    }
}

class Gps : public Module {
public:
    const char* Name() const override { return "Gps"; }

    void OnGameShutdown() override {
        DropAll();
        g_partnerOn = false;
    }

    void OnPostProcess() override {
        CPlayerPed* me = core::IsPlayerReady() ? FindPlayerPed(0) : nullptr;
        CVehicle* car = me ? me->VehicleIfIn() : nullptr;
        int type = car ? car->VehicleSubClass() : -1;
        CVector from = car ? car->GetPosition() : CVector{};
        CVector2D here{from.x, from.y};
        // in a car, a quad, a bike or a bicycle (no boat, plane, helicopter or train), at its wheel or beside the driver
        // (28.10: the passenger looked for the route too), outside, out of a cutscene (CCutsceneMgr::ms_running)
        bool canRoute = Cfg().gps && car && ((type >= 0 && type <= VEHICLE_TYPE_QUAD) || car->IsBike()) && !me->AreaCode() &&
                        !Ref<int32_t>(0xB72914) && !Ref<uint8_t>(0xB5F851) && PathsInPlace();
        if (!canRoute) {
            DropAll();
            return;
        }

        TargetChoice quest = ReadQuestTarget(here);
        TargetChoice wp = ReadWaypointTarget();
        bool hasQuest = quest.active && Dist(here, quest.pos) >= kArrivalRadius;
        bool hasWp = wp.active && Dist(here, wp.pos) >= kArrivalRadius;
        if (!hasQuest && !hasWp) {
            DropAll();
            return;
        }

        bool cleared = false;
        if (!hasQuest && g_quest.on) g_quest.Clear(), cleared = true;
        if (!hasWp && g_waypoint.on) g_waypoint.Clear(), cleared = true;

        uint64_t now = NowMs();
        if (now - g_radarMs > 1000) return;  // the radar's map is not drawn (the HUD is off, a scene): nothing to show

        CVector2D activeTargets[2];
        size_t activeCount = 0;
        if (hasQuest) activeTargets[activeCount++] = quest.pos;
        if (hasWp) activeTargets[activeCount++] = wp.pos;
        if (cleared) Request(from, activeTargets, activeCount);

        SlotKind slot =
            PickSearchSlot(g_quest, hasQuest, quest.pos, quest.colour, g_waypoint, hasWp, wp.pos, wp.colour, here, now);
        if (slot == SlotKind::None) return;

        RouteSlot& r = slot == SlotKind::Quest ? g_quest : g_waypoint;
        const TargetChoice& target = slot == SlotKind::Quest ? quest : wp;
        if (!SameColour(r.logged, target.colour))
            r.logged = target.colour,
            LOGI("GPS (%s): the route to %.0f, %.0f in %02X%02X%02X", r.name, target.pos.x, target.pos.y, target.colour.r,
                 target.colour.g, target.colour.b);
        r.searchMs = now;
        r.target = target.pos;
        r.on = true;
        r.colour = target.colour;
        Request(from, activeTargets, activeCount);
        Search(r, from, target.pos);
        r.offAtSearch = r.nodes.size() >= 2 ? OffRoute(r.nodes, here) : 0.0f;
    }

    static Gps& Instance() {
        static Gps m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&Gps::Instance()); }
} g_reg;
}  // namespace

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
    const CVector2D& origin = Ref<CVector2D>(0xBAA248);  // CRadar::vec2DRadarOrigin: the player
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
        return gps::RouteState{r.on, r.nodes.size(), r.target, r.colour, r.drawnFrames};
    };
    return gps::State{snap(g_quest), snap(g_waypoint), g_bothDrawnFrames};
}

}  // namespace coop
