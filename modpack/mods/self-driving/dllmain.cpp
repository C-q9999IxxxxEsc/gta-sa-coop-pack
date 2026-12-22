#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "drive_session.h"
#include "hot_reload_api.h"


namespace {

using VoidFn = void(__cdecl*)();

VoidFn g_origGameProcess = nullptr;
VoidFn g_origRender = nullptr;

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
    selfdrive::TickDriving();
}

void __cdecl HookRender() {
    if (g_origRender) g_origRender();
    selfdrive::RenderDriving();
}

void WriteLog(const char* status, const selfdrive::Config& cfg, bool hooked) {
    char logPath[MAX_PATH] = {};
    if (!GetTempPathA(MAX_PATH, logPath)) return;
    lstrcatA(logPath, "SelfDriving.log");
    FILE* f = std::fopen(logPath, "w");
    if (!f) return;
    std::fprintf(f,
                 "SelfDriving.asi status: %s (PID %lu)\n"
                 "Enabled: %s\n"
                 "Speeds: Normal=%.1f Hurry=%.1f m/s\n"
                 "ArrivalRadius: %.1fm (WaypointAutoClearGrace: %.1fm)\n"
                 "Hooks: %s\n",
                 status,
                 static_cast<unsigned long>(GetCurrentProcessId()),
                 cfg.enabled ? "YES" : "NO",
                 cfg.planner.normalSpeedMps,
                 cfg.planner.hurrySpeedMps,
                 cfg.arrivalRadius,
                 cfg.waypointAutoClearGraceRadius,
                 hooked ? "OK" : "FAILED");
    std::fclose(f);
}

void InstallStandalonePlugin(HMODULE self) {
    selfdrive::Config cfg = selfdrive::LoadConfigNearModule(self);
    if (!IsSupportedExecutable()) {
        WriteLog("UNSUPPORTED_EXECUTABLE", cfg, false);
        return;
    }

    selfdrive::InitDriving(cfg);
    if (!cfg.enabled) {
        WriteLog("DISABLED_IN_INI", cfg, false);
        return;
    }

    // Chain at the same call sites as SA:COOP and the other gameplay mods.
    const bool hooked = RedirectCall(0x53E981, reinterpret_cast<const void*>(&HookGameProcess), &g_origGameProcess) &&
                        RedirectCall(0x53EBE4, reinterpret_cast<const void*>(&HookRender), &g_origRender);
    WriteLog(hooked ? "LOADED" : "HOOK_FAILURE", cfg, hooked);
}

}  // namespace

extern "C" {

__declspec(dllexport) const selfdrive::api::Api* __cdecl SelfDrivingGetApiV1(uint32_t size, uint32_t version) {
    return size == sizeof(selfdrive::api::Api) && version == selfdrive::api::kVersion ? selfdrive::GetDrivingApi()
                                                                                      : nullptr;
}

__declspec(dllexport) int __cdecl SelfDrivingGetPlannerStateV1(selfdrive::probe::PlannerState* out) {
    return selfdrive::GetPlannerProbeState(out);
}

__declspec(dllexport) int __cdecl SelfDrivingGetSessionStateV1(selfdrive::probe::SessionState* out) {
    return selfdrive::GetSessionProbeState(out);
}

__declspec(dllexport) void __cdecl SelfDrivingPressKeysV1(uint32_t keys) { selfdrive::PressProbeKeys(keys); }

__declspec(dllexport) uint32_t __cdecl HotReloadGetApiVersion() {
    return hotreload::kApiVersion;
}

__declspec(dllexport) bool __cdecl HotReloadInit(const hotreload::HotReloadContext* ctx) {
    if (!ctx || ctx->apiVersion != hotreload::kApiVersion) return false;
    selfdrive::Config cfg = selfdrive::LoadConfigFromDir(ctx->configDir);
    selfdrive::InitDriving(cfg);
    if (ctx->logFn) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "Init gen=%u enabled=%d speed=%.0f/%.0f",
                      ctx->generation, cfg.enabled ? 1 : 0, cfg.planner.normalSpeedMps, cfg.planner.hurrySpeedMps);
        ctx->logFn("SelfDriving", msg);
    }
    return true;
}

__declspec(dllexport) void __cdecl HotReloadOnConfigChanged(const hotreload::HotReloadContext* ctx) {
    if (!ctx) return;
    selfdrive::Config cfg = selfdrive::LoadConfigFromDir(ctx->configDir);
    selfdrive::ReloadDrivingConfig(cfg);
    if (ctx->logFn) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "Config reloaded enabled=%d speed=%.0f/%.0f arrival=%.1fm",
                      cfg.enabled ? 1 : 0, cfg.planner.normalSpeedMps, cfg.planner.hurrySpeedMps, cfg.arrivalRadius);
        ctx->logFn("SelfDriving", msg);
    }
}

__declspec(dllexport) void __cdecl HotReloadTick() {
    selfdrive::TickDriving();
}

__declspec(dllexport) void __cdecl HotReloadRenderHud() {
    selfdrive::RenderDriving();
}

__declspec(dllexport) void __cdecl HotReloadShutdown() {
    selfdrive::ShutdownDriving();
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
