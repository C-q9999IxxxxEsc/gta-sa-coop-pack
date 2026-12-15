#include "GasolineFixture.h"

#include "shared/game/Script.h"

namespace coop::test {
using namespace game;
using namespace game::script;

GasolineFixture* GasolineFixture::active = nullptr;

void GasolineFixture::InstallBridge() {
    if (hooked) return;
    real = fuelBridge;
    active = this;
    fuelBridge.reportState = OnReport;
    fuelBridge.testOverride = OnTestOverride;
    fuelBridge.setEngine = OnSetEngine;
    fuelBridge.chargeMoney = OnChargeMoney;
    hooked = true;
}

void GasolineFixture::SeedFuelOnce(int handle, int fuelValue) {
    pendingForceHandle = handle;
    pendingForceFuel = fuelValue;
}

void GasolineFixture::PulseBuyCanister() {
    pendingBuy = true;
}

void GasolineFixture::HoldUseCanister(bool held) {
    holdingUse = held;
}

void GasolineFixture::EnsureMoney(int32_t minimum) {
    if (auto* info = PlayerInfo(0)) {
        if (info->money < minimum) info->money = minimum;
        initialMoney = info->money;
    }
}

bool GasolineFixture::WarpIntoVehicle(int handle) {
    if (handle < 0 || !GetVehicle(handle)) return false;
    Cmd(OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(handle).Run();
    auto* me = FindPlayerPed(0);
    return me && me->InVehicle() && me->Vehicle() == GetVehicle(handle);
}

bool GasolineFixture::FindStreamedPump(CVector center, float radius, fuel::Position& outPump) {
    return real.nearPump && real.nearPump({center.x, center.y, center.z}, radius, &outPump) != 0;
}

bool GasolineFixture::GroundUnderCanopy(CVector& point) {
    bool found = false;
    float z = Call<0x5696C0, float>(point.x, point.y, point.z + 1.0f, &found, (CEntity**)nullptr);
    if (!found || std::abs(z - point.z) >= 2.0f) return false;
    point.z = z;
    return true;
}

void __cdecl GasolineFixture::OnReport(int32_t handle, uint16_t netId, int32_t fuelVal, uint8_t stalled,
                                       uint8_t refueling, uint8_t hasCanister) {
    if (auto* self = active) {
        bool changed = !self->sawTelemetry || self->lastFuel != fuelVal || self->lastStalled != stalled ||
                       self->lastRefueling != refueling || self->lastHasCanister != hasCanister ||
                       self->lastReportedHandle != handle;
        self->sawTelemetry = true;
        self->lastReportedHandle = handle;
        self->lastFuel = fuelVal;
        self->lastStalled = stalled;
        self->lastRefueling = refueling;
        self->lastHasCanister = hasCanister;
        if (changed) self->Record("fuel state");
    }
    if (active && active->real.reportState) {
        active->real.reportState(handle, netId, fuelVal, stalled, refueling, hasCanister);
    }
}

int __cdecl GasolineFixture::OnTestOverride(uint8_t* buyPressed, uint8_t* useHeld, int32_t* forceHandle,
                                            int32_t* forceFuel) {
    auto* self = active;
    if (!self) return 0;
    bool any = false;
    if (buyPressed) {
        *buyPressed = self->pendingBuy ? 1 : 0;
        if (self->pendingBuy) {
            self->pendingBuy = false;
            any = true;
        }
    }
    if (useHeld) {
        *useHeld = self->holdingUse ? 1 : 0;
        if (self->holdingUse) any = true;
    }
    if (forceHandle && forceFuel) {
        *forceHandle = self->pendingForceHandle;
        *forceFuel = self->pendingForceFuel;
        if (self->pendingForceHandle >= 0 && self->pendingForceFuel >= 0) {
            self->pendingForceHandle = -1;
            self->pendingForceFuel = -1;
            any = true;
        }
    }
    return any ? 1 : 0;
}

int __cdecl GasolineFixture::OnSetEngine(uint32_t world, int32_t handle, uint8_t on, float rotorCap) {
    auto* self = active;
    int rc = self && self->real.setEngine ? self->real.setEngine(world, handle, on, rotorCap) : 0;
    if (self && rc) {
        if (on) ++self->engineOnCalls;
        else ++self->engineOffCalls;
        self->Record(on ? "engine on" : "engine off");
    }
    return rc;
}

int __cdecl GasolineFixture::OnChargeMoney(uint32_t world, int32_t delta) {
    auto* self = active;
    int rc = self && self->real.chargeMoney ? self->real.chargeMoney(world, delta) : 0;
    if (self && rc) {
        self->moneyDeltaTotal += delta;
        self->Record("charge money");
    }
    return rc;
}

void GasolineFixture::Observe() {}

void GasolineFixture::Reset() {
    if (hooked) {
        fuelBridge = real;
        active = nullptr;
        hooked = false;
    }
    holdingUse = false;
    pendingBuy = false;
    pendingForceHandle = -1;
    pendingForceFuel = -1;
}

void GasolineFixture::Details(std::ostream& out) const {
    auto* v = vehHandle >= 0 ? GetVehicle(vehHandle) : nullptr;
    auto* info = PlayerInfo(0);
    out << ",\"veh_handle\":" << vehHandle
        << ",\"fuel\":" << lastFuel
        << ",\"stalled\":" << int(lastStalled)
        << ",\"refueling\":" << int(lastRefueling)
        << ",\"canister\":" << int(lastHasCanister)
        << ",\"engine_on\":" << (v ? int(v->EngineOn()) : -1)
        << ",\"money\":" << (info ? info->money : -1);
}

void GasolineFixture::Metrics(std::ostream& out) const {
    out << ",\"engine_off_calls\":" << engineOffCalls
        << ",\"engine_on_calls\":" << engineOnCalls
        << ",\"money_delta\":" << moneyDeltaTotal
        << ",\"final_fuel\":" << lastFuel;
}

}  // namespace coop::test
