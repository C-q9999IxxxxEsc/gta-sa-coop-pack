#include <cmath>
#include <cstring>

#include "../../Scenario.h"
#include "entities/player/Players.h"
#include "features/waypoint/Gps.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop::test {
namespace {

constexpr uintptr_t kPaths = 0x96F050;
constexpr uintptr_t kRadarTraces = 0xBA86F0;

constexpr game::CVector2D kGrove{2490.0f, -1666.0f};
constexpr game::CVector2D kQuestFar{1944.0f, -1770.0f};      // Idlewood (~555 m west)
constexpr game::CVector2D kQuestNear{2498.0f, -1666.0f};     // ~8 m from Grove (< 30 m arrival)
constexpr game::CVector2D kWpFirst{2050.0f, -1180.0f};       // Glen Park (~655 m NW)
constexpr game::CVector2D kWpSecond{2740.0f, -1420.0f};      // East Beach (~350 m NE)
constexpr game::CVector2D kWpNear{2482.0f, -1666.0f};        // ~8 m from Grove (< 30 m arrival)
constexpr float kScriptRect[4] = {-1234.0f, -234.0f, 111.0f, 911.0f};

bool Near(game::CVector2D a, game::CVector2D b, float eps = 5.0f) {
    return std::hypot(a.x - b.x, a.y - b.y) <= eps;
}

bool BlipAlive(int handle) {
    int i = handle & 0xFFFF;
    if (!handle || i < 0 || i >= 175) return false;
    uintptr_t t = kRadarTraces + (uintptr_t)i * 0x28;
    return (game::Ref<uint8_t>(t + 0x25) & 2) && game::Ref<uint16_t>(t + 0x14) == (uint16_t)(handle >> 16);
}

void ClearMapWaypoint() {
    int& h = game::Ref<int32_t>(game::addr::MenuManager + 0x2C);
    if (h) {
        game::Call<0x587CE0>(h);
        h = 0;
    }
}

bool SetMapWaypoint(game::CVector2D p) {
    ClearMapWaypoint();
    int h = game::Call<0x583820, int>(4, p.x, p.y, 0.0f, 0u, 2, "");
    if (!h) return false;
    game::Call<0x583D70>(h, (uint16_t)41);
    game::Ref<int32_t>(game::addr::MenuManager + 0x2C) = h;
    return BlipAlive(h);
}

bool ScriptRectIntact() {
    if (!game::Ref<uint8_t>(kPaths + 0x3C6C)) return false;
    return std::memcmp(&game::Ref<float>(kPaths + 0x3C70), kScriptRect, sizeof kScriptRect) == 0;
}

}  // namespace

// Exercises full dual-route lifecycle edge cases in live GTA SA:
// 1) Map waypoint created BEFORE quest blip (reverse order).
// 2) Moving the map waypoint updates waypoint urgently without dropping the quest route.
// 3) Changing markColour updates waypoint colour while quest stays yellow.
// 4) Arrival (< 30 m) on one target clears only that route while the other continues drawing.
// 5) Mission script LOAD_PATH_NODES_IN_AREA is never overwritten or released by GPS.
// 6) Vehicle exit clears both routes and releases our own path-node request; re-entry restores both.
struct RouteLifecycle final : Scenario {
    int vehHandle = -1;
    int questBlip = 0;
    bool savedCfg = false;
    bool oldGps = true;
    std::string oldMarkColour;
    bool scriptRequested = false;
    bool guardQuestContinuous = false;
    gps::State state{};
    gps::State base{};
    game::CRGBA expectedBlue{};

    bool AllowInVehicle() const override { return true; }

