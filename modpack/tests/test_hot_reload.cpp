#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "manager.h"

namespace {

std::wstring MakeTempTestDir() {
    wchar_t base[MAX_PATH] = {};
    DWORD n = GetTempPathW(MAX_PATH, base);
    assert(n > 0 && n < MAX_PATH);
    wchar_t dir[MAX_PATH] = {};
    _snwprintf(dir, MAX_PATH, L"%ssacoop_hr_test_%lu\\", base, static_cast<unsigned long>(GetCurrentProcessId()));
    CreateDirectoryW(dir, nullptr);
    return dir;
}

void WriteTextFile(const std::wstring& path, const std::string& content) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    assert(f != nullptr);
    std::fwrite(content.data(), 1, content.size(), f);
    std::fclose(f);
}

std::string ReadTextFile(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    assert(f != nullptr);
    std::string out;
    char buf[1024];
    while (size_t got = std::fread(buf, 1, sizeof(buf), f)) {
        out.append(buf, got);
    }
    std::fclose(f);
    return out;
}

void BumpFileTime(const std::wstring& path, uint64_t delta100ns) {
    HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES | FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    assert(h != INVALID_HANDLE_VALUE);
    FILETIME ft{};
    assert(GetFileTime(h, nullptr, nullptr, &ft));
    uint64_t t = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    t += delta100ns;
    ft.dwLowDateTime = static_cast<DWORD>(t & 0xFFFFFFFFULL);
    ft.dwHighDateTime = static_cast<DWORD>(t >> 32);
    assert(SetFileTime(h, nullptr, nullptr, &ft));
    CloseHandle(h);
}

void RemoveTree(const std::wstring& dir) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring item = dir + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                RemoveTree(item + L"\\");
            } else {
                DeleteFileW(item.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

}  // namespace

int main(int argc, char** argv) {
    using namespace hotreload;

    // 1. Host config parsing & clamping.
    {
        HostConfig cfg = ParseHostConfigText(
            "; dev host config\n"
            "[HotReload]\n"
            "AutoReload=0\n"
            "ShowHudBanner=false\n"
            "PollIntervalMs=20\n"
            "DebounceMs=9999\n");
        assert(cfg.autoReload == false);
        assert(cfg.showHudBanner == false);
        assert(cfg.pollIntervalMs == 50);   // clamped lower bound
        assert(cfg.debounceMs == 2000);     // clamped upper bound
    }

    // 2. End-to-end live DLL shadow-copy, hot-reload, INI reload, error recovery, and unload.
    assert(argc >= 2 && "Pass path to a hot-reloadable test DLL/ASI as argv[1]");
    int wlen = MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, nullptr, 0);
    std::wstring builtMod(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, builtMod.data(), wlen);
    builtMod.resize(wcslen(builtMod.c_str()));

    std::wstring root = MakeTempTestDir();
    std::wstring scriptsDir = root + L"scripts\\";
    std::wstring hotReloadDir = scriptsDir + L"hotreload\\";
    CreateDirectoryW(scriptsDir.c_str(), nullptr);
    CreateDirectoryW(hotReloadDir.c_str(), nullptr);

    std::wstring modPath = hotReloadDir + L"TestMod.asi";
    std::wstring iniPath = scriptsDir + L"TestMod.ini";
    assert(CopyFileW(builtMod.c_str(), modPath.c_str(), FALSE));
    WriteTextFile(iniPath, "[General]\nEnabled=1\n[Keys]\nRobKey=R\n");

    std::vector<std::string> toasts;
    HostConfig cfg;
    cfg.autoReload = true;
    cfg.showHudBanner = true;
    cfg.pollIntervalMs = 100;
    cfg.debounceMs = 50;

    Manager mgr;
    mgr.Initialize(root, scriptsDir, hotReloadDir, cfg, [&](const std::string& text, uint32_t) {
        toasts.push_back(text);
    });

    assert(mgr.ModCount() == 1);
    assert(mgr.ActiveModCount() == 1);
    assert(mgr.Mods()[0].generation == 1);
    std::wstring firstShadow = mgr.Mods()[0].shadowPath;
    assert(QueryFileStamp(firstShadow).exists);

    // Multi-instance safety: a second Manager (simulating SA:COOP multi_instance=1) must load the
    // exact same mod concurrently using its own isolated shadow directory without sharing violations.
    {
        Manager mgr2;
        mgr2.Initialize(root, scriptsDir, hotReloadDir, cfg);
        assert(mgr2.ModCount() == 1);
        assert(mgr2.ActiveModCount() == 1);
        assert(mgr2.Mods()[0].shadowPath != firstShadow);
        assert(QueryFileStamp(mgr2.Mods()[0].shadowPath).exists);
        assert(QueryFileStamp(firstShadow).exists);  // Instance 1's shadow must remain untouched!
        mgr2.Shutdown();
        assert(QueryFileStamp(firstShadow).exists);  // Shutting down instance 2 must not break instance 1!
    }

    // Crucial: source mod binary must NOT be locked by LoadLibraryW while loaded.
    assert(CopyFileW(builtMod.c_str(), modPath.c_str(), FALSE));
    BumpFileTime(modPath, 20000000ULL);  // +2s

    // First poll detects change; second poll after debounce performs live reload.
    mgr.Poll(1000);
    assert(mgr.Mods()[0].generation == 1);
    mgr.Poll(1120);
    assert(mgr.Mods()[0].generation == 2);
    assert(mgr.ActiveModCount() == 1);
    assert(!QueryFileStamp(firstShadow).exists);  // old shadow cleaned up
    assert(!toasts.empty() && toasts.back().find("RELOADED TestMod (#2)") != std::string::npos);

    // Live INI hot-reload (zero DLL unload; generation stays 2).
    WriteTextFile(iniPath, "[General]\nEnabled=1\n[Keys]\nRobKey=E\n");
    BumpFileTime(iniPath, 20000000ULL);
    mgr.Poll(1300);
    mgr.Poll(1450);
    assert(mgr.Mods()[0].generation == 2);
    assert(!toasts.empty() && toasts.back().find("CONFIG RELOADED TestMod.ini") != std::string::npos);
    std::string logText = ReadTextFile(mgr.LogPath());
    assert(logText.find("Config reloaded key=E") != std::string::npos);

    // Manual Ctrl+F10 force reload bumps generation without file change.
    int reloaded = mgr.ForceReloadAll(1600);
    assert(reloaded == 1);
    assert(mgr.Mods()[0].generation == 3);

    // Graceful recovery from a corrupt/bad DLL: fails cleanly, then reloads when fixed.
    WriteTextFile(modPath, "not a valid PE binary");
    BumpFileTime(modPath, 40000000ULL);
    mgr.Poll(1800);
    mgr.Poll(1950);
    assert(mgr.ActiveModCount() == 0);
    assert(!toasts.empty() && toasts.back().find("LOAD FAILED TestMod") != std::string::npos);

    assert(CopyFileW(builtMod.c_str(), modPath.c_str(), FALSE));
    BumpFileTime(modPath, 60000000ULL);
    mgr.Poll(2100);
    mgr.Poll(2250);
    assert(mgr.ActiveModCount() == 1);
    assert(mgr.Mods()[0].generation == 4);

    // Removing the mod file live unloads it cleanly.
    assert(DeleteFileW(modPath.c_str()));
    mgr.Poll(2400);
    assert(mgr.ModCount() == 0);
    assert(mgr.ActiveModCount() == 0);

    mgr.Shutdown();
    RemoveTree(root);

    std::puts("HotReload C++ end-to-end tests: OK");
    return 0;
}
