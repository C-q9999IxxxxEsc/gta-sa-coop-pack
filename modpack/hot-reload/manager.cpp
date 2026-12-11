#include "manager.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace hotreload {

namespace {

std::atomic<uint32_t> g_managerCounter{1};

bool IsProcessAlive(DWORD pid) {
    if (pid == 0) return false;
    if (pid == GetCurrentProcessId()) return true;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) {
        // ERROR_ACCESS_DENIED means the process exists under another privilege level; treat as alive.
        return GetLastError() == ERROR_ACCESS_DENIED;
    }
    DWORD exitCode = 0;
    bool alive = GetExitCodeProcess(h, &exitCode) && exitCode == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}

void DeleteDirContentsAndSelf(const std::wstring& dirWithSlash) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dirWithSlash + L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            DeleteFileW((dirWithSlash + fd.cFileName).c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::wstring noSlash = dirWithSlash;
    while (!noSlash.empty() && (noSlash.back() == L'\\' || noSlash.back() == L'/')) noSlash.pop_back();
    if (!noSlash.empty()) RemoveDirectoryW(noSlash.c_str());
}

constexpr uint32_t kColorSuccess = 0x58D68D;  // emerald green
constexpr uint32_t kColorConfig = 0xE6C36A;   // warm gold
constexpr uint32_t kColorInfo = 0x90CAF9;     // crisp sky blue
constexpr uint32_t kColorError = 0xE5534B;    // crimson red

Manager* g_activeManager = nullptr;

std::wstring EnsureTrailingSlash(std::wstring p) {
    if (!p.empty() && p.back() != L'\\' && p.back() != L'/') p.push_back(L'\\');
    return p;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string Trim(std::string s) {
    auto isSpace = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::string Upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

bool ParseBool(const std::string& val, bool fallback) {
    std::string u = Upper(Trim(val));
    if (u == "1" || u == "TRUE" || u == "YES" || u == "ON") return true;
    if (u == "0" || u == "FALSE" || u == "NO" || u == "OFF") return false;
    return fallback;
}

uint32_t ParseU32(const std::string& val, uint32_t fallback, uint32_t lo, uint32_t hi) {
    std::string t = Trim(val);
    if (t.empty()) return fallback;
    char* end = nullptr;
    unsigned long v = std::strtoul(t.c_str(), &end, 0);
    if (!end || *end != '\0') return fallback;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return static_cast<uint32_t>(v);
}

bool EndsWithInsensitive(const std::wstring& s, const wchar_t* suffix) {
    size_t slen = wcslen(suffix);
    if (s.size() < slen) return false;
    return _wcsicmp(s.c_str() + (s.size() - slen), suffix) == 0;
}

std::wstring FileStem(const std::wstring& filename) {
    size_t dot = filename.find_last_of(L'.');
    return dot == std::wstring::npos ? filename : filename.substr(0, dot);
}

std::wstring ReplaceExt(const std::wstring& path, const wchar_t* newExt) {
    size_t dot = path.find_last_of(L'.');
    size_t slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) {
        return path + newExt;
    }
    return path.substr(0, dot) + newExt;
}

std::wstring FormatSeq(uint32_t seq) {
    wchar_t buf[16] = {};
    _snwprintf(buf, 16, L"%04u", seq);
    return buf;
}

bool IsTransientCopyError(DWORD err) {
    return err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION || err == ERROR_ACCESS_DENIED;
}

struct ScopedLoadingEnv {
    ScopedLoadingEnv() { SetEnvironmentVariableW(kEnvLoadingVar, L"1"); }
    ~ScopedLoadingEnv() { SetEnvironmentVariableW(kEnvLoadingVar, nullptr); }
};

}  // namespace

HostConfig ParseHostConfigText(const std::string& text) {
    HostConfig cfg;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        size_t semi = line.find(';');
        size_t hash = line.find('#');
        size_t cut = std::min(semi, hash);
        if (cut != std::string::npos) line.resize(cut);
        line = Trim(line);
        if (line.empty() || (line.front() == '[' && line.back() == ']')) continue;

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Upper(Trim(line.substr(0, eq)));
        std::string val = Trim(line.substr(eq + 1));

        if (key == "AUTORELOAD") cfg.autoReload = ParseBool(val, cfg.autoReload);
        else if (key == "SHOWHUDBANNER") cfg.showHudBanner = ParseBool(val, cfg.showHudBanner);
        else if (key == "POLLINTERVALMS") cfg.pollIntervalMs = ParseU32(val, cfg.pollIntervalMs, 50, 5000);
        else if (key == "DEBOUNCEMS") cfg.debounceMs = ParseU32(val, cfg.debounceMs, 0, 2000);
    }
    return cfg;
}

