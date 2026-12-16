#include <cmath>

#include "../../Scenario.h"
#include "features/waypoint/Gps.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop::test {
namespace {

constexpr uintptr_t kRadarTraces = 0xBA86F0;
constexpr uintptr_t kEnexPool = 0x96A7D8;
constexpr size_t kEnexSize = 0x3C;

constexpr game::CVector2D kGrove{2490.0f, -1666.0f};
constexpr game::CVector2D kFarWest{520.0f, -1760.0f};   // Santa Maria Beach (~1.97 km west of Grove Street)
constexpr game::CVector2D kFarNorth{2150.0f, -150.0f};  // North East Los Santos / Palomino road (~1.55 km north)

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

// Finds a real street-level CEntryExit near Grove Street leading into an interior whose
// skybox coordinates lie far from its outside door (just like Ryder's barber/pizza mission blips).
bool FindInteriorDoor(void*& outEnex, game::CVector& outInteriorPos, game::CVector2D& outDoorPos) {
    auto* pool = game::Ref<game::CPoolHeader*>(kEnexPool);
    if (!pool || !pool->objects || !pool->byteMap) return false;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        uint8_t* e = pool->objects + (size_t)i * kEnexSize;
        uint8_t* link = game::Ref<uint8_t*>((uintptr_t)e + 0x38);
        uint8_t* to = link ? link : e;
        if (game::Ref<int8_t>((uintptr_t)to + 0x32) <= 0) continue;  // must enter an interior area
        game::CVector interior = game::Ref<game::CVector>((uintptr_t)to + 0x20);
        if (interior.z < 500.0f) continue;  // interior skybox
        game::CVector worldPos = interior;
        game::CallMethod<0x43EA00>(e, &worldPos);  // CEntryExit::GetPositionRelativeToOutsideWorld
        game::CVector2D door{worldPos.x, worldPos.y};
        float doorDistFromGrove = std::hypot(door.x - kGrove.x, door.y - kGrove.y);
        float shiftDist = std::hypot(door.x - interior.x, door.y - interior.y);
        if (doorDistFromGrove >= 150.0f && doorDistFromGrove <= 900.0f && shiftDist >= 500.0f) {
            outEnex = e;
            outInteriorPos = interior;
            outDoorPos = door;
            return true;
        }
    }
    return false;
}

}  // namespace

// Probes two real-world failure modes for coexisting GPS routes:
// 1) A quest blip bound to an interior entrance (m_pEntryExit) must route to the street door,
//    not raw interior skybox coordinates, while coexisting with a map waypoint.
// 2) Two far targets in orthogonal/unloaded path areas (~2.0 km west and ~1.55 km north) must
//    both stream path nodes and resolve routes simultaneously without evicting each other.
struct InteriorAndFarRoutes final : Scenario {
    int vehHandle = -1;
    int questBlip = 0;
    void* doorEnex = nullptr;
    game::CVector interiorPos{};
    game::CVector2D doorPos{};
    bool savedGps = false;
    bool oldGps = true;
    gps::State state{};
    gps::State base{};
    gps::State farBase{};

    bool AllowInVehicle() const override { return true; }

    void Plan() override {
        oldGps = Cfg().gps;
        savedGps = true;
        Cfg().gps = true;
        ClearMapWaypoint();
        fixture.QuietStreet();
        fixture.Teleport({kGrove.x, kGrove.y, 13.5f});

        Setup("vehicle", "spawn car on Grove Street and bind interior quest blip to real street door", 10000, [this] {
            game::CVector spot{kGrove.x, kGrove.y, 13.5f};
            if (!fixture.Stream({445}) || !fixture.Ground(spot)) return false;
            if (!Expect(FindInteriorDoor(doorEnex, interiorPos, doorPos), "no Los Santos interior CEntryExit found"))
                return false;
            vehHandle = fixture.Vehicle(445, spot);
            if (!Expect(vehHandle >= 0, "car spawn failed")) return false;
            game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(vehHandle).Run();
            auto* me = game::FindPlayerPed(0);
            if (!Expect(me && me->InVehicle() && me->Vehicle() == game::GetVehicle(vehHandle),
                        "warp into car failed"))
                return false;
            // Create interior mission blip exactly like SET_BLIP_ENTRY_EXIT: interior coords + m_pEntryExit.
            game::script::Cmd(0x018A)
                .F(interiorPos.x)
                .F(interiorPos.y)
                .F(interiorPos.z)
                .Out(&questBlip)
                .Run();
            if (!Expect(BlipAlive(questBlip), "interior quest blip creation failed")) return false;
            game::Ref<void*>(kRadarTraces + (uintptr_t)(questBlip & 0xFFFF) * 0x28 + 0x20) = doorEnex;
            if (!Expect(SetMapWaypoint({2050.0f, -1180.0f}), "map waypoint creation failed")) return false;
            base = gps::DebugState();
            return true;
        });

        Wait("interior-door", "interior quest blip routes to outside street door alongside map waypoint", 6000, [this] {
            state = gps::DebugState();
            if (state.quest.active && Near(state.quest.target, {interiorPos.x, interiorPos.y}, 25.0f)) {
                return Expect(false, "quest GPS targeted raw interior skybox coords instead of outside CEntryExit door");
            }
            bool ok = state.quest.active && state.quest.nodes >= 2 && Near(state.quest.target, doorPos, 10.0f) &&
                      state.waypoint.active && state.waypoint.nodes >= 2 &&
                      Near(state.waypoint.target, {2050.0f, -1180.0f}, 5.0f) &&
                      state.bothDrawnFrames >= base.bothDrawnFrames + 3;
            if (!ok) return false;

            // Transition to far orthogonal targets (~2.0 km west and ~1.55 km north) to stress node area streaming.
            game::script::Cmd(0x0164).I(questBlip).Run();
            questBlip = 0;
            game::script::Cmd(0x018A).F(kFarWest.x).F(kFarWest.y).F(10.0f).Out(&questBlip).Run();
            if (!Expect(BlipAlive(questBlip), "far quest blip creation failed")) return false;
            if (!Expect(SetMapWaypoint(kFarNorth), "far map waypoint creation failed")) return false;
            farBase = state;
            Record("far orthogonal targets set");
            return true;
        });

        Wait("far-orthogonal", "both far quest and far map waypoint resolve routes and draw together", 8000, [this] {
            state = gps::DebugState();
            return state.quest.active && state.quest.nodes >= 2 && Near(state.quest.target, kFarWest, 5.0f) &&
                   state.waypoint.active && state.waypoint.nodes >= 2 && Near(state.waypoint.target, kFarNorth, 5.0f) &&
                   state.bothDrawnFrames >= farBase.bothDrawnFrames + 3;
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
        out << ",\"quest_active\":" << int(state.quest.active) << ",\"wp_active\":" << int(state.waypoint.active)
            << ",\"quest_tx\":" << int(state.quest.target.x) << ",\"quest_ty\":" << int(state.quest.target.y)
            << ",\"door_x\":" << int(doorPos.x) << ",\"door_y\":" << int(doorPos.y);
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"quest_nodes\":" << state.quest.nodes << ",\"wp_nodes\":" << state.waypoint.nodes
            << ",\"both_drawn\":" << state.bothDrawnFrames;
    }
};

static Registration<InteriorAndFarRoutes> interiorAndFarRoutes(__FILE__);

}  // namespace coop::test
