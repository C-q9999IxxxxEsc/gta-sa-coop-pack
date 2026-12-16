#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "VehicleFuelApi.h"
#include "NativeCases.h"
#include "config.h"
#include "coop_sync.h"
#include "fuel_sim.h"
#include "hud.h"
#include "sound.h"
#include "stations.h"

namespace {

using namespace gasoline;

struct FakeWorld {
    fuel::Frame frame{};
    bool hasPlayerVeh = false;
    fuel::Vehicle playerVeh{};
    std::map<int32_t, fuel::Vehicle> byHandle;
    std::map<uint16_t, fuel::Vehicle> byNetId;
    bool hasPump = false;
    fuel::Position pumpPos{};

    int engineSetCalls = 0;
    uint8_t lastEngineOn = 1;
    float lastRotorCap = 0.0f;
    int moneyCharges = 0;

    struct SentPacket {
        uint8_t channel;
        uint32_t tag;
        std::vector<uint8_t> bytes;
    };
    std::vector<SentPacket> sent;

    FakeWorld() {
        frame.world = 1;
        frame.gameTime = 10000;
        frame.now = 10000;
        frame.playerMoney = 500;
        frame.screenW = 1280;
        frame.screenH = 720;
        frame.ready = 1;
        frame.hudVisible = 1;
        frame.foreground = 1;
        frame.partnerCheats = 1;
        frame.playerAlive = 1;
        frame.playerControllable = 1;
        frame.playerOnFoot = 1;
        frame.playerStopped = 1;
    }

    void Advance(uint32_t dtMs) {
        frame.now += dtMs;
        if (!frame.paused && !frame.menuActive) frame.gameTime += dtMs;
    }

    void PutVehicle(const fuel::Vehicle& v, bool playerInIt = true) {
        byHandle[v.handle] = v;
        if (v.netId != 0) byNetId[v.netId] = v;
        if (playerInIt) {
            hasPlayerVeh = true;
            playerVeh = v;
            frame.playerOnFoot = 0;
            frame.playerPos = v.pos;
        }
    }

