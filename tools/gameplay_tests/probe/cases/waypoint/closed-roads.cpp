#include <algorithm>
#include <cmath>

#include "../../PedRideHelpers.h"
#include "../../Scenario.h"
#include "features/waypoint/Gps.h"
#include "features/waypoint/GpsLogic.h"
#include "shared/config/Config.h"

namespace coop::test {

// From San Fierro's southern freeway. A pin on the airfield behind the airport gate: the route ends at the gate until
// the player can fly well enough for it to open. Then a script switches off a street on the way into town.
struct ClosedRoads final : Scenario {
    static constexpr game::CVector kCar{-1692.0f, -572.0f, 12.3f};
    static constexpr game::CVector2D kAirfield{-1310.0f, -448.0f}, kTown{-1990.0f, 140.0f};
    static constexpr game::CVector2D kGateStop{-1549.8f, -434.7f};
    static constexpr game::CVector kStreet{-1825.5f, -506.8f, 13.9f};
    static constexpr uint32_t kStreetNode = 505u << 16 | 25u;
    static constexpr int kFlyingSkill = 223;

    int car = -1, oldSkill = 0, oldGate = 0, switched = 0;
    bool oldGps = true, prepared = false, streetOff = false;
    float endX = 0, endY = 0, reach = 0;
    size_t closedNodes = 0;

    bool AllowInVehicle() const override { return true; }

    static void SetSkill(int value) { game::script::Cmd(0x0629).I(kFlyingSkill).I(value).Run(); }  // SET_INT_STAT

    static int32_t& MissionGate() { return game::Ref<int32_t>(game::addr::ScriptSpace + 7200); }  // $7200

    // SWITCH_ROADS_OFF or SWITCH_ROADS_BACK_TO_ORIGINAL round the one node.
    static void Street(uint16_t opcode) {
        game::script::Cmd(opcode).F(kStreet.x - 3).F(kStreet.y - 3).F(kStreet.z - 3).F(kStreet.x + 3).F(kStreet.y + 3)
            .F(kStreet.z + 3).Run();
    }

    // Road nodes of the area round the street without ambient traffic.
    static int SwitchedOffNodes() {
        constexpr uintptr_t kPaths = 0x96F050, kArea = 25;
        const auto* nodes = game::Ref<uint8_t*>(kPaths + 0x804 + kArea * 4);
        if (!nodes) return -1;
        int out = 0;
        for (uint32_t i = 0; i < game::Ref<uint32_t>(kPaths + 0x10C4 + kArea * 4); ++i)
            out += gps::logic::IsSwitchedOffNode(game::Field<uint32_t>(nodes + i * 0x1C, 0x18));
        return out;
    }

    bool Route() {
        drive::RoadPoint points[512];
        drive::RouteMeta meta{};
        const uint32_t count = gps::CopyWaypointRoute(points, 512, &meta);
        closedNodes = gps::DebugState().waypoint.closedNodes;
        if (count < 2) return false;
        endX = points[count - 1].x;
        endY = points[count - 1].y;
        reach = meta.reach;
        return true;
    }

    static bool ViaStreet() {
        const auto nodes = gps::DebugRouteAddrs(false);
        return std::find(nodes.begin(), nodes.end(), kStreetNode) != nodes.end();
    }

    void Plan() override {
        oldGps = Cfg().gps;
        Cfg().gps = true;
        game::script::Cmd(0x0652).I(kFlyingSkill).Out(&oldSkill).Run();  // GET_INT_STAT
        oldGate = MissionGate();
        prepared = true;
        SetSkill(0);
        MissionGate() = 0;
        fixture.QuietStreet();
        fixture.Teleport({kCar.x + 3.0f, kCar.y, kCar.z});
        Setup("freeway", "a car on the freeway, the pin on the airfield", 15000, [this] {
            if (!fixture.Stream({445})) return false;
            game::CVector pos = kCar;
            if (!fixture.Ground(pos)) return false;
            car = fixture.Vehicle(445, pos);
            if (!Expect(car >= 0, "could not spawn car")) return false;
            game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(car).Run();
            return Expect(pedride::SetMapWaypoint(kAirfield), "could not create waypoint");
        });
        Wait("gate-shut", "the route ends at the gate and goes on in grey", 6000, [this] {
            if (!Route() || reach != drive::kRoadClosed || closedNodes < 2 ||
                std::hypot(endX - kGateStop.x, endY - kGateStop.y) > 2.0f) return false;
            Record("ends at the gate");
            MissionGate() = 1;
            return true;
        });
        Wait("mission-gate", "Mike Toreno's gate is open at any skill", 4000, [this] {
            if (!Route() || reach != 1.0f || closedNodes != 0) return false;
            Record("goes through the mission's gate");
            MissionGate() = oldGate;
            return true;
        });
        Wait("gate-shut-again", "without the mission the gate is shut", 4000, [this] {
            if (!Route() || reach != drive::kRoadClosed) return false;
            SetSkill(200);
            return true;
        });
        Wait("gate-open", "with 200 flying skill the route goes through", 4000, [this] {
            if (!Route() || reach != 1.0f || closedNodes != 0 ||
                std::hypot(endX - kAirfield.x, endY - kAirfield.y) > 5.0f) return false;
            Record("goes through the gate");
            return Expect(pedride::SetMapWaypoint(kTown), "could not move the waypoint");
        });
        Wait("street-on", "the way into town uses the street", 4000, [this] {
            if (!Route() || !ViaStreet() || reach != 1.0f) return false;
            Record("uses the street");
            const int before = SwitchedOffNodes();
            Street(0x01E8);
            streetOff = true;
            switched = SwitchedOffNodes() - before;
            // RoadNetwork::SwitchedOff turns off the same 20 nodes: the street without its junctions.
            return Expect(switched == 20, "the game switched off other nodes than the GPS expects");
        });
        Wait("street-off", "the route avoids the street", 4000, [this] {
            if (!Route() || ViaStreet() || closedNodes != 0 || reach != 1.0f) return false;
            Record("avoids the street");
            Street(0x091D);
            streetOff = false;
            return true;
        });
        Wait("street-back", "the route uses the street again", 4000, [this] { return Route() && ViaStreet(); });
    }

    void Reset() override {
        if (!prepared) return;
        prepared = false;
        if (streetOff) Street(0x091D);
        streetOff = false;
        SetSkill(oldSkill);
        MissionGate() = oldGate;
        pedride::ClearMapWaypoint();
        Cfg().gps = oldGps;
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"end_x\":" << endX << ",\"end_y\":" << endY << ",\"reach\":" << reach << ",\"closed_nodes\":" << closedNodes
            << ",\"switched_nodes\":" << switched;
    }
};

static Registration<ClosedRoads> closedRoads(__FILE__);
}  // namespace coop::test
