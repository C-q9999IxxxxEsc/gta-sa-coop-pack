#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "config.h"
#include "hot_reload_api.h"
#include "hud.h"
#include "interaction.h"

namespace {

using VoidFn = void(__cdecl*)();

VoidFn g_origGameProcess = nullptr;
VoidFn g_origDebugDisplayText = nullptr;

bool IsSupportedExecutable() {
    auto* base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    if (!base || reinterpret_cast<uintptr_t>(base) != 0x400000) return false;
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->OptionalHeader.AddressOfEntryPoint != 0x424570 ||
        nt->OptionalHeader.SizeOfImage != 0x1177000) {
        return false;
    }
    return *reinterpret_cast<const uint32_t*>(0x82457C) == 0x94BF;
}

bool RedirectCall(uintptr_t callSite, const void* detour, VoidFn* previous) {
    auto* code = reinterpret_cast<uint8_t*>(callSite);
    if (code[0] != 0xE8) return false;

    int32_t oldRel = 0;
    std::memcpy(&oldRel, code + 1, sizeof(oldRel));
    uintptr_t oldTarget = callSite + 5 + static_cast<uintptr_t>(static_cast<intptr_t>(oldRel));
    *previous = reinterpret_cast<VoidFn>(oldTarget);

    int32_t newRel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(detour) - (callSite + 5));
    DWORD oldProt = 0;
    if (!VirtualProtect(code + 1, sizeof(newRel), PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    std::memcpy(code + 1, &newRel, sizeof(newRel));
    DWORD ignored = 0;
    VirtualProtect(code + 1, sizeof(newRel), oldProt, &ignored);
    FlushInstructionCache(GetCurrentProcess(), code, 5);
    return true;
}

void __cdecl HookGameProcess() {
    if (g_origGameProcess) g_origGameProcess();
    pedrob::TickInteraction();
}

void __cdecl HookDebugDisplayText() {
    if (g_origDebugDisplayText) g_origDebugDisplayText();
    pedrob::RenderHud(pedrob::GetHudModel());
}

void WriteLog(const char* status, const pedrob::Config& cfg, bool hookTick, bool hookHud) {
    char logPath[MAX_PATH] = {};
    if (!GetTempPathA(MAX_PATH, logPath)) return;
    lstrcatA(logPath, "PedRobbery.log");
    FILE* f = std::fopen(logPath, "w");
    if (!f) return;
    HMODULE coop = GetModuleHandleW(L"coop.asi");
    if (!coop) coop = GetModuleHandleW(L"coop.dll");
    bool hasCoopInterop = coop && GetProcAddress(coop, "CoopGetPedOwnership") != nullptr;
    std::fprintf(f,
                 "PedRobbery.asi status: %s (PID %lu)\n"
                 "Enabled: %s\n"
                 "CoopInterop: %s\n"
                 "Keys: Rob=%s Greet=%s Antagonize=%s Defuse=%s\n"
                 "Hooks: GameProcess=%s HudDraw=%s\n",
                 status,
                 static_cast<unsigned long>(GetCurrentProcessId()),
                 cfg.enabled ? "YES" : "NO",
                 hasCoopInterop ? "YES" : "DEFERRED",
                 pedrob::KeyLabel(cfg.robKey).c_str(),
                 pedrob::KeyLabel(cfg.greetKey).c_str(),
                 pedrob::KeyLabel(cfg.antagonizeKey).c_str(),
                 pedrob::KeyLabel(cfg.defuseKey).c_str(),
                 hookTick ? "OK" : "FAILED",
                 hookHud ? "OK" : "FAILED");
    std::fclose(f);
}

void InstallStandalonePlugin(HMODULE self) {
    pedrob::Config cfg = pedrob::LoadConfigNearModule(self);
    if (!IsSupportedExecutable()) {
        WriteLog("UNSUPPORTED_EXECUTABLE", cfg, false, false);
        return;
    }

    pedrob::InitInteraction(cfg);
    if (!cfg.enabled) {
        WriteLog("DISABLED_IN_INI", cfg, false, false);
        return;
    }

    // Chain cleanly at the same call sites used by SA:COOP (Idle -> CGame::Process & DebugDisplayTextBuffer).
    bool okTick = RedirectCall(0x53E981, reinterpret_cast<const void*>(&HookGameProcess), &g_origGameProcess);
    bool okHud = RedirectCall(0x53EBE4, reinterpret_cast<const void*>(&HookDebugDisplayText), &g_origDebugDisplayText);
    WriteLog((okTick && okHud) ? "LOADED" : "PARTIAL_HOOK_FAILURE", cfg, okTick, okHud);
}

}  // namespace

extern "C" {

__declspec(dllexport) const pedrob::api::HostApi* __cdecl PedRobberyGetHostApiV1(uint32_t size, uint32_t version) {
    return pedrob::GetHostApi(size, version);
}

__declspec(dllexport) void __cdecl PedRobberySetProbeInputV1(const pedrob::api::ProbeInput* in) {
    pedrob::SetProbeInput(in);
}

__declspec(dllexport) int __cdecl PedRobberyGetProbeStateV1(pedrob::api::ProbeState* out) {
    return pedrob::GetProbeState(out);
}

__declspec(dllexport) uint32_t __cdecl HotReloadGetApiVersion() {
    return hotreload::kApiVersion;
}

__declspec(dllexport) bool __cdecl HotReloadInit(const hotreload::HotReloadContext* ctx) {
    if (!ctx || ctx->apiVersion != hotreload::kApiVersion) return false;
    pedrob::Config cfg = pedrob::LoadConfigFromDir(ctx->configDir);
    pedrob::InitInteraction(cfg);
    if (ctx->logFn) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "Init gen=%u enabled=%d keys=%s/%s/%s/%s",
                      ctx->generation, cfg.enabled ? 1 : 0,
                      pedrob::KeyLabel(cfg.robKey).c_str(),
                      pedrob::KeyLabel(cfg.greetKey).c_str(),
                      pedrob::KeyLabel(cfg.antagonizeKey).c_str(),
                      pedrob::KeyLabel(cfg.defuseKey).c_str());
        ctx->logFn("PedRobbery", msg);
    }
    return true;
}

__declspec(dllexport) void __cdecl HotReloadOnConfigChanged(const hotreload::HotReloadContext* ctx) {
    if (!ctx) return;
    pedrob::Config cfg = pedrob::LoadConfigFromDir(ctx->configDir);
    pedrob::ReloadInteractionConfig(cfg);
    if (ctx->logFn) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "Config reloaded enabled=%d keys=%s/%s/%s/%s",
                      cfg.enabled ? 1 : 0,
                      pedrob::KeyLabel(cfg.robKey).c_str(),
                      pedrob::KeyLabel(cfg.greetKey).c_str(),
                      pedrob::KeyLabel(cfg.antagonizeKey).c_str(),
                      pedrob::KeyLabel(cfg.defuseKey).c_str());
        ctx->logFn("PedRobbery", msg);
    }
}

__declspec(dllexport) void __cdecl HotReloadTick() {
    pedrob::TickInteraction();
}

__declspec(dllexport) void __cdecl HotReloadRenderHud() {
    pedrob::RenderHud(pedrob::GetHudModel());
}

__declspec(dllexport) void __cdecl HotReloadShutdown() {
    pedrob::ShutdownInteraction();
}

}  // extern "C"

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        if (hotreload::IsBeingLoadedByHost() || hotreload::IsDeferredToHost(self)) {
            return TRUE;
        }
        InstallStandalonePlugin(self);
    }
    return TRUE;
}