    void LeaveVehicle() {
        hasPlayerVeh = false;
        frame.playerOnFoot = 1;
    }
};

FakeWorld* g_w = nullptr;

void __cdecl FakeFrame(fuel::Frame* out) { *out = g_w->frame; }

int __cdecl FakePlayerVeh(fuel::Vehicle* out) {
    if (!g_w->hasPlayerVeh) return 0;
    *out = g_w->playerVeh;
    return 1;
}

int __cdecl FakeResolveHandle(int32_t handle, fuel::Vehicle* out) {
    auto it = g_w->byHandle.find(handle);
    if (it == g_w->byHandle.end()) return 0;
    *out = it->second;
    return 1;
}

int __cdecl FakeResolveNetId(uint16_t netId, fuel::Vehicle* out) {
    auto it = g_w->byNetId.find(netId);
    if (it == g_w->byNetId.end()) return 0;
    *out = it->second;
    return 1;
}

int __cdecl FakeNearestVeh(fuel::Position pos, float radius, fuel::Vehicle* out) {
    float best = radius;
    const fuel::Vehicle* found = nullptr;
    for (const auto& [h, v] : g_w->byHandle) {
        float d = Distance3D(pos, v.pos);
        if (d <= best) {
            best = d;
            found = &v;
        }
    }
    if (!found) return 0;
    *out = *found;
    return 1;
}

int __cdecl FakeNearPump(fuel::Position pos, float radius, fuel::Position* outPump) {
    if (!g_w->hasPump) return 0;
    if (Distance3D(pos, g_w->pumpPos) > radius) return 0;
    if (outPump) *outPump = g_w->pumpPos;
    return 1;
}

int __cdecl FakeSetEngine(uint32_t world, int32_t handle, uint8_t on, float rotorCap) {
    if (world != g_w->frame.world) return 0;
    auto it = g_w->byHandle.find(handle);
    if (it == g_w->byHandle.end() || it->second.isMirror) return 0;
    it->second.engineOn = on;
    if (!on && rotorCap > 0.0f && it->second.rotorSpeed > rotorCap) {
        it->second.rotorSpeed = rotorCap;
    }
    if (it->second.netId != 0) g_w->byNetId[it->second.netId] = it->second;
    if (g_w->hasPlayerVeh && g_w->playerVeh.handle == handle) {
        g_w->playerVeh = it->second;
    }
    ++g_w->engineSetCalls;
    g_w->lastEngineOn = on;
    g_w->lastRotorCap = rotorCap;
    return 1;
}

int __cdecl FakeChargeMoney(uint32_t world, int32_t delta) {
    if (world != g_w->frame.world) return 0;
    if (g_w->frame.playerMoney + delta < 0) return 0;
    g_w->frame.playerMoney += delta;
    ++g_w->moneyCharges;
    return 1;
}

int __cdecl FakeSend(uint8_t ch, uint32_t tag, const void* data, uint32_t len) {
    const auto* b = static_cast<const uint8_t*>(data);
    g_w->sent.push_back({ch, tag, std::vector<uint8_t>(b, b + len)});
    return 1;
}

fuel::Api MakeApi() {
    fuel::Api api{};
    api.size = sizeof(fuel::Api);
    api.version = fuel::Version;
    api.frame = FakeFrame;
    api.playerVehicle = FakePlayerVeh;
    api.resolveHandle = FakeResolveHandle;
    api.resolveNetId = FakeResolveNetId;
    api.nearestVehicle = FakeNearestVeh;
    api.nearPump = FakeNearPump;
    api.setEngine = FakeSetEngine;
    api.chargeMoney = FakeChargeMoney;
    return api;
}

fuel::Vehicle MakeCar(int32_t handle, uint16_t netId = 0, int32_t subclass = 0, uint16_t model = 445) {
    fuel::Vehicle v{};
    v.handle = handle;
    v.netId = netId;
    v.model = model;
    v.subclass = subclass;
    v.valid = 1;
    v.isDriver = 1;
    v.engineOn = 1;
    v.stopped = 1;
    v.health = 1000.0f;
    v.pos = {2490.0f, -1660.0f, 13.5f};
    return v;
}

void TestConfigParsing() {
    const std::string ini =
        "[General]\nEnabled=1\nDebug=1\n"
        "[Settings]\nTime=3500\nOn Mission=1\nOil leaking mod=1\nBike=0\n"
        "[Visual Settings]\nMode=2\nClassic Style=0\nLine Static Color=1\nLine Color=2\nMap Icon R=10\n"
        "[Fuel canister]\nPrice=225\nHoldMs=1500\nBuyKey=0x47\n";
    Config c = LoadConfigFromText(ini);
    assert(c.enabled && c.debug);
    assert(c.timeMs == 3500);
    assert(c.onMission && c.oilLeaking);
    assert(c.trackCar && !c.trackBike);
    assert(c.mode == 2 && !c.classicStyle);
    assert(c.lineStaticColor && c.lineColor == 2);
    assert(c.mapIconR == 10);
    assert(c.canisterPrice == 225 && c.canisterHoldMs == 1500 && c.canisterBuyKey == 0x47);
    assert(KeyName('E') == "E");
    ColorRGBA staticGreen = ComputeFuelBarColor(c, 100);
    assert(staticGreen.r == 0 && staticGreen.g == 255 && staticGreen.b == 0);
}

void TestEligibilityAndSubclasses() {
    Config c;
    assert(IsVehicleEligible(c, 445, 0));   // Car
    assert(IsVehicleEligible(c, 444, 1));   // Big car
    assert(IsVehicleEligible(c, 471, 2));   // Quad
    assert(IsVehicleEligible(c, 487, 3));   // Heli
    assert(IsVehicleEligible(c, 519, 4));   // Plane
    assert(IsVehicleEligible(c, 452, 5));   // Boat
    assert(IsVehicleEligible(c, 522, 9));   // Bike
    assert(!IsVehicleEligible(c, 537, 6));  // Train excluded
    assert(!IsVehicleEligible(c, 509, 10)); // BMX excluded
    assert(!IsVehicleEligible(c, 435, 11)); // Trailer excluded
    assert(!IsVehicleEligible(c, 441, 0));  // RC Bandit excluded
    assert(!IsVehicleEligible(c, 464, 4));  // RC Baron excluded

    // Vortex (539, subclass 4) routes as boat, NOT air.
    assert(IsBoatLike(539, 4));
    assert(!IsAirLike(539, 4));
    assert(IsAirLike(519, 4));
    assert(CanUseCanisterOn(539, 4));
    assert(!CanUseCanisterOn(519, 4));

    c.trackBike = false;
    assert(!IsVehicleEligible(c, 522, 9));
}

void TestInitialSeedingAndPersistence() {
    FakeWorld w;
    g_w = &w;
    auto api = MakeApi();
    FuelSim sim;
    sim.SetRngSeed(12345);

    // Free roam: 400..1000
    auto car1 = MakeCar(0x1001);
    w.PutVehicle(car1);
    sim.Tick(api, {}, FakeSend);
    const FuelRecord* r1 = sim.FindByHandle(0x1001);
    assert(r1 && r1->fuel >= 400 && r1->fuel <= 1000);
    int32_t initialFuel = r1->fuel;

    // Exit and re-enter must preserve fuel without re-rolling.
    w.LeaveVehicle();
    w.Advance(100);
    sim.Tick(api, {}, FakeSend);
    w.PutVehicle(car1);
    w.Advance(100);
    sim.Tick(api, {}, FakeSend);
    assert(sim.FindByHandle(0x1001)->fuel == initialFuel);

    // Garage spawn starts at full tank (1000).
    auto garageCar = MakeCar(0x1002);
    garageCar.isGarageSpawn = 1;
    w.PutVehicle(garageCar);
    w.Advance(33);
    sim.Tick(api, {}, FakeSend);
    assert(sim.FindByHandle(0x1002)->fuel == kGasFull);

    // Mission vehicle (when OnMission enabled) starts in 750..1000.
    Config cfg;
    cfg.onMission = true;
    sim.SetConfig(cfg);
    w.frame.mission = 1;
    auto missionCar = MakeCar(0x1003);
    w.PutVehicle(missionCar);
    w.Advance(33);
    sim.Tick(api, {}, FakeSend);
    const FuelRecord* r3 = sim.FindByHandle(0x1003);
    assert(r3 && r3->fuel >= 750 && r3->fuel <= 1000);
}

void TestFramerateIndependenceAndSpikeClamp() {
    auto runAtStep = [](uint32_t stepMs, uint32_t totalMs) {
        FakeWorld w;
        g_w = &w;
        auto api = MakeApi();
        FuelSim sim;
        auto car = MakeCar(0x2001);
        car.speed = 25.0f;
        car.stopped = 0;
        car.gasPedal = 1.0f;
        w.PutVehicle(car);
        sim.Tick(api, {}, FakeSend);
        sim.ForceSetFuel(0x2001, 0, 800);
        for (uint32_t t = 0; t < totalMs; t += stepMs) {
            w.Advance(stepMs);
            sim.Tick(api, {}, FakeSend);
        }
        return sim.FindByHandle(0x2001)->fuel;
    };

    int32_t fuel30 = runAtStep(33, 10000);
    int32_t fuel60 = runAtStep(16, 10000);
    int32_t fuel125 = runAtStep(8, 10000);
    assert(fuel30 < 800);
    assert(std::abs(fuel30 - fuel60) <= 2);
    assert(std::abs(fuel30 - fuel125) <= 2);

    // Huge 10-second Alt+Tab spike must be clamped to 250 ms max (<= 1 unit burned).
    FakeWorld w;
    g_w = &w;
    auto api = MakeApi();
    FuelSim sim;
    auto car = MakeCar(0x2002);
    car.speed = 30.0f;
    car.stopped = 0;
    car.gasPedal = 1.0f;
    w.PutVehicle(car);
    sim.Tick(api, {}, FakeSend);
    sim.ForceSetFuel(0x2002, 0, 500);
    w.Advance(10000);
    sim.Tick(api, {}, FakeSend);
    assert(sim.FindByHandle(0x2002)->fuel >= 498);
}

void TestConsumptionModifiersAndOilLeak() {
    auto burn = [](float speed, float gas, float health, bool oilLeak) {
        FakeWorld w;
        g_w = &w;
        auto api = MakeApi();
        FuelSim sim;
        Config cfg;
        cfg.oilLeaking = oilLeak;
        sim.SetConfig(cfg);
        auto car = MakeCar(0x2100);
        car.speed = speed;
        car.stopped = speed < 0.1f ? 1 : 0;
        car.gasPedal = gas;
        car.health = health;
        w.PutVehicle(car);
        sim.Tick(api, {}, FakeSend);
        sim.ForceSetFuel(0x2100, 0, 900);
        for (int i = 0; i < 300; ++i) {  // 10s at 30 Hz
            w.Advance(33);
            sim.Tick(api, {}, FakeSend);
        }
        return 900 - sim.FindByHandle(0x2100)->fuel;
    };

    int32_t idle = burn(0.0f, 0.0f, 1000.0f, false);
    int32_t cruise = burn(20.0f, 0.0f, 1000.0f, false);
    int32_t fullThrottle = burn(20.0f, 1.0f, 1000.0f, false);
    int32_t leaking = burn(20.0f, 1.0f, 400.0f, true);
    assert(idle > 0);
    assert(cruise > idle);
    assert(fullThrottle > cruise);
    assert(leaking > fullThrottle);
}

void TestEmptyStallHeliRotorAndSafeRestart() {
    // 1. Helicopter stalls with rotorSpeed cap <= 0.03f AND engineOn = 0.
    FakeWorld w;
    g_w = &w;
    auto api = MakeApi();
    FuelSim sim;
    auto heli = MakeCar(0x3001, 0, 3 /* heli */, 487);
    heli.rotorSpeed = 0.22f;
    w.PutVehicle(heli);
    sim.Tick(api, {}, FakeSend);
    sim.ForceSetFuel(0x3001, 0, kGasEmpty);  // 55: one burn ticks down to 54 -> stall!
    for (int i = 0; i < 80; ++i) {
        w.Advance(33);
        sim.Tick(api, {}, FakeSend);
    }
    assert(w.playerVeh.engineOn == 0);
    assert(w.playerVeh.rotorSpeed <= 0.031f);
    assert(sim.FindByHandle(0x3001)->stalledByFuel);

    // Move heli to Verdant Meadows airport refuel zone -> restarts automatically!
    w.playerVeh.pos = {357.8f, 2539.9f, 16.7f};
    w.byHandle[0x3001] = w.playerVeh;
    for (int i = 0; i < 20; ++i) {
        w.Advance(33);
        sim.Tick(api, {}, FakeSend);
    }
    assert(sim.FindByHandle(0x3001)->fuel > kGasEmpty);
    assert(w.playerVeh.engineOn == 1);
    assert(!sim.FindByHandle(0x3001)->stalledByFuel);

    // 2. Externally turned-off engine (not stalled by fuel) must NOT be overridden.
    auto car = MakeCar(0x3002);
    car.engineOn = 0;
    w.PutVehicle(car);
    w.hasPump = true;
    w.pumpPos = car.pos;
    sim.Tick(api, {}, FakeSend);
    sim.ForceSetFuel(0x3002, 0, 150, false);
    int beforeCalls = w.engineSetCalls;
    for (int i = 0; i < 15; ++i) {
        w.Advance(33);
        sim.Tick(api, {}, FakeSend);
    }
    assert(w.playerVeh.engineOn == 0);
    assert(w.engineSetCalls == beforeCalls);
}

void TestStationRefuelZonesAndMoneyBounds() {
    FakeWorld w;
    g_w = &w;
    auto api = MakeApi();
    FuelSim sim;

    // Ground car near pump with only $12 -> charges never go negative.
    w.frame.playerMoney = 12;
    auto car = MakeCar(0x4001);
    w.hasPump = true;
    w.pumpPos = {car.pos.x + 2.0f, car.pos.y, car.pos.z};
    w.PutVehicle(car);
    sim.Tick(api, {}, FakeSend);
    sim.ForceSetFuel(0x4001, 0, 500);
    for (int i = 0; i < 40; ++i) {  // ~1.3s
        w.Advance(33);
        sim.Tick(api, {}, FakeSend);
    }
    assert(sim.FindByHandle(0x4001)->fuel > 550);
    assert(w.frame.playerMoney == 0);  // Clamped at 0, never negative!

    // With $0 remaining, refueling pauses and noMoneyWarning activates.
    int32_t fuelAtZero = sim.FindByHandle(0x4001)->fuel;
    w.Advance(33);
    sim.Tick(api, {}, FakeSend);
    assert(sim.Hud().noMoneyWarning);
    assert(sim.FindByHandle(0x4001)->fuel == fuelAtZero);

    // Vortex (model 539, subclass 4) refuels at a boat dock, NOT at an airport!
    w.frame.playerMoney = 500;
    w.hasPump = false;
    auto vortex = MakeCar(0x4002, 0, 4 /* plane subclass */, 539 /* Vortex */);
    vortex.pos = {357.8f, 2539.9f, 16.7f};  // Airport
    w.PutVehicle(vortex);
    sim.Tick(api, {}, FakeSend);
    sim.ForceSetFuel(0x4002, 0, 500);
    w.Advance(33);
    sim.Tick(api, {}, FakeSend);
    assert(!sim.Hud().refueling);  // Rejected at airport

    vortex.pos = {192.7418f, -1947.5878f, 1.4659f};  // Santa Maria boat dock
    vortex.speed = 1.5f;  // Boats/Vortex allowed to drift up to < 2.0 m/s
    vortex.stopped = 0;
    w.PutVehicle(vortex);
    w.Advance(33);
    sim.Tick(api, {}, FakeSend);
    assert(sim.Hud().refueling);
}

void TestStationPriceAndRestart() {
    FakeWorld w;
    g_w = &w;
    auto api = MakeApi();
    FuelSim sim;
    auto car = MakeCar(0x4101);
    car.engineOn = 0;
    w.PutVehicle(car);
    w.hasPump = true;
    w.pumpPos = car.pos;
    sim.Tick(api, {}, FakeSend);
    sim.ForceSetFuel(car.handle, 0, 30, true);

    // A full wallet distinguishes $20 from $200 even when both would exhaust
    // the low-balance fixture. Check each payment, not just the final balance.
    for (int tick = 1; tick <= 162; ++tick) {
        w.Advance(100);
        sim.Tick(api, {}, FakeSend);
        int expected = std::min(1000, 30 + 6 * tick);
        assert(sim.FindByHandle(car.handle)->fuel == expected);
        assert(w.playerVeh.engineOn == (expected >= 55));
        assert(w.engineSetCalls == (expected >= 55 ? 1 : 0));
        assert(w.frame.playerMoney == 500 - 20 * (tick / 10));
        assert(w.moneyCharges == tick / 10);
    }
    assert(!sim.Hud().refueling);

    // At 60 units/s the last 15 units take exactly 250 ms. Unlike the
    // 200 ms remainder above this is billable, at a quarter of the price.
    sim.ForceSetFuel(car.handle, 0, 985);
    w.Advance(250);
    sim.Tick(api, {}, FakeSend);
    assert(sim.FindByHandle(car.handle)->fuel == 1000);
    assert(w.frame.playerMoney == 175 && w.moneyCharges == 17);
}

// Compare the simulation to an elapsed-time contract, not its fractional
// accumulators. Include exact boundaries, zero time and long frame stalls.
int FrameStep(Property& p) {
    constexpr int boundaries[] = {0, 1, 16, 33, 249, 250, 251, 1000};
    int i = p.Pick(0, 11);
    return p.Input("dt-ms", i < 8 ? boundaries[i] : p.Pick(1, 350));
}

void PumpBilling(Property& p) {
    FakeWorld w;
    g_w = &w;
    auto api = MakeApi();
    FuelSim sim;
    auto car = MakeCar(0x4101);
    car.engineOn = 0;
    w.PutVehicle(car);
    w.hasPump = true;
    w.pumpPos = car.pos;
    int initial = p.Input("initial-fuel", p.Pick(1, 54));
    int cash = w.frame.playerMoney = p.Input("cash", p.Pick(200, 2000));
    sim.Tick(api, {}, FakeSend);
    sim.ForceSetFuel(car.handle, 0, initial, true);
    int elapsed = 0;
    for (int tick = 1; tick <= 64 && elapsed < 4000; ++tick) {
        p.Input("tick", tick);
        int dt = FrameStep(p);
        w.Advance(dt);
        elapsed += std::min(dt, 250);
        p.Input("elapsed-ms", elapsed);
        sim.Tick(api, {}, FakeSend);
        int fuel = sim.LastFuel();
        int whole = initial + 60 * elapsed / 1000;
        // Floating-point accumulation can land just below a whole unit.
        if (!(elapsed && elapsed % 50 == 0 && fuel == whole - 1))
            p.Check("pump-rate", whole, fuel);
        p.Check("station-price", -20 * (elapsed / 1000), w.frame.playerMoney - cash);
        p.Check("payment-count", elapsed / 1000, w.moneyCharges);
        p.Check("restart", fuel >= 55, w.playerVeh.engineOn);
        p.Check("restart-count", fuel >= 55, w.engineSetCalls);
    }
}

void IdleStall(Property& p) {
    FakeWorld w;
    g_w = &w;
    auto api = MakeApi();
    FuelSim sim;
    auto car = MakeCar(0x4201);
    w.PutVehicle(car);
    sim.Tick(api, {}, FakeSend);
    int initial = p.Input("initial-fuel", p.Pick(55, 58));
    sim.ForceSetFuel(car.handle, 0, initial);
    int announce = p.Input("announce-tick", p.Pick(1, 30));
    int elapsed = 0;
    for (int tick = 1; tick <= 100; ++tick) {
        p.Input("tick", tick);
        if (tick == announce) {
            w.playerVeh.netId = 42;
            w.PutVehicle(w.playerVeh);
        }
        w.frame.paused = p.Input("paused", p.Pick(0, 4) == 0);
        int dt = FrameStep(p);
        w.Advance(dt);
        if (!w.frame.paused) elapsed += std::min(dt, 250);
        p.Input("elapsed-ms", elapsed);
        sim.Tick(api, {}, FakeSend);
        int fuel = std::max(54, initial - elapsed / 2000);
        auto* record = sim.FindByHandle(car.handle);
        if (!record) record = sim.FindByNetId(42);
        p.Check("idle-drain", fuel, record ? record->fuel : -1);
        p.Check("stall", fuel >= 55, w.playerVeh.engineOn);
        p.Check("stall-count", fuel < 55, w.engineSetCalls);
        if (tick >= announce && !w.frame.paused) {
            p.Check("announced-record", 1, sim.FindByNetId(42) != nullptr);
            p.Check("stale-handle", 0, sim.FindByHandle(car.handle) != nullptr);
        }
    }
}

void CanisterInterruption(Property& p) {
    FakeWorld w;
    g_w = &w;
    auto api = MakeApi();
    FuelSim sim;
    w.hasPump = true;
    int cash = w.frame.playerMoney = p.Input("cash", p.Pick(150, 500));
    InputState buy{};
    buy.buyCanisterPressed = true;
    sim.Tick(api, buy, FakeSend);
    p.Check("purchase", 1, sim.HasCanister());
    w.hasPump = false;
    auto car = MakeCar(0x4301);
    car.engineOn = 0;
    w.PutVehicle(car);
    sim.Tick(api, {}, FakeSend);
    sim.ForceSetFuel(car.handle, 0, 30, true);

    int tick = 0;
    auto hold = [&](bool held, int dt, bool complete) {
        p.Input("tick", ++tick);
        p.Input("held", held);
        w.Advance(p.Input("dt-ms", dt));
        InputState input{};
        input.useCanisterHeld = held;
        sim.Tick(api, input, FakeSend);
        p.Check("canister-inventory", !complete, sim.HasCanister());
        p.Check("canister-fuel", complete ? 1000 : 30, sim.LastFuel());
        p.Check("canister-restart", complete, w.engineSetCalls);
        p.Check("canister-price", -150, w.frame.playerMoney - cash);
    };
    // Drop a partially completed hold. The next one must start at zero,
    // remain incomplete at 1999 ms and consume exactly once at 2000 ms.
    auto holdFor = [&](int remaining) {
        while (remaining) {
            int dt = std::min(remaining, p.Pick(1, 250));
            remaining -= dt;
            hold(true, dt, false);
        }
    };
    holdFor(p.Input("first-hold-ms", p.Pick(1, 1999)));
    hold(false, 1, false);
    holdFor(1999);
    hold(true, 1, true);
    hold(true, 1, true);
}

void TestCanisterBuyAndUse() {
    FakeWorld w;
    g_w = &w;
    auto api = MakeApi();
    FuelSim sim;
    w.hasPump = true;
    w.pumpPos = {1944.85f, -1769.55f, 13.5f};
    w.frame.playerPos = {1945.5f, -1769.55f, 13.5f};

    // Insufficient funds ($100 < $150).
    w.frame.playerMoney = 100;
    InputState in{};
    in.buyCanisterPressed = true;
    sim.Tick(api, in, FakeSend);
    assert(!sim.HasCanister());
    assert(w.frame.playerMoney == 100);

    // Buy canister with $200 -> succeeds, deducts $150.
    w.frame.playerMoney = 200;
    w.Advance(33);
    sim.Tick(api, in, FakeSend);
    assert(sim.HasCanister());
    assert(w.frame.playerMoney == 50);

    // Get into a stalled car far from pumps; hold use key for 1s then release -> resets!
    auto car = MakeCar(0x5001);
    car.pos = {0.0f, 0.0f, 10.0f};
    car.engineOn = 0;
    w.PutVehicle(car);
    sim.Tick(api, {}, FakeSend);
    sim.ForceSetFuel(0x5001, 0, 30, true);

    InputState hold{};
    hold.useCanisterHeld = true;
    for (int i = 0; i < 30; ++i) {  // ~1.0s < 2.0s
        w.Advance(33);
        sim.Tick(api, hold, FakeSend);
    }
    assert(sim.HasCanister());
    assert(sim.Hud().canisterHoldProgress > 0.4f);

    // Release -> resets hold progress.
    w.Advance(33);
    sim.Tick(api, {}, FakeSend);
    assert(sim.Hud().canisterHoldProgress == 0.0f);

    // The use sound is a one-tick pulse, on the tick that consumes the canister.
    for (int i = 0; i < 20; ++i) {
        w.Advance(100);
        sim.Tick(api, hold, FakeSend);
        assert(sim.Sound().playCanisterUse == (i == 19));
        assert(sim.HasCanister() == (i < 19));
        assert(w.playerVeh.engineOn == (i == 19));
    }
    assert(sim.FindByHandle(0x5001)->fuel == kGasFull);
    w.Advance(33);
    sim.Tick(api, hold, FakeSend);
    assert(!sim.Sound().playCanisterUse && w.engineSetCalls == 1);
}

void TestCoopSyncHandoffAndPartnerCanister() {
    FakeWorld hostW, guestW;
    hostW.frame.online = 1;
    hostW.frame.isHost = 1;
    hostW.frame.local = 0;
    guestW.frame.online = 1;
    guestW.frame.isHost = 0;
    guestW.frame.local = 1;

    auto api = MakeApi();
    FuelSim hostSim, guestSim;

    auto relay = [&](FakeWorld& fromW, uint8_t fromId, FuelSim& toSim) {
        for (const auto& p : fromW.sent) {
            if (p.tag == kModTag) toSim.Receive(fromId, p.bytes.data(), static_cast<uint32_t>(p.bytes.size()));
        }
        fromW.sent.clear();
    };

    // Host owns car netId=0x0042, burns fuel down to 220, broadcasts to Guest.
    auto hostCar = MakeCar(0x6001, 0x0042);
    hostCar.owner = 0;
    hostCar.isMirror = 0;
    hostW.PutVehicle(hostCar);
    g_w = &hostW;
    hostSim.Tick(api, {}, FakeSend);
    hostSim.ForceSetFuel(0x6001, 0x0042, 220);
    hostCar.speed = 20.0f;
    hostCar.stopped = 0;
    hostW.PutVehicle(hostCar);
    for (int i = 0; i < 60; ++i) {
        hostW.Advance(33);
        hostSim.Tick(api, {}, FakeSend);
    }
    int32_t hostFuel = hostSim.FindByNetId(0x0042)->fuel;
    assert(hostFuel < 220);
    relay(hostW, 0, guestSim);

    // Guest sees car as mirror passenger: displays synced host fuel (within sync quantization),
    // NEVER burns or calls setEngine.
    auto guestMirror = MakeCar(0x7001, 0x0042);
    guestMirror.owner = 0;
    guestMirror.isMirror = 1;
    guestMirror.isDriver = 0;
    guestMirror.isPassenger = 1;
    guestW.PutVehicle(guestMirror);
    g_w = &guestW;
    guestW.Advance(33);
    guestSim.Tick(api, {}, FakeSend);
    // Guest also sends FUEL_QUERY on coming online; relay it to Host -> Host responds with exact current fuel!
    relay(guestW, 1, hostSim);
    g_w = &hostW;
    hostW.Advance(33);
    hostSim.Tick(api, {}, FakeSend);
    hostFuel = hostSim.FindByNetId(0x0042)->fuel;
    relay(hostW, 0, guestSim);
    g_w = &guestW;
    guestW.Advance(33);
    guestSim.Tick(api, {}, FakeSend);

    assert(guestSim.FindByNetId(0x0042) != nullptr);
    assert(guestSim.FindByNetId(0x0042)->fuel == hostFuel);
    assert(guestW.engineSetCalls == 0);

    // Ownership handoff: Guest takes driver seat (becomes owner=1, isMirror=0).
    // Must continue seamlessly from hostFuel (NOT re-roll a random 400..1000 tank!).
    guestMirror.owner = 1;
    guestMirror.isMirror = 0;
    guestMirror.isDriver = 1;
    guestMirror.isPassenger = 0;
    guestW.PutVehicle(guestMirror);
    guestW.Advance(33);
    guestSim.Tick(api, {}, FakeSend);
    assert(guestSim.FindByNetId(0x0042)->fuel == hostFuel);

    // Partner on-foot canister assist: Host has a stalled car; Guest buys canister and refuels Host's mirror!
    hostCar.owner = 0;
    hostCar.isMirror = 0;
    hostCar.stopped = 1;
    hostCar.speed = 0.0f;
    hostCar.engineOn = 0;
    hostW.PutVehicle(hostCar);
    g_w = &hostW;
    hostSim.ForceSetFuel(0x6001, 0x0042, 30, true);

    // Give guest a canister at a pump, then stand next to Host's mirror car.
    guestW.LeaveVehicle();
    guestW.hasPump = true;
    guestW.pumpPos = guestW.frame.playerPos;
    g_w = &guestW;
    InputState buy{};
    buy.buyCanisterPressed = true;
    guestW.Advance(33);
    guestSim.Tick(api, buy, FakeSend);
    assert(guestSim.HasCanister());

    guestW.hasPump = false;
    guestMirror.owner = 0;
    guestMirror.isMirror = 1;
    guestMirror.stopped = 1;
    guestMirror.speed = 0.0f;
    guestMirror.pos = guestW.frame.playerPos;
    guestW.PutVehicle(guestMirror, false);  // On foot next to mirror!
    InputState hold{};
    hold.useCanisterHeld = true;
    for (int i = 0; i < 66; ++i) {
        guestW.Advance(33);
        guestSim.Tick(api, hold, FakeSend);
    }
    assert(!guestSim.HasCanister());
    relay(guestW, 1, hostSim);

    // Host processes FUEL_REQUEST_REFUEL -> refills to 1000 and restarts engine!
    g_w = &hostW;
    hostW.Advance(33);
    hostSim.Tick(api, {}, FakeSend);
    assert(hostSim.FindByNetId(0x0042)->fuel == kGasFull);
    assert(hostW.playerVeh.engineOn == 1);
}

void TestMissionSceneAndPacketSecurity() {
    FakeWorld w;
    w.frame.online = 1;
    w.frame.local = 1;
    g_w = &w;
    auto api = MakeApi();
    FuelSim sim;

    auto car = MakeCar(0x8001, 0x0088);
    car.owner = 1;
    car.isMirror = 0;
    w.PutVehicle(car);
    sim.Tick(api, {}, FakeSend);
    sim.ForceSetFuel(0x8001, 0x0088, 600);

    // Host mission pauses guest fuel burn and hides gauge when OnMission=0.
    w.frame.mission = 1;
    for (int i = 0; i < 100; ++i) {
        w.Advance(33);
        sim.Tick(api, {}, FakeSend);
    }
    assert(sim.FindByNetId(0x0088)->fuel == 600);
    assert(!sim.Hud().showGauge);
    w.frame.mission = 0;

    // Spoofed packet claiming ownerId != sender or trying to overwrite our locally owned vehicle is rejected.
    uint8_t buf[kFuelStateSize];
    EncodeFuelState({0x0088, 10, 0, 2, 999}, buf);
    sim.Receive(2, buf, kFuelStateSize);  // We own 0x0088 locally -> must ignore!
    w.Advance(33);
    sim.Tick(api, {}, FakeSend);
    assert(sim.FindByNetId(0x0088)->fuel == 600);

    // Malformed packets rejected cleanly.
    DecodedPacket dec{};
    uint8_t badVer[kFuelStateSize] = {99, PKT_FUEL_STATE};
    assert(!DecodePacket(2, badVer, sizeof(badVer), dec));
    assert(!DecodePacket(2, buf, 4, dec));

    // World generation change clears stale handle caches cleanly.
    // Reuse the same IDs in a new world. A garage spawn has a deterministic
    // initial value, unlike a random free-roam roll which can also equal 600.
    w.LeaveVehicle();
    w.frame.world = 2;
    w.Advance(33);
    sim.Tick(api, {}, FakeSend);
    assert(!sim.FindByNetId(0x0088));
    car.isGarageSpawn = 1;
    w.PutVehicle(car);
    w.Advance(33);
    sim.Tick(api, {}, FakeSend);
    assert(sim.FindByNetId(0x0088) != nullptr);
    assert(sim.FindByNetId(0x0088)->fuel == kGasFull);
}

void TestNearbyBlipAndAudioSynth() {
    FakeWorld w;
    g_w = &w;
    auto api = MakeApi();
    FuelSim sim;

    // Place car 300 m east of Idlewood gas station (1944.852, -1769.554).
    auto car = MakeCar(0x9001);
    car.pos = {2244.852f, -1769.554f, 13.5f};
    w.PutVehicle(car);
    sim.Tick(api, {}, FakeSend);
    sim.ForceSetFuel(0x9001, 0, 600);  // Above 25% -> no nearby blip.
    w.Advance(33);
    sim.Tick(api, {}, FakeSend);
    assert(sim.NearbyStationIndex() == -1);

    // Drop fuel below 25% (200) -> selects Idlewood (index 0).
    sim.ForceSetFuel(0x9001, 0, 200);
    w.Advance(33);
    sim.Tick(api, {}, FakeSend);
    assert(sim.NearbyStationIndex() == 0);

    // Drive within 100 m (< 150 m clear threshold) -> nearby blip clears.
    car.pos = {2044.852f, -1769.554f, 13.5f};
    w.PutVehicle(car);
    w.Advance(33);
    sim.Tick(api, {}, FakeSend);
    assert(sim.NearbyStationIndex() == -1);

    // Procedural audio clips are non-empty and within [-1, 1].
    for (auto kind : {FuelSound::WarningBeep, FuelSound::RefuelLoop, FuelSound::CanisterPickup, FuelSound::CanisterPour}) {
        auto pcm = SynthesizeFuelClip(kind);
        assert(!pcm.empty());
        for (float s : pcm) assert(s >= -1.01f && s <= 1.01f);
    }
}

}  // namespace

