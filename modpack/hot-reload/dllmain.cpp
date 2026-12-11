#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "hud.h"
#include "manager.h"

namespace {

using VoidFn = void(__cdecl*)();
using MenuProcessFn = void(__fastcall*)(void* self, void* edx);

VoidFn g_origGameProcess = nullptr;
MenuProcessFn g_origMenuProcess = nullptr;
VoidFn g_origDebugDisplayText = nullptr;
VoidFn g_origDebugDisplayTextMenu = nullptr;
VoidFn g_origGameShutdown = nullptr;

std::wstring g_gameDir;
std::wstring g_scriptsDir;
std::wstring g_hotReloadDir;
bool g_hostInitialized = false;

hotreload::Manager g_manager;
bool g_prevReloadHotkey = false;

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

template <typename Fn>
bool RedirectCall(uintptr_t callSite, const void* detour, Fn* previous) {
    auto* code = reinterpret_cast<uint8_t*>(callSite);
    if (code[0] != 0xE8) return false;

    int32_t oldRel = 0;
    std::memcpy(&oldRel, code + 1, sizeof(oldRel));
    uintptr_t oldTarget = callSite + 5 + static_cast<uintptr_t>(static_cast<intptr_t>(oldRel));
    *previous = reinterpret_cast<Fn>(oldTarget);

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

std::wstring DirOfModule(HMODULE mod) {
    wchar_t path[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(mod, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return L"";
    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash) return L"";
    return std::wstring(path, static_cast<size_t>(slash - path + 1));
}

hotreload::HostConfig LoadHostConfig(const std::wstring& scriptsDir) {
    std::wstring iniPath = scriptsDir + L"DevHotReload.ini";
    FILE* f = _wfopen(iniPath.c_str(), L"rb");
    if (!f) return hotreload::HostConfig{};
    std::string content;
    char buf[1024];
    while (size_t got = std::fread(buf, 1, sizeof(buf), f)) {
        content.append(buf, got);
    }
    std::fclose(f);
    return hotreload::ParseHostConfigText(content);
}

bool IsGameForeground() {
    void* ps = *reinterpret_cast<void* const*>(0xC17040 + 0x14);  // RsGlobal.ps
    HWND gw = ps ? *reinterpret_cast<HWND const*>(ps) : nullptr;
    if (gw) return GetForegroundWindow() == gw;
    return *reinterpret_cast<const uint8_t*>(0x8D621C) != 0;
}

void EnsureInitialized() {
    if (g_hostInitialized) return;
    g_hostInitialized = true;

    hotreload::HostConfig cfg = LoadHostConfig(g_scriptsDir);
    g_manager.Initialize(g_gameDir, g_scriptsDir, g_hotReloadDir, cfg, [](const std::string& text, uint32_t rgb) {
        hotreload::ShowHudToast(text, rgb, GetTickCount());
    });
}

void CheckManualHotkey(uint32_t nowMs) {
    if (!IsGameForeground()) {
        g_prevReloadHotkey = false;
        return;
    }
    bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    bool f10Down = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    bool combo = ctrlDown && f10Down;
    if (combo && !g_prevReloadHotkey) {
        g_manager.ForceReloadAll(nowMs);
    }
    g_prevReloadHotkey = combo;
}

void __cdecl HookGameProcess() {
    if (g_origGameProcess) g_origGameProcess();
    EnsureInitialized();
    uint32_t nowMs = GetTickCount();
    CheckManualHotkey(nowMs);
    g_manager.Tick(nowMs);
}

void __fastcall HookMenuProcess(void* self, void* edx) {
    if (g_origMenuProcess) g_origMenuProcess(self, edx);
    // FrontendIdle runs when CGame::Process is paused in the menu; keep polling & hotkey active.
    constexpr int32_t kGameStateIdle = 9;
    if (*reinterpret_cast<const int32_t*>(0xC8D4C0) != kGameStateIdle) {
        EnsureInitialized();
        uint32_t nowMs = GetTickCount();
        CheckManualHotkey(nowMs);
        g_manager.Poll(nowMs);
    }
}

void __cdecl HookDebugDisplayText() {
    if (g_origDebugDisplayText) g_origDebugDisplayText();
    if (g_hostInitialized) {
        g_manager.RenderHud();
        hotreload::RenderHudToast(GetTickCount());
    }
}

void __cdecl HookDebugDisplayTextMenu() {
    if (g_origDebugDisplayTextMenu) g_origDebugDisplayTextMenu();
    if (g_hostInitialized) {
        hotreload::RenderHudToast(GetTickCount());
    }
}

void __cdecl HookGameShutdown() {
    if (g_hostInitialized) {
        g_manager.Shutdown();
        g_hostInitialized = false;
    }
    if (g_origGameShutdown) g_origGameShutdown();
}

void InstallHost(HMODULE self) {
    if (!IsSupportedExecutable()) return;

    g_gameDir = DirOfModule(nullptr);
    g_scriptsDir = DirOfModule(self);
    if (g_scriptsDir.empty()) g_scriptsDir = g_gameDir + L"scripts\\";
    g_hotReloadDir = g_scriptsDir + L"hotreload\\";

    // Only install lightweight call-site trampolines under loader lock;
    // actual mod discovery and LoadLibraryW happen on the first main-thread frame.
    RedirectCall(0x53E981, reinterpret_cast<const void*>(&HookGameProcess), &g_origGameProcess);
    RedirectCall(0x53E7A5, reinterpret_cast<const void*>(&HookMenuProcess), &g_origMenuProcess);
    RedirectCall(0x53EBE4, reinterpret_cast<const void*>(&HookDebugDisplayText), &g_origDebugDisplayText);
    RedirectCall(0x53E86C, reinterpret_cast<const void*>(&HookDebugDisplayTextMenu), &g_origDebugDisplayTextMenu);
    RedirectCall(0x748E6B, reinterpret_cast<const void*>(&HookGameShutdown), &g_origGameShutdown);
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        InstallHost(self);
    } else if (reason == DLL_PROCESS_DETACH) {
        // Avoid FreeLibrary under loader lock; HookGameShutdown handles normal exit cleanup.
    }
    return TRUE;
}
