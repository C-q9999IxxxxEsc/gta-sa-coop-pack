#pragma once
// Pure GPS route selection, scheduling, path-node request and draw planning logic (no GTA memory reads).
#include <cstddef>
#include <cstdint>
#include <vector>

#include "shared/game/Types.h"

namespace coop::gps::logic {

constexpr game::CRGBA kRed{225, 45, 45, 255};
constexpr game::CRGBA kYellow{240, 200, 40, 255};
constexpr float kArrivalRadius = 30.0f;
constexpr float kAhead = 1500.0f;
constexpr float kMargin = 200.0f;
constexpr float kTargetMoveThreshold = 5.0f;
constexpr float kOffRouteMargin = 40.0f;
constexpr uint64_t kUrgentIntervalMs = 250u;
constexpr uint64_t kNormalIntervalMs = 1000u;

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
    std::vector<game::CVector2D> nodes;  // nodes from the player's end
    game::CVector2D target{};
    game::CRGBA colour{};
    game::CRGBA logged{0, 0, 0, 0};      // logged once per colour change, not every car
    bool on = false;
    float offAtSearch = 0.0f;            // player's distance from the route when found
    float reach = -1.0f;                 // share of the way the last route went (-1: none)
    uint64_t searchMs = 0;
    uint32_t drawnFrames = 0;

    void Clear() {
        on = false;
        nodes.clear();
        offAtSearch = 0.0f;
        reach = -1.0f;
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

float Dist(game::CVector2D a, game::CVector2D b);
bool SameColour(const game::CRGBA& a, const game::CRGBA& b);

size_t Beside(const std::vector<game::CVector2D>& nodes, game::CVector2D p, game::CVector2D& at);
float OffRoute(const std::vector<game::CVector2D>& nodes, game::CVector2D p);

TargetChoice SelectWaypointTarget(bool localActive, game::CVector2D localPos, const game::CRGBA& localColour,
                                  bool partnerActive, game::CVector2D partnerPos, const game::CRGBA& partnerColour);
TargetChoice SelectQuestTarget(const TraceSample* traces, size_t count, int targetBlipHandle, game::CVector2D from);

bool IsRouteUrgent(const RouteSlot& slot, game::CVector2D to, const game::CRGBA& colour, game::CVector2D here);
bool ShouldSearchNow(const RouteSlot& slot, game::CVector2D to, const game::CRGBA& colour, game::CVector2D here,
                     uint64_t nowMs);
SlotKind PickSearchSlot(const RouteSlot& quest, bool hasQuest, game::CVector2D questPos, const game::CRGBA& questColour,
                        const RouteSlot& waypoint, bool hasWp, game::CVector2D wpPos, const game::CRGBA& wpColour,
                        game::CVector2D here, uint64_t nowMs);

RequestRect ComputeRequestRect(game::CVector2D from, const game::CVector2D* targets, size_t count);
bool RectEqual(const RequestRect& a, const RequestRect& b);
bool RectMoved(const RequestRect& a, const RequestRect& b, float eps = 1.0f);
bool CanModifyNodeRequest(bool enginePending, bool ourRequested, const RequestRect& engineRect,
                          const RequestRect& ourRect);

DrawPlan PlanDraw(bool hasQuestNodes, bool hasWpNodes, float baseWidth);

}  // namespace coop::gps::logic