int main(int argc, char** argv) {
    NativeCases run(argc, argv);
    if (run("config-parsing")) TestConfigParsing();
    if (run("eligibility-subclasses")) TestEligibilityAndSubclasses();
    if (run("initial-seeding")) TestInitialSeedingAndPersistence();
    if (run("framerate-independence")) TestFramerateIndependenceAndSpikeClamp();
    if (run("consumption-modifiers")) TestConsumptionModifiersAndOilLeak();
    if (run("empty-stall-and-restart")) TestEmptyStallHeliRotorAndSafeRestart();
    if (run("station-refuel-zones")) TestStationRefuelZonesAndMoneyBounds();
    if (run("station-price-and-restart")) TestStationPriceAndRestart();
    if (run("canister-buy-and-use")) TestCanisterBuyAndUse();
    if (run("coop-handoff-and-partner-canister")) TestCoopSyncHandoffAndPartnerCanister();
    if (run("mission-and-world-reset")) TestMissionSceneAndPacketSecurity();
    if (run("nearby-blip-and-audio")) TestNearbyBlipAndAudioSynth();
    run.Generate("property-pump-billing", PumpBilling);
    run.Generate("property-idle-stall", IdleStall);
    run.Generate("property-canister-interruption", CanisterInterruption);
    return run.Result();
}
