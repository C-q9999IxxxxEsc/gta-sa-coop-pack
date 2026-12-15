#pragma once
#include "Scenario.h"
#include "shared/api/VehicleFuelApi.h"

namespace coop {
extern fuel::Api fuelBridge;
}

namespace coop::test {

// Shared fixture for live Gasoline.asi scenarios. Wraps fuelBridge to observe telemetry
// and optionally inject deterministic fuel seeds or canister key presses.
class GasolineFixture : public Scenario {
protected:
    bool AllowInVehicle() const override { return true; }
    void InstallBridge();
    void SeedFuelOnce(int handle, int fuelValue);
    void PulseBuyCanister();
    void HoldUseCanister(bool held);
    void EnsureMoney(int32_t minimum);
    bool WarpIntoVehicle(int vehicleHandle);
    bool FindStreamedPump(game::CVector center, float radius, fuel::Position& outPump);
    bool GroundUnderCanopy(game::CVector& point);

    int vehHandle = -1;
    int32_t lastReportedHandle = -1;
    int32_t lastFuel = -1;
    int32_t initialMoney = 0;
    uint8_t lastStalled = 0;
    uint8_t lastRefueling = 0;
    uint8_t lastHasCanister = 0;
    int engineOffCalls = 0;
    int engineOnCalls = 0;
    int moneyDeltaTotal = 0;
    bool sawTelemetry = false;

private:
    fuel::Api real{};
    bool hooked = false;
    bool pendingBuy = false;
    bool holdingUse = false;
    int32_t pendingForceHandle = -1;
    int32_t pendingForceFuel = -1;

    static GasolineFixture* active;
    static void __cdecl OnReport(int32_t handle, uint16_t netId, int32_t fuel, uint8_t stalled, uint8_t refueling,
                                 uint8_t hasCanister);
    static int __cdecl OnTestOverride(uint8_t* buyPressed, uint8_t* useHeld, int32_t* forceHandle, int32_t* forceFuel);
    static int __cdecl OnSetEngine(uint32_t world, int32_t handle, uint8_t on, float rotorCap);
    static int __cdecl OnChargeMoney(uint32_t world, int32_t delta);

    void Observe() override;
    void Reset() override;
    void Details(std::ostream& out) const override;
    void Metrics(std::ostream& out) const override;
};

}  // namespace coop::test
