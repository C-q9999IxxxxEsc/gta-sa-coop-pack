// Linked only by build.py --with. All callbacks run on the game thread.
#include <windows.h>
#include <filesystem>
#include <iomanip>
#include <map>
#include <sstream>

#include "Scenario.h"
#include "shared/api/net-session/Session.h"
#include "shared/lib/core/Core.h"

namespace coop::test {
static auto& Cases() {
    static std::map<std::string, Scenario::Factory> cases;
    return cases;
}

void Scenario::Register(const char* source, Factory make) {
    std::filesystem::path path(source);
    auto id = path.parent_path().filename().string() + "/" + path.stem().string();
    auto [it, unique] = Cases().emplace(id, make);
    if (!unique) it->second = nullptr;
}

struct Runtime final : Module {
    std::unique_ptr<Scenario> active;
    bool warm = false, announced = false, guest = false;
    decltype(ambientBridge.frame) readFrame = nullptr;
    Runtime() { core::RegisterModule(this); }
    const char* Name() const override { return "GameplayProbe"; }

    void OnInstallHooks() override {
        warm = GetFileAttributesA("warm.txt") != INVALID_FILE_ATTRIBUTES;
        guest = GetFileAttributesA("guest.txt") != INVALID_FILE_ATTRIBUTES;
        if (!warm) Start();
    }

    void Start() {
        std::ifstream request("request.txt");
        std::string line, args, id, run, shadow;
        std::getline(request, line);
        std::getline(request, args);  // optional second line: the case's own input
        std::istringstream header(line);
        if (!(header >> id >> run) || run.size() != 32 ||
            run.find_first_not_of("0123456789abcdef") != std::string::npos) return;
        std::string role;
        header >> shadow >> role;
        if (shadow == "-") shadow.clear();
        if (!role.empty() && role != "observer" && role != "owner") return;
        request.close();
        if (!DeleteFileA("request.txt")) return;
        auto it = Cases().find(id);
        if (it == Cases().end() || !it->second) return;
        active = it->second();
        readFrame = ambientBridge.frame; // runtime reads must bypass the scenario's dispatch recorder
        active->id = id;
        active->run = run;
        active->shadow = shadow;
        active->args = args;
        active->role = role;
        active->start = GetTickCount();
        active->trace.open("timeline.jsonl");
        active->Setup("ready", role.empty() ? "solo free-roam host" : "two free-roam players", 15000, [this] {
            if (active->Paired()) {
                for (int i = 0; i < ambient::MaxPlayers; ++i)
                    if (i != active->frame.local && active->frame.players[i].present) active->peer = i;
            }
            return active->FreeRoam();
        });
        active->Enter();
    }

    void OnGameStarted() override {
        if (active && !active->index) active->since = GetTickCount();
    }

