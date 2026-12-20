#include <cmath>
#include <algorithm>
#include <cstring>

#include "../../PedRideHelpers.h"
#include "../../RideRecorder.h"
#include "../../Scenario.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"

namespace coop::test {

// End-to-end live GTA SA 1.0 US probe for AskForRide.asi + PedRobbery.asi + Gps.cpp + Vehicles.cpp:
// 1) Aiming at a stopped driver on Grove St shows "Ask for Ride" via PedRobbery's extension API.
// 2) Pressing X boards the passenger seat and starts direct-physics Pure Pursuit driving along the GPS route.
// 3) Tests Hurry (Y), Pull Over & Resume (N), real cornering & driving to the waypoint, clean Arrival,
//    and Stop & Get Out (X) returning the driver cleanly to ambient traffic.
struct AskForRideWaypointAndExit final : Scenario {
    // Start on Grove St facing West (heading 90 deg) -> drive West & turn South onto Ganton Rd (~215 m total).
    static constexpr game::CVector kCarStart{2440.0f, -1666.0f, 13.5f};
    static constexpr game::CVector kPlayerStart{2440.0f, -1662.5f, 13.5f};
    static constexpr game::CVector2D kWaypoint{2225.0f, -1720.0f};

    int carHandle = -1;
    int driverHandle = -1;
    int wpHandle = 0;
    uint64_t phaseMs = 0;
    bool savedGps = false;
    bool oldGps = true;
    bool recordingStarted = false;
    uint32_t recordingStartMs = 0;
    RideRecorder recorder;

    pedrob::api::SetProbeInputFn setInput = nullptr;
    pedrob::api::GetProbeStateFn getPedRobState = nullptr;
    askride::probe::GetStateFn getRideState = nullptr;
    askride::probe::GetPlannerStateFn getPlannerState = nullptr;

    pedrob::api::ProbeState prState{};
    askride::probe::State rideState{};
    askride::probe::PlannerState plannerState{};

    bool sawAskOffer = false;
    bool sawGpsAndDirect = false;
    bool sawPlanner = false;
    bool sawHurry = false;
    bool sawPulledOverStop = false;
    bool sawResumed = false;
    bool sawArrived = false;
    bool sawExitingHold = false;
    float maxSpeedMps = 0.0f;
    float finalSpeedMps = 0.0f;
    float finalDriverTargetMps = 0.0f;
    float finalPlannerTargetMps = 0.0f;
    float finalSelectedTargetMps = 0.0f;
    uint32_t finalSelectedProfile = 255;
    uint32_t finalSelectedPathFamily = 255;
    float finalGas = 0.0f;
    float finalBrake = 0.0f;
    float finalSteerRad = 0.0f;
    uint32_t finalPrimaryThreat = 0;
    float maxDrivenDist = 0.0f;
    float minDistToDest = 9999.0f;
    uint32_t maxRouteNodes = 0;
    uint32_t maxPlannerCandidates = 0;
    uint32_t maxPlannerActors = 0;
    uint32_t maxPlannerObjects = 0;
    uint32_t maxPlannerContactRisks = 0;

    bool AllowInVehicle() const override { return true; }

    void PulsePedRob(int targetHandle, bool greet, bool antag, bool defuse) {
        if (!setInput) return;
        pedrob::api::ProbeInput in{};
        in.size = sizeof(in);
        in.forceTargetHandle = targetHandle;
        in.forceFocused = 1;
        in.forceAiming = (targetHandle >= 0) ? 1u : 0u;
        in.greetPulse = greet ? 1u : 0u;
        in.antagonizePulse = antag ? 1u : 0u;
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
            if (plannerState.active) {
                maxPlannerCandidates = std::max(maxPlannerCandidates, plannerState.candidateCount);
                maxPlannerActors = std::max(maxPlannerActors, plannerState.actorCount);
                maxPlannerObjects = std::max(maxPlannerObjects, plannerState.objectCount);
                maxPlannerContactRisks = std::max(maxPlannerContactRisks, plannerState.contactRiskCount);
            }
        }
        if (auto* v = game::GetVehicle(carHandle)) {
            float spd = v->MoveSpeed().Length() * 50.0f;
            finalSpeedMps = spd;
            if (spd > maxSpeedMps) maxSpeedMps = spd;
            auto p = v->GetPosition();
            float driven = std::hypot(p.x - kCarStart.x, p.y - kCarStart.y);
            if (driven > maxDrivenDist) maxDrivenDist = driven;
            float dGoal = std::hypot(p.x - kWaypoint.x, p.y - kWaypoint.y);
            if (dGoal < minDistToDest) minDistToDest = dGoal;
            if (!recordingStarted) {
                recordingStarted = true;
                recordingStartMs = frame.gameTime;
            }
            recorder.Sample(frame.gameTime, frame.gameTime - recordingStartMs, v, rideState, nullptr);
        }
        finalDriverTargetMps = rideState.targetSpeedMps;
        finalGas = rideState.gasPedal;
        finalBrake = rideState.brakePedal;
        finalSteerRad = rideState.steerAngle;
        finalPrimaryThreat = rideState.primaryThreat;
        finalPlannerTargetMps = plannerState.targetSpeedMps;
        finalSelectedTargetMps = plannerState.selectedTargetSpeedMps;
        finalSelectedProfile = plannerState.selectedProfile;
        finalSelectedPathFamily = plannerState.selectedPathFamily;
        if (rideState.routeNodes > maxRouteNodes) maxRouteNodes = rideState.routeNodes;
        return ok;
    }

