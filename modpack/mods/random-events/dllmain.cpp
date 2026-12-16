// RandomEvents.asi: random street events for GTA San Andreas 1.0 US, standalone or with SA:COOP.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "config.h"
#include "coop_sync.h"
#include "events.h"
#include "game_sa.h"
#include "hot_reload_api.h"
#include "hud.h"
#include "random_events_api.h"

namespace {

using VoidFn = void(__cdecl*)();
using ModPacketCb = void(__cdecl*)(uint8_t, uint32_t, const void*, uint32_t);
using RegisterCbFn = void(__cdecl*)(uint32_t, ModPacketCb);

VoidFn g_origProcess = nullptr;
VoidFn g_origRender = nullptr;
revents::Director g_director;
std::wstring g_logPath;
bool g_enabled = false;
bool g_coopTried = false;
RegisterCbFn g_setCallback = nullptr;

void Log(const char* line) {
    if (g_logPath.empty()) return;
    if (FILE* f = _wfopen(g_logPath.c_str(), L"a")) {
        std::fprintf(f, "[%10u] %s\n", static_cast<unsigned>(revents::sa::TimeMs()), line);
        std::fclose(f);
    }
}

void __cdecl ReceivePacket(uint8_t sender, uint32_t tag, const void* data, uint32_t size) {
    if (g_enabled && tag == revents::kModTag) g_director.Receive(sender, data, size);
}

// coop.asi loads before the scripts folder's plugins but may not be there at all (standalone play)
void BindCoopPackets() {
    if (g_coopTried) return;
    g_coopTried = true;
    HMODULE coop = GetModuleHandleW(L"coop.asi");
    if (!coop) coop = GetModuleHandleW(L"coop.dll");
    if (!coop) {
        Log("SA:COOP not loaded: running alone.");
        return;
    }
    auto send = reinterpret_cast<revents::SendFn>(GetProcAddress(coop, "CoopSendModPacket"));
    g_setCallback = reinterpret_cast<RegisterCbFn>(GetProcAddress(coop, "CoopSetModPacketCallback"));
    if (!send || !g_setCallback) {
        g_setCallback = nullptr;
        Log("SA:COOP has no mod packets: events are not announced to other players.");
        return;
    }
    g_director.SetSend(send);
    g_setCallback(revents::kModTag, ReceivePacket);
    Log("Connected to SA:COOP mod packets (tag RNDE).");
}

void Configure(const std::wstring& dir) {
    g_logPath = dir + L"RandomEvents.log";
    revents::Config cfg = revents::LoadConfigFromFile(dir + L"RandomEvents.ini");
    g_director.SetLog(Log);
    g_director.Configure(cfg);
    g_enabled = cfg.enabled;
    char line[160];
    std::snprintf(line, sizeof(line), "RandomEvents.asi: enabled=%d debug=%d language=%s events=0x%X interval=%u-%us",
                  cfg.enabled ? 1 : 0, cfg.debug ? 1 : 0, cfg.language == revents::Language::Polish ? "pl" : "en",
                  cfg.enabledMask, cfg.minIntervalSec, cfg.maxIntervalSec);
    Log(line);
}

void Tick() {
    if (!g_enabled) return;
    BindCoopPackets();
    g_director.Tick();
}

void Render() {
    if (g_enabled) revents::RenderHud(g_director.Hud(), revents::sa::TimeMs());
}

void Shutdown() {
    if (g_setCallback) g_setCallback(revents::kModTag, nullptr);
    g_setCallback = nullptr;
    g_coopTried = false;
    g_director.SetSend(nullptr);
    g_director.Shutdown();
}

void __cdecl HookProcess() {
    g_origProcess();
    Tick();
}

void __cdecl HookRender() {
    g_origRender();
    Render();
}

bool RedirectCall(uintptr_t site, const void* detour, VoidFn* prev) {
    auto* code = reinterpret_cast<uint8_t*>(site);
    if (*code != 0xE8) return false;
    DWORD old = 0;
    if (!VirtualProtect(code + 1, 4, PAGE_EXECUTE_READWRITE, &old)) return false;
    uint32_t rel = 0;
    std::memcpy(&rel, code + 1, 4);
    *prev = reinterpret_cast<VoidFn>(site + 5 + rel);
    rel = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(detour) - (site + 5));
    std::memcpy(code + 1, &rel, 4);
    VirtualProtect(code + 1, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), code, 5);
    return true;
}

// The same executable check and call sites as the other mods: Idle's CGame::Process and DebugDisplayTextBuffer calls.
bool InstallStandalone() {
    auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    if (reinterpret_cast<uintptr_t>(base) != 0x400000) return false;
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto& hdr = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew)->OptionalHeader;
    if (hdr.AddressOfEntryPoint != 0x424570 || hdr.SizeOfImage != 0x1177000 ||
        *reinterpret_cast<const uint32_t*>(0x82457C) != 0x94BF) {
        return false;
    }
    return RedirectCall(0x53E981, reinterpret_cast<const void*>(&HookProcess), &g_origProcess) &&
           RedirectCall(0x53EBE4, reinterpret_cast<const void*>(&HookRender), &g_origRender);
}

// --- test API -------------------------------------------------------------------------------------------------------

int __cdecl TestForce(int type, int variant, int hasPoint, float x, float y, float z) {
    if (type <= 0 || type >= static_cast<int>(revents::EventType::Count)) return 0;
    revents::Point p{x, y, z};
    return g_director.Force(static_cast<revents::EventType>(type), variant, hasPoint ? &p : nullptr);
}

void __cdecl TestInput(int accept, int decline, int honk) { g_director.Inject(accept != 0, decline != 0, honk != 0); }

void __cdecl TestStatus(revents::RandomEventsStatus* out) {
    if (out) g_director.Read(*out);
}

const revents::RandomEventsTestApi g_testApi{sizeof(revents::RandomEventsTestApi), revents::kTestApiVersion,
                                             TestForce, TestInput, TestStatus};

}  // namespace

extern "C" {

__declspec(dllexport) const revents::RandomEventsTestApi* __cdecl RandomEventsGetTestApiV1(uint32_t size,
                                                                                          uint32_t version) {
    return size == sizeof(revents::RandomEventsTestApi) && version == revents::kTestApiVersion ? &g_testApi : nullptr;
}

__declspec(dllexport) uint32_t __cdecl HotReloadGetApiVersion() { return hotreload::kApiVersion; }

__declspec(dllexport) bool __cdecl HotReloadInit(const hotreload::HotReloadContext* ctx) {
    if (!ctx || ctx->apiVersion != hotreload::kApiVersion) return false;
    Configure(ctx->configDir);
    return true;
}

__declspec(dllexport) void __cdecl HotReloadOnConfigChanged(const hotreload::HotReloadContext* ctx) {
    if (ctx) Configure(ctx->configDir);
}

__declspec(dllexport) void __cdecl HotReloadTick() { Tick(); }
__declspec(dllexport) void __cdecl HotReloadRenderHud() { Render(); }
__declspec(dllexport) void __cdecl HotReloadShutdown() { Shutdown(); }

}  // extern "C"

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        if (hotreload::IsBeingLoadedByHost() || hotreload::IsDeferredToHost(self)) return TRUE;
        wchar_t path[MAX_PATH]{};
        DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
        if (!n || n >= MAX_PATH) return TRUE;
        std::wstring dir(path);
        dir.erase(dir.find_last_of(L"\\/") + 1);
        Configure(dir);
        if (!InstallStandalone()) Log("Unsupported gta_sa.exe (needs 1.0 US) or hooks taken: inactive.");
    }
    return TRUE;
}
