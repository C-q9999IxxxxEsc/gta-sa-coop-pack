#include <cstring>

#include "../../PedRideHelpers.h"
#include "../../Scenario.h"
#include "common/lib/util/Util.h"
#include "shared/game/Script.h"

namespace coop::test {

// Verifies PedRobbery.asi standalone behavior (without AskForRide.asi loaded):
// 1) Aiming at a stopped driver shows "DRIVER" + "Wave On" and does NOT offer "Ask for Ride".
// 2) Aiming at an on-foot civilian shows "STRANGER" + "Greet"; pressing Greet turns them "FRIENDLY".
// 3) Equipping a pistol and pressing Rob triggers a hold-up/reaction; Defuse/Let Go releases cleanly.
struct PedRobberyInteractAndDecouple final : Scenario {
    int carHandle = -1;
    int driverHandle = -1;
    int civHandle = -1;
    uint64_t stepMs = 0;

    pedrob::api::SetProbeInputFn setInput = nullptr;
    pedrob::api::GetProbeStateFn getState = nullptr;
    pedrob::api::ProbeState lastState{};
    bool sawDriverNoRide = false;
    bool sawFriendly = false;
    bool sawRobReaction = false;

    void SendInput(int targetHandle, bool rob, bool greet, bool defuse) {
        if (!setInput) return;
        pedrob::api::ProbeInput in{};
        in.size = sizeof(in);
        in.forceTargetHandle = targetHandle;
        in.forceFocused = 1;
        in.forceAiming = 1;
        in.robPulse = rob ? 1u : 0u;
        in.greetPulse = greet ? 1u : 0u;
        in.defusePulse = defuse ? 1u : 0u;
        setInput(&in);
    }

    bool ReadState() {
        if (!getState) return false;
        lastState.size = sizeof(lastState);
        return getState(&lastState) != 0;
    }

    void Plan() override {
        fixture.QuietStreet();
        fixture.Teleport({2480.0f, -1666.0f, 13.5f});

        Setup("spawn-targets", "load PedRobbery exports and spawn stopped driver + on-foot civilian", 10000, [this] {
            setInput = pedride::FindModExport<pedrob::api::SetProbeInputFn>(L"PedRobbery", L"PedRobbery.asi",
                                                                            "PedRobberySetProbeInputV1");
            getState = pedride::FindModExport<pedrob::api::GetProbeStateFn>(L"PedRobbery", L"PedRobbery.asi",
                                                                            "PedRobberyGetProbeStateV1");
            if (!setInput || !getState) return false;

            if (!fixture.Stream({445, 21, 23, 346})) return false;  // Admiral, civs, colt45
            game::CVector civPos{2476.0f, -1666.0f, 13.5f};
            if (!fixture.Ground(civPos)) return false;

            if (!pedride::SpawnDriverInCar(fixture, 445, 21, {2475.0f, -1671.0f, 13.5f}, 90.0f, carHandle, driverHandle)) {
                return false;
            }
            civHandle = fixture.Civilian(23, civPos);
            if (!Expect(civHandle >= 0, "civilian spawn failed")) return false;
            // Start unarmed so Greet/Wave On prompts appear cleanly.
            game::script::Cmd(game::script::OP_SET_CURRENT_CHAR_WEAPON).I(fixture.player).I(0).Run();
            stepMs = NowMs();
            return true;
        });

        Wait("driver-decoupled", "aiming at stopped driver without AskForRide shows Wave On and no Ask for Ride", 4000,
             [this] {
                 SendInput(driverHandle, false, false, false);
                 if (!ReadState() || !lastState.hudVisible) return false;
                 if (lastState.currentTargetHandle != driverHandle) return false;
                 if (!Expect(lastState.extensionCount == 0, "unexpected extension registered during standalone test")) {
                     return false;
                 }
                 if (!Expect(!pedride::HasHudAction(lastState, "Ask for Ride"),
                             "Ask for Ride appeared even though AskForRide.asi is not loaded")) {
                     return false;
                 }
                 bool ok = std::strcmp(lastState.targetTitle, "DRIVER") == 0 &&
                           pedride::HasHudAction(lastState, "Wave On");
                 if (!ok) return false;
                 sawDriverNoRide = true;
                 Record("driver prompt decoupled");
                 stepMs = NowMs();
                 return true;
             });

        Wait("greet-civilian", "aiming at civilian and pressing Greet turns disposition FRIENDLY", 5000, [this] {
            bool pulsed = (NowMs() - stepMs >= 300 && NowMs() - stepMs <= 450);
            SendInput(civHandle, false, pulsed, false);
            if (!ReadState() || !lastState.hudVisible || lastState.currentTargetHandle != civHandle) return false;
            if (std::strcmp(lastState.statusBadge, "FRIENDLY") == 0) {
                sawFriendly = true;
                Record("civilian greeted friendly");
                // Arm CJ with a 9mm pistol for the hold-up step.
                game::script::Cmd(game::script::OP_GIVE_WEAPON_TO_CHAR).I(fixture.player).I(22).I(30).Run();
                game::script::Cmd(game::script::OP_SET_CURRENT_CHAR_WEAPON).I(fixture.player).I(22).Run();
                stepMs = NowMs();
                return true;
            }
            return false;
        });

        Wait("rob-civilian", "armed hold-up shows Rob prompt and triggers civilian reaction", 5000, [this] {
            if (!ReadState()) {
                SendInput(civHandle, false, false, false);
                return false;
            }
            bool readyToRob = lastState.hudVisible && lastState.currentTargetHandle == civHandle &&
                              lastState.armedMode == 1 && pedride::HasHudAction(lastState, "Rob") &&
                              (NowMs() - stepMs >= 700);
            SendInput(civHandle, readyToRob, false, false);
            if (lastState.hudVisible && lastState.currentTargetHandle == civHandle &&
                (std::strcmp(lastState.statusBadge, "HANDS UP") == 0 ||
                 std::strcmp(lastState.statusBadge, "ROBBED") == 0 ||
                 std::strcmp(lastState.statusBadge, "FLEEING") == 0 ||
                 std::strcmp(lastState.statusBadge, "HOSTILE") == 0)) {
                sawRobReaction = true;
                Record("robbery reaction triggered");
                stepMs = NowMs();
                return true;
            }
            return false;
        });

        Wait("defuse-or-clear", "release held-up civilian cleanly and clear probe input", 4000, [this] {
            if (!ReadState()) return false;
            if (std::strcmp(lastState.statusBadge, "HANDS UP") == 0) {
                bool pulse = (NowMs() - stepMs >= 650 && NowMs() - stepMs <= 800);
                SendInput(civHandle, false, false, pulse);
                return false;
            }
            if (setInput) setInput(nullptr);
            Record("ped-robbery interaction clean");
            return true;
        });
    }

    void Reset() override {
        if (setInput) setInput(nullptr);
        game::script::Cmd(game::script::OP_REMOVE_ALL_CHAR_WEAPONS).I(fixture.player).Run();
    }

    void Details(std::ostream& out) const override {
        out << ",\"ext_count\":" << lastState.extensionCount
            << ",\"saw_driver_no_ride\":" << int(sawDriverNoRide)
            << ",\"saw_friendly\":" << int(sawFriendly)
            << ",\"saw_rob_reaction\":" << int(sawRobReaction);
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"pedrob_ticks\":" << lastState.tickCount;
    }
};

static Registration<PedRobberyInteractAndDecouple> pedRobberyInteractAndDecouple(__FILE__);

}  // namespace coop::test
