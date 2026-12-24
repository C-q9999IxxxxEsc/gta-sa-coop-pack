#include <algorithm>
#include <cmath>
#include <cstdio>

#include "../../PedRideHelpers.h"
#include "../../Scenario.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop::test {

// The player's car drives one requested route in Hurry with live traffic:
// "model x y z heading pinX pinY speedMps driveM limitS record". A driveM above 0 ends the drive after that many metres.
// It ends on arrival, when stuck, wrecked or out of time. All of these are measurements.
struct SelfDrivingRouteDrive final : Scenario {
    enum Phase { Off, Passenger, Driving, Stopping, TakenOver };
    static constexpr uint32_t kTrafficMs = 8000;
    // Over 116 recorded rides, no car that got away had stood longer than 33.6 s; at 15 s, 9 would have been cut off.
    static constexpr uint32_t kStuckMs = 35000;
    static constexpr float kStuckRadius = 8.0f;
    static constexpr int kDrivingSkill = 160;

    int model = 0, carHandle = -1, record = 0;
    uint32_t limitMs = 0;
    float startMps = 0, driveM = 0, drivenM = 0;
    game::CVector start{}, anchor{}, last{};
    game::CVector2D pin{};
    float headingDeg = 0;
    const char* outcome = "";
    bool arrived = false, prepared = false, oldGps = true;
    int oldSkill = 0, hits = 0;
    float oldHealth = 100, oldArmour = 0;
    uint32_t readyAt = 0, drivingAt = 0, travel = 0, sampleAt = 0, anchorAt = 0;
    float health = 1000, remaining = 0, topMps = 0;
    selfdrive::probe::SessionState state{};
    selfdrive::probe::GetSessionStateFn getState = nullptr;
    selfdrive::probe::PressKeysFn press = nullptr;

    bool AllowInVehicle() const override { return true; }

    // The same start in a fresh game and after any number of drives. Reset() restores what a drive changes.
    void PrepareWorld() {
        using game::script::Cmd;
        auto* me = game::FindPlayerPed(0);
        oldGps = Cfg().gps;
        oldHealth = me->Health();
        oldArmour = me->Armour();
        Cmd(0x0652).I(kDrivingSkill).Out(&oldSkill).Run();  // GET_INT_STAT
        prepared = true;
        Cfg().gps = true;
        Cmd(0x01F0).I(0).Run();  // SET_MAX_WANTED_LEVEL: a star would abort the case
        Cmd(0x0395).F(0.0f).F(0.0f).F(0.0f).F(5000.0f).I(1).Run();  // CLEAR_AREA: traffic, wrecks and fires, whole map
        Cmd(game::script::OP_SET_TIME_OF_DAY).I(12).I(0).Run();
        Cmd(game::script::OP_FORCE_WEATHER_NOW).I(1).Run();  // sunny: rain changes grip
        pedride::ClearMapWaypoint();
    }

    void Plan() override {
        float limitS = 0;
        const bool ok = std::sscanf(Args().c_str(), "%d %f %f %f %f %f %f %f %f %f %d", &model, &start.x, &start.y,
                                    &start.z, &headingDeg, &pin.x, &pin.y, &startMps, &driveM, &limitS, &record) == 11;
        limitMs = uint32_t(limitS * 1000);
        if (ok) {
            PrepareWorld();
            fixture.Teleport({start.x + 3.0f, start.y, start.z + 1.0f});
        }
        Setup("seat-player", "player behind the wheel with the pin set", 20000, [this, ok] {
            using namespace selfdrive::probe;
            if (!Expect(ok, "missing or invalid route in the request")) return false;
            getState = pedride::FindModExport<GetSessionStateFn>(L"SelfDriving", L"SelfDriving.asi",
                                                                 "SelfDrivingGetSessionStateV1");
            press = pedride::FindModExport<PressKeysFn>(L"SelfDriving", L"SelfDriving.asi", "SelfDrivingPressKeysV1");
            if (!getState || !press || !fixture.Stream({model})) return false;
            game::CVector pos = start;
            if (!fixture.Ground(pos)) return false;
            carHandle = fixture.Vehicle(model, pos, true);
            if (carHandle < 0) return false;
            game::script::Cmd(game::script::OP_SET_CAR_HEADING).I(carHandle).F(headingDeg).Run();
            game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(carHandle).Run();
            return Expect(pedride::SetMapWaypoint(pin), "could not set the waypoint");
        });
        Setup("traffic", "8 s for traffic to fill in", 20000, [this] {
            if (!readyAt) readyAt = frame.gameTime;
            if (frame.gameTime - readyAt < kTrafficMs) return false;
            press(selfdrive::probe::kAutoDrive | (record ? selfdrive::probe::kRecord : 0));
            return true;
        });
        Wait("begin", "AI in control", 5000, [this] {
            if (state.phase != Driving || !state.inControl) return false;
            press(selfdrive::probe::kHurry);
            auto* car = game::GetVehicle(carHandle);
            if (!Expect(car && car->Matrix(), "car lost")) return false;
            if (startMps > 0) car->MoveSpeed() = car->Matrix()->forward * (startMps / 50.0f);
            last = car->GetPosition();
            drivingAt = frame.gameTime;
            Record("driving");
            return true;
        });
        Wait("route", "the drive ends", limitMs + 20000, [this] { return Drive(); });
        Wait("flush", "recording closed", 3000, [this] { return !state.recording || arrived; });
    }

