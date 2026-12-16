#include "../../GasolineFixture.h"

namespace coop::test {

// Teleports player on foot beside a live Idlewood gas pump, buys a fuel canister ($150),
// then warps into a stalled empty car away from pumps, holds canister use key for 2s,
// and verifies fuel fills to 1000 and native engine restarts.
struct CanisterBuyAndRefuel final : GasolineFixture {
    fuel::Position pump{};
    bool buySent = false;
    bool seeded = false;

    void Plan() override {
        InstallBridge(fueltrace::Canister);
        fixture.QuietStreet();
        EnsureMoney(1000);
        fixture.Teleport({1944.852f, -1769.554f, 13.5f});
        Setup("at-pump", "stand on foot within 3m of live gas pump", 12000, [this] {
            if (!fixture.Stream({445})) return false;
            if (!FindStreamedPump({1944.852f, -1769.554f, 13.5f}, 15.0f, pump)) return false;
            game::CVector footSpot{pump.x + 1.6f, pump.y, pump.z};
            if (!GroundUnderCanopy(footSpot)) return false;
            fixture.Teleport(footSpot);
            return true;
        });
        Wait("buy", "purchase fuel canister for $150", 4000, [this] {
            auto* me = game::FindPlayerPed(0);
            if (!me || me->MoveSpeed().Length() * 50.0f >= 0.10f) return false;
            if (!buySent) {
                PulseBuyCanister();
                buySent = true;
                Record("pulse buy canister");
            }
            return lastHasCanister == 1 && moneyDeltaTotal == -150;
        });
        Setup("spawn-car", "spawn stalled car away from pumps and warp player in", 8000, [this] {
            game::CVector away{1958.0f, -1769.0f, 13.5f};
            if (!fixture.Ground(away)) return false;
            vehHandle = fixture.Vehicle(445, away);
            if (!Expect(vehHandle >= 0, "car spawn failed")) return false;
            if (!Expect(WarpIntoVehicle(vehHandle), "warp into car failed")) return false;
            if (auto* v = game::GetVehicle(vehHandle)) {
                v->MoveSpeed() = {0.0f, 0.0f, 0.0f};
                v->SetEngineOn(false);
            }
            return true;
        });
        Wait("use-canister", "hold use key for 2s to refill stalled tank to 1000 and restart engine", 6000, [this] {
            auto* v = game::GetVehicle(vehHandle);
            if (!Expect(v != nullptr, "vehicle disappeared")) return false;
            if (!seeded && lastReportedHandle == vehHandle) {
                SeedFuelOnce(vehHandle, 30);
                seeded = true;
                HoldUseCanister(true);
                Record("seed stalled and hold canister");
                return false;
            }
            if (seeded && lastHasCanister == 0 && lastFuel == 1000 && v->EngineOn() && engineOnCalls >= 1) {
                HoldUseCanister(false);
                return true;
            }
            return false;
        });
    }
};

static Registration<CanisterBuyAndRefuel> canisterBuyAndRefuel(__FILE__);

}  // namespace coop::test
