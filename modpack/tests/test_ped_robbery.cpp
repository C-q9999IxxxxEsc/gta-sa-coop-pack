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
        "InCarTalkRange=9.5\n"
        "InCarMaxSpeed=6.0\n"
        "WitnessWantedChance=150\n"
        "EnableSubtitles=0\n"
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
    assert(std::fabs(cfg.inCarTalkRange - 9.5f) < 0.01f);
    assert(std::fabs(cfg.inCarMaxSpeed - 6.0f) < 0.01f);
    assert(cfg.witnessWantedChance == 100);  // clamped
    assert(cfg.enableSubtitles == false);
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

    // 4. Ped archetype profiles & gang alliance rules.
    PedProfile civ = ProfileForPedType(sa::PED_TYPE_CIVMALE);
    PedProfile dealer = ProfileForPedType(sa::PED_TYPE_DEALER);
    PedProfile cop = ProfileForPedType(sa::PED_TYPE_COP);
    PedProfile ballas = ProfileForPedType(sa::PED_TYPE_GANG1);
    PedProfile aztecas = ProfileForPedType(sa::PED_TYPE_GANG8);
    assert(std::string(civ.title) == "STRANGER");
    assert(dealer.maxCash > civ.maxCash);
    assert(cop.isCop == true);
    assert(cop.complyGunPct < civ.complyGunPct);
    assert(std::string(ballas.title) == "BALLAS");
    assert(std::string(aztecas.title) == "AZTECAS");

    // Own gang (Grove Street) is always allied; Aztecas become allied after the Lowrider mission.
    assert(IsGangPedType(sa::PED_TYPE_GANG1) == true);
    assert(IsGangPedType(sa::PED_TYPE_GANG8) == true);
    assert(IsGangPedType(sa::PED_TYPE_CIVMALE) == false);
    assert(IsGangPedType(sa::PED_TYPE_MEDIC) == false);
    assert(IsAlliedGangType(sa::PED_TYPE_GANG2, false) == true);
    assert(IsAlliedGangType(sa::PED_TYPE_GANG2, true) == true);
    assert(IsAlliedGangType(sa::PED_TYPE_GANG8, false) == false);
    assert(IsAlliedGangType(sa::PED_TYPE_GANG8, true) == true);
    assert(IsAlliedGangType(sa::PED_TYPE_GANG1, true) == false);
    assert(IsAlliedGangType(sa::PED_TYPE_GANG3, true) == false);
    assert(IsAlliedGangType(sa::PED_TYPE_CIVMALE, true) == false);

    // Non-gang contextual talk option labels.
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_CIVMALE, PedDisposition::Idle, false)) == "Small Talk");
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_CIVMALE, PedDisposition::Friendly, false)) == "Ask Rumor");
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_CIVMALE, PedDisposition::Friendly, true)) == "Small Talk");
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_CIVMALE, PedDisposition::Agitated, false)) == "Back Off");
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_MEDIC, PedDisposition::Friendly, false)) == "Ask for Checkup");
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_MEDIC, PedDisposition::Friendly, true)) == "Thank Medic");
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_BUM, PedDisposition::Friendly, false)) == "Give $5");
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_COP, PedDisposition::Friendly, false)) == "Ask Officer");
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_DEALER, PedDisposition::Friendly, false)) == "Ask About Product");

    // Driver-specific talk labels.
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_CIVMALE, PedDisposition::Idle, false, true)) == "Ask Traffic");
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_CIVMALE, PedDisposition::Friendly, false, true)) == "Ask About Ride");
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_CIVMALE, PedDisposition::Friendly, true, true)) == "Small Talk");
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_CIVMALE, PedDisposition::Agitated, false, true)) == "Keep Driving");
    assert(std::string(TalkOptionLabel(sa::PED_TYPE_COP, PedDisposition::Friendly, false, true)) == "Ask Officer");

    // 5. main.scm ScriptSpace scan for $flag_sweet_mission_counter before PRINT_BIG 'SWEET_6'.
    uint8_t fakeScm[256] = {};
    // Offset 0x0040 = 64 holds the variable; bytecode at index 100 checks == 6 then prints 'SWEET_6'.
    fakeScm[100] = 0x38; fakeScm[101] = 0x00; fakeScm[102] = 0x02;
    fakeScm[103] = 0x40; fakeScm[104] = 0x00;  // global var byte offset 0x0040
    fakeScm[105] = 0x04; fakeScm[106] = 6;     // int8 literal 6
    fakeScm[120] = 0xBA; fakeScm[121] = 0x00; fakeScm[122] = 0x09;
    fakeScm[123] = 'S'; fakeScm[124] = 'W'; fakeScm[125] = 'E'; fakeScm[126] = 'E';
    fakeScm[127] = 'T'; fakeScm[128] = '_'; fakeScm[129] = '6'; fakeScm[130] = 0;
    assert(FindSweetMissionCounterOffset(fakeScm, sizeof(fakeScm)) == 0x0040);
    uint8_t emptyScm[64] = {};
    assert(FindSweetMissionCounterOffset(emptyScm, sizeof(emptyScm)) == -1);

    // 6. Aim-cone candidate scoring.
    assert(ScoreTargetCandidate(5.0f, 15.0f, 12.0f, 0.99f) < 0.0f);  // out of range
    assert(ScoreTargetCandidate(5.0f, 5.0f, 12.0f, 0.80f) < 0.0f);   // outside aim cone
    float deadCenter = ScoreTargetCandidate(5.0f, 5.0f, 12.0f, 0.999f);
    float offCenter = ScoreTargetCandidate(5.0f, 5.0f, 12.0f, 0.95f);
    assert(deadCenter >= 0.0f && offCenter > deadCenter);

    // 7. In-car talk speed gate and candidate scoring.
    assert(CanTalkFromVehicle(0.0f, 5.5f) == true);
    assert(CanTalkFromVehicle(5.5f, 5.5f) == true);
    assert(CanTalkFromVehicle(5.6f, 5.5f) == false);
    assert(CanTalkFromVehicle(0.0f, 0.0f) == false);   // disabled when maxSpeed <= 0
    assert(CanTalkFromVehicle(-1.0f, 5.5f) == false);

    assert(CanTalkToDriver(true, true, 0.0f, 5.5f) == true);
    assert(CanTalkToDriver(true, true, 4.0f, 5.5f) == true);
    assert(CanTalkToDriver(true, true, 6.0f, 5.5f) == false);   // driving too fast
    assert(CanTalkToDriver(true, false, 0.0f, 5.5f) == false);  // passenger, not driver
    assert(CanTalkToDriver(false, true, 0.0f, 5.5f) == false);  // not in vehicle

    // 8. PedRobbery extension API (KeySlot resolution, registration, reset & shutdown callbacks).
    assert(ResolveExtensionOfferVk(cfg, api::KeySlotRob, 0) == cfg.robKey);
    assert(ResolveExtensionOfferVk(cfg, api::KeySlotGreet, 0) == cfg.greetKey);
    assert(ResolveExtensionOfferVk(cfg, api::KeySlotAntagonize, 0) == cfg.antagonizeKey);
    assert(ResolveExtensionOfferVk(cfg, api::KeySlotDefuse, 0) == cfg.defuseKey);
    assert(ResolveExtensionOfferVk(cfg, api::KeySlotCustom, 'G') == 'G');
    assert(ResolveExtensionOfferVk(cfg, api::KeySlotCustom, 0) == 0);

    // Reject mismatched ABI size/version; accept valid v1 request.
    assert(GetHostApi(sizeof(api::HostApi) - 4, api::kVersion) == nullptr);
    assert(GetHostApi(sizeof(api::HostApi), api::kVersion + 1) == nullptr);
    const api::HostApi* host = GetHostApi(sizeof(api::HostApi), api::kVersion);
    assert(host != nullptr);
    assert(host->registerExtension != nullptr);
    assert(host->unregisterExtension != nullptr);

    static int resetCalls = 0;
    static int shutdownCalls = 0;
    api::Extension fakeExt{};
    fakeExt.size = sizeof(api::Extension);
    fakeExt.version = api::kVersion;
    fakeExt.id = "test-ext";
    fakeExt.onReset = []() { ++resetCalls; };
    fakeExt.onHostShutdown = []() { ++shutdownCalls; };

    uint32_t tok1 = host->registerExtension(&fakeExt);
    assert(tok1 != 0);
    // Re-registering the same id updates in place and keeps the same token.
    assert(host->registerExtension(&fakeExt) == tok1);

    InitInteraction(cfg);
    assert(host->generation >= 1);
    assert(resetCalls == 1);

    api::HostKeys keys{};
    host->getHostKeys(&keys);
    assert(keys.robKey == cfg.robKey && keys.defuseKey == cfg.defuseKey);

    api::SpeechIds speech{};
    host->getHostSpeechIds(&speech);
    assert(speech.rob == cfg.speechRob);

    char keyBuf[16] = {};
    host->formatKeyLabel(0x20, keyBuf, sizeof(keyBuf));
    assert(std::string(keyBuf) == "SPC");

    ShutdownInteraction();
    assert(shutdownCalls == 1);

    // Invalid extension struct is rejected cleanly.
    api::Extension badExt{};
    badExt.size = sizeof(api::Extension) - 4;
    badExt.version = api::kVersion;
    assert(host->registerExtension(&badExt) == 0);

    assert(ScoreInCarCandidate(0.3f, 8.5f, 1.0f) < 0.0f);   // too close / inside car
    assert(ScoreInCarCandidate(9.0f, 8.5f, 1.0f) < 0.0f);   // out of range
    float frontNear = ScoreInCarCandidate(4.0f, 8.5f, 0.9f);
    float behindSameDist = ScoreInCarCandidate(4.0f, 8.5f, -0.5f);
    float closerSide = ScoreInCarCandidate(2.0f, 8.5f, 0.0f);
    assert(frontNear >= 0.0f && behindSameDist > frontNear);
    assert(closerSide >= 0.0f && closerSide < frontNear);

    std::puts("PedRobbery C++ unit tests: OK");
    return 0;
}
