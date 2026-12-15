#include "hot_reload_api.h"
#include "dispatch.h"
#include <cstdio>
#include <cstring>
#include <string>

namespace {
using TickFn = void (__cdecl *)();
using Callback = void (__cdecl *)(uint8_t, uint32_t, const void*, uint32_t);
using Register = void (__cdecl *)(uint32_t, Callback);

TickFn previous = nullptr;
const ambient::Api* api = nullptr;
Register setCallback = nullptr;
police::Send sendPacket = nullptr;
police::Dispatch dispatch;
std::wstring logPath;
bool enabled = false, debug = false, warned = false;

void Log(const char* line) {
    if (FILE* f = _wfopen(logPath.c_str(), L"a")) {
        std::fprintf(f, "%s\n", line);
        std::fclose(f);
    }
}
void Shutdown() {
    if (setCallback) setCallback(police::Tag, nullptr);
    dispatch.Stop();
    api = nullptr;
    setCallback = nullptr;
    sendPacket = nullptr;
    enabled = false;
}
void Configure(std::wstring dir) {
    logPath = dir + L"FairPolice.log";
    auto ini = dir + L"FairPolice.ini";
    debug = GetPrivateProfileIntW(L"General", L"Debug", 0, ini.c_str()) != 0;
    bool on = GetPrivateProfileIntW(L"General", L"Enabled", 1, ini.c_str()) != 0;
    if (!on && enabled) Shutdown();
    enabled = on;
}
void __cdecl Receive(uint8_t sender, uint32_t tag, const void* data, uint32_t size) {
    if (enabled && tag == police::Tag) dispatch.Receive(sender, data, size);
}
void Tick() {
    if (!enabled) return;
    if (!api) {
        HMODULE mod = GetModuleHandleW(L"coop.asi");
        if (!mod) mod = GetModuleHandleW(L"coop.dll");
        if (mod) {
            api = ambient::Bind(reinterpret_cast<ambient::GetApi>(GetProcAddress(mod, "CoopGetAmbientPedApiV1")));
            sendPacket = reinterpret_cast<police::Send>(GetProcAddress(mod, "CoopSendModPacket"));
            setCallback = reinterpret_cast<Register>(GetProcAddress(mod, "CoopSetModPacketCallback"));
        }
        if (!api || !setCallback || !sendPacket) {
            api = nullptr;
            setCallback = nullptr;
            if (!warned) Log("Missing or incompatible co-op ambient ped API; inactive.");
            warned = true;
            return;
        }
        setCallback(police::Tag, Receive);
        if (debug) Log("Connected to co-op ambient ped API v1.");
    }
    dispatch.Tick(*api, sendPacket, debug ? Log : nullptr);
}

void __cdecl Process() {
    previous();
    Tick();
}

// Chain Idle -> CGame::Process only in release mode. DevHotReload owns that call site in development.
bool Install() {
    auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    if (uintptr_t(base) != 0x400000) return false;
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto& header = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew)->OptionalHeader;
    if (header.AddressOfEntryPoint != 0x424570 || header.SizeOfImage != 0x1177000 ||
        *reinterpret_cast<const uint32_t*>(0x82457C) != 0x94BF) return false;
    constexpr uintptr_t site = 0x53E981;
    auto* code = reinterpret_cast<uint8_t*>(site);
    if (*code != 0xE8) return false;
    DWORD old;
    if (!VirtualProtect(code + 1, 4, PAGE_EXECUTE_READWRITE, &old)) return false;
    uint32_t offset;
    std::memcpy(&offset, code + 1, 4);
    previous = reinterpret_cast<TickFn>(site + 5 + offset);
    offset = uintptr_t(Process) - (site + 5);
    std::memcpy(code + 1, &offset, 4);
    VirtualProtect(code + 1, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), code, 5);
    return true;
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
__declspec(dllexport) void __cdecl HotReloadShutdown() { Shutdown(); }
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        if (hotreload::IsBeingLoadedByHost() || hotreload::IsDeferredToHost(self)) return TRUE;
        wchar_t path[MAX_PATH]{};
        auto n = GetModuleFileNameW(self, path, MAX_PATH);
        if (!n || n >= MAX_PATH) return TRUE;
        std::wstring dir(path);
        Configure(dir.substr(0, dir.find_last_of(L'\\') + 1));
        if (enabled && !Install()) Log("Unsupported executable or game process hook unavailable.");
    } else if (reason == DLL_PROCESS_DETACH && !reserved && previous) {
        Shutdown();
    }
    return TRUE;
}
