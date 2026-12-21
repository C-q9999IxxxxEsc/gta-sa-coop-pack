// Makes the save every live case starts from (host.clean_save). A new game's prologue ends before its first
// command, as it does for a partner joining after it (Missions.cpp, HookStartNewScript), and the story's threads
// end with it: left running, they start missions and phone calls in the middle of a case.
#include <windows.h>
#include <fstream>
#include <string>

#include "Scenario.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop::test {
using namespace game;
using namespace game::script;
namespace {

constexpr uintptr_t kMissionBlock = 0xA7A6A0;
constexpr uint32_t kSettleMs = 5000;
bool introEnded = false;
using StartScriptFn = void*(__cdecl*)(uint8_t*);
StartScriptFn startScript = nullptr, startScriptToo = nullptr;

void* __cdecl StartMission(uint8_t* ip) {
    static const uint8_t intro[] = {0xA4, 0x03, 0x09, 'I', 'N', 'T', 'R', 'O', 0};  // SCRIPT_NAME 'INTRO'
    if (ip == (uint8_t*)kMissionBlock && !memcmp(ip, intro, sizeof intro)) {
        ip[0] = 0x4E, ip[1] = 0x00;  // TERMINATE_THIS_SCRIPT
        introEnded = true;
    }
    return startScript(ip);
}

void EndStory() {
    for (const char* name : {"INT", "INTROST", "HELP", "FLOW", "OPENUP", "KEYCARD", "MOB_LA1", "MOB_LA2", "MOB_CAT",
                             "MOB_SF", "MOB_VEG", "MOB_RAN", "MOB_GF"})
        Cmd(0x0459).S8(name).Run();  // TERMINATE_ALL_SCRIPTS_WITH_THIS_NAME
}

struct CleanSave final : Module {
    bool wanted = false, arranged = false, done = false;
    uint32_t since = 0;
    CleanSave() { core::RegisterModule(this); }
    const char* Name() const override { return "CleanSave"; }

    void OnInstallHooks() override {
        wanted = GetFileAttributesA("clean-save.txt") != INVALID_FILE_ATTRIBUTES;
        if (!wanted) return;
        // Both launches of a mission in 1.0 US. The client's own hook is inside StartNewScript.
        if (!mem::RedirectCallFn(0x4899FA, &StartMission, &startScript) ||
            !mem::RedirectCallFn(0x489A7A, &StartMission, &startScriptToo) || startScript != startScriptToo)
            Fail("mission launch hook not installed");
    }

    void OnPostProcess() override {
        if (!wanted || done || !introEnded || !core::IsPlayerReady()) return;
        ambient::Frame frame{};
        ambientBridge.frame(&frame);
        const uint32_t now = GetTickCount();
        if (!arranged) {
            arranged = true;
            since = now;
            EndStory();
            CallMethod<0x50AC20>((void*)addr::TheCamera, 1.f, (int16_t)1);  // main.scm left the screen black
            Cmd(OP_SET_PLAYER_CONTROL).I(0).I(1).Run();
            Cmd(OP_DISPLAY_RADAR).I(1).Run();
            Cmd(OP_SET_TIME_OF_DAY).I(12).I(0).Run();
            // STAT_CITY_UNLOCKED: below 4, San Fierro and Las Venturas give wanted stars
            Ref<int32_t>(0xB79000 + (181 - 120) * 4) = 4;
            Fixtures fixture;
            fixture.Begin(frame.world);
            fixture.Teleport({2495.f, -1668.f, 13.4f});  // Grove Street
            return;
        }
        // One undisturbed stretch, so a script that raises the mission flag late can't get into the save.
        if (!frame.ready || frame.mission || frame.scene || frame.prologue || frame.saving) since = now;
        if (now - since < kSettleMs) return;
        std::vector<uint8_t> save;
        if (!core::SaveWorldSnapshot(save)) return Fail("the game refused to save");
        std::ofstream out("clean.tmp", std::ios::binary);
        out.write((const char*)save.data(), (std::streamsize)save.size());
        out.close();
        done = true;
        if (!out || !MoveFileA("clean.tmp", "clean.b")) Fail("could not write clean.b");
    }

    void Fail(const char* reason) {
        done = true;
        std::ofstream("clean-save.err") << reason;
    }
} cleanSave;

}  // namespace
}  // namespace coop::test
