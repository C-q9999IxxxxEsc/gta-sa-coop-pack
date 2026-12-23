#pragma once
// Pure GPS route selection, scheduling, path-node filtering, A* road routing,
// waypoint arrival auto-clear, node-request and draw planning logic (no GTA memory reads).
#include <cstddef>
#include <cstdint>
#include <vector>

#include "shared/game/Types.h"
#include "shared/api/RoadGeometry.h"

namespace coop::gps::logic {

constexpr game::CRGBA kRed{225, 45, 45, 255};
constexpr game::CRGBA kYellow{240, 200, 40, 255};
constexpr game::CRGBA kClosedGrey{190, 190, 190, 255};
constexpr float kArrivalRadius = 30.0f;
constexpr float kDrivingArrivalRadius = 30.0f;
constexpr float kOnFootArrivalRadius = 15.0f;
constexpr float kRearmMargin = 10.0f;
constexpr float kImmediatePinRadius = 10.0f;
constexpr float kNearbyMoveMin = 8.0f;
constexpr uint64_t kArrivalGraceMs = 500u;
constexpr float kAhead = 1500.0f;
constexpr float kMargin = 200.0f;
constexpr float kTargetMoveThreshold = 5.0f;
constexpr float kKeepWhilePending = 100.0f;  // a moving target's last route is still nearly right
constexpr float kOffRouteMargin = 40.0f;
constexpr uint64_t kUrgentIntervalMs = 250u;
constexpr uint64_t kNormalIntervalMs = 1000u;

constexpr uint32_t kNoNode = 0xFFFFFFFFu;  // CNodeAddress: low 16 bits area, high 16 bits node id
constexpr size_t kMaxRouteNodes = 1000u;
constexpr size_t kMaxSearchExpansions = 6000u;
constexpr float kExactGoalSnapLimit = 250.0f;

// Verified against GTA SA 1.0 US (gta_sa.exe 0x44F2C0, 0x44F9C5, 0x4514C8, 0x4515D0, 0x451D30)
// and gta3.img nodes0..63.dat. CPathNode +0x18..+0x1B (uint32_t m_nFlags).
namespace node_flags {
constexpr uint32_t kNumLinksMask = 0x0000000Fu;   // +0x18 bits 0..3: connected link count (0..15)
constexpr uint32_t kDeadEnd = 0x00000010u;        // +0x18 bit 4: dead-end spur / off-road stub
constexpr uint32_t kSwitchedOff = 0x00000020u;    // +0x18 bit 5: no ambient traffic (alleys, cul-de-sacs, dirt tracks)
constexpr uint32_t kWaterNode = 0x00000080u;      // +0x18 bit 7: boat water path
// FindNthNodeClosestToCoors clears this scratch bit, then sets it on each
// nearest result so the next lookup skips it (1.0 US 44F926, 44F992–44F9D7).
// It can remain set on the roads immediately around a stationary player.
constexpr uint32_t kSearchMark = 0x00000200u;
constexpr uint32_t kRoadBlock = 0x00000400u;      // +0x19 bit 2: runtime roadblock / dont-wander
constexpr uint32_t kTrafficLevelShift = 12u;      // +0x19 bits 4..5: 0=non-road, 1=street, 2=highway
constexpr uint32_t kTrafficLevelMask = 0x3u;
constexpr uint32_t kTrafficLevelHighway = 2u;
constexpr uint32_t kBehaviourShift = 20u;         // +0x1A bits 4..7: 0=normal, 2=parking spot
constexpr uint32_t kBehaviourMask = 0xFu;
constexpr uint32_t kBehaviourParking = 2u;
constexpr uint8_t kMainRoadFloodFill = 1u;
constexpr uint32_t kExteriorAreaCount = 64u;
}  // namespace node_flags

struct TraceSample {
    int index = 0;
    uint16_t counter = 0;
    uint8_t flags25 = 0;   // tRadarTrace +0x25: bit 1 in-use, bit 2 short-range
    uint8_t bits26 = 0;    // tRadarTrace +0x26: bits 0..1 display, bits 2..5 blip type
    uint8_t sprite = 0;    // tRadarTrace +0x24: RADAR_SPRITE_* (0 = plain blip)
    game::CVector2D worldPos{};  // already mapped through m_pEntryExit when bound to an interior
};

struct TargetChoice {
    bool active = false;
    game::CVector2D pos{};
    game::CRGBA colour{};
};

struct RequestRect {
    float minX = 0.0f;
    float maxX = 0.0f;
    float minY = 0.0f;
    float maxY = 0.0f;
};

struct RouteSlot {
    const char* name = "";
    std::vector<drive::RoadPoint> nodes;  // nodes from the player's end
    std::vector<uint32_t> nodeAddrs;     // corresponding CNodeAddress values in ThePaths
    std::vector<drive::RoadPoint> closed;  // from the end of `nodes` on, behind a closed road; mostly empty
    game::CVector2D target{};
    game::CRGBA colour{};
    game::CRGBA logged{0, 0, 0, 0};      // logged once per colour change, not every car
    bool on = false;
    float offAtSearch = 0.0f;            // player's distance from the route when found
    float reach = -1.0f;                 // share of the way the last route went (-1: none)
    uint64_t searchMs = 0;
    uint32_t drawnFrames = 0;
    int segment = -1;                    // of the whole-map network, where the route starts (RoadTable.h)

