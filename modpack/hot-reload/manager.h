#pragma once
// Core hot-reload manager for DevHotReload.asi (pure Win32, independent of GTA SA memory
// so it can be unit-tested end-to-end with real DLLs outside the game).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "hot_reload_api.h"

namespace hotreload {

struct FileStamp {
    bool exists = false;
    uint64_t writeTime = 0;
    uint64_t size = 0;

    bool operator==(const FileStamp& o) const {
        return exists == o.exists && writeTime == o.writeTime && size == o.size;
    }
    bool operator!=(const FileStamp& o) const { return !(*this == o); }
};

struct HostConfig {
    bool autoReload = true;
    bool showHudBanner = true;
    uint32_t pollIntervalMs = 250;
    uint32_t debounceMs = 150;
};

struct ManagedMod {
    std::wstring stem;        // e.g. L"PedRobbery"
    std::string stemUtf8;     // e.g. "PedRobbery"
    std::wstring sourcePath;  // e.g. L"...\\scripts\\hotreload\\PedRobbery.asi"
    std::wstring shadowPath;  // e.g. L"...\\scripts\\hotreload\\.shadow\\PedRobbery.0001.dll"
    std::wstring iniPath;     // e.g. L"...\\scripts\\PedRobbery.ini"

    HMODULE module = nullptr;
    uint32_t generation = 0;
    bool active = false;

    InitFn fnInit = nullptr;
    OnConfigChangedFn fnConfigChanged = nullptr;
    TickFn fnTick = nullptr;
    RenderHudFn fnRenderHud = nullptr;
    ShutdownFn fnShutdown = nullptr;

    FileStamp loadedBinStamp;
    FileStamp seenBinStamp;
    uint32_t binChangedAtMs = 0;
    bool pendingBinReload = false;

    FileStamp loadedIniStamp;
    FileStamp seenIniStamp;
    uint32_t iniChangedAtMs = 0;
    bool pendingIniReload = false;
};

using ToastCallback = std::function<void(const std::string& text, uint32_t rgb)>;

// Parses optional DevHotReload.ini text (pure helper for tests & host).
HostConfig ParseHostConfigText(const std::string& text);

// Reads write timestamp + size of a file using GetFileAttributesExW.
FileStamp QueryFileStamp(const std::wstring& path);

class Manager {
public:
    Manager() = default;
    ~Manager();

    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;

    // Initializes directories, cleans stale shadow files, discovers & loads all mods.
    void Initialize(const std::wstring& gameDir, const std::wstring& configDir,
                    const std::wstring& hotReloadDir, const HostConfig& cfg,
                    ToastCallback toastCb = nullptr);

    // Polls for new/removed/modified mods and INIs and performs safe main-thread reloads.
    void Poll(uint32_t nowMs);

    // Calls HotReloadTick() on all active mods.
    void TickMods();

    // Convenience: Poll(nowMs) followed by TickMods().
    void Tick(uint32_t nowMs);

    // Calls HotReloadRenderHud() on all active mods.
    void RenderHud();

    // Immediately reloads all discovered mods and their configs regardless of timestamps.
    // Returns the number of successfully reloaded mods.
    int ForceReloadAll(uint32_t nowMs);

    // Unloads all managed mods cleanly and removes shadow copies.
    void Shutdown();

    size_t ModCount() const { return m_mods.size(); }
    size_t ActiveModCount() const;
    const std::vector<ManagedMod>& Mods() const { return m_mods; }
    const HostConfig& Config() const { return m_cfg; }
    const std::wstring& LogPath() const { return m_logPath; }

    void Log(const char* modName, const char* message);
    void Notify(const std::string& text, uint32_t rgb);

private:
    void CleanupShadowDir();
    void DiscoverMods(uint32_t nowMs, bool initialLoad);
    bool LoadOrReloadMod(ManagedMod& mod, bool isInitial);
    void UnloadMod(ManagedMod& mod);
    void ReloadModConfig(ManagedMod& mod);
    void TryDeleteShadow(const std::wstring& shadowDll);
    HotReloadContext BuildContext(const ManagedMod& mod, uint32_t generation) const;

    static void __cdecl StaticLogBridge(const char* modName, const char* message);
    static void __cdecl StaticToastBridge(const char* message, uint32_t rgb);

    std::wstring m_gameDir;
    std::wstring m_configDir;
    std::wstring m_hotReloadDir;
    std::wstring m_shadowRoot;
    std::wstring m_shadowDir;
    std::wstring m_logPath;
    uint32_t m_instanceTag = 0;
    HostConfig m_cfg;
    ToastCallback m_toastCb;

    std::vector<ManagedMod> m_mods;
    uint32_t m_lastPollMs = 0;
    uint32_t m_nextShadowSeq = 1;
    bool m_initialized = false;
};

}  // namespace hotreload
