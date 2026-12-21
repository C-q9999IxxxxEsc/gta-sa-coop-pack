#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

#include "PedRideHelpers.h"
#include "Scenario.h"
#include "common/lib/util/Util.h"
#include "features/waypoint/Gps.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop::test {

// Board a Grove Street ride and wait for actual GPS-controlled driving.
struct TrafficRide : Scenario {
    static constexpr game::CVector kCarStart{2465.0f, -1664.0f, 13.5f};
    static constexpr game::CVector2D kWaypoint{2240.0f, -1666.0f};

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

    std::vector<uint32_t> initialGpsAddrs;
    int gpsRouteSwitches = 0;
    float minSpeedDuringPass = 999.0f;

    bool AllowInVehicle() const override { return true; }

    void PulsePedRob(int targetHandle, bool defuse, bool hurry = false) {
        if (!setInput) return;
        pedrob::api::ProbeInput in{};
        in.size = sizeof(in);
        in.forceTargetHandle = targetHandle;
        in.forceFocused = 1;
        in.forceAiming = (targetHandle >= 0) ? 1u : 0u;
        in.defusePulse = defuse ? 1u : 0u;
        in.greetPulse = hurry ? 1u : 0u;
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
        return ok;
    }

    void CheckGpsStability() {
        if (initialGpsAddrs.empty()) return;
        auto cur = gps::DebugRouteAddrs(false);
        if (cur.size() < 2) return;
        // Every node in the trimmed radar route must still belong to the original route (no route switches!).
        for (uint32_t addr : cur) {
            if (std::find(initialGpsAddrs.begin(), initialGpsAddrs.end(), addr) == initialGpsAddrs.end()) {
                ++gpsRouteSwitches;
                initialGpsAddrs = cur;
                break;
            }
        }
    }

    void StartRide(bool hurry) {
        auto start = kCarStart;
        if (hurry) start.y = -1656.875f;
        StartRide(hurry, kWaypoint, 0, start, 90.f);
    }

    void StartRide(bool hurry, game::CVector2D waypoint, float traffic, game::CVector start, float heading) {
        oldGps = Cfg().gps;
        savedGps = true;
        Cfg().gps = true;
        pedride::ClearMapWaypoint();
        if (traffic > 0) fixture.SetTraffic(traffic, 1.f);
        else fixture.QuietStreet();
        float rad = heading * .0174532925f;
        fixture.Teleport({start.x + 3.5f * std::cos(rad), start.y + 3.5f * std::sin(rad), start.z});

        Setup("spawn-ride", "load exports, spawn ride car and set waypoint", 10000, [this, start, heading, waypoint] {
            setInput = pedride::FindModExport<pedrob::api::SetProbeInputFn>(L"PedRobbery", L"PedRobbery.asi",
                                                                            "PedRobberySetProbeInputV1");
            getPedRobState = pedride::FindModExport<pedrob::api::GetProbeStateFn>(L"PedRobbery", L"PedRobbery.asi",
                                                                                  "PedRobberyGetProbeStateV1");
            getRideState = pedride::FindModExport<askride::probe::GetStateFn>(L"AskForRide", L"AskForRide.asi",
                                                                              "AskForRideGetProbeStateV1");
            if (!setInput || !getPedRobState || !getRideState) return false;
            if (!RefreshStates() || !rideState.boundToHost) return false;
            if (!fixture.Stream({445, 560, 21})) return false;
            if (!pedride::SpawnDriverInCar(fixture, 445, 21, start, heading, carHandle, driverHandle)) return false;
            wpHandle = pedride::SetMapWaypoint(waypoint);
            if (!Expect(wpHandle != 0, "waypoint creation failed")) return false;
            game::script::Cmd(game::script::OP_SET_CURRENT_CHAR_WEAPON).I(fixture.player).I(0).Run();
            phaseMs = NowMs();
            return true;
        });

        Wait("board-ride", "board and start driving along the GPS route", 14000, [this, hurry, traffic] {
            RefreshStates();
            if (rideState.phase == 0) {
                bool offered = prState.hudVisible && prState.currentTargetHandle == driverHandle &&
                               pedride::HasHudAction(prState, "Ask for Ride");
                PulsePedRob(driverHandle, offered && (NowMs() - phaseMs >= 350));
                return false;
            }
            PulsePedRob(-1, false, hurry && rideState.phase == 3 && !rideState.hurry);
            auto* v = game::GetVehicle(carHandle);
            float spd = v ? (v->MoveSpeed().Length() * 50.0f) : 0.0f;
            auto addrs = gps::DebugRouteAddrs(false);
            if (rideState.phase != 3 || !rideState.usingDirectPhysics || !rideState.usingGpsRoute ||
                (hurry && !rideState.hurry) || (traffic == 0 && spd < 8.0f) || addrs.size() < 4) return false;

            initialGpsAddrs = addrs;

            return true;
        });
    }

    void Observe() override { RefreshStates(); }

    int SpawnBlocker(game::CVector pos) {
        if (!fixture.Ground(pos)) return -1;
        int h = fixture.Vehicle(560, pos, /*keepUntilReset=*/true);
        if (h >= 0) game::script::Cmd(game::script::OP_SET_CAR_HEADING).I(h).F(90.0f).Run();
        return h;
    }

    bool CheckPass(game::CVehicle* v) {
        CheckGpsStability();
        if (!Expect(v && rideState.phase == 3 && rideState.usingDirectPhysics && rideState.usingGpsRoute,
                    "lost GPS-driven ride")) return false;
        minSpeedDuringPass = std::min(minSpeedDuringPass, v->MoveSpeed().Length() * 50.f);
        return Expect(gpsRouteSwitches == 0 && gps::DebugState().waypoint.nodes >= 2, "lost or switched GPS route") &&
               Expect(minSpeedDuringPass >= 3.5f, "driver nearly stopped instead of passing");
    }

    void Reset() override {
        if (setInput) setInput(nullptr);
        pedride::ClearMapWaypoint();
        if (savedGps) {
            Cfg().gps = oldGps;
            savedGps = false;
        }
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"min_speed_during_pass\":" << minSpeedDuringPass
            << ",\"gps_route_switches\":" << gpsRouteSwitches;
        // Why boarding or the first metres failed: the offer, the seat, the route or the driving.
        auto* me = game::FindPlayerPed(0);
        auto* v = game::GetVehicle(carHandle);
        out << ",\"ride_phase\":" << int(rideState.phase) << ",\"ride_hurry\":" << int(rideState.hurry)
            << ",\"ride_gps\":" << int(rideState.usingGpsRoute) << ",\"offer_target\":" << prState.currentTargetHandle
            << ",\"offer_hud\":" << int(prState.hudVisible) << ",\"driver\":" << driverHandle
            << ",\"seated\":" << int(me && me->InVehicle()) << ",\"car_mps\":" << (v ? v->MoveSpeed().Length() * 50.f : -1.f)
            << ",\"car_driven\":" << int(v && v->Driver()) << ",\"car_m\":"
            << (me && v ? (v->GetPosition() - me->GetPosition()).Length() : -1.f);
    }
};

}  // namespace coop::test