    void Plan() override {
        recorder.Start(RunId());
        oldGps = Cfg().gps;
        savedGps = true;
        Cfg().gps = true;
        pedride::ClearMapWaypoint();
        fixture.QuietStreet();
        fixture.Teleport(kPlayerStart);

        Setup("spawn-driver", "load PedRobbery + AskForRide exports, spawn driver car and set map waypoint", 10000,
              [this] {
                  setInput = pedride::FindModExport<pedrob::api::SetProbeInputFn>(L"PedRobbery", L"PedRobbery.asi",
                                                                                  "PedRobberySetProbeInputV1");
                  getPedRobState = pedride::FindModExport<pedrob::api::GetProbeStateFn>(
                      L"PedRobbery", L"PedRobbery.asi", "PedRobberyGetProbeStateV1");
                  getRideState = pedride::FindModExport<askride::probe::GetStateFn>(
                      L"AskForRide", L"AskForRide.asi", "AskForRideGetProbeStateV1");
                  getPlannerState = pedride::FindModExport<askride::probe::GetPlannerStateFn>(
                      L"AskForRide", L"AskForRide.asi", "AskForRideGetPlannerStateV1");
                  if (!setInput || !getPedRobState || !getRideState || !getPlannerState) return false;
                  if (!RefreshStates() || !rideState.boundToHost) return false;

                  if (!fixture.Stream({445, 21, 596, 280})) return false;
                  if (!pedride::SpawnDriverInCar(fixture, 445, 21, kCarStart, 90.0f, carHandle, driverHandle)) {
                      return false;
                  }
                  // Park a witness police cruiser with an officer ~8 m behind/beside us to verify
                  // asking for a ride and boarding as passenger never triggers Wanted Level 1 (CRIME_STEAL_CAR).
                  game::CVector copSpot{2448.0f, -1661.0f, 13.5f};
                  if (!fixture.Ground(copSpot)) return false;
                  int copCar = fixture.Vehicle(596, copSpot);
                  if (copCar >= 0) {
                      fixture.PoliceDriver(copCar);
                      game::script::Cmd(0x00AD /* SET_CAR_CRUISE_SPEED */).I(copCar).F(0.0f).Run();
                  }
                  wpHandle = pedride::SetMapWaypoint(kWaypoint);
                  if (!Expect(wpHandle != 0, "failed to create map waypoint")) return false;
                  game::script::Cmd(game::script::OP_SET_CURRENT_CHAR_WEAPON).I(fixture.player).I(0).Run();
                  phaseMs = NowMs();
                  return true;
              });

        Wait("ask-for-ride-offer", "aiming at stopped driver shows Ask for Ride and pressing X starts boarding", 5000,
             [this] {
                 RefreshStates();
                 bool offered = prState.hudVisible && prState.currentTargetHandle == driverHandle &&
                                pedride::HasHudAction(prState, "Ask for Ride");
                 if (offered) sawAskOffer = true;
                 bool pulseAsk = offered && (NowMs() - phaseMs >= 400);
                 PulsePedRob(driverHandle, false, false, pulseAsk);
                 if (rideState.phase == 1 /* Boarding */ || rideState.phase == 3 /* Driving */) {
                     Record("ride accepted and boarding");
                     phaseMs = NowMs();
                     return true;
                 }
                 return false;
             });

         Wait("board-and-drive", "CJ enters passenger seat and the configured GPS driver starts",
             12000, [this] {
                 PulsePedRob(-1, false, false, false);
                 RefreshStates();
                 if (!Expect(frame.players[frame.local].wanted == 0, "asking for ride triggered wanted level")) {
                     return false;
                 }
                 auto* me = game::FindPlayerPed(0);
                 auto* v = game::GetVehicle(carHandle);
                  bool driving = me && me->InVehicle() && me->Vehicle() == v &&
                                 rideState.phase == 3 /* Driving */ &&
                                 rideState.usingDirectPhysics == 1 && rideState.usingGpsRoute == 1 &&
                                 rideState.routeNodes >= 2 &&
                                 (!plannerState.enabled || (plannerState.active && plannerState.feasible &&
                                                            plannerState.candidateCount > 0));
                  if (!driving) return false;
                  sawGpsAndDirect = true;
                  sawPlanner = plannerState.active != 0;
                 if (maxDrivenDist < 30.0f) return false;
                 Record("driving on gps route");
                 phaseMs = NowMs();
                 return true;
             });

        Wait("hurry-toggle", "pressing Y toggles Hurry mode while driving", 4000, [this] {
            RefreshStates();
            bool pulse = (NowMs() - phaseMs >= 200 && NowMs() - phaseMs <= 350);
            PulsePedRob(-1, pulse, false, false);
            if (rideState.phase == 3 && rideState.hurry == 1) {
                sawHurry = true;
                Record("hurry toggled on");
                phaseMs = NowMs();
                return true;
            }
            return false;
        });

        Wait("pull-over-and-stop", "pressing N pulls over and brings vehicle to a controlled stop", 6000, [this] {
            RefreshStates();
            bool pulse = (rideState.phase == 3 && NowMs() - phaseMs >= 650 && NowMs() - phaseMs <= 800);
            PulsePedRob(-1, false, pulse, false);
            auto* v = game::GetVehicle(carHandle);
            float spd = v ? (v->MoveSpeed().Length() * 50.0f) : 99.0f;
            if (rideState.phase == 4 /* PulledOver */ && spd < 1.5f) {
                sawPulledOverStop = true;
                Record("pulled over cleanly");
                phaseMs = NowMs();
                return true;
            }
            return false;
        });

        Wait("resume-and-arrive", "pressing N resumes ride, navigates turn to waypoint, and arrives cleanly", 32000,
             [this] {
                 RefreshStates();
                 bool pulseResume = (rideState.phase == 4 /* PulledOver */ &&
                                     NowMs() - phaseMs >= 650 && NowMs() - phaseMs <= 800);
                 PulsePedRob(-1, false, pulseResume, false);
                 if (rideState.phase == 3 /* Driving */ && !sawResumed) {
                     sawResumed = true;
                     Record("ride resumed");
                 }
                 auto* v = game::GetVehicle(carHandle);
                 float spd = v ? (v->MoveSpeed().Length() * 50.0f) : 99.0f;
                 if (rideState.phase == 5 /* Arrived */ && spd < 2.0f) {
                     sawArrived = true;
                     Record("arrived at waypoint");
                     phaseMs = NowMs();
                     return true;
                 }
                 return false;
             });

        Wait("exit-and-release", "pressing X exits car safely while holding braked and releases driver to traffic",
             9000, [this] {
                 RefreshStates();
                 bool pulseExit = (rideState.phase == 5 /* Arrived */ &&
                                   NowMs() - phaseMs >= 650 && NowMs() - phaseMs <= 800);
                 PulsePedRob(-1, false, false, pulseExit);
                 if (rideState.phase == 6 /* Exiting */) {
                     sawExitingHold = true;
                 }
                 auto* me = game::FindPlayerPed(0);
                 if (me && !me->InVehicle() && rideState.phase == 0 /* None */) {
                     if (setInput) setInput(nullptr);
                     Record("exited and driver released");
                     return true;
                 }
                 return false;
             });
    }

