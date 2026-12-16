#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>

#include "GpsLogic.h"
#include "NativeCases.h"

using namespace coop::gps::logic;
using game::CRGBA;
using game::CVector2D;

namespace {

int MakeHandle(int idx, uint16_t counter) { return (int)((uint32_t)counter << 16 | (uint32_t)(idx & 0xFFFF)); }

TraceSample MakeCoordTrace(int idx, uint16_t counter, CVector2D pos, uint8_t sprite = 0, uint8_t flags25 = 2,
                           uint8_t display = 3, uint8_t blipType = 4) {
    uint8_t bits26 = (uint8_t)(((blipType & 0xF) << 2) | (display & 3));
    return {idx, counter, flags25, bits26, sprite, pos};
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
    if (nodeCount == 1) slot.nodes.push_back(slot.target);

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
    CVector2D here{0.0f, 0.0f};
    CVector2D qPos{500.0f, 0.0f}, wPos{0.0f, 500.0f};
    quest.target = qPos;
    wp.target = wPos;
    quest.nodes = {here, qPos};
    wp.nodes = {here, wPos};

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
    p.Check("single-quest-exact-width", 1, int(onlyQ.drawQuest && !onlyQ.drawWaypoint && std::fabs(onlyQ.questWidth - base) < 0.001f));

    DrawPlan onlyW = PlanDraw(false, true, base);
    p.Check("single-wp-exact-width", 1, int(!onlyW.drawQuest && onlyW.drawWaypoint && std::fabs(onlyW.waypointWidth - base) < 0.001f));

    DrawPlan none = PlanDraw(false, false, base);
    p.Check("none-draws-nothing", 1, int(!none.drawQuest && !none.drawWaypoint));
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
            MakeCoordTrace(1, 1, {50, 0}, /*sprite=*/41),                     // map waypoint sprite
            MakeCoordTrace(2, 1, {60, 0}, /*sprite=*/0, /*flags25=*/6),       // short-range
            MakeCoordTrace(3, 1, {70, 0}, /*sprite=*/0, /*flags25=*/2, 1),    // marker only (not radar)
            MakeCoordTrace(4, 1, {80, 0}, /*sprite=*/0, /*flags25=*/2, 3, 1), // BLIP_CAR (not BLIP_COORD)
            MakeCoordTrace(5, 1, {90, 0}, /*sprite=*/0, /*flags25=*/0),       // not in use
            MakeCoordTrace(6, 1, {250, 0}, /*sprite=*/0),                     // valid quest blip (farther)
            MakeCoordTrace(7, 1, {150, 0}, /*sprite=*/0),                     // valid quest blip (nearest)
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
        assert(IsRouteUrgent(s, {510.0f, 0.0f}, kRed, {100.0f, 10.0f}));      // target moved > 5m
        assert(IsRouteUrgent(s, {500.0f, 0.0f}, kYellow, {100.0f, 10.0f}));   // colour changed
        assert(IsRouteUrgent(s, {500.0f, 0.0f}, kRed, {100.0f, 50.0f}));      // drifted off route > 40m
        s.nodes.clear();
        assert(IsRouteUrgent(s, {500.0f, 0.0f}, kRed, {100.0f, 0.0f}));       // empty nodes retry
    }

    cases.Generate("property-quest-excludes-waypoint-blip", PropertyQuestExcludesWaypointBlip);
    cases.Generate("property-empty-route-retry", PropertyEmptyRouteRetry);
    cases.Generate("property-script-request-protection", PropertyScriptRequestProtection);
    cases.Generate("property-union-request-rect", PropertyUnionRequestRect);
    cases.Generate("property-scheduler-fairness", PropertySchedulerFairness);
    cases.Generate("property-dual-draw-plan", PropertyDualDrawPlan);

    return cases.Result();
}
