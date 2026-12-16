#include "features/waypoint/GpsLogic.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace coop::gps::logic {

float Dist(game::CVector2D a, game::CVector2D b) { return std::hypot(a.x - b.x, a.y - b.y); }

bool SameColour(const game::CRGBA& a, const game::CRGBA& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

size_t Beside(const std::vector<game::CVector2D>& nodes, game::CVector2D p, game::CVector2D& at) {
    for (size_t i = 0;; ++i) {
        const game::CVector2D &a = nodes[i], &b = nodes[i + 1];
        float dx = b.x - a.x, dy = b.y - a.y, l = dx * dx + dy * dy;
        float t = l > 0.0f ? ((p.x - a.x) * dx + (p.y - a.y) * dy) / l : 1.0f;
        if (t < 1.0f || i + 2 >= nodes.size() || i >= 32) {
            t = std::clamp(t, 0.0f, 1.0f);
            at = {a.x + dx * t, a.y + dy * t};
            return i;
        }
    }
}

float OffRoute(const std::vector<game::CVector2D>& nodes, game::CVector2D p) {
    if (nodes.size() < 2) return 0.0f;
    game::CVector2D at;
    Beside(nodes, p, at);
    return Dist(p, at);
}

TargetChoice SelectWaypointTarget(bool localActive, game::CVector2D localPos, const game::CRGBA& localColour,
                                  bool partnerActive, game::CVector2D partnerPos, const game::CRGBA& partnerColour) {
    if (localActive) return {true, localPos, localColour};
    if (partnerActive) return {true, partnerPos, partnerColour};
    return {};
}

TargetChoice SelectQuestTarget(const TraceSample* traces, size_t count, int targetBlipHandle, game::CVector2D from) {
    TargetChoice out{};
    float best = 1e30f;
    for (size_t i = 0; i < count; ++i) {
        const TraceSample& t = traces[i];
        if (targetBlipHandle && (targetBlipHandle & 0xFFFF) == t.index &&
            t.counter == (uint16_t)(targetBlipHandle >> 16))
            continue;
        // tracked (in use) and not short-range, coordinate blip (type 4) shown on radar (display 2 or 3), no sprite
        if ((t.flags25 & 6) != 2 || ((t.bits26 >> 2) & 0xF) != 4 || !(t.bits26 & 2) || t.sprite != 0) continue;
        float d = Dist(t.worldPos, from);
        if (d < best) {
            best = d;
            out = {true, t.worldPos, kYellow};
        }
    }
    return out;
}

bool IsRouteUrgent(const RouteSlot& slot, game::CVector2D to, const game::CRGBA& colour, game::CVector2D here) {
    if (!slot.on || slot.nodes.size() < 2) return true;
    if (Dist(to, slot.target) > kTargetMoveThreshold || !SameColour(slot.colour, colour)) return true;
    return OffRoute(slot.nodes, here) > slot.offAtSearch + kOffRouteMargin;
}

bool ShouldSearchNow(const RouteSlot& slot, game::CVector2D to, const game::CRGBA& colour, game::CVector2D here,
                     uint64_t nowMs) {
    bool urgent = IsRouteUrgent(slot, to, colour, here);
    if (urgent && slot.searchMs == 0) return true;
    uint64_t interval = urgent ? kUrgentIntervalMs : kNormalIntervalMs;
    return nowMs >= slot.searchMs && (nowMs - slot.searchMs) >= interval;
}

SlotKind PickSearchSlot(const RouteSlot& quest, bool hasQuest, game::CVector2D questPos, const game::CRGBA& questColour,
                        const RouteSlot& waypoint, bool hasWp, game::CVector2D wpPos, const game::CRGBA& wpColour,
                        game::CVector2D here, uint64_t nowMs) {
    bool qDue = hasQuest && ShouldSearchNow(quest, questPos, questColour, here, nowMs);
    bool wDue = hasWp && ShouldSearchNow(waypoint, wpPos, wpColour, here, nowMs);
    if (!qDue && !wDue) return SlotKind::None;
    if (qDue && !wDue) return SlotKind::Quest;
    if (wDue && !qDue) return SlotKind::Waypoint;
    return waypoint.searchMs <= quest.searchMs ? SlotKind::Waypoint : SlotKind::Quest;
}

RequestRect ComputeRequestRect(game::CVector2D from, const game::CVector2D* targets, size_t count) {
    float minX = from.x, maxX = from.x, minY = from.y, maxY = from.y;
    for (size_t i = 0; i < count; ++i) {
        minX = std::min(minX, targets[i].x);
        maxX = std::max(maxX, targets[i].x);
        minY = std::min(minY, targets[i].y);
        maxY = std::max(maxY, targets[i].y);
    }
    return {
        std::max(minX, from.x - kAhead) - kMargin,
        std::min(maxX, from.x + kAhead) + kMargin,
        std::max(minY, from.y - kAhead) - kMargin,
        std::min(maxY, from.y + kAhead) + kMargin,
    };
}

bool RectEqual(const RequestRect& a, const RequestRect& b) {
    return std::memcmp(&a, &b, sizeof(RequestRect)) == 0;
}

bool RectMoved(const RequestRect& a, const RequestRect& b, float eps) {
    return std::fabs(a.minX - b.minX) >= eps || std::fabs(a.maxX - b.maxX) >= eps ||
           std::fabs(a.minY - b.minY) >= eps || std::fabs(a.maxY - b.maxY) >= eps;
}

bool CanModifyNodeRequest(bool enginePending, bool ourRequested, const RequestRect& engineRect,
                          const RequestRect& ourRect) {
    if (!enginePending) return true;
    return ourRequested && RectEqual(engineRect, ourRect);
}

DrawPlan PlanDraw(bool hasQuestNodes, bool hasWpNodes, float baseWidth) {
    if (hasQuestNodes && hasWpNodes) return {true, true, baseWidth * 1.2f, baseWidth * 0.75f};
    if (hasQuestNodes) return {true, false, baseWidth, 0.0f};
    if (hasWpNodes) return {false, true, 0.0f, baseWidth};
    return {};
}

}  // namespace coop::gps::logic