FileStamp QueryFileStamp(const std::wstring& path) {
    FileStamp st;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return st;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return st;
    st.exists = true;
    st.writeTime = (static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
                   static_cast<uint64_t>(data.ftLastWriteTime.dwLowDateTime);
    st.size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) |
              static_cast<uint64_t>(data.nFileSizeLow);
    return st;
}

Manager::~Manager() {
    Shutdown();
}

void Manager::Initialize(const std::wstring& gameDir, const std::wstring& configDir,
                         const std::wstring& hotReloadDir, const HostConfig& cfg,
                         ToastCallback toastCb) {
    Shutdown();

    m_gameDir = EnsureTrailingSlash(gameDir);
    m_configDir = EnsureTrailingSlash(configDir);
    m_hotReloadDir = EnsureTrailingSlash(hotReloadDir);
    m_shadowRoot = m_hotReloadDir + L".shadow\\";
    m_instanceTag = g_managerCounter.fetch_add(1);
    wchar_t pidBuf[48] = {};
    _snwprintf(pidBuf, 48, L"pid_%lu_%u\\", static_cast<unsigned long>(GetCurrentProcessId()), m_instanceTag);
    m_shadowDir = m_shadowRoot + pidBuf;
    m_logPath = m_hotReloadDir + L"DevHotReload.log";
    m_cfg = cfg;
    m_toastCb = std::move(toastCb);
    m_lastPollMs = 0;
    m_nextShadowSeq = 1;
    m_initialized = true;
    g_activeManager = this;

    CreateDirectoryW(m_hotReloadDir.c_str(), nullptr);
    CreateDirectoryW(m_shadowRoot.c_str(), nullptr);
    CreateDirectoryW(m_shadowDir.c_str(), nullptr);

    // Append with PID header so multiple GTA SA instances (multi_instance=1) don't clobber each other's log.
    if (FILE* f = _wfopen(m_logPath.c_str(), L"a")) {
        std::fprintf(f, "=== DevHotReload session started (PID %lu) ===\n",
                     static_cast<unsigned long>(GetCurrentProcessId()));
        std::fclose(f);
    }

    CleanupShadowDir();
    CreateDirectoryW(m_shadowDir.c_str(), nullptr);
    DiscoverMods(GetTickCount(), true);

    char msg[160];
    size_t active = ActiveModCount();
    std::snprintf(msg, sizeof(msg), "DEV HOT-RELOAD ACTIVE  [Ctrl+F10]  (%u mod%s)",
                  static_cast<unsigned>(active), active == 1 ? "" : "s");
    Log("Host", msg);
    Notify(msg, kColorInfo);
}