    void Plan() override {
        oldGps = Cfg().gps;
        oldMarkColour = Cfg().markColour;
        savedCfg = true;
        Cfg().gps = true;
        Cfg().markColour.clear();
        ClearMapWaypoint();
        fixture.QuietStreet();
        fixture.Teleport({kGrove.x, kGrove.y, 13.5f});

        Setup("vehicle", "spawn car on Grove Street and set map waypoint before any quest blip", 10000, [this] {
            game::CVector spot{kGrove.x, kGrove.y, 13.5f};
            if (!fixture.Stream({445}) || !fixture.Ground(spot)) return false;
            vehHandle = fixture.Vehicle(445, spot);
            if (!Expect(vehHandle >= 0, "car spawn failed")) return false;
            game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(vehHandle).Run();
            auto* me = game::FindPlayerPed(0);
            if (!Expect(me && me->InVehicle() && me->Vehicle() == game::GetVehicle(vehHandle),
                        "warp into car failed"))
                return false;
            if (!Expect(SetMapWaypoint(kWpFirst), "initial map waypoint creation failed")) return false;
            expectedBlue = MarkRgba("blue");
            base = gps::DebugState();
            return true;
        });

        Wait("waypoint-first", "map waypoint route resolves alone before quest blip exists", 6000, [this] {
            state = gps::DebugState();
            bool ok = !state.quest.active && state.quest.nodes == 0 && state.waypoint.active &&
                      state.waypoint.nodes >= 2 && Near(state.waypoint.target, kWpFirst) &&
                      state.waypoint.drawnFrames >= base.waypoint.drawnFrames + 2;
            if (!ok) return false;
            game::script::Cmd(0x018A).F(kQuestFar.x).F(kQuestFar.y).F(13.5f).Out(&questBlip).Run();
            if (!Expect(BlipAlive(questBlip), "quest blip creation failed")) return false;
            base = state;
            Record("quest blip added after waypoint");
            return true;
        });

        Wait("quest-joins", "quest route joins existing map waypoint route", 6000, [this] {
            state = gps::DebugState();
            bool ok = state.quest.active && state.quest.nodes >= 2 && Near(state.quest.target, kQuestFar) &&
                      state.waypoint.active && state.waypoint.nodes >= 2 && Near(state.waypoint.target, kWpFirst) &&
                      state.bothDrawnFrames >= base.bothDrawnFrames + 2;
            if (!ok) return false;
            // Now move map waypoint AND switch mark colour; quest must never drop during the transition.
            if (!Expect(SetMapWaypoint(kWpSecond), "moving map waypoint failed")) return false;
            Cfg().markColour = "blue";
            guardQuestContinuous = true;
            base = state;
            Record("waypoint moved and colour changed");
            return true;
        });

        Wait("move-and-recolour", "moved waypoint updates target and colour while quest stays uninterrupted", 6000,
             [this] {
                 state = gps::DebugState();
                 if (!Expect(state.quest.active && state.quest.nodes >= 2,
                             "quest route dropped while moving map waypoint"))
                     return false;
                 bool ok = Near(state.waypoint.target, kWpSecond) && state.waypoint.nodes >= 2 &&
                           state.waypoint.colour.r == expectedBlue.r && state.waypoint.colour.g == expectedBlue.g &&
                           state.waypoint.colour.b == expectedBlue.b && state.quest.colour.r == 240 &&
                           state.quest.colour.g == 200 && state.quest.colour.b == 40 &&
                           state.bothDrawnFrames >= base.bothDrawnFrames + 2;
                 if (!ok) return false;
                 guardQuestContinuous = false;
                 // Move map waypoint within arrival radius (< 30 m) while quest remains far.
                 if (!Expect(SetMapWaypoint(kWpNear), "near map waypoint placement failed")) return false;
                 base = state;
                 Record("waypoint within arrival radius");
                 return true;
             });

        Wait("waypoint-arrival", "arriving at map waypoint clears only waypoint route", 4000, [this] {
            state = gps::DebugState();
            bool ok = !state.waypoint.active && state.waypoint.nodes == 0 && state.quest.active &&
                      state.quest.nodes >= 2 && Near(state.quest.target, kQuestFar) &&
                      state.quest.drawnFrames >= base.quest.drawnFrames + 2;
            if (!ok) return false;
            // Swap: far map waypoint + arrived (< 30 m) quest blip.
            if (!Expect(SetMapWaypoint(kWpFirst), "restore far map waypoint failed")) return false;
            game::script::Cmd(0x0164).I(questBlip).Run();
            questBlip = 0;
            game::script::Cmd(0x018A).F(kQuestNear.x).F(kQuestNear.y).F(13.5f).Out(&questBlip).Run();
            if (!Expect(BlipAlive(questBlip), "near quest blip creation failed")) return false;
            base = state;
            Record("quest within arrival radius");
            return true;
        });

        Wait("quest-arrival", "arriving at quest blip clears only quest route", 6000, [this] {
            state = gps::DebugState();
            bool ok = !state.quest.active && state.quest.nodes == 0 && state.waypoint.active &&
                      state.waypoint.nodes >= 2 && Near(state.waypoint.target, kWpFirst) &&
                      state.waypoint.drawnFrames >= base.waypoint.drawnFrames + 2;
            if (!ok) return false;
            // Restore far quest blip and install a simulated mission-script LOAD_PATH_NODES_IN_AREA request.
            game::script::Cmd(0x0164).I(questBlip).Run();
            questBlip = 0;
            game::script::Cmd(0x018A).F(kQuestFar.x).F(kQuestFar.y).F(13.5f).Out(&questBlip).Run();
            if (!Expect(BlipAlive(questBlip), "restore far quest blip failed")) return false;
            game::CallMethod<0x450D70>((void*)kPaths, kScriptRect[0], kScriptRect[1], kScriptRect[2], kScriptRect[3]);
            scriptRequested = true;
            if (!Expect(ScriptRectIntact(), "failed to install sentinel script node request")) return false;
            base = state;
            Record("script node request installed");
            return true;
        });

        Wait("script-request-preserved", "dual GPS updates never overwrite a mission script node request", 6000, [this] {
            state = gps::DebugState();
            if (!Expect(ScriptRectIntact(), "GPS overwrote mission script LOAD_PATH_NODES_IN_AREA request"))
                return false;
            bool ok = state.quest.active && state.quest.nodes >= 2 && state.waypoint.active &&
                      state.waypoint.nodes >= 2 && state.bothDrawnFrames >= base.bothDrawnFrames + 2;
            if (!ok) return false;
            // Exit vehicle while script request is active: GPS must clear routes without releasing script's request.
            game::script::Cmd(game::script::OP_WARP_CHAR_FROM_CAR_TO_COORD)
                .I(fixture.player)
                .F(kGrove.x + 3.0f)
                .F(kGrove.y)
                .F(13.5f)
                .Run();
            Record("exited vehicle under script request");
            return true;
        });

        Wait("exit-keeps-script-request", "exiting vehicle drops both routes while keeping script node request", 3000,
             [this] {
                 state = gps::DebugState();
                 if (!Expect(ScriptRectIntact(), "GPS released mission script node request on vehicle exit"))
                     return false;
                 if (state.quest.active || state.quest.nodes != 0 || state.waypoint.active || state.waypoint.nodes != 0)
                     return false;
                 // Now release the script's request and re-enter the car so GPS owns its own node request.
                 game::CallMethod<0x44DD00>((void*)kPaths);
                 scriptRequested = false;
                 game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(vehHandle).Run();
                 base = state;
                 Record("re-entered vehicle");
                 return true;
             });

        Wait("reenter-restores-both", "re-entering vehicle restores both routes and acquires GPS node request", 6000,
             [this] {
                 state = gps::DebugState();
                 bool ok = state.quest.active && state.quest.nodes >= 2 && state.waypoint.active &&
                           state.waypoint.nodes >= 2 && state.bothDrawnFrames >= base.bothDrawnFrames + 2 &&
                           game::Ref<uint8_t>(kPaths + 0x3C6C) != 0;
                 if (!ok) return false;
                 // Exit vehicle again without any script request: GPS must release its own node request cleanly.
                 game::script::Cmd(game::script::OP_WARP_CHAR_FROM_CAR_TO_COORD)
                     .I(fixture.player)
                     .F(kGrove.x + 3.0f)
                     .F(kGrove.y)
                     .F(13.5f)
                     .Run();
                 Record("exited vehicle owning request");
                 return true;
             });

        Wait("exit-releases-own-request", "exiting vehicle clears both routes and releases GPS node request", 3000,
             [this] {
                 state = gps::DebugState();
                 return !state.quest.active && state.quest.nodes == 0 && !state.waypoint.active &&
                        state.waypoint.nodes == 0 && game::Ref<uint8_t>(kPaths + 0x3C6C) == 0;
             });
    }

