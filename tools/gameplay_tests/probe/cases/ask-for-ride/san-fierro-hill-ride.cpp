#include <cmath>

#include "../../PedRideHelpers.h"
#include "../../Scenario.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop::test {

// Live GTA SA 1.0 US probe on San Fierro's sloped streets (using Bobcat model 422 from user's repro):
// Verifies pitch-aware world whiskers & drivable-slope filtering prevent false uphill wall stops,
// and route hysteresis keeps the driver cleanly on its committed road route up/down San Fierro hills.
struct AskForRideSanFierroHillRide final : Scenario {
    // San Fierro Doherty -> uphill north-west along Garcia/Queens road toward (-2151, -74) (~220 m with slopes).
    static constexpr game::CVector kCarStart{-2006.0f, 128.0f, 27.6f};
    static constexpr game::CVector kPlayerStart{-2002.5f, 128.0f, 27.6f};
    static constexpr game::CVector2D kWaypoint{-2151.0f, -74.0f};

    int carHandle = -1;
    int driverHandle = -1;
    int wpHandle = 0;
    uint64_t phaseMs = 0;
    bool savedGps = false;
    bool oldGps = true;

    pedrob::api::SetProbeInputFn setInput = nullptr;
    pedrob::api::GetProbeStateFn getPedRobState = nullptr;
    askride::probe::GetStateFn getRideState = nullptr;

    pedrob::api::ProbeState prState{};
    askride::probe::State rideState{};

    float maxDrivenDist = 0.0f;
    float maxSpeedMps = 0.0f;
    float maxElevationChange = 0.0f;
    float startZ = 27.6f;
    bool sawArrived = false;

    bool AllowInVehicle() const override { return true; }

    void PulsePedRob(int targetHandle, bool defuse) {
        if (!setInput) return;
        pedrob::api::ProbeInput in{};
        in.size = sizeof(in);
        in.forceTargetHandle = targetHandle;
        in.forceFocused = 1;
        in.forceAiming = (targetHandle >= 0) ? 1u : 0u;
        in.defusePulse = defuse ? 1u : 0u;
        setInput(&in);
    }

    bool RefreshStates() {
        bool ok = true;
        if (getPedRobState) {
            prState.size = sizeof(prState);
            ok &= (getPedRobState(&prState) != 0);
        }
        if (getRideState) {
            rideState.size = sizeof(rideState);
            ok &= (getRideState(&rideState) != 0);
        }
        if (auto* v = game::GetVehicle(carHandle)) {
            auto p = v->GetPosition();
            float spd = v->MoveSpeed().Length() * 50.0f;
            if (spd > maxSpeedMps) maxSpeedMps = spd;
            float d = std::hypot(p.x - kCarStart.x, p.y - kCarStart.y);
            if (d > maxDrivenDist) maxDrivenDist = d;
            float dz = std::fabs(p.z - startZ);
            if (dz > maxElevationChange) maxElevationChange = dz;
        }
        return ok;
    }

    void Plan() override {
        oldGps = Cfg().gps;
        savedGps = true;
        Cfg().gps = true;
        pedride::ClearMapWaypoint();
        fixture.QuietStreet();
        fixture.Teleport(kPlayerStart);

        Setup("spawn-sf", "spawn Bobcat + driver in San Fierro and set sloped waypoint (-2151, -74)", 12000, [this] {
            setInput = pedride::FindModExport<pedrob::api::SetProbeInputFn>(L"PedRobbery", L"PedRobbery.asi",
                                                                            "PedRobberySetProbeInputV1");
            getPedRobState = pedride::FindModExport<pedrob::api::GetProbeStateFn>(L"PedRobbery", L"PedRobbery.asi",
                                                                                  "PedRobberyGetProbeStateV1");
            getRideState = pedride::FindModExport<askride::probe::GetStateFn>(L"AskForRide", L"AskForRide.asi",
                                                                              "AskForRideGetProbeStateV1");
            if (!setInput || !getPedRobState || !getRideState) return false;
            if (!RefreshStates() || !rideState.boundToHost) return false;
            if (!fixture.Stream({422, 21})) return false;  // Bobcat (422) + civilian driver
            if (!pedride::SpawnDriverInCar(fixture, 422, 21, kCarStart, 180.0f, carHandle, driverHandle)) {
                return false;
            }
            if (auto* v = game::GetVehicle(carHandle)) startZ = v->GetPosition().z;
            wpHandle = pedride::SetMapWaypoint(kWaypoint);
            if (!Expect(wpHandle != 0, "San Fierro waypoint creation failed")) return false;
            game::script::Cmd(game::script::OP_SET_CURRENT_CHAR_WEAPON).I(fixture.player).I(0).Run();
            phaseMs = NowMs();
            return true;
        });

        Wait("board-sf-ride", "ask driver for ride and start driving on San Fierro GPS route", 12000, [this] {
            RefreshStates();
            if (rideState.phase == 0) {
                bool offered = prState.hudVisible && prState.currentTargetHandle == driverHandle &&
                               pedride::HasHudAction(prState, "Ask for Ride");
                PulsePedRob(driverHandle, offered && (NowMs() - phaseMs >= 350));
                return false;
            }
            PulsePedRob(-1, false);
            if (rideState.phase == 3 && rideState.usingDirectPhysics == 1 && rideState.usingGpsRoute == 1 &&
                maxDrivenDist >= 25.0f) {
                Record("driving in san fierro");
                phaseMs = NowMs();
                return true;
            }
            return false;
        });

        Wait("arrive-sf-hills", "navigate sloped San Fierro roads to (-2151, -74) without hill stalls", 38000, [this] {
            PulsePedRob(-1, false);
            RefreshStates();
            if (rideState.phase == 5 /* Arrived */) {
                sawArrived = true;
                if (setInput) setInput(nullptr);
                Record("arrived in san fierro");
                return true;
            }
            return false;
        });
    }

    void Observe() override { RefreshStates(); }

    void Reset() override {
        if (setInput) setInput(nullptr);
        pedride::ClearMapWaypoint();
        if (savedGps) {
            Cfg().gps = oldGps;
            savedGps = false;
        }
    }

    void Details(std::ostream& out) const override {
        out << ",\"saw_arrived\":" << int(sawArrived)
            << ",\"reverse_count\":" << rideState.reverseCount
            << ",\"reposition_count\":" << rideState.repositionCount;
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"max_driven_m\":" << maxDrivenDist
            << ",\"max_speed_mps\":" << maxSpeedMps
            << ",\"max_dz_m\":" << maxElevationChange
            << ",\"reverse_count\":" << rideState.reverseCount
            << ",\"reposition_count\":" << rideState.repositionCount;
    }
};

static Registration<AskForRideSanFierroHillRide> askForRideSanFierroHillRide(__FILE__);

}  // namespace coop::test