    void OnPostProcess() override {
        if (warm && !active) {
            if (!announced) {
                ambient::Frame frame{};
                ambientBridge.frame(&frame);
                if (!frame.ready || frame.restarting || !frame.online || Net().IsHost() == guest) return;
                std::ofstream("ready.tmp") << "{\"pid\":" << GetCurrentProcessId()
                    << ",\"local\":" << int(frame.local) << ",\"host\":" << int(Net().IsHost()) << "}";
                announced = MoveFileA("ready.tmp", "ready.json");
                return;
            }
            if (GetFileAttributesA("request.txt") != INVALID_FILE_ATTRIBUTES) Start();
        }
        if (!active) return;
        readFrame(&active->frame);
        // The runner verified the hash of this exact shadow DLL before
        // publishing the request. Don't run through a mid-case unload.
        if (!active->Finished() && !active->shadow.empty() && !GetModuleHandleA(active->shadow.c_str()))
            active->Finish("SETUP_ERROR", "expected hot-reload generation is not loaded");
        if (active->verdict.empty()) return active->Tick();
        if (active->verdict == "PASS" || GetFileAttributesA("failure.bmp") != INVALID_FILE_ATTRIBUTES ||
            GetTickCount() - active->since >= 500) {
            active->Cleanup();
            active.reset();
        }
    }
} runtime;

bool Scenario::FreeRoam() const {
    if (!frame.ready || (!Paired() && !Net().IsHost()) || frame.restarting || frame.mission || frame.scene ||
        frame.saving || frame.prologue || core::ConnectMenuVisible()) return false;
    if (Paired()) {
        if (!frame.online || peer < 0) return false;
        auto& remote = frame.players[peer];
        if (!remote.present || !remote.known || !remote.alive || remote.wanted) return false;
    }
    for (int i = 0; i < ambient::MaxPlayers; ++i)
        if (i != frame.local && i != peer && frame.players[i].present) return false;
    const auto& me = frame.players[frame.local];
    auto* player = game::FindPlayerPed(0);
    return me.known && me.alive && !me.wanted && player && (!player->InVehicle() || (index > 0 && AllowInVehicle()));
}

void Scenario::Setup(const char* name, const char* goal, uint32_t ms, Condition ready) {
    steps.push_back({name, goal, ms, std::move(ready), true});
}

void Scenario::Wait(const char* name, const char* goal, uint32_t ms, Condition done) {
    steps.push_back({name, goal, ms, std::move(done), false});
}

bool Scenario::Expect(bool condition, const char* reason) {
    if (!condition) Finish(steps[index].setup ? "SETUP_ERROR" : "FAIL", reason);
    return condition;
}

void Scenario::Enter() {
    since = GetTickCount();
    Record("enter");
}

void Scenario::Tick() {
    if (index && (frame.world != fixture.world || !FreeRoam() || game::FindPlayerPed(0) != game::GetPed(fixture.player)))
        return Finish("SETUP_ERROR", "lost free-roam session");
    if ((index || core::IsInGame()) && GetTickCount() - since >= steps[index].limit) {
        Expect(false, "condition not reached before deadline");
        return;
    }
    if (!index) {
        if (!steps[0].done()) return;
        arranged = GetTickCount();
        fixture.Begin(frame.world);
        Plan();
        if (!verdict.empty()) return;
        if (steps.size() == 1 || steps.back().setup) return Finish("SETUP_ERROR", "missing gameplay assertion");
        ++index;
        return Enter();
    }
    Observe();
    // Consume consecutive satisfied waits in the same frame: a child task
    // may only exist on the first frame after assignment.
    while (!Finished()) {
        if (!steps[index].done() || Finished()) return;
        if (index + 1 == steps.size()) return Finish("PASS", "all conditions satisfied");
        ++index;
        Enter();
    }
}

void Scenario::Record(const char* event, const char* step) {
    trace << "{\"run_id\":\"" << run << "\",\"scenario\":\"" << id << "\",\"elapsed_ms\":" << GetTickCount() - start
          << ",\"world\":" << frame.world << ",\"game_ms\":" << frame.gameTime
          << ",\"local\":" << int(frame.local) << ",\"peer\":" << peer << ",\"role\":\"" << role << "\""
          << ",\"mission\":" << int(frame.mission) << ",\"scene\":" << int(frame.scene)
          << ",\"menu_or_save\":" << int(frame.saving) << ",\"wanted\":"
          << (frame.ready ? int(frame.players[frame.local].wanted) : -1)
          << ",\"step\":" << std::quoted(step ? step : steps[index].name) << ",\"event\":" << std::quoted(event);
    Metrics(trace);
    if (!step && fixture.player >= 0 && frame.ready && frame.world == fixture.world && !frame.restarting) Details(trace);
    trace << "}" << std::endl;
}

void Scenario::Finish(const char* status, const char* reason) {
    if (!verdict.empty()) return;
    verdict = status;
    actual = reason;
    Record(reason);
    since = GetTickCount();
    if (verdict != "PASS") core::RequestScreenshot("failure.bmp");
}

void Scenario::Cleanup() {
    Reset();
    bool clean = fixture.Restore(frame);
    const char* step = steps[index].name;
    const char* expected = steps[index].goal;
    if (!clean && verdict == "PASS") {
        verdict = "SETUP_ERROR";
        step = "reset";
        expected = "fixture removed and player restored";
        actual = "fixture remained or player not restored";
    }
    Record(clean ? "removed" : "discard world", "reset");
    trace.close();
    std::ofstream out("result.tmp");
    auto end = GetTickCount();
    out << "{\"run_id\":\"" << run << "\",\"scenario\":\"" << id << "\",\"verdict\":\"" << verdict
        << "\",\"pid\":" << GetCurrentProcessId() << ",\"shadow\":" << std::quoted(shadow)
        << ",\"step\":" << std::quoted(step) << ",\"expected\":" << std::quoted(expected)
        << ",\"actual\":" << std::quoted(actual) << ",\"world\":" << fixture.world
        << ",\"elapsed_ms\":" << end - start << ",\"reset_ms\":" << end - since
        << ",\"scenario_ms\":" << (arranged ? since - arranged : 0);
    Metrics(out);
    out << "}";
    out.close();
    if (out) MoveFileW(L"result.tmp", L"result.json");
}

}  // namespace coop::test
