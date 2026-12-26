#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "game_sa.h"
#include "hot_reload_api.h"

namespace {

using VoidFn = void(__cdecl*)();
constexpr uintptr_t kTickCall = 0x53E981;  // call CGame::Process

VoidFn g_previous = nullptr;
bool g_enabled = false, g_debug = false;
lively::NativeGame g_game;
lively::Sip g_sip(g_game);

bool SupportedGame() {
    auto* base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    if (reinterpret_cast<uintptr_t>(base) != 0x400000) return false;
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    return nt->OptionalHeader.AddressOfEntryPoint == 0x424570 && nt->OptionalHeader.SizeOfImage == 0x1177000 &&
           *reinterpret_cast<const uint32_t*>(0x82457C) == 0x94BF;
}

void __cdecl Tick() {
    if (g_previous) g_previous();
    g_sip.Tick();
}

// Chains to whatever the call led to before (the client, other mods). Anything but a call there: stay out.
bool InstallTick() {
    auto* code = reinterpret_cast<uint8_t*>(kTickCall);
    if (*code != 0xE8) return false;
    int32_t offset;
    std::memcpy(&offset, code + 1, sizeof(offset));
    g_previous = reinterpret_cast<VoidFn>(kTickCall + 5 + offset);
    offset = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&Tick) - (kTickCall + 5));
    DWORD old = 0, ignored = 0;
    if (!VirtualProtect(code + 1, sizeof(offset), PAGE_EXECUTE_READWRITE, &old)) return false;
    std::memcpy(code + 1, &offset, sizeof(offset));
    VirtualProtect(code + 1, sizeof(offset), old, &ignored);
    FlushInstructionCache(GetCurrentProcess(), code, 5);
    return true;
}

void ReadConfig(const std::string& ini) {
    g_enabled = GetPrivateProfileIntA("General", "Enabled", 0, ini.c_str()) != 0;
    g_debug = GetPrivateProfileIntA("General", "Debug", 0, ini.c_str()) != 0;
}

void OpenLog(const std::string& path, const char* status) {
    g_game.log = std::fopen(path.c_str(), "w");
    if (!g_game.log) return;
    std::fprintf(g_game.log, "LivelyPeds: %s, enabled=%d debug=%d, previous tick %08X\n", status, g_enabled, g_debug,
                 static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_previous)));
    std::fflush(g_game.log);
}

void Install(HMODULE self) {
    char path[MAX_PATH] = {};
    DWORD length = GetModuleFileNameA(self, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return;
    std::string stem(path, length);
    stem.resize(stem.find_last_of('.'));
    ReadConfig(stem + ".ini");
    if (!g_enabled) return;
    const char* status = !SupportedGame() ? "unsupported game" : !InstallTick() ? "tick call not found" : "ready";
    if (std::strcmp(status, "ready")) g_enabled = false;  // nothing would run a started sip
    OpenLog(stem + ".log", status);
}

std::string HostPath(const hotreload::HotReloadContext* ctx, const char* name) {
    char dir[MAX_PATH] = {};
    WideCharToMultiByte(CP_ACP, 0, ctx->configDir, -1, dir, MAX_PATH, nullptr, nullptr);
    return std::string(dir) + name;
}

}  // namespace

void lively::NativeGame::Log(const probe::State& s) {
    if (!log) return;
    std::fprintf(log,
                 "seq=%u ped=%u:%04x/%d clip=%s phase=%d end=%d prepare=%u stand=%u slot=%u time=%.3f/%.3f loaded=%d "
                 "blocker=%s drink=%d out=%d made=%u removed=%u gone=%u\n",
                 s.sequence, s.owner, s.netId, s.handle, probe::ClipName(s.clip), int(s.phase), int(s.end), s.prepareMs,
                 s.standMs, s.slotMs, s.clipTime, s.clipTotal, s.loadedAtStart, s.blocker[0] ? s.blocker : "-", s.drink, s.drinkOut,
                 s.drinksMade, s.drinksRemoved, s.drinksGone);
    std::fflush(log);
}

extern "C" {

__declspec(dllexport) int __cdecl LivelyPedsStartV1(const lively::probe::Start* in) {
    if (!g_enabled || !g_debug || !in || in->size != sizeof(*in) || in->clip > lively::Clip::VendDrink ||
        in->standMs > 10000 || in->fault > lively::probe::Fault::KeepDrink) return 0;
    return g_sip.Start(in->handle, in->clip, in->standMs, in->allowUnannounced, in->fault);
}

__declspec(dllexport) int __cdecl LivelyPedsGetStateV1(lively::probe::State* out) {
    if (!g_enabled || !g_debug || !out || out->size != sizeof(*out)) return 0;
    *out = g_sip.State();
    out->size = sizeof(*out);
    return 1;
}

// What switching the mod off does, without switching it off.
__declspec(dllexport) int __cdecl LivelyPedsCancelV1() { return g_enabled && g_debug && g_sip.Cancel(); }

// Development only: DevHotReload.asi calls these on the game thread and owns the tick.
__declspec(dllexport) uint32_t __cdecl HotReloadGetApiVersion() { return hotreload::kApiVersion; }

__declspec(dllexport) bool __cdecl HotReloadInit(const hotreload::HotReloadContext* ctx) {
    if (!ctx || ctx->apiVersion != hotreload::kApiVersion || !SupportedGame()) return false;
    ReadConfig(HostPath(ctx, "LivelyPeds.ini"));
    OpenLog(HostPath(ctx, "LivelyPeds.log"), "hot reload");
    return true;
}

__declspec(dllexport) void __cdecl HotReloadOnConfigChanged(const hotreload::HotReloadContext* ctx) {
    if (!ctx) return;
    ReadConfig(HostPath(ctx, "LivelyPeds.ini"));
    if (!g_enabled) g_sip.Cancel();
}

__declspec(dllexport) void __cdecl HotReloadTick() { g_sip.Tick(); }

// The DLL goes after this. The game's own code runs both tasks, so one that is no longer ours may stay.
__declspec(dllexport) void __cdecl HotReloadShutdown() {
    g_enabled = false;
    g_sip.Cancel();
    if (g_game.log) std::fclose(g_game.log);
    g_game.log = nullptr;
}

}  // extern "C"

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        if (!hotreload::IsBeingLoadedByHost() && !hotreload::IsDeferredToHost(self)) Install(self);
    }
    // No work on detach: it may not be the game thread. A standalone copy is never unloaded before the game closes.
    return TRUE;
}
