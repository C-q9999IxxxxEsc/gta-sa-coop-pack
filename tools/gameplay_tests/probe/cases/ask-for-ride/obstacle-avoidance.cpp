#include <cmath>

#include "../../PedRideHelpers.h"
#include "../../Scenario.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop::test {

// Live GTA SA 1.0 US probe verifying that the trajectory planner safely handles a pedestrian:
// 1) Starts an active autonomous ride down Grove Street.
// 2) Places a pedestrian in front of the car and verifies the planner remains active and avoids a collision.
struct AskForRideObstacleAvoidance final : Scenario {
    static constexpr game::CVector kCarStart{2455.0f, -1666.0f, 13.5f};
    static constexpr game::CVector kPlayerStart{2455.0f, -1662.5f, 13.5f};
    static constexpr game::CVector2D kWaypoint{2240.0f, -1666.0f};

    int carHandle = -1;
    int driverHandle = -1;
    int blockerPedHandle = -1;
    int wpHandle = 0;
    game::CVector blockerPedPos{};
    uint64_t phaseMs = 0;
    bool savedGps = false;
    bool oldGps = true;

    pedrob::api::SetProbeInputFn setInput = nullptr;
    pedrob::api::GetProbeStateFn getPedRobState = nullptr;
    askride::probe::GetStateFn getRideState = nullptr;
    selfdrive::probe::GetPlannerStateFn getPlannerState = nullptr;

    pedrob::api::ProbeState prState{};
    askride::probe::State rideState{};
    selfdrive::probe::PlannerState plannerState{};

    bool sawPlannerDuringPed = false;
    bool pedSurvived = false;
    float minSpeedNearPed = 999.0f;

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
        if (getPlannerState) {
            plannerState.size = sizeof(plannerState);
            ok &= (getPlannerState(&plannerState) != 0);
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

        Setup("spawn-ride", "load exports, spawn driver car and set straight Grove St waypoint", 10000, [this] {
            setInput = pedride::FindModExport<pedrob::api::SetProbeInputFn>(L"PedRobbery", L"PedRobbery.asi",
                                                                            "PedRobberySetProbeInputV1");
            getPedRobState = pedride::FindModExport<pedrob::api::GetProbeStateFn>(L"PedRobbery", L"PedRobbery.asi",
                                                                                  "PedRobberyGetProbeStateV1");
            getRideState = pedride::FindModExport<askride::probe::GetStateFn>(L"AskForRide", L"AskForRide.asi",
                                                                              "AskForRideGetProbeStateV1");
            getPlannerState = pedride::FindModExport<selfdrive::probe::GetPlannerStateFn>(
                L"SelfDriving", L"SelfDriving.asi", "SelfDrivingGetPlannerStateV1");
            if (!setInput || !getPedRobState || !getRideState || !getPlannerState) return false;
            if (!RefreshStates() || !rideState.boundToHost) return false;
            if (!fixture.Stream({445, 21, 23})) return false;
            if (!pedride::SpawnDriverInCar(fixture, 445, 21, kCarStart, 90.0f, carHandle, driverHandle)) return false;
            wpHandle = pedride::SetMapWaypoint(kWaypoint);
            if (!Expect(wpHandle != 0, "waypoint creation failed")) return false;
            game::script::Cmd(game::script::OP_SET_CURRENT_CHAR_WEAPON).I(fixture.player).I(0).Run();
            phaseMs = NowMs();
            return true;
        });

        Wait("start-ride", "ask driver for ride and accelerate down Grove Street", 14000, [this] {
            RefreshStates();
            if (rideState.phase == 0) {
                bool offered = prState.hudVisible && prState.currentTargetHandle == driverHandle &&
                               pedride::HasHudAction(prState, "Ask for Ride");
                PulsePedRob(driverHandle, offered && (NowMs() - phaseMs >= 350));
                return false;
            }
            PulsePedRob(-1, false);
            auto* v = game::GetVehicle(carHandle);
            float spd = v ? (v->MoveSpeed().Length() * 50.0f) : 0.0f;
            if (rideState.phase != 3 || !rideState.usingDirectPhysics || spd < 7.0f) return false;

            // Spawn a pedestrian directly in front of the moving car (~18 m ahead along its forward vector).
            game::CVector p = v->GetPosition();
            game::CVector fwd = v->Matrix() ? v->Matrix()->forward : game::CVector{-1.0f, 0.0f, 0.0f};
            game::CVector pedPos{p.x + fwd.x * 18.0f, p.y + fwd.y * 18.0f, p.z};
            if (!fixture.Ground(pedPos)) return false;
            blockerPedPos = pedPos;
            blockerPedHandle = fixture.Civilian(23, pedPos);
            if (!Expect(blockerPedHandle >= 0, "blocker pedestrian spawn failed")) return false;
            game::script::Cmd(game::script::OP_TASK_STAND_STILL).I(blockerPedHandle).I(6000).Run();
            Record("pedestrian obstacle spawned ahead");
            phaseMs = NowMs();
            return true;
        });

         Wait("pedestrian-avoidance", "planner safely passes the pedestrian without a collision", 8000,
             [this] {
                 PulsePedRob(-1, false);
                 RefreshStates();
                 auto* v = game::GetVehicle(carHandle);
                 auto* ped = game::GetPed(blockerPedHandle);
                 if (!Expect(ped && ped->Health() > 50.0f && ped->PedState() != 54 && ped->PedState() != 55,
                             "driver hit and injured pedestrian")) {
                     return false;
                 }
                 float spd = v ? (v->MoveSpeed().Length() * 50.0f) : 99.0f;
                 if (spd < minSpeedNearPed) minSpeedNearPed = spd;
                  sawPlannerDuringPed |= plannerState.active && plannerState.candidateCount > 0;
                  // Passed cleanly past the pedestrian heading West (-X) without stopping dead in front of them!
                  if (v && v->GetPosition().x < blockerPedPos.x - 8.0f) {
                      if (!Expect(sawPlannerDuringPed, "planner did not generate candidates near pedestrian"))
                          return false;
                      pedSurvived = true;
                      Record("avoided pedestrian cleanly");
                      game::script::Cmd(game::script::OP_DELETE_CHAR).I(blockerPedHandle).Run();
                      blockerPedHandle = -1;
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
        out << ",\"planner_active\":" << int(sawPlannerDuringPed)
            << ",\"ped_survived\":" << int(pedSurvived);
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"min_speed_near_ped\":" << minSpeedNearPed;
    }
};

static Registration<AskForRideObstacleAvoidance> askForRideObstacleAvoidance(__FILE__);

}  // namespace coop::test
