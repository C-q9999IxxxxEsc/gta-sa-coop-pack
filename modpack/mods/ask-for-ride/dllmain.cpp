#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "config.h"
#include "hot_reload_api.h"
#include "ride.h"

namespace {

using VoidFn = void(__cdecl*)();

VoidFn g_origGameProcess = nullptr;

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
    askride::TickHostBinding();
}

void WriteLog(const char* status, const askride::Config& cfg, bool hookTick) {
    char logPath[MAX_PATH] = {};
    if (!GetTempPathA(MAX_PATH, logPath)) return;
    lstrcatA(logPath, "AskForRide.log");
    FILE* f = std::fopen(logPath, "w");
    if (!f) return;
    std::fprintf(f,
                 "AskForRide.asi status: %s (PID %lu)\n"
                 "Enabled: %s\n"
                 "Speeds: Normal=%.1f (style %d) Hurry=%.1f (style %d)\n"
                 "ArrivalRadius: %.1fm (WaypointAutoClearGrace: %.1fm)\n"
                 "Hook: GameProcess=%s\n",
                 status,
                 static_cast<unsigned long>(GetCurrentProcessId()),
                 cfg.enabled ? "YES" : "NO",
                 cfg.normalCruiseSpeed,
                 cfg.normalDrivingStyle,
                 cfg.hurryCruiseSpeed,
                 cfg.hurryDrivingStyle,
                 cfg.arrivalRadius,
                 cfg.waypointAutoClearGraceRadius,
                 hookTick ? "OK" : "FAILED");
    std::fclose(f);
}

void InstallStandalonePlugin(HMODULE self) {
    askride::Config cfg = askride::LoadConfigNearModule(self);
    if (!IsSupportedExecutable()) {
        WriteLog("UNSUPPORTED_EXECUTABLE", cfg, false);
        return;
    }

    askride::InitRide(cfg);
    if (!cfg.enabled) {
        WriteLog("DISABLED_IN_INI", cfg, false);
        return;
    }

    // Chain cleanly at CGame::Process (same call site as SA:COOP and PedRobbery); binding to
    // PedRobbery.asi happens lazily on the main thread so load order never matters.
    bool okTick = RedirectCall(0x53E981, reinterpret_cast<const void*>(&HookGameProcess), &g_origGameProcess);
    WriteLog(okTick ? "LOADED" : "HOOK_FAILURE", cfg, okTick);
}

}  // namespace

extern "C" {

__declspec(dllexport) int __cdecl AskForRideGetProbeStateV1(askride::probe::State* out) {
    return askride::GetProbeState(out);
}

__declspec(dllexport) int __cdecl AskForRideGetProbePlanV1(askride::probe::Plan* out) {
    return askride::GetProbePlan(out);
}

__declspec(dllexport) int __cdecl AskForRideGetPlannerStateV1(askride::probe::PlannerState* out) {
    return askride::GetPlannerProbeState(out);
}

__declspec(dllexport) uint32_t __cdecl HotReloadGetApiVersion() {
    return hotreload::kApiVersion;
}

__declspec(dllexport) bool __cdecl HotReloadInit(const hotreload::HotReloadContext* ctx) {
    if (!ctx || ctx->apiVersion != hotreload::kApiVersion) return false;
    askride::Config cfg = askride::LoadConfigFromDir(ctx->configDir);
    askride::InitRide(cfg);
    askride::TickHostBinding();
    if (ctx->logFn) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "Init gen=%u enabled=%d bound=%d speed=%.0f/%.0f",
                      ctx->generation, cfg.enabled ? 1 : 0, askride::IsBoundToHost() ? 1 : 0,
                      cfg.normalCruiseSpeed, cfg.hurryCruiseSpeed);
        ctx->logFn("AskForRide", msg);
    }
    return true;
}

__declspec(dllexport) void __cdecl HotReloadOnConfigChanged(const hotreload::HotReloadContext* ctx) {
    if (!ctx) return;
    askride::Config cfg = askride::LoadConfigFromDir(ctx->configDir);
    askride::ReloadRideConfig(cfg);
    if (ctx->logFn) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "Config reloaded enabled=%d speed=%.0f/%.0f arrival=%.1fm",
                      cfg.enabled ? 1 : 0, cfg.normalCruiseSpeed, cfg.hurryCruiseSpeed, cfg.arrivalRadius);
        ctx->logFn("AskForRide", msg);
    }
}

__declspec(dllexport) void __cdecl HotReloadTick() {
    askride::TickHostBinding();
}

__declspec(dllexport) void __cdecl HotReloadShutdown() {
    askride::ShutdownRide();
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
