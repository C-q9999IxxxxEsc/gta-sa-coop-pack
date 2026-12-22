#include <algorithm>
#include <cmath>

#include "../../PedRideHelpers.h"
#include "../../Scenario.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop::test {

// Bumper to bumper between two occupied cars. The AI must push its way out instead of waiting forever.
struct SelfDrivingBoxedIn final : Scenario {
    static constexpr game::CVector kCarStart{-2006.0f, 128.0f, 27.6f};
    static constexpr game::CVector2D kWaypoint{-2151.0f, -74.0f};
    static constexpr int kCar = 402, kDriver = 7;
    static constexpr float kSpacing = 5.75f;  // the car is 5.67 m long

    std::array<int, 3> cars{-1, -1, -1};  // mine, ahead, behind
    std::array<int, 3> drivers{-1, -1, -1};
    bool oldGps = true, savedGps = false;
    uint64_t startedMs = 0, freeAfterMs = 0;
    float movedM = 0.0f, pushedM = 0.0f, health = 0.0f;
    selfdrive::probe::SessionState state{};
    selfdrive::probe::GetSessionStateFn getState = nullptr;
    selfdrive::probe::PressKeysFn press = nullptr;

    bool AllowInVehicle() const override { return true; }

    static float StartY(int i) { return kCarStart.y + (i == 1 ? -kSpacing : i == 2 ? kSpacing : 0.0f); }

    void Plan() override {
        oldGps = Cfg().gps;
        savedGps = true;
        Cfg().gps = true;
        pedride::ClearMapWaypoint();
        fixture.QuietStreet();
        fixture.Teleport({kCarStart.x + 3.5f, kCarStart.y, kCarStart.z});

        Setup("box-in", "put the player between two occupied cars with a waypoint set", 12000, [this] {
            using namespace selfdrive::probe;
            getState = pedride::FindModExport<GetSessionStateFn>(L"SelfDriving", L"SelfDriving.asi",
                                                                 "SelfDrivingGetSessionStateV1");
            press = pedride::FindModExport<PressKeysFn>(L"SelfDriving", L"SelfDriving.asi", "SelfDrivingPressKeysV1");
            if (!getState || !press || !fixture.Stream({kCar, kDriver})) return false;
            for (int i = 0; i < 3; ++i) {
                game::CVector pos{kCarStart.x, StartY(i), kCarStart.z};
                if (!fixture.Ground(pos)) return false;
                cars[i] = fixture.Vehicle(kCar, pos, true);
                if (cars[i] < 0) return false;
                game::script::Cmd(game::script::OP_SET_CAR_HEADING).I(cars[i]).F(180.0f).Run();
                if (!i) continue;
                drivers[i] = fixture.Civilian(kDriver, {pos.x + 3.0f, pos.y, pos.z});
                if (drivers[i] < 0) return false;
                game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(drivers[i]).I(cars[i]).Run();
            }
            game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(cars[0]).Run();
            if (!Expect(pedride::SetMapWaypoint(kWaypoint), "could not set the waypoint")) return false;
            press(kRecord | kAutoDrive);
            startedMs = NowMs();
            return true;
        });
        Wait("driving", "the AI takes the wheel", 3000, [this] {
            if (state.phase != 2 || !state.inControl) return false;
            Record("started boxed in");
            return true;
        });
        Wait("free", "the car gets 15 m away", 25000, [this] {
            if (movedM < 15.0f) return false;
            freeAfterMs = NowMs() - startedMs;
            Record("got out");
            return true;
        });
    }

    void Observe() override {
        if (press) press(selfdrive::probe::kNoKeys);  // keep the unfocused window active
        state.size = sizeof(state);
        if (getState) getState(&state);
        for (int i = 0; i < 3; ++i) {
            auto* car = game::GetVehicle(cars[i]);
            if (!car) continue;
            const auto pos = car->GetPosition();
            const float moved = std::hypot(pos.x - kCarStart.x, pos.y - StartY(i));
            if (i) pushedM = std::max(pushedM, moved);
            else movedM = moved, health = car->Health();
        }
    }

    void Reset() override {
        pedride::ClearMapWaypoint();
        if (savedGps) Cfg().gps = oldGps;
        savedGps = false;
    }

    void Details(std::ostream& out) const override {
        out << ",\"phase\":" << int(state.phase) << ",\"moved_m\":" << movedM << ",\"pushed_m\":" << pushedM;
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"free_after_ms\":" << freeAfterMs << ",\"pushed_m\":" << pushedM << ",\"health\":" << health;
    }
};

static Registration<SelfDrivingBoxedIn> selfDrivingBoxedIn(__FILE__);

}  // namespace coop::test
