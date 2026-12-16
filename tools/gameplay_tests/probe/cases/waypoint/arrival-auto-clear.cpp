#include <cmath>

#include "../../Scenario.h"
#include "common/lib/util/Util.h"
#include "features/waypoint/Gps.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop::test {
namespace {

constexpr uintptr_t kRadarTraces = 0xBA86F0;
constexpr uintptr_t kTargetBlip = game::addr::MenuManager + 0x2C;

constexpr game::CVector2D kGrove{2490.0f, -1666.0f};
constexpr game::CVector2D kQuestPos{1944.0f, -1770.0f};     // Idlewood (~555 m west)
constexpr game::CVector2D kSelfPinPos{2495.0f, -1666.0f};   // 5 m east of Grove (stationary self-pin)
constexpr game::CVector2D kDriveWpPos{2260.0f, -1666.0f};   // ~230 m west of Grove
constexpr game::CVector2D kFootWpPos{2340.0f, -1666.0f};    // ~80 m east of drive arrival spot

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
    int& h = game::Ref<int32_t>(kTargetBlip);
    if (h) {
        game::Call<0x587CE0>(h);
        h = 0;
    }
}

int SetMapWaypoint(game::CVector2D p) {
    ClearMapWaypoint();
    int h = game::Call<0x583820, int>(4, p.x, p.y, 0.0f, 0u, 2, "");
    if (!h) return 0;
    game::Call<0x583D70>(h, (uint16_t)41);
    game::Ref<int32_t>(kTargetBlip) = h;
    return BlipAlive(h) ? h : 0;
}

void MoveCar(int vehHandle, game::CVector to) {
    game::script::Cmd(game::script::OP_REQUEST_COLLISION).F(to.x).F(to.y).Run();
    game::script::Cmd(game::script::OP_LOAD_SCENE).F(to.x).F(to.y).F(to.z).Run();
    game::script::Cmd(game::script::OP_SET_CAR_COORDINATES).I(vehHandle).F(to.x).F(to.y).F(to.z).Run();
}

}  // namespace

// Verifies custom map waypoint arrival auto-clear in live GTA SA 1.0 US:
// 1) A nearby self-pin (5 m) placed while stationary stays alive past the grace window.
// 2) Arriving at a custom map waypoint in a vehicle clears m_nTargetBlipIndex and the waypoint GPS route
//    without affecting an active quest blip or its yellow GPS route.
// 3) On-foot arrival uses the tighter 15 m radius: stopping at 22 m keeps the blip alive, moving to 5 m clears it.
struct ArrivalAutoClear final : Scenario {
    int vehHandle = -1;
    int questBlip = 0;
    int selfPinHandle = 0;
    int driveWpHandle = 0;
    int footWpHandle = 0;
    uint64_t phaseMs = 0;
    bool savedGps = false;
    bool oldGps = true;
    gps::State state{};
    gps::State afterClearBase{};

    bool AllowInVehicle() const override { return true; }