    void Clear() {
        on = false;
        nodes.clear();
        nodeAddrs.clear();
        closed.clear();
        offAtSearch = 0.0f;
        reach = -1.0f;
        segment = -1;
    }
};

enum class SlotKind : uint8_t {
    None = 0,
    Quest = 1,
    Waypoint = 2,
};

struct DrawPlan {
    bool drawQuest = false;
    bool drawWaypoint = false;
    float questWidth = 0.0f;
    float waypointWidth = 0.0f;
};

// Local custom map waypoint arrival tracker (never fed remote partner waypoints).
struct ArrivalTracker {
    bool tracking = false;
    int handle = 0;
    game::CVector2D wpPos{};
    bool hasUnpaused = false;
    uint64_t unpausedMs = 0;
    game::CVector2D anchorPos{};
    float startDist = 0.0f;
    bool armed = false;

    void Reset() { *this = {}; }
};

struct ArrivalInput {
    bool hasLocalWaypoint = false;
    int localBlipHandle = 0;
    game::CVector2D wpPos{};
    game::CVector2D playerPos{};
    bool inVehicle = false;
    bool menuActive = false;
    bool inCutscene = false;
    bool inInterior = false;
    uint64_t nowMs = 0;
    bool otherLevel = false;
};

struct RoadNodeInfo {
    uint32_t addr = kNoNode;
    game::CVector pos{};
    uint8_t floodFill = 0;
    uint32_t flags = 0;
};

struct RoadLink {
    uint32_t to = kNoNode;
    uint8_t length = 1;
    uint8_t lanesForward = 1;   // legal lanes from current node -> to (0 = wrong-way on one-way road)
    uint8_t lanesOpposite = 1;  // oncoming lanes from to -> current node (0 = one-way road)
    uint8_t medianWidth = 0;    // CCarPathLink +0x0A width byte (used in OneWayLaneOffset at 0x44DB46)
};

struct IRoadGraph {
    virtual ~IRoadGraph() = default;
    virtual bool GetNode(uint32_t addr, RoadNodeInfo& out) const = 0;
    virtual size_t GetLinks(uint32_t addr, RoadLink* out, size_t cap) const = 0;
    virtual void ForEachLoadedNode(void (*cb)(const RoadNodeInfo& node, void* ctx), void* ctx) const = 0;
};

struct PlannedRoute {
    std::vector<uint32_t> nodeAddrs;
    std::vector<drive::RoadPoint> positions;
    // The rest of the way when a closed road ends `positions`, from that end on. The end is no node: kNoNode.
    std::vector<drive::RoadPoint> closed;
    float reach = -1.0f;
    bool exactTarget = false;
};

float Dist(game::CVector2D a, game::CVector2D b);
bool SameColour(const game::CRGBA& a, const game::CRGBA& b);

inline game::CVector2D XY(drive::RoadPoint p) { return {p.x, p.y}; }
// Drops the nodes passed. False when the car left the route, or the route came from the whole-map table: its roads may
// not be the loaded ones that are searched instead now.
bool TrimOnRoute(RouteSlot& slot, drive::RoadPoint here);
// Whether the slot's route is shown until the one to `to` is ready.
bool KeepWhilePending(const RouteSlot& slot, game::CVector2D to);

TargetChoice SelectWaypointTarget(bool localActive, game::CVector2D localPos, const game::CRGBA& localColour,
                                  bool partnerActive, game::CVector2D partnerPos, const game::CRGBA& partnerColour);
TargetChoice SelectQuestTarget(const TraceSample* traces, size_t count, int targetBlipHandle, game::CVector2D from);

bool IsRouteUrgent(const RouteSlot& slot, game::CVector2D to, const game::CRGBA& colour, drive::RoadPoint here);
bool ShouldSearchNow(const RouteSlot& slot, game::CVector2D to, const game::CRGBA& colour, drive::RoadPoint here,
                     uint64_t nowMs);
SlotKind PickSearchSlot(const RouteSlot& quest, bool hasQuest, game::CVector2D questPos, const game::CRGBA& questColour,
                        const RouteSlot& waypoint, bool hasWp, game::CVector2D wpPos, const game::CRGBA& wpColour,
                        drive::RoadPoint here, uint64_t nowMs);

RequestRect ComputeRequestRect(game::CVector2D from, const game::CVector2D* targets, size_t count);
bool RectEqual(const RequestRect& a, const RequestRect& b);
bool RectMoved(const RequestRect& a, const RequestRect& b, float eps = 1.0f);
bool CanModifyNodeRequest(bool enginePending, bool ourRequested, const RequestRect& engineRect,
                          const RequestRect& ourRect);

DrawPlan PlanDraw(bool hasQuestNodes, bool hasWpNodes, float baseWidth);

// Returns true when the player's own local map waypoint should be auto-cleared on arrival.
bool StepWaypointArrival(ArrivalTracker& tracker, const ArrivalInput& in);

// CPathNode flag filters and A* road routing over loaded vehicle nodes.
bool IsParkingNode(uint32_t flags);
bool IsDeadEndNode(uint32_t flags);
bool IsSwitchedOffNode(uint32_t flags);
bool IsValidRoadNode(uint32_t area, uint32_t flags);
bool IsPreferredRoadNode(uint32_t area, uint32_t flags);
float RoadEdgeCostMultiplier(uint32_t toFlags);
float RoadLinkCostMultiplier(uint32_t toFlags, const RoadLink& link);
float ComputeRoadLaneOffset(uint8_t lanesForward, uint8_t lanesOpposite, uint8_t medianWidth);

uint32_t SelectStartRoadNode(const IRoadGraph& graph, const game::CVector& from);
uint32_t SelectTargetRoadNode(const IRoadGraph& graph, game::CVector2D to, uint8_t floodFill, float* outDist = nullptr);
PlannedRoute PlanRoadRoute(const IRoadGraph& graph, const game::CVector& from, game::CVector2D to,
                           size_t maxExpansions = kMaxSearchExpansions);

}  // namespace coop::gps::logic
