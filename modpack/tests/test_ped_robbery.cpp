#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>

#include "config.h"
#include "game_sa.h"
#include "interaction.h"

int main() {
    using namespace pedrob;

    // 1. Key parsing & HUD keycap labels.
    assert(ParseKeyCode("r", 'X') == 'R');
    assert(ParseKeyCode("  e  ", 'R') == 'E');
    assert(ParseKeyCode("0x52", 'A') == 0x52);
    assert(ParseKeyCode("F5", 'A') == 0x74);
    assert(ParseKeyCode("SPACE", 'A') == 0x20);
    assert(ParseKeyCode("invalid-key", 'Q') == 'Q');

    assert(KeyLabel('R') == "R");
    assert(KeyLabel('Y') == "Y");
    assert(KeyLabel(0x20) == "SPC");
    assert(KeyLabel(0x74) == "F5");

    // 2. INI parsing with comments, clamping, and custom keybinds.
    const std::string ini =
        "; comment line\n"
        "[General]\n"
        "Enabled=1\n"
        "ArmedRange=14.5 ; inline comment\n"
        "MeleeRange=5.5\n"
        "TalkRange=8.0\n"
        "WitnessWantedChance=150\n"
        "EnableWanted=false\n"
        "[Keys]\n"
        "RobKey=E\n"
        "GreetKey=G\n"
        "AntagonizeKey=H\n"
        "DefuseKey=SPACE\n"
        "[Speech]\n"
        "Rob=227\n";
    Config cfg = ParseConfigText(ini);
    assert(cfg.enabled == true);
    assert(std::fabs(cfg.armedRange - 14.5f) < 0.01f);
    assert(std::fabs(cfg.meleeRange - 5.5f) < 0.01f);
    assert(std::fabs(cfg.talkRange - 8.0f) < 0.01f);
    assert(cfg.witnessWantedChance == 100);  // clamped
    assert(cfg.enableWanted == false);
    assert(cfg.robKey == 'E');
    assert(cfg.greetKey == 'G');
    assert(cfg.antagonizeKey == 'H');
    assert(cfg.defuseKey == 0x20);
    assert(cfg.speechRob == 227);

    // 3. Weapon classification.
    assert(ClassifyWeapon(0) == 0);   // fist
    assert(ClassifyWeapon(14) == 0);  // flowers
    assert(ClassifyWeapon(43) == 0);  // camera
    assert(ClassifyWeapon(4) == 1);   // knife
    assert(ClassifyWeapon(5) == 1);   // bat
    assert(ClassifyWeapon(22) == 2);  // 9mm pistol
    assert(ClassifyWeapon(24) == 2);  // desert eagle
    assert(ClassifyWeapon(25) == 2);  // shotgun
    assert(ClassifyWeapon(31) == 2);  // M4

    // 4. Ped archetype profiles.
    PedProfile civ = ProfileForPedType(sa::PED_TYPE_CIVMALE);
    PedProfile dealer = ProfileForPedType(sa::PED_TYPE_DEALER);
    PedProfile cop = ProfileForPedType(sa::PED_TYPE_COP);
    PedProfile ballas = ProfileForPedType(sa::PED_TYPE_GANG1);
    assert(std::string(civ.title) == "STRANGER");
    assert(dealer.maxCash > civ.maxCash);
    assert(cop.isCop == true);
    assert(cop.complyGunPct < civ.complyGunPct);
    assert(std::string(ballas.title) == "BALLAS");

    // 5. Aim-cone candidate scoring.
    assert(ScoreTargetCandidate(5.0f, 15.0f, 12.0f, 0.99f) < 0.0f);  // out of range
    assert(ScoreTargetCandidate(5.0f, 5.0f, 12.0f, 0.80f) < 0.0f);   // outside aim cone
    float deadCenter = ScoreTargetCandidate(5.0f, 5.0f, 12.0f, 0.999f);
    float offCenter = ScoreTargetCandidate(5.0f, 5.0f, 12.0f, 0.95f);
    assert(deadCenter >= 0.0f && offCenter > deadCenter);

    std::puts("PedRobbery C++ unit tests: OK");
    return 0;
}
