#include "../../GasolineFixture.h"

namespace coop::test {

// Teleports to Idlewood gas station, locates a live streamed pump via nearPump, spawns a stopped stalled car
// beside the pump, and verifies Gasoline.asi refuels to 1000, charges money, and restarts native EngineOn().
struct StationRefuel final : GasolineFixture {
    fuel::Position pump{};
    bool seeded = false;

    void Plan() override {
        InstallBridge();
        fixture.QuietStreet();
        EnsureMoney(1000);
        fixture.Teleport({1944.852f, -1769.554f, 13.5f});
        Setup("pump", "locate streamed Idlewood gas pump and spawn stalled car beside it", 12000, [this] {
            if (!fixture.Stream({445})) return false;
            if (!FindStreamedPump({1944.852f, -1769.554f, 13.5f}, 15.0f, pump)) return false;
            game::CVector spot{pump.x + 2.4f, pump.y, pump.z};
            if (!GroundUnderCanopy(spot)) return false;
            vehHandle = fixture.Vehicle(445, spot);
            if (!Expect(vehHandle >= 0, "car spawn failed")) return false;
            if (!Expect(WarpIntoVehicle(vehHandle), "warp into car failed")) return false;
            if (auto* v = game::GetVehicle(vehHandle)) {
                v->MoveSpeed() = {0.0f, 0.0f, 0.0f};
                v->SetEngineOn(false);
            }
            return true;
        });
        Wait("seed", "Gasoline.asi tracks car and accepts empty stalled seed", 3000, [this] {
            if (!sawTelemetry || lastReportedHandle != vehHandle) return false;
            if (!seeded) {
                SeedFuelOnce(vehHandle, 30);
                seeded = true;
                Record("seed stalled empty");
            }
            return true;
        });
        Wait("restart", "refueling crosses 55 and restarts stalled engine", 5000, [this] {
            auto* v = game::GetVehicle(vehHandle);
            if (!Expect(v != nullptr, "vehicle disappeared")) return false;
            return lastFuel >= 55 && v->EngineOn() && engineOnCalls >= 1;
        });
        Wait("full", "tank reaches 1000 and player money was charged", 25000, [this] {
            return lastFuel == 1000 && moneyDeltaTotal < 0;
        });
    }
};

static Registration<StationRefuel> stationRefuel(__FILE__);

}  // namespace coop::test
