#include <algorithm>
#include <cmath>

#include "../../PedRideHelpers.h"
#include "../../Scenario.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop::test {

// The player's own car: start with the shortcut, take over, keep recording for 10 s, start again, arrive.
struct SelfDrivingDriverSeat final : Scenario {
    static constexpr game::CVector kCarStart{-2006.0f, 128.0f, 27.6f};
    static constexpr game::CVector2D kWaypoint{-2151.0f, -74.0f};
    enum Phase { Off, Passenger, Driving, Stopping, TakenOver };

    int carHandle = -1;
    bool oldGps = true, savedGps = false;
    uint64_t takenOverMs = 0, recordedAfterMs = 0;
    float maxDrivenM = 0.0f;
    selfdrive::probe::SessionState state{};
    selfdrive::probe::GetSessionStateFn getState = nullptr;
    selfdrive::probe::PressKeysFn press = nullptr;

    bool AllowInVehicle() const override { return true; }

    bool Seated() const {
        auto* me = game::FindPlayerPed(0);
        auto* car = game::GetVehicle(carHandle);
        return me && car && me->InVehicle() && me->Vehicle() == car && car->Driver() == me;
    }

    void Plan() override {
        oldGps = Cfg().gps;
        savedGps = true;
        Cfg().gps = true;
        pedride::ClearMapWaypoint();
        fixture.QuietStreet();
        fixture.Teleport({kCarStart.x + 3.5f, kCarStart.y, kCarStart.z});

        Setup("seat-player", "put the player behind the wheel with a waypoint set", 12000, [this] {
            using namespace selfdrive::probe;
            getState = pedride::FindModExport<GetSessionStateFn>(L"SelfDriving", L"SelfDriving.asi",
                                                                 "SelfDrivingGetSessionStateV1");
            press = pedride::FindModExport<PressKeysFn>(L"SelfDriving", L"SelfDriving.asi", "SelfDrivingPressKeysV1");
            if (!getState || !press || !fixture.Stream({422})) return false;
            game::CVector pos = kCarStart;
            if (!fixture.Ground(pos)) return false;
            carHandle = fixture.Vehicle(422, pos);
            if (carHandle < 0) return false;
            game::script::Cmd(game::script::OP_SET_CAR_HEADING).I(carHandle).F(180.0f).Run();
            game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(carHandle).Run();
            if (!Expect(Seated() && pedride::SetMapWaypoint(kWaypoint), "could not seat the player")) return false;
            press(kRecord | kAutoDrive);
            return true;
        });
        Wait("drive", "the AI drives and records", 12000, [this] {
            if (state.phase != Driving || !state.recording || !state.inControl || maxDrivenM < 25.0f) return false;
            Record("driving my car");
            press(selfdrive::probe::kAutoDrive);
            return true;
        });
        Wait("take-over", "the player has control and the recording continues", 2000, [this] {
            if (state.phase != TakenOver || !state.recording || state.inControl) return false;
            takenOverMs = NowMs();
            Record("took over");
            return true;
        });
        Wait("recording-ends", "the recording stops after 10 seconds", 13000, [this] {
            if (state.phase != Off) return false;
            recordedAfterMs = NowMs() - takenOverMs;
            Record("recording ended");
            press(selfdrive::probe::kAutoDrive);
            return true;
        });
        Wait("drive-again", "the AI drives on", 3000, [this] {
            if (state.phase != Driving || !state.inControl) return false;
            Record("driving again");
            return true;
        });
        Wait("arrive", "the AI stops at the waypoint and lets go", 40000, [this] {
            if (state.phase != Off) return false;
            auto* car = game::GetVehicle(carHandle);
            const auto pos = car ? car->GetPosition() : game::CVector{};
            if (!Expect(car && std::hypot(pos.x - kWaypoint.x, pos.y - kWaypoint.y) < 45.0f &&
                        car->MoveSpeed().Length() * 50.0f < 1.0f, "the trip ended before the waypoint")) return false;
            Record("stopped at waypoint");
            return true;
        });
    }

    void Observe() override {
        if (press) press(selfdrive::probe::kNoKeys);  // keep the unfocused window active
        state.size = sizeof(state);
        if (getState) getState(&state);
        if (auto* car = game::GetVehicle(carHandle)) {
            const auto pos = car->GetPosition();
            maxDrivenM = std::max(maxDrivenM, std::hypot(pos.x - kCarStart.x, pos.y - kCarStart.y));
        }
    }

    void Reset() override {
        pedride::ClearMapWaypoint();
        if (savedGps) Cfg().gps = oldGps;
        savedGps = false;
    }

    void Details(std::ostream& out) const override {
        out << ",\"phase\":" << int(state.phase) << ",\"seated\":" << int(Seated());
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"max_driven_m\":" << maxDrivenM << ",\"recorded_after_ms\":" << recordedAfterMs;
    }
};

static Registration<SelfDrivingDriverSeat> selfDrivingDriverSeat(__FILE__);

}  // namespace coop::test
