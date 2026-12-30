#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "driving/drive_session.h"
#include "game/hooks.h"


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

void __cdecl HookGameProcess() {
    if (g_origGameProcess) g_origGameProcess();
    selfdrive::TickDriving();
}

void __cdecl HookRender() {
    // Below chat and menus of other mods.
    selfdrive::RenderDriving();
    if (g_origRender) g_origRender();
}

void WriteLog(const char* status, const selfdrive::Config& cfg, bool hooked) {
    wchar_t logPath[MAX_PATH] = {};
    DWORD n = GetTempPathW(MAX_PATH, logPath);
    if (!n || n + 16 >= MAX_PATH) return;
    wcscpy(logPath + n, L"SelfDriving.log");
    FILE* f = _wfopen(logPath, L"w");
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
    if (!IsSupportedExecutable()) {
        WriteLog("UNSUPPORTED_EXECUTABLE", {}, false);
        return;
    }

    const auto cfg = selfdrive::LoadConfigNearModule(self);
    if (!cfg.enabled) {
        WriteLog("DISABLED_IN_INI", cfg, false);
        return;
    }

    // Chain at the same call sites as SA:COOP and the other gameplay mods.
    using namespace selfdrive::hooks;
    g_origGameProcess = Previous(0x53E981);
    g_origRender = Previous(0x53EBE4);
    Patch idle[] = {Patch::Branch(0x53E981, 0xE8, uintptr_t(g_origGameProcess), uintptr_t(&HookGameProcess)),
                    Patch::Branch(0x53EBE4, 0xE8, uintptr_t(g_origRender), uintptr_t(&HookRender))};
    const bool hooked = g_origGameProcess && g_origRender && Install(idle);
    if (hooked) selfdrive::InitDriving(cfg, true);
    WriteLog(hooked ? "LOADED" : "HOOK_FAILURE", cfg, hooked);
}

}  // namespace

extern "C" {

__declspec(dllexport) const selfdrive::api::Api* __cdecl SelfDrivingGetApiV1(uint32_t size, uint32_t version) {
    return size == sizeof(selfdrive::api::Api) && version == selfdrive::api::kVersion ? selfdrive::GetDrivingApi()
                                                                                      : nullptr;
}

}  // extern "C"

#ifdef SELFDRIVING_LOADER
#include "driver_loader.h"
#endif

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
#ifdef SELFDRIVING_LOADER
        if (ManagedByLoader(self)) return TRUE;
#endif
        InstallStandalonePlugin(self);
    }
    return TRUE;
}