    void Plan() override {
        oldGps = Cfg().gps;
        savedGps = true;
        Cfg().gps = true;
        ClearMapWaypoint();
        fixture.QuietStreet();
        fixture.Teleport({kGrove.x, kGrove.y, 13.5f});

        Setup("vehicle", "spawn car on Grove Street with quest blip and nearby self-pin waypoint", 10000, [this] {
            game::CVector spot{kGrove.x, kGrove.y, 13.5f};
            if (!fixture.Stream({445}) || !fixture.Ground(spot)) return false;
            vehHandle = fixture.Vehicle(445, spot);
            if (!Expect(vehHandle >= 0, "car spawn failed")) return false;
            game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(vehHandle).Run();
            auto* me = game::FindPlayerPed(0);
            if (!Expect(me && me->InVehicle() && me->Vehicle() == game::GetVehicle(vehHandle),
                        "warp into car failed"))
                return false;
            game::script::Cmd(0x018A).F(kQuestPos.x).F(kQuestPos.y).F(13.5f).Out(&questBlip).Run();
            if (!Expect(BlipAlive(questBlip), "quest blip creation failed")) return false;
            selfPinHandle = SetMapWaypoint(kSelfPinPos);
            if (!Expect(selfPinHandle != 0, "self-pin waypoint creation failed")) return false;
            phaseMs = NowMs();
            return true;
        });

        Wait("stationary-self-pin-kept", "stationary nearby self-pin stays alive past grace period", 4000, [this] {
            state = gps::DebugState();
            if (NowMs() - phaseMs < 1100u) return false;
            int cur = game::Ref<int32_t>(kTargetBlip);
            if (!Expect(cur == selfPinHandle && BlipAlive(selfPinHandle),
                        "stationary nearby self-pin was prematurely auto-cleared"))
                return false;
            // Now place a normal map waypoint 230 m away to test driving arrival auto-clear.
            driveWpHandle = SetMapWaypoint(kDriveWpPos);
            if (!Expect(driveWpHandle != 0, "driving waypoint creation failed")) return false;
            phaseMs = NowMs();
            Record("driving waypoint placed");
            return true;
        });

        Wait("driving-routes-armed", "both quest and driving map waypoint routes resolve before arrival", 6000, [this] {
            state = gps::DebugState();
            bool ok = state.quest.active && state.quest.nodes >= 2 && Near(state.quest.target, kQuestPos) &&
                      state.waypoint.active && state.waypoint.nodes >= 2 && Near(state.waypoint.target, kDriveWpPos) &&
                      NowMs() - phaseMs >= 700u;
            if (!ok) return false;
            // Arrive at the map waypoint in the vehicle (~2 m away, well inside 30 m driving arrival radius).
            MoveCar(vehHandle, {kDriveWpPos.x + 2.0f, kDriveWpPos.y, 14.5f});
            afterClearBase = state;
            Record("arrived at map waypoint in vehicle");
            return true;
        });

        Wait("driving-arrival-clears", "reaching map waypoint clears blip and waypoint route while quest survives", 4000,
             [this] {
                 state = gps::DebugState();
                 if (!Expect(BlipAlive(questBlip), "quest blip was cleared on map waypoint arrival")) return false;
                 int cur = game::Ref<int32_t>(kTargetBlip);
                 bool cleared = cur == 0 && !BlipAlive(driveWpHandle) && !state.waypoint.active &&
                                state.waypoint.nodes == 0 && state.quest.active && state.quest.nodes >= 2 &&
                                state.quest.drawnFrames >= afterClearBase.quest.drawnFrames + 2;
                 if (!cleared) return false;

                 // Exit car to test on-foot arrival threshold (15 m).
                 game::script::Cmd(game::script::OP_WARP_CHAR_FROM_CAR_TO_COORD)
                     .I(fixture.player)
                     .F(kDriveWpPos.x)
                     .F(kDriveWpPos.y)
                     .F(14.5f)
                     .Run();
                 footWpHandle = SetMapWaypoint(kFootWpPos);
                 if (!Expect(footWpHandle != 0, "on-foot waypoint creation failed")) return false;
                 phaseMs = NowMs();
                 Record("on-foot waypoint placed 80m away");
                 return true;
             });

        Wait("onfoot-mid-distance-kept", "on-foot approach to 22m keeps waypoint alive (tighter 15m radius)", 4000,
             [this] {
                 if (NowMs() - phaseMs < 700u) return false;
                 // Move on foot to 22 m from kFootWpPos (inside 30 m driving radius, outside 15 m on-foot radius).
                 fixture.Teleport({kFootWpPos.x - 22.0f, kFootWpPos.y, 14.5f});
                 phaseMs = NowMs();
                 Record("moved on foot to 22m from waypoint");
                 return true;
             });

        Wait("onfoot-22m-still-alive", "verify waypoint remains alive at 22m on foot before final approach", 3000,
             [this] {
                 if (NowMs() - phaseMs < 600u) return false;
                 int cur = game::Ref<int32_t>(kTargetBlip);
                 if (!Expect(cur == footWpHandle && BlipAlive(footWpHandle),
                             "on-foot waypoint cleared at 22m (should require <= 15m on foot)"))
                     return false;
                 // Now move within 5 m on foot.
                 fixture.Teleport({kFootWpPos.x - 5.0f, kFootWpPos.y, 14.5f});
                 Record("moved on foot to 5m from waypoint");
                 return true;
             });

        Wait("onfoot-arrival-clears", "reaching map waypoint within 15m on foot clears m_nTargetBlipIndex", 3000,
             [this] {
                 if (!Expect(BlipAlive(questBlip), "quest blip removed during on-foot waypoint clear")) return false;
                 int cur = game::Ref<int32_t>(kTargetBlip);
                 return cur == 0 && !BlipAlive(footWpHandle);
             });
    }

    void Observe() override { state = gps::DebugState(); }

    void Reset() override {
        ClearMapWaypoint();
        if (questBlip) {
            game::script::Cmd(0x0164).I(questBlip).Run();
            questBlip = 0;
        }
        if (savedGps) {
            Cfg().gps = oldGps;
            savedGps = false;
        }
    }

    void Details(std::ostream& out) const override {
        out << ",\"target_blip\":" << game::Ref<int32_t>(kTargetBlip)
            << ",\"quest_alive\":" << int(BlipAlive(questBlip))
            << ",\"quest_active\":" << int(state.quest.active)
            << ",\"wp_active\":" << int(state.waypoint.active);
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"quest_nodes\":" << state.quest.nodes << ",\"wp_nodes\":" << state.waypoint.nodes
            << ",\"quest_drawn\":" << state.quest.drawnFrames;
    }
};

static Registration<ArrivalAutoClear> arrivalAutoClear(__FILE__);

}  // namespace coop::test