void Manager::CleanupShadowDir() {
    // 1. Clean our own per-instance shadow subdirectory.
    if (!m_shadowDir.empty()) {
        DeleteDirContentsAndSelf(m_shadowDir);
    }

    // 2. Opportunistically clean dead-process shadow subdirs & legacy loose files under .shadow\.
    //    Never disrupts shadow DLLs currently locked by another live GTA SA instance (multi_instance=1).
    if (m_shadowRoot.empty()) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((m_shadowRoot + L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring entry = m_shadowRoot + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (_wcsnicmp(fd.cFileName, L"pid_", 4) == 0) {
                DWORD pid = static_cast<DWORD>(wcstoul(fd.cFileName + 4, nullptr, 10));
                if (pid != 0 && !IsProcessAlive(pid)) {
                    DeleteDirContentsAndSelf(entry + L"\\");
                }
            }
        } else {
            DeleteFileW(entry.c_str());
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void Manager::TryDeleteShadow(const std::wstring& shadowDll) {
    if (shadowDll.empty()) return;
    DeleteFileW(shadowDll.c_str());
    std::wstring shadowPdb = ReplaceExt(shadowDll, L".pdb");
    DeleteFileW(shadowPdb.c_str());
}

HotReloadContext Manager::BuildContext(const ManagedMod& mod, uint32_t generation) const {
    HotReloadContext ctx{};
    ctx.apiVersion = kApiVersion;
    ctx.generation = generation;
    ctx.gameDir = m_gameDir.c_str();
    ctx.configDir = m_configDir.c_str();
    ctx.sourcePath = mod.sourcePath.c_str();
    ctx.logFn = &Manager::StaticLogBridge;
    ctx.toastFn = &Manager::StaticToastBridge;
    return ctx;
}

void __cdecl Manager::StaticLogBridge(const char* modName, const char* message) {
    if (g_activeManager && message) {
        g_activeManager->Log(modName ? modName : "Mod", message);
    }
}

void __cdecl Manager::StaticToastBridge(const char* message, uint32_t rgb) {
    if (g_activeManager && message) {
        g_activeManager->Notify(message, rgb);
    }
}

void Manager::Log(const char* modName, const char* message) {
    if (m_logPath.empty() || !message) return;
    FILE* f = _wfopen(m_logPath.c_str(), L"a");
    if (!f) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    std::fprintf(f, "[%02u:%02u:%02u.%03u] [PID %lu] [%s] %s\n",
                 st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                 static_cast<unsigned long>(GetCurrentProcessId()),
                 modName ? modName : "Host", message);
    std::fclose(f);
}

void Manager::Notify(const std::string& text, uint32_t rgb) {
    if (m_cfg.showHudBanner && m_toastCb) {
        m_toastCb(text, rgb);
    }
}

void Manager::UnloadMod(ManagedMod& mod) {
    if (mod.active && mod.fnShutdown) {
        g_activeManager = this;
        mod.fnShutdown();
    }
    mod.active = false;
    mod.fnInit = nullptr;
    mod.fnConfigChanged = nullptr;
    mod.fnTick = nullptr;
    mod.fnRenderHud = nullptr;
    mod.fnShutdown = nullptr;

    if (mod.module) {
        FreeLibrary(mod.module);
        mod.module = nullptr;
    }
    if (!mod.shadowPath.empty()) {
        TryDeleteShadow(mod.shadowPath);
        mod.shadowPath.clear();
    }
}

bool Manager::LoadOrReloadMod(ManagedMod& mod, bool isInitial) {
    FileStamp binStamp = QueryFileStamp(mod.sourcePath);
    if (!binStamp.exists || binStamp.size == 0) {
        return false;
    }

    // Shadow-copy BEFORE unloading the current module so a transient file lock never breaks the live mod.
    uint32_t seq = m_nextShadowSeq++;
    std::wstring nextShadow = m_shadowDir + mod.stem + L"." + FormatSeq(seq) + L".dll";
    if (!CopyFileW(mod.sourcePath.c_str(), nextShadow.c_str(), FALSE)) {
        DWORD err = GetLastError();
        if (IsTransientCopyError(err)) {
            // Keep pendingBinReload set so next poll retries automatically (including after initial discovery).
            mod.pendingBinReload = true;
            return false;
        }
        char msg[192];
        std::snprintf(msg, sizeof(msg), "COPY FAILED %s (err %lu)", mod.stemUtf8.c_str(),
                      static_cast<unsigned long>(err));
        Log("Host", msg);
        Notify(msg, kColorError);
        mod.loadedBinStamp = binStamp;
        mod.pendingBinReload = false;
        return false;
    }

    // Copy optional PDB alongside shadow DLL for stack traces / debugger attachment.
    std::wstring srcPdb = ReplaceExt(mod.sourcePath, L".pdb");
    if (QueryFileStamp(srcPdb).exists) {
        CopyFileW(srcPdb.c_str(), ReplaceExt(nextShadow, L".pdb").c_str(), FALSE);
    }

    // Tear down old instance now that the new shadow binary is ready.
    UnloadMod(mod);

    HMODULE loaded = nullptr;
    {
        ScopedLoadingEnv guard;
        loaded = LoadLibraryW(nextShadow.c_str());
    }
    if (!loaded) {
        DWORD err = GetLastError();
        TryDeleteShadow(nextShadow);
        char msg[192];
        std::snprintf(msg, sizeof(msg), "LOAD FAILED %s (err %lu)", mod.stemUtf8.c_str(),
                      static_cast<unsigned long>(err));
        Log("Host", msg);
        Notify(msg, kColorError);
        mod.loadedBinStamp = binStamp;
        mod.pendingBinReload = false;
        return false;
    }

    auto fnApi = reinterpret_cast<GetApiVersionFn>(GetProcAddress(loaded, "HotReloadGetApiVersion"));
    auto fnInit = reinterpret_cast<InitFn>(GetProcAddress(loaded, "HotReloadInit"));
    if (!fnApi || !fnInit) {
        FreeLibrary(loaded);
        TryDeleteShadow(nextShadow);
        char msg[192];
        std::snprintf(msg, sizeof(msg), "NOT HOT-RELOADABLE: %s (missing ABI exports)", mod.stemUtf8.c_str());
        Log("Host", msg);
        Notify(msg, kColorError);
        mod.loadedBinStamp = binStamp;
        mod.pendingBinReload = false;
        return false;
    }

    uint32_t ver = fnApi();
    if (ver != kApiVersion) {
        FreeLibrary(loaded);
        TryDeleteShadow(nextShadow);
        char msg[192];
        std::snprintf(msg, sizeof(msg), "ABI MISMATCH: %s (v%u != v%u)", mod.stemUtf8.c_str(), ver, kApiVersion);
        Log("Host", msg);
        Notify(msg, kColorError);
        mod.loadedBinStamp = binStamp;
        mod.pendingBinReload = false;
        return false;
    }

    uint32_t nextGen = mod.generation + 1;
    HotReloadContext ctx = BuildContext(mod, nextGen);
    g_activeManager = this;
    bool ok = fnInit(&ctx);
    if (!ok) {
        FreeLibrary(loaded);
        TryDeleteShadow(nextShadow);
        char msg[192];
        std::snprintf(msg, sizeof(msg), "INIT FAILED: %s", mod.stemUtf8.c_str());
        Log("Host", msg);
        Notify(msg, kColorError);
        mod.loadedBinStamp = binStamp;
        mod.pendingBinReload = false;
        return false;
    }

    mod.module = loaded;
    mod.shadowPath = nextShadow;
    mod.generation = nextGen;
    mod.active = true;
    mod.fnInit = fnInit;
    mod.fnConfigChanged = reinterpret_cast<OnConfigChangedFn>(GetProcAddress(loaded, "HotReloadOnConfigChanged"));
    mod.fnTick = reinterpret_cast<TickFn>(GetProcAddress(loaded, "HotReloadTick"));
    mod.fnRenderHud = reinterpret_cast<RenderHudFn>(GetProcAddress(loaded, "HotReloadRenderHud"));
    mod.fnShutdown = reinterpret_cast<ShutdownFn>(GetProcAddress(loaded, "HotReloadShutdown"));

    mod.loadedBinStamp = binStamp;
    mod.seenBinStamp = binStamp;
    mod.pendingBinReload = false;

    FileStamp iniStamp = QueryFileStamp(mod.iniPath);
    mod.loadedIniStamp = iniStamp;
    mod.seenIniStamp = iniStamp;
    mod.pendingIniReload = false;

    char msg[192];
    if (nextGen == 1) {
        std::snprintf(msg, sizeof(msg), "LOADED %s (#%u)", mod.stemUtf8.c_str(), mod.generation);
    } else {
        std::snprintf(msg, sizeof(msg), "RELOADED %s (#%u)", mod.stemUtf8.c_str(), mod.generation);
    }
    Log("Host", msg);
    if (!isInitial) {
        Notify(msg, kColorSuccess);
    }
    return true;
}

void Manager::ReloadModConfig(ManagedMod& mod) {
    FileStamp iniStamp = QueryFileStamp(mod.iniPath);
    mod.loadedIniStamp = iniStamp;
    mod.seenIniStamp = iniStamp;
    mod.pendingIniReload = false;

    if (mod.active && mod.fnConfigChanged) {
        HotReloadContext ctx = BuildContext(mod, mod.generation);
        g_activeManager = this;
        mod.fnConfigChanged(&ctx);
        char msg[192];
        std::snprintf(msg, sizeof(msg), "CONFIG RELOADED %s.ini", mod.stemUtf8.c_str());
        Log("Host", msg);
        Notify(msg, kColorConfig);
    } else {
        LoadOrReloadMod(mod, false);
    }
}

void Manager::DiscoverMods(uint32_t nowMs, bool initialLoad) {
    std::vector<std::wstring> foundFiles;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((m_hotReloadDir + L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring name = fd.cFileName;
            if (EndsWithInsensitive(name, L".asi") || EndsWithInsensitive(name, L".dll")) {
                foundFiles.push_back(name);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    std::sort(foundFiles.begin(), foundFiles.end(), [](const std::wstring& a, const std::wstring& b) {
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
    });

    // 1. Unload mods whose source files were removed from scripts/hotreload/.
    for (auto it = m_mods.begin(); it != m_mods.end();) {
        bool stillPresent = std::any_of(foundFiles.begin(), foundFiles.end(), [&](const std::wstring& fname) {
            return _wcsicmp((m_hotReloadDir + fname).c_str(), it->sourcePath.c_str()) == 0;
        });
        if (!stillPresent) {
            char msg[192];
            std::snprintf(msg, sizeof(msg), "UNLOADED %s (file removed)", it->stemUtf8.c_str());
            Log("Host", msg);
            Notify(msg, kColorInfo);
            UnloadMod(*it);
            it = m_mods.erase(it);
        } else {
            ++it;
        }
    }

    // 2. Load any newly added mod files.
    for (const std::wstring& fname : foundFiles) {
        std::wstring fullPath = m_hotReloadDir + fname;
        bool exists = std::any_of(m_mods.begin(), m_mods.end(), [&](const ManagedMod& m) {
            return _wcsicmp(m.sourcePath.c_str(), fullPath.c_str()) == 0;
        });
        if (exists) continue;

        ManagedMod mod;
        mod.stem = FileStem(fname);
        mod.stemUtf8 = WideToUtf8(mod.stem);
        mod.sourcePath = fullPath;
        mod.iniPath = m_configDir + mod.stem + L".ini";
        mod.seenBinStamp = QueryFileStamp(mod.sourcePath);
        mod.seenIniStamp = QueryFileStamp(mod.iniPath);
        mod.binChangedAtMs = nowMs;
        mod.iniChangedAtMs = nowMs;

        m_mods.push_back(std::move(mod));
        LoadOrReloadMod(m_mods.back(), initialLoad);
    }
}

void Manager::Poll(uint32_t nowMs) {
    if (!m_initialized) return;

    if (m_cfg.autoReload && (m_lastPollMs == 0 || (nowMs - m_lastPollMs) >= m_cfg.pollIntervalMs)) {
        m_lastPollMs = nowMs;
        DiscoverMods(nowMs, false);

        for (ManagedMod& mod : m_mods) {
            // Check mod binary changes.
            FileStamp curBin = QueryFileStamp(mod.sourcePath);
            if (curBin != mod.seenBinStamp) {
                mod.seenBinStamp = curBin;
                mod.binChangedAtMs = nowMs;
                mod.pendingBinReload = (curBin.exists && curBin != mod.loadedBinStamp);
            }
            if (mod.pendingBinReload && (nowMs - mod.binChangedAtMs) >= m_cfg.debounceMs) {
                LoadOrReloadMod(mod, false);
                continue;  // Binary reload also refreshed INI.
            }

            // Check INI config changes.
            FileStamp curIni = QueryFileStamp(mod.iniPath);
            if (curIni != mod.seenIniStamp) {
                mod.seenIniStamp = curIni;
                mod.iniChangedAtMs = nowMs;
                mod.pendingIniReload = (curIni != mod.loadedIniStamp);
            }
            if (mod.pendingIniReload && (nowMs - mod.iniChangedAtMs) >= m_cfg.debounceMs) {
                ReloadModConfig(mod);
            }
        }
    }
}

void Manager::TickMods() {
    if (!m_initialized) return;
    for (ManagedMod& mod : m_mods) {
        if (mod.active && mod.fnTick) {
            mod.fnTick();
        }
    }
}

void Manager::Tick(uint32_t nowMs) {
    Poll(nowMs);
    TickMods();
}

void Manager::RenderHud() {
    if (!m_initialized) return;
    for (ManagedMod& mod : m_mods) {
        if (mod.active && mod.fnRenderHud) {
            mod.fnRenderHud();
        }
    }
}

int Manager::ForceReloadAll(uint32_t nowMs) {
    if (!m_initialized) return 0;
    DiscoverMods(nowMs, false);
    int okCount = 0;
    for (ManagedMod& mod : m_mods) {
        if (LoadOrReloadMod(mod, false)) {
            ++okCount;
        }
    }
    if (m_mods.empty()) {
        Log("Host", "Manual reload: no mods in scripts\\hotreload\\");
        Notify("HOT-RELOAD: no mods in scripts\\hotreload\\", kColorInfo);
    } else if (m_mods.size() > 1) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "RELOADED %d/%u MODS", okCount, static_cast<unsigned>(m_mods.size()));
        Notify(msg, okCount == static_cast<int>(m_mods.size()) ? kColorSuccess : kColorError);
    }
    return okCount;
}

void Manager::Shutdown() {
    if (!m_initialized) return;
    for (ManagedMod& mod : m_mods) {
        UnloadMod(mod);
    }
    m_mods.clear();
    CleanupShadowDir();
    Log("Host", "=== DevHotReload session ended ===");
    if (g_activeManager == this) g_activeManager = nullptr;
    m_initialized = false;
}

size_t Manager::ActiveModCount() const {
    size_t count = 0;
    for (const ManagedMod& mod : m_mods) {
        if (mod.active) ++count;
    }
    return count;
}

}  // namespace hotreload
