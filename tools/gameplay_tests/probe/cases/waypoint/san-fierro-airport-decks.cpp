#include "../../PedRideHelpers.h"
#include "../../Scenario.h"
#include "features/waypoint/Gps.h"
#include "shared/config/Config.h"

namespace coop::test {

// Area 25: airport access road 745-746-747 passes below expressway 408-409-410.
// Change only the vehicle height, keeping the very same map pin and XY position.
struct AirportDecks final : Scenario {
    static constexpr game::CVector crossing{-1510.375f, -290.625f, 5.85f};
    int car = -1;
    int pin = 0;
    bool oldGps = true;
    float carZ = 0, roadZ = 0;
    uint32_t firstNode = 0;
    uint32_t matchedSince = 0;

    bool AllowInVehicle() const override { return true; }

    bool OnLevel(bool upper) {
        auto* vehicle = game::GetVehicle(car);
        if (!Expect(vehicle && pedride::BlipAlive(pin), "lost vehicle or original waypoint")) return false;
        auto pos = vehicle->GetPosition();
        carZ = pos.z;
        auto nodes = gps::DebugRouteAddrs(false);
        drive::RoadPoint points[2];
        drive::RouteMeta meta{};
        if (nodes.size() < 2 || gps::CopyWaypointRoute(points, 2, &meta) != 2) {
            matchedSince = 0;
            return false;
        }
        firstNode = nodes.front() >> 16;
        roadZ = points[0].z;
        bool matches = (nodes.front() & 0xFFFF) == 25 &&
                       (upper ? firstNode == 408 || firstNode == 409 : firstNode == 746) &&
                       std::fabs(roadZ - (upper ? 11.f : 4.75f)) < .2f &&
                       std::fabs(carZ - roadZ) < 2.f && (pos - crossing).Length2D() < 3.f &&
                       std::fabs(points[1].z - roadZ) < 1.f && meta.reach == 1.f;
        if (!matches) {
            matchedSince = 0;
            return false;
        }
        if (!matchedSince) matchedSince = frame.gameTime;
        if (frame.gameTime - matchedSince < 1200) return false; // survive a normal GPS refresh
        matchedSince = 0;
        Record(upper ? "expressway route" : "access road route");
        return true;
    }

    void Plan() override {
        oldGps = Cfg().gps;
        Cfg().gps = true;
        fixture.QuietStreet();
        fixture.Teleport(crossing);
        Setup("crossing", "place car under the airport bridge", 10000, [this] {
            if (!fixture.Stream({445})) return false;
            bool found = false;
            float z = game::Call<0x5696C0, float>(crossing.x, crossing.y, crossing.z + 1.f, &found, (game::CEntity**)nullptr);
            if (!found || std::fabs(z - crossing.z) > 1.f) return false;
            car = fixture.Vehicle(445, {crossing.x, crossing.y, z});
            if (!Expect(car >= 0, "could not spawn car")) return false;
            game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(car).Run();
            pin = pedride::SetMapWaypoint({-1568.875f, -326.f});
            return Expect(pin != 0, "could not create waypoint");
        });
        Wait("underpass", "start on the lower access road", 6000, [this] {
            if (!OnLevel(false)) return false;
            game::script::Cmd(game::script::OP_SET_CAR_COORDINATES).I(car).F(crossing.x).F(crossing.y).F(12.f).Run();
            return true;
        });
        Wait("bridge", "replan from expressway with unchanged pin", 6000, [this] {
            if (!OnLevel(true)) return false;
            game::script::Cmd(game::script::OP_SET_CAR_COORDINATES).I(car).F(crossing.x).F(crossing.y).F(crossing.z).Run();
            return true;
        });
        Wait("back-under", "release bridge lock and replan underneath", 6000, [this] {
            if (!OnLevel(false)) return false;
            // Arm auto-clear from outside the 30 m driving radius, on the access road.
            game::script::Cmd(game::script::OP_SET_CAR_COORDINATES).I(car).F(-1549.375f).F(-327.f).F(5.85f).Run();
            pin = pedride::SetMapWaypoint({-1514.75f, -291.125f}); // upper node 409
            matchedSince = frame.gameTime;
            return Expect(pin != 0, "could not mark the expressway");
        });
        Wait("bridge-pin", "resolve a route to the upper deck before approach", 5000, [this] {
            auto nodes = gps::DebugRouteAddrs(false);
            if (nodes.size() < 2 || nodes.back() != (409u << 16 | 25u) || frame.gameTime - matchedSince < 800)
                return false;
            game::script::Cmd(game::script::OP_SET_CAR_COORDINATES).I(car).F(crossing.x).F(crossing.y).F(crossing.z).Run();
            matchedSince = frame.gameTime;
            return true;
        });
        Wait("below-pin", "passing underneath keeps the waypoint and route", 4000, [this] {
            auto* v = game::GetVehicle(car);
            if (!Expect(v && pedride::BlipAlive(pin) && gps::DebugState().waypoint.active,
                        "bridge waypoint cleared from the access road")) return false;
            carZ = v->GetPosition().z;
            if (frame.gameTime - matchedSince < 1200) return false;
            if (!Expect((v->GetPosition() - crossing).Length() < 2.f, "car not beneath waypoint")) return false;
            Record("waypoint retained underneath");
            game::script::Cmd(game::script::OP_SET_CAR_COORDINATES).I(car).F(crossing.x).F(crossing.y).F(12.f).Run();
            return true;
        });
        Wait("reach-pin", "arrival on the expressway clears the waypoint", 4000, [this] {
            auto* v = game::GetVehicle(car);
            if (!v) return false;
            carZ = v->GetPosition().z;
            return std::fabs(carZ - 12.f) < 1.f && !pedride::BlipAlive(pin) && !gps::DebugState().waypoint.active;
        });
    }

    void Reset() override {
        pedride::ClearMapWaypoint();
        Cfg().gps = oldGps;
    }
    void Metrics(std::ostream& out) const override {
        out << ",\"car_z\":" << carZ << ",\"road_z\":" << roadZ << ",\"start_node\":" << firstNode;
    }
};

static Registration<AirportDecks> airportDecks(__FILE__);
}  // namespace coop::test