    void Observe() override {
        state = gps::DebugState();
        if (guardQuestContinuous && (!state.quest.active || state.quest.nodes < 2)) {
            Expect(false, "quest route flickered off during map waypoint move");
        }
    }

    void Reset() override {
        guardQuestContinuous = false;
        if (scriptRequested) {
            game::CallMethod<0x44DD00>((void*)kPaths);
            scriptRequested = false;
        }
        ClearMapWaypoint();
        if (questBlip) {
            game::script::Cmd(0x0164).I(questBlip).Run();
            questBlip = 0;
        }
        if (savedCfg) {
            Cfg().gps = oldGps;
            Cfg().markColour = oldMarkColour;
            savedCfg = false;
        }
    }

    void Details(std::ostream& out) const override {
        out << ",\"quest_active\":" << int(state.quest.active) << ",\"wp_active\":" << int(state.waypoint.active)
            << ",\"node_req\":" << int(game::Ref<uint8_t>(kPaths + 0x3C6C));
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"quest_nodes\":" << state.quest.nodes << ",\"wp_nodes\":" << state.waypoint.nodes
            << ",\"both_drawn\":" << state.bothDrawnFrames;
    }
};

static Registration<RouteLifecycle> routeLifecycle(__FILE__);

}  // namespace coop::test