    bool Drive() {
        auto* car = game::GetVehicle(carHandle);
        if (!Expect(car, "car lost")) return false;
        const auto p = car->GetPosition();
        travel = frame.gameTime - drivingAt;
        drivenM += (p - last).Length2D();
        last = p;
        remaining = std::hypot(p.x - pin.x, p.y - pin.y);
        topMps = std::max(topMps, car->MoveSpeed().Length2D() * 50.0f);
        if (car->Health() < health - 5) {
            ++hits;
            Record("damage");
        }
        health = std::min(health, car->Health());
        if (travel >= sampleAt) {
            Record("progress");
            sampleAt = travel + 1000;
        }
        if (!anchorAt || (p - anchor).Length2D() > kStuckRadius) {
            anchor = p;
            anchorAt = frame.gameTime;
        }
        if (state.phase == Stopping) arrived = true;
        if (state.phase == Off) outcome = arrived ? "arrived" : "ended early";
        else if (health < 250) outcome = "wrecked";
        else if (driveM > 0 && drivenM >= driveM) outcome = "arrived";
        else if (frame.gameTime - anchorAt > kStuckMs) outcome = "stuck";
        else if (travel > limitMs) outcome = "time limit";
        else return false;
        Record(outcome);
        if (state.phase != Off && state.recording) press(selfdrive::probe::kRecord);  // stop recording, keep the file
        return true;
    }

    void Observe() override {
        if (press) press(selfdrive::probe::kNoKeys);  // keep the unfocused window active
        state.size = sizeof(state);
        if (getState) getState(&state);
    }

    void Reset() override {
        if (!prepared) return;
        prepared = false;
        using game::script::Cmd;
        pedride::ClearMapWaypoint();
        Cfg().gps = oldGps;
        Cmd(0x01B7).Run();  // RELEASE_WEATHER
        Cmd(0x0110).I(0).Run();  // CLEAR_WANTED_LEVEL
        Cmd(0x01F0).I(6).Run();
        Cmd(0x0629).I(kDrivingSkill).I(oldSkill).Run();  // SET_INT_STAT
        auto* me = game::FindPlayerPed(0);
        if (me && me->Health() > 0) {  // never revive: a death must discard this game
            me->Health() = oldHealth;
            me->Armour() = oldArmour;
        }
    }

    void Details(std::ostream& out) const override {
        auto* car = game::GetVehicle(carHandle);
        const auto p = car ? car->GetPosition() : game::CVector{};
        out << ",\"phase\":" << int(state.phase) << ",\"hurry\":" << int(state.hurry) << ",\"x\":" << p.x
            << ",\"y\":" << p.y << ",\"z\":" << p.z;
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"outcome\":\"" << outcome << "\",\"travel_ms\":" << travel << ",\"damage_events\":" << hits
            << ",\"health\":" << health << ",\"remaining_m\":" << remaining << ",\"driven_m\":" << drivenM << ",\"top_mps\":" << topMps;
    }
};

static Registration<SelfDrivingRouteDrive> selfDrivingRouteDrive(__FILE__);

}  // namespace coop::test
