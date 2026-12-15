#include "../../GasolineFixture.h"

namespace coop::test {

// Spawns a car on quiet Grove Street, warps player in as driver, seeds fuel to 57 (just above Gas_empty=55),
// and verifies Gasoline.asi drains fuel to 54 and turns off native CVehicle::EngineOn().
struct FuelDrainAndStall final : GasolineFixture {
    bool seeded = false;

    void Plan() override {
        InstallBridge();
        fixture.QuietStreet();
        fixture.Teleport({2490.0f, -1666.0f, 13.5f});
        Setup("spawn", "spawn car and warp player into driver seat", 10000, [this] {
            game::CVector ground{2496.0f, -1660.0f, 12.5f};
            if (!fixture.Stream({445}) || !fixture.Ground(ground)) return false;
            vehHandle = fixture.Vehicle(445, ground);
            if (!Expect(vehHandle >= 0, "car spawn failed")) return false;
            if (!Expect(WarpIntoVehicle(vehHandle), "warp into car failed")) return false;
            if (auto* v = game::GetVehicle(vehHandle)) v->SetEngineOn(true);
            return true;
        });
        Wait("init", "Gasoline.asi detects player vehicle and initializes fuel", 3000, [this] {
            if (!sawTelemetry || lastReportedHandle != vehHandle || lastFuel < 0) return false;
            if (!seeded) {
                SeedFuelOnce(vehHandle, 57);
                seeded = true;
                Record("seed low fuel");
            }
            return true;
        });
        Wait("stall", "fuel burns below 55 and native engine turns off", 10000, [this] {
            auto* v = game::GetVehicle(vehHandle);
            if (!Expect(v != nullptr, "vehicle disappeared")) return false;
            return lastFuel < 55 && lastStalled == 1 && !v->EngineOn() && engineOffCalls >= 1;
        });
    }
};

static Registration<FuelDrainAndStall> fuelDrainAndStall(__FILE__);

}  // namespace coop::test
