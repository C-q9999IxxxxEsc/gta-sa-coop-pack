#include <cmath>

#include "../../PedRideHelpers.h"
#include "../../Scenario.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop::test {

// Live GTA SA 1.0 US probe verifying Obstacle Avoidance (pedestrian braking) & Flipped-Car Emergency Reposition:
// 1) Starts an active autonomous ride down Grove Street.
// 2) Places a pedestrian directly in front of the moving car -> verifies driver detects ObstacleKind::Pedestrian,
//    applies service brake / slows down without harming the pedestrian.
// 3) Flips the vehicle upside down -> verifies stuck-recovery watchdog triggers EmergencyReposition back upright
//    onto a valid GPS road node.
struct AskForRideObstacleAndRecovery final : Scenario {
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

    pedrob::api::ProbeState prState{};
    askride::probe::State rideState{};

    bool sawPedHazard = false;
    bool pedSurvived = false;
    bool sawFlippedReposition = false;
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
            if (!setInput || !getPedRobState || !getRideState) return false;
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

        Wait("pedestrian-avoidance", "driver detects pedestrian and swerves around them without stopping or hitting them", 8000,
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
                 if (rideState.primaryThreat == 3 /* Pedestrian */) {
                     sawPedHazard = true;
                 }
                 // Passed cleanly past the pedestrian heading West (-X) without stopping dead in front of them!
                 if (v && v->GetPosition().x < blockerPedPos.x - 8.0f) {
                     if (!Expect(sawPedHazard, "never detected pedestrian obstacle")) return false;
                     if (!Expect(minSpeedNearPed >= 3.0f, "driver stopped dead in front of pedestrian")) return false;
                     pedSurvived = true;
                     Record("avoided pedestrian cleanly");
                     // Remove blocker ped and flip car upside down to verify emergency road reposition.
                     game::script::Cmd(game::script::OP_DELETE_CHAR).I(blockerPedHandle).Run();
                     blockerPedHandle = -1;
                     if (v->Matrix()) {
                         v->Matrix()->pos.z += 0.9f;
                         v->Matrix()->up = {0.0f, 0.0f, -1.0f};
                         v->Matrix()->right = {-v->Matrix()->right.x, -v->Matrix()->right.y, 0.0f};
                         v->MoveSpeed() = {0.0f, 0.0f, 0.0f};
                         v->TurnSpeed() = {0.0f, 0.0f, 0.0f};
                     }
                     Record("vehicle flipped for emergency recovery test");
                     phaseMs = NowMs();
                     return true;
                 }
                 return false;
             });

        Wait("flipped-emergency-reposition", "watchdog detects flipped vehicle and repositions it upright onto road",
             7000, [this] {
                 PulsePedRob(-1, false);
                 RefreshStates();
                 auto* v = game::GetVehicle(carHandle);
                 float upZ = (v && v->Matrix()) ? v->Matrix()->up.z : 0.0f;
                 if (rideState.repositionCount >= 1 && upZ > 0.70f) {
                     sawFlippedReposition = true;
                     if (setInput) setInput(nullptr);
                     Record("emergency reposition upright succeeded");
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
        out << ",\"saw_ped_hazard\":" << int(sawPedHazard)
            << ",\"ped_survived\":" << int(pedSurvived)
            << ",\"reposition_count\":" << rideState.repositionCount
            << ",\"saw_reposition\":" << int(sawFlippedReposition);
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"min_speed_near_ped\":" << minSpeedNearPed
            << ",\"reposition_count\":" << rideState.repositionCount;
    }
};

static Registration<AskForRideObstacleAndRecovery> askForRideObstacleAndRecovery(__FILE__);

}  // namespace coop::test
