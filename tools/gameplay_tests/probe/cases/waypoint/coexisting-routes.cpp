#include <cmath>

#include "../../Scenario.h"
#include "features/waypoint/Gps.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop::test {
namespace {

constexpr game::CVector2D kQuestPos{1944.0f, -1770.0f};     // Idlewood (~555 m west of Grove Street)
constexpr game::CVector2D kWaypointPos{2050.0f, -1180.0f};  // Glen Park (~655 m north-west of Grove Street)

bool Near(game::CVector2D a, game::CVector2D b, float eps = 2.0f) {
    return std::hypot(a.x - b.x, a.y - b.y) <= eps;
}

bool BlipAlive(int handle) {
    int i = handle & 0xFFFF;
    if (!handle || i < 0 || i >= 175) return false;
    uintptr_t t = 0xBA86F0 + (uintptr_t)i * 0x28;
    return (game::Ref<uint8_t>(t + 0x25) & 2) && game::Ref<uint16_t>(t + 0x14) == (uint16_t)(handle >> 16);
}

void ClearMapWaypoint() {
    int& h = game::Ref<int32_t>(game::addr::MenuManager + 0x2C);  // FrontEndMenuManager.m_nTargetBlipIndex
    if (h) {
        game::Call<0x587CE0>(h);  // CRadar::ClearBlip
        h = 0;
    }
}

bool SetMapWaypoint(game::CVector2D p) {
    ClearMapWaypoint();
    int h = game::Call<0x583820, int>(4, p.x, p.y, 0.0f, 0u, 2, "");  // CRadar::SetCoordBlip
    if (!h) return false;
    game::Call<0x583D70>(h, (uint16_t)41);  // CRadar::SetBlipSprite(RADAR_SPRITE_WAYPOINT)
    game::Ref<int32_t>(game::addr::MenuManager + 0x2C) = h;
    return BlipAlive(h);
}

}  // namespace

// Verifies that creating a pause-menu map waypoint while driving with an active quest blip
// keeps both GPS routes active and drawn simultaneously, and clearing either leaves the other intact.
struct CoexistingRoutes final : Scenario {
    int vehHandle = -1;
    int questBlip = 0;
    bool savedGps = false;
    bool oldGps = true;
    gps::State state{};
    gps::State baseline{};
    gps::State coexistBase{};
    gps::State clearedWpBase{};
    gps::State clearedQuestBase{};

    bool AllowInVehicle() const override { return true; }

    void Plan() override {
        oldGps = Cfg().gps;
        savedGps = true;
        Cfg().gps = true;
        ClearMapWaypoint();
        fixture.QuietStreet();
        fixture.Teleport({2490.0f, -1666.0f, 13.5f});

        Setup("vehicle", "spawn car on Grove Street, seat player, and create quest blip", 10000, [this] {
            game::CVector spot{2490.0f, -1666.0f, 13.5f};
            if (!fixture.Stream({445}) || !fixture.Ground(spot)) return false;
            vehHandle = fixture.Vehicle(445, spot);
            if (!Expect(vehHandle >= 0, "car spawn failed")) return false;
            game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(vehHandle).Run();
            auto* me = game::FindPlayerPed(0);
            if (!Expect(me && me->InVehicle() && me->Vehicle() == game::GetVehicle(vehHandle),
                        "warp into car failed"))
                return false;
            game::script::Cmd(0x018A).F(kQuestPos.x).F(kQuestPos.y).F(13.5f).Out(&questBlip).Run();  // ADD_BLIP_FOR_COORD
            if (!Expect(BlipAlive(questBlip), "quest blip creation failed")) return false;
            baseline = gps::DebugState();
            return true;
        });

        Wait("quest-only", "quest GPS route resolves and draws in yellow without a map waypoint", 6000, [this] {
            state = gps::DebugState();
            bool ok = state.quest.active && state.quest.nodes >= 2 && Near(state.quest.target, kQuestPos) &&
                      state.quest.colour.r == 240 && state.quest.colour.g == 200 && state.quest.colour.b == 40 &&
                      !state.waypoint.active && state.waypoint.nodes == 0 &&
                      state.quest.drawnFrames >= baseline.quest.drawnFrames + 2;
            if (!ok) return false;
            if (!Expect(SetMapWaypoint(kWaypointPos), "map waypoint creation failed")) return false;
            coexistBase = state;
            Record("map waypoint placed");
            return true;
        });

        Wait("coexist", "map waypoint and quest GPS routes both stay active and draw together", 6000, [this] {
            state = gps::DebugState();
            if (!Expect(BlipAlive(questBlip), "quest blip removed after setting map waypoint")) return false;
            bool ok = state.quest.active && state.quest.nodes >= 2 && Near(state.quest.target, kQuestPos) &&
                      state.waypoint.active && state.waypoint.nodes >= 2 && Near(state.waypoint.target, kWaypointPos) &&
                      state.bothDrawnFrames >= coexistBase.bothDrawnFrames + 3;
            if (!ok) return false;
            ClearMapWaypoint();
            clearedWpBase = state;
            Record("map waypoint cleared");
            return true;
        });

        Wait("quest-survives", "clearing map waypoint keeps quest GPS route active", 4000, [this] {
            state = gps::DebugState();
            bool ok = !state.waypoint.active && state.waypoint.nodes == 0 && state.quest.active &&
                      state.quest.nodes >= 2 && Near(state.quest.target, kQuestPos) &&
                      state.quest.drawnFrames >= clearedWpBase.quest.drawnFrames + 3;
            if (!ok) return false;
            if (!Expect(SetMapWaypoint(kWaypointPos), "map waypoint re-creation failed")) return false;
            game::script::Cmd(0x0164).I(questBlip).Run();  // REMOVE_BLIP
            questBlip = 0;
            clearedQuestBase = state;
            Record("quest blip cleared");
            return true;
        });

        Wait("waypoint-survives", "clearing quest blip leaves map waypoint GPS route active", 6000, [this] {
            state = gps::DebugState();
            return !state.quest.active && state.quest.nodes == 0 && state.waypoint.active &&
                   state.waypoint.nodes >= 2 && Near(state.waypoint.target, kWaypointPos) &&
                   state.waypoint.drawnFrames >= clearedQuestBase.waypoint.drawnFrames + 3;
        });
    }

    void Observe() override { state = gps::DebugState(); }

    void Reset() override {
        ClearMapWaypoint();
        if (questBlip) {
            game::script::Cmd(0x0164).I(questBlip).Run();  // REMOVE_BLIP
            questBlip = 0;
        }
        if (savedGps) {
            Cfg().gps = oldGps;
            savedGps = false;
        }
    }

    void Details(std::ostream& out) const override {
        out << ",\"quest_active\":" << int(state.quest.active) << ",\"wp_active\":" << int(state.waypoint.active);
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"quest_nodes\":" << state.quest.nodes << ",\"wp_nodes\":" << state.waypoint.nodes
            << ",\"quest_drawn\":" << state.quest.drawnFrames << ",\"wp_drawn\":" << state.waypoint.drawnFrames
            << ",\"both_drawn\":" << state.bothDrawnFrames;
    }
};

static Registration<CoexistingRoutes> coexistingRoutes(__FILE__);

}  // namespace coop::test
