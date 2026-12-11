#pragma once
// Shared C ABI between the dev-only DevHotReload.asi host and hot-reloadable custom ASI mods.
//
// Custom mods stay 100% standalone for player releases (loaded directly by vorbisFile.dll).
// When DevHotReload.asi is installed in scripts/ during development, it loads shadow-copied
// binaries from scripts/hotreload/ and drives their lifecycle through these exported C symbols:
//
//   extern "C" {
//       __declspec(dllexport) uint32_t __cdecl HotReloadGetApiVersion();
//       __declspec(dllexport) bool     __cdecl HotReloadInit(const HotReloadContext* ctx);
//       __declspec(dllexport) void     __cdecl HotReloadOnConfigChanged(const HotReloadContext* ctx); // optional
//       __declspec(dllexport) void     __cdecl HotReloadTick();                                       // optional
//       __declspec(dllexport) void     __cdecl HotReloadRenderHud();                                  // optional
//       __declspec(dllexport) void     __cdecl HotReloadShutdown();                                   // optional
//   }
//
// Because DevHotReload.asi installs the GTA SA trampoline hooks once and never unloads,
// mod DLLs can be freely rebuilt, shadow-copied, unloaded, and reloaded while GTA SA is running.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <cwchar>

namespace hotreload {

constexpr uint32_t kApiVersion = 1;

// Process-scoped env var temporarily set by DevHotReload.asi while calling LoadLibraryW
// on a shadow-copied mod binary, so the mod's DllMain knows not to install standalone hooks.
constexpr const wchar_t* kEnvLoadingVar = L"SACOOP_DEV_HOTRELOAD_LOADING";

// Module name of the dev host ASI, used by standalone DllMain to detect an active host.
constexpr const wchar_t* kHostModuleName = L"DevHotReload.asi";

struct HotReloadContext {
    uint32_t apiVersion;        // Always kApiVersion
    uint32_t generation;        // 1 on initial load, incremented on each hot-reload
    const wchar_t* gameDir;     // e.g. L"C:\\Games\\GTA San Andreas\\" (with trailing backslash)
    const wchar_t* configDir;   // e.g. L"C:\\Games\\GTA San Andreas\\scripts\\" (with trailing backslash)
    const wchar_t* sourcePath;  // Original (non-shadow) mod path inside scripts/hotreload/
    void(__cdecl* logFn)(const char* modName, const char* message);
    void(__cdecl* toastFn)(const char* message, uint32_t rgbColor);
};

using GetApiVersionFn = uint32_t(__cdecl*)();
using InitFn = bool(__cdecl*)(const HotReloadContext* ctx);
using OnConfigChangedFn = void(__cdecl*)(const HotReloadContext* ctx);
using TickFn = void(__cdecl*)();
using RenderHudFn = void(__cdecl*)();
using ShutdownFn = void(__cdecl*)();

// Call from DllMain(DLL_PROCESS_ATTACH) to check if the dev hot-reload host is currently loading this DLL.
inline bool IsBeingLoadedByHost() {
    wchar_t buf[8] = {};
    return GetEnvironmentVariableW(kEnvLoadingVar, buf, 8) > 0 && buf[0] == L'1';
}

// Call from standalone DllMain(DLL_PROCESS_ATTACH) to avoid running a duplicate copy when
// DevHotReload.asi is already installed and managing scripts\hotreload\<filename>.
inline bool IsDeferredToHost(HMODULE self) {
    if (!GetModuleHandleW(kHostModuleName)) return false;
    wchar_t path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(self, path, MAX_PATH);
    if (!len || len >= MAX_PATH) return false;

    const wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash) return false;
    const wchar_t* fileName = slash + 1;

    wchar_t candidate[MAX_PATH] = {};
    size_t dirLen = static_cast<size_t>(slash - path + 1);
    if (dirLen + 10 + wcslen(fileName) + 1 >= MAX_PATH) return false;
    wmemcpy(candidate, path, dirLen);
    wcscpy(candidate + dirLen, L"hotreload\\");
    wcscat(candidate, fileName);

    DWORD attrs = GetFileAttributesW(candidate);
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

}  // namespace hotreload
