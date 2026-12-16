#include "GasolineFixture.h"

#include "shared/game/Script.h"

namespace coop {
extern void (__cdecl *modPacketObserver)(uint8_t, uint32_t, const void*, uint32_t);
}

namespace coop::test {
using namespace game;
using namespace game::script;

GasolineFixture* GasolineFixture::active = nullptr;

void GasolineFixture::InstallBridge(fueltrace::Scenario scenario) {
    if (hooked) return;
    real = fuelBridge;
    active = this;
    std::memcpy(recorder.header.run, RunId().data(), sizeof(recorder.header.run));
    recorder.header.scenario = scenario;
    modPacketObserver = [](uint8_t, uint32_t tag, const void*, uint32_t) {
        // This adapter only models the solo host. Never silently omit peer inputs.
        if (tag == 0x46534147) active->recorder.header.truncated = 1;
    };
    fuelBridge.frame = [](fuel::Frame* out) {
        active->real.frame(out);
        active->fuelFrame = *out;
    };
    fuelBridge.playerVehicle = [](fuel::Vehicle* out) {
        int ok = active->real.playerVehicle(out);
        if (ok && !active->Finished() && !active->recorder.ticks.empty())
            active->recorder.ticks.back().car = *out;
        return ok;
    };
    fuelBridge.nearPump = [](fuel::Position pos, float radius, fuel::Position* pump) {
        int ok = active->real.nearPump(pos, radius, pump);
        if (!active->Finished() && !active->recorder.ticks.empty())
            active->recorder.ticks.back().pump = int8_t(ok);
        return ok;
    };
    fuelBridge.nearestVehicle = [](fuel::Position pos, float radius, fuel::Vehicle* out) {
        int ok = active->real.nearestVehicle(pos, radius, out);
        if (!active->Finished() && !active->recorder.ticks.empty()) {
            auto& sample = active->recorder.ticks.back();
            sample.nearby = int8_t(ok);
            if (ok) sample.nearest = *out;
        }
        return ok;
    };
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
    // Cleanup runs on the next frame. Freeze the evidence at completion.
    if (auto* self = active; self && !self->Finished()) {
        bool changed = !self->sawTelemetry || self->lastFuel != fuelVal || self->lastStalled != stalled ||
                       self->lastRefueling != refueling || self->lastHasCanister != hasCanister ||
                       self->lastReportedHandle != handle || self->reportedNetId != netId;
        self->sawTelemetry = true;
        self->lastReportedHandle = handle;
        self->reportedNetId = netId;
        self->lastFuel = fuelVal;
        self->lastStalled = stalled;
        self->lastRefueling = refueling;
        self->lastHasCanister = hasCanister;
        // After the trigger every tick matters, including unchanged fuel during a hold.
        if (changed || self->seededInput) self->Record("fuel state");
    }
    if (active && active->real.reportState) {
        active->real.reportState(handle, netId, fuelVal, stalled, refueling, hasCanister);
    }
}

int __cdecl GasolineFixture::OnTestOverride(uint8_t* buyPressed, uint8_t* useHeld, int32_t* forceHandle,
                                            int32_t* forceFuel) {
    auto* self = active;
    if (!self || self->Finished()) return 0;
    // Both the plugin and FuelSim read the frame. Only the simulation consumes
    // this input, once per tick, immediately after its own clock read.
    ++self->tick;
    self->tickMs = self->fuelFrame.now;
    auto& sample = self->recorder.Begin(self->fuelFrame, [](auto& t) { return !t.buy && t.seed < 0; });
    sample.index = self->recorder.header.recorded = self->tick;
    sample.buy = self->pendingBuy;
    sample.held = self->holdingUse;
    sample.seed = self->pendingForceFuel;
    sample.seedHandle = self->pendingForceHandle;
    if (sample.seed >= 0) self->recorder.header.handle = sample.seedHandle;
    bool any = false;
    if (buyPressed) {
        *buyPressed = self->pendingBuy ? 1 : 0;
        if (self->pendingBuy) {
            self->Record("buy applied");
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
            self->seededInput = true;
            self->Record("seed applied");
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
    if (self && rc && !self->Finished()) {
        if (on) ++self->engineOnCalls;
        else ++self->engineOffCalls;
        self->engineTarget = handle;
        self->Record(on ? "engine on" : "engine off");
        self->engineTarget = -1;
    }
    return rc;
}

int __cdecl GasolineFixture::OnChargeMoney(uint32_t world, int32_t delta) {
    auto* self = active;
    int rc = self && self->real.chargeMoney ? self->real.chargeMoney(world, delta) : 0;
    if (self && rc && !self->Finished()) {
        self->moneyDeltaTotal += delta;
        self->Record("charge money");
    }
    return rc;
}

void GasolineFixture::Reset() {
    if (hooked) {
        fuelBridge = real;
        modPacketObserver = nullptr;
        recorder.Flush("fuel.gfl");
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
    fuel::Vehicle car{};
    bool driving = real.playerVehicle(&car) && car.isDriver && !car.isMirror;
    out << ",\"tick\":" << tick << ",\"tick_ms\":" << tickMs
        << ",\"veh_handle\":" << vehHandle << ",\"driver_handle\":" << (driving ? car.handle : -1)
        << ",\"model\":" << car.model << ",\"net_id\":" << car.netId
        << ",\"reported_handle\":" << lastReportedHandle << ",\"reported_net_id\":" << reportedNetId
        << ",\"engine_target\":" << engineTarget
        << ",\"seed_handle\":" << pendingForceHandle << ",\"seed_fuel\":" << pendingForceFuel
        << ",\"hold\":" << int(holdingUse) << ",\"stopped\":" << int(car.stopped)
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