    void Observe() override { RefreshStates(); }

    void Reset() override {
        recorder.Close();
        if (setInput) setInput(nullptr);
        pedride::ClearMapWaypoint();
        if (savedGps) {
            Cfg().gps = oldGps;
            savedGps = false;
        }
    }

    void Details(std::ostream& out) const override {
        out << ",\"bound\":" << int(rideState.boundToHost)
            << ",\"phase\":" << int(rideState.phase)
            << ",\"direct_physics\":" << int(sawGpsAndDirect)
            << ",\"planner_enabled\":" << int(plannerState.enabled)
            << ",\"planner_active\":" << int(sawPlanner)
            << ",\"saw_offer\":" << int(sawAskOffer)
            << ",\"saw_hurry\":" << int(sawHurry)
            << ",\"saw_pull_over\":" << int(sawPulledOverStop)
            << ",\"saw_resumed\":" << int(sawResumed)
            << ",\"saw_arrived\":" << int(sawArrived)
            << ",\"saw_exiting\":" << int(sawExitingHold);
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"max_speed_mps\":" << maxSpeedMps
            << ",\"max_driven_m\":" << maxDrivenDist
            << ",\"min_dest_m\":" << minDistToDest
            << ",\"max_route_nodes\":" << maxRouteNodes
            << ",\"reverse_count\":" << rideState.reverseCount
            << ",\"reposition_count\":" << rideState.repositionCount
            << ",\"planner_status\":" << int(plannerState.status)
            << ",\"planner_candidates\":" << maxPlannerCandidates
            << ",\"planner_actors\":" << maxPlannerActors
            << ",\"planner_objects\":" << maxPlannerObjects
            << ",\"planner_contact_risks\":" << maxPlannerContactRisks
            << ",\"final_speed_mps\":" << finalSpeedMps
            << ",\"final_driver_target_mps\":" << finalDriverTargetMps
            << ",\"final_planner_target_mps\":" << finalPlannerTargetMps
            << ",\"final_selected_target_mps\":" << finalSelectedTargetMps
            << ",\"final_selected_profile\":" << finalSelectedProfile
            << ",\"final_selected_path_family\":" << finalSelectedPathFamily
            << ",\"final_gas\":" << finalGas
            << ",\"final_brake\":" << finalBrake
            << ",\"final_steer_rad\":" << finalSteerRad
            << ",\"final_primary_threat\":" << finalPrimaryThreat;
    }
};

static Registration<AskForRideWaypointAndExit> askForRideWaypointAndExit(__FILE__);

}  // namespace coop::test
