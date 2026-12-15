#include "hot_reload_api.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "VehicleFuelApi.h"
#include "config.h"
#include "coop_sync.h"
#include "fuel_sim.h"
#include "hud.h"
#include "sound.h"

namespace {

using VoidFn = void(__cdecl*)();
using ModPacketCb = void(__cdecl*)(uint8_t, uint32_t, const void*, uint32_t);
using RegisterCbFn = void(__cdecl*)(uint32_t, ModPacketCb);

VoidFn g_origProcess = nullptr;
VoidFn g_origRender = nullptr;
const fuel::Api* g_api = nullptr;
RegisterCbFn g_setCallback = nullptr;
gasoline::SendFn g_sendPacket = nullptr;

gasoline::FuelSim g_sim;
std::wstring g_logPath;
std::wstring g_iniPath;
bool g_enabled = false;
bool g_debug = false;
bool g_warned = false;
bool g_audioStarted = false;
bool g_prevBuyDown = false;
std::string g_cheatBuf;
bool g_prevAlphaDown[26] = {};

void Log(const char* line) {
    if (g_logPath.empty()) return;
    if (FILE* f = _wfopen(g_logPath.c_str(), L"a")) {
        std::fprintf(f, "%s\n", line);
        std::fclose(f);
    }
}

void __cdecl DrawRadarOverlay() {
    if (!g_enabled || !g_api || !g_api->drawRadarBlip) return;
    for (const auto& b : g_sim.RadarBlips()) {
        g_api->drawRadarBlip(b.x, b.y, b.r, b.g, b.b, b.a, b.shortRange, b.kind);
    }
}

void __cdecl ReceivePacket(uint8_t sender, uint32_t tag, const void* data, uint32_t size) {
    if (g_enabled && tag == gasoline::kModTag) {
        g_sim.Receive(sender, data, size);
    }
}

void UnbindApi() {
    if (g_api && g_api->setRadarCallback) g_api->setRadarCallback(nullptr);
    if (g_setCallback) g_setCallback(gasoline::kModTag, nullptr);
    g_api = nullptr;
    g_setCallback = nullptr;
    g_sendPacket = nullptr;
}

void Shutdown() {
    UnbindApi();
    g_sim.Stop();
    gasoline::ShutdownHud();
    if (g_audioStarted) {
        gasoline::ShutdownFuelAudio();
        g_audioStarted = false;
    }
    g_enabled = false;
    g_prevBuyDown = false;
    g_cheatBuf.clear();
}

void Configure(const std::wstring& dir) {
    g_logPath = dir + L"Gasoline.log";
    g_iniPath = dir + L"Gasoline.ini";
    gasoline::Config cfg = gasoline::LoadConfigFromFile(g_iniPath);
    g_debug = cfg.debug;
    g_sim.SetConfig(cfg);
    if (!cfg.enabled && g_enabled) {
        Shutdown();
    }
    g_enabled = cfg.enabled;
}

bool PollCheatBuffer(const char* target) {
    for (int i = 0; i < 26; ++i) {
        bool down = (GetAsyncKeyState('A' + i) & 0x8000) != 0;
        if (down && !g_prevAlphaDown[i]) {
            g_cheatBuf.push_back(static_cast<char>('A' + i));
            if (g_cheatBuf.size() > 24) g_cheatBuf.erase(0, g_cheatBuf.size() - 24);
        }
        g_prevAlphaDown[i] = down;
    }
    size_t len = std::strlen(target);
    if (g_cheatBuf.size() >= len && g_cheatBuf.compare(g_cheatBuf.size() - len, len, target) == 0) {
        g_cheatBuf.clear();
        return true;
    }
    return false;
}

void Tick() {
    if (!g_enabled) return;
    // Never call waveOutOpen or spawn threads inside DllMain (Windows loader lock deadlock).
    if (!g_audioStarted) {
        gasoline::InitFuelAudio();
        g_audioStarted = true;
    }
    if (!g_api) {
        HMODULE mod = GetModuleHandleW(L"coop.asi");
        if (!mod) mod = GetModuleHandleW(L"coop.dll");
        if (mod) {
            g_api = fuel::Bind(reinterpret_cast<fuel::GetApi>(GetProcAddress(mod, "CoopGetVehicleFuelApiV1")));
            g_sendPacket = reinterpret_cast<gasoline::SendFn>(GetProcAddress(mod, "CoopSendModPacket"));
            g_setCallback = reinterpret_cast<RegisterCbFn>(GetProcAddress(mod, "CoopSetModPacketCallback"));
        }
        if (!g_api || !g_setCallback || !g_sendPacket) {
            g_api = nullptr;
            g_setCallback = nullptr;
            g_sendPacket = nullptr;
            if (!g_warned) Log("Missing or incompatible co-op vehicle fuel API; inactive.");
            g_warned = true;
            return;
        }
        g_setCallback(gasoline::kModTag, ReceivePacket);
        if (g_api->setRadarCallback) g_api->setRadarCallback(DrawRadarOverlay);
        if (g_debug) Log("Connected to co-op vehicle fuel API v1.");
    }

    fuel::Frame f{};
    g_api->frame(&f);

    gasoline::InputState input{};
    if (f.ready && f.foreground && !f.menuActive && !f.paused) {
        const auto& cfg = g_sim.GetConfig();
        bool buyDown = (GetAsyncKeyState(static_cast<int>(cfg.canisterBuyKey)) & 0x8000) != 0;
        input.buyCanisterPressed = buyDown && !g_prevBuyDown;
        g_prevBuyDown = buyDown;
        input.useCanisterHeld = (GetAsyncKeyState(static_cast<int>(cfg.canisterUseKey)) & 0x8000) != 0;
        if (cfg.allowCheats && PollCheatBuffer("GASOLINEQA")) {
            input.cheatFullTank = true;
        }
    } else {
        g_prevBuyDown = false;
    }

    g_sim.Tick(*g_api, input, g_sendPacket, g_debug ? Log : nullptr);
    bool muted = !f.ready || !f.foreground || f.menuActive || f.paused;
    gasoline::ApplyFuelAudio(g_sim.GetConfig(), g_sim.Sound(), muted);
}

void Render() {
    if (!g_enabled || !g_api) return;
    gasoline::RenderHud(g_sim.GetConfig(), g_sim.Hud(), g_api);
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

}  // namespace

extern "C" {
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
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        if (hotreload::IsBeingLoadedByHost() || hotreload::IsDeferredToHost(self)) return TRUE;
        wchar_t path[MAX_PATH]{};
        DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
        if (!n || n >= MAX_PATH) return TRUE;
        std::wstring dir(path);
        Configure(dir.substr(0, dir.find_last_of(L'\\') + 1));
        if (g_enabled && !InstallStandalone()) {
            Log("Unsupported executable or game hooks unavailable.");
        }
    } else if (reason == DLL_PROCESS_DETACH && !reserved && g_origProcess) {
        Shutdown();
    }
    return TRUE;
}
