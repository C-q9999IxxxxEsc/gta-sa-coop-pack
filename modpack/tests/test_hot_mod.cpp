// Minimal hot-reloadable test plugin used by test_hot_reload.cpp.
#include <cstdio>
#include <cstring>
#include <string>

#include "hot_reload_api.h"

namespace {

std::string ReadRobKey(const wchar_t* configDir) {
    if (!configDir || !configDir[0]) return "R";
    std::wstring path = configDir;
    if (path.back() != L'\\' && path.back() != L'/') path.push_back(L'\\');
    path += L"TestMod.ini";
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return "R";
    char buf[512] = {};
    size_t got = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    buf[got] = '\0';
    const char* p = std::strstr(buf, "RobKey=");
    if (!p) return "R";
    p += 7;
    std::string out;
    while (*p && *p != '\r' && *p != '\n' && *p != ' ') out.push_back(*p++);
    return out.empty() ? "R" : out;
}

}  // namespace

extern "C" {

__declspec(dllexport) uint32_t __cdecl HotReloadGetApiVersion() {
    return hotreload::kApiVersion;
}

__declspec(dllexport) bool __cdecl HotReloadInit(const hotreload::HotReloadContext* ctx) {
    if (!ctx || ctx->apiVersion != hotreload::kApiVersion) return false;
    if (ctx->logFn) {
        std::string key = ReadRobKey(ctx->configDir);
        char msg[128];
        std::snprintf(msg, sizeof(msg), "Init gen=%u key=%s", ctx->generation, key.c_str());
        ctx->logFn("TestMod", msg);
    }
    return true;
}

__declspec(dllexport) void __cdecl HotReloadOnConfigChanged(const hotreload::HotReloadContext* ctx) {
    if (!ctx || !ctx->logFn) return;
    std::string key = ReadRobKey(ctx->configDir);
    char msg[128];
    std::snprintf(msg, sizeof(msg), "Config reloaded key=%s", key.c_str());
    ctx->logFn("TestMod", msg);
}

__declspec(dllexport) void __cdecl HotReloadTick() {}
__declspec(dllexport) void __cdecl HotReloadRenderHud() {}
__declspec(dllexport) void __cdecl HotReloadShutdown() {}

}  // extern "C"

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
    }
    return TRUE;
}
