#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "game_sa.h"
#include "hot_reload_api.h"
#include "routines.h"
#include "scheduler.h"

namespace {

using VoidFn = void(__cdecl*)();
constexpr uintptr_t kTickCall = 0x53E981;  // call CGame::Process

VoidFn g_previous = nullptr;
bool g_enabled = false, g_debug = false, g_modCbRegistered = false;
lively::NativeGame g_game;
lively::Scheduler g_scheduler(g_game);
lively::SpotCoordinator g_spots;
lively::GalleryManager g_gallery(g_game, g_spots);

void __cdecl OnModPacket(uint8_t fromPeer, uint32_t modTag, const void* data, uint32_t len) {
    if (!g_enabled || modTag != lively::kSpotModTag) return;
    ambient::Frame f{};
    g_game.Frame(&f);
    g_spots.OnPacket(fromPeer, f.local, data, len, f.now);
}

void EnsureModCallback() {
    if (g_modCbRegistered) return;
    g_modCbRegistered = g_game.SetModDataCallback(lively::kSpotModTag, &OnModPacket);
}

bool SupportedGame() {
    auto* base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    if (reinterpret_cast<uintptr_t>(base) != lively::kExpectedBase) return false;
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    return lively::SupportedImage(reinterpret_cast<uintptr_t>(base), nt->OptionalHeader.AddressOfEntryPoint,
                                  nt->OptionalHeader.SizeOfImage, *reinterpret_cast<const uint32_t*>(0x82457C));
}

void __cdecl Tick() {
    if (g_previous) g_previous();
    if (g_enabled) {
        EnsureModCallback();
        g_scheduler.Tick();
        int32_t drinkH = g_scheduler.State().phase != lively::Phase::Idle ? g_scheduler.State().handle : -1;
        g_gallery.Tick(drinkH);
    }
}

// Chains to whatever the call led to before (the client, other mods). Anything but a call there: stay out.
bool InstallTick() {
    auto* code = reinterpret_cast<uint8_t*>(kTickCall);
    if (*code != 0xE8) return false;
    DWORD old = 0, ignored = 0;
    if (!VirtualProtect(code + 1, sizeof(int32_t), PAGE_EXECUTE_READWRITE, &old)) return false;
    uintptr_t prev = 0;
    bool ok = lively::PatchRelativeCall(code, kTickCall, reinterpret_cast<uintptr_t>(&Tick), &prev);
    VirtualProtect(code + 1, sizeof(int32_t), old, &ignored);
    if (ok) {
        g_previous = reinterpret_cast<VoidFn>(prev);
        FlushInstructionCache(GetCurrentProcess(), code, 5);
    }
    return ok;
}

float ReadFloat(const char* section, const char* key, float fallback, const std::string& ini) {
    char buf[64] = {};
    if (!GetPrivateProfileStringA(section, key, "", buf, sizeof(buf), ini.c_str()) || !buf[0]) return fallback;
    char* end = nullptr;
    float value = std::strtof(buf, &end);
    return end && end != buf ? value : fallback;
}

lively::Config ReadConfig(const std::string& ini) {
    g_enabled = GetPrivateProfileIntA("General", "Enabled", 0, ini.c_str()) != 0;
    g_debug = GetPrivateProfileIntA("General", "Debug", 0, ini.c_str()) != 0;

    lively::Config cfg{};
    cfg.autoSelect = GetPrivateProfileIntA("General", "Auto", 1, ini.c_str()) != 0;
    cfg.scanIntervalMs = GetPrivateProfileIntA("DrinkBreak", "ScanIntervalMs", static_cast<int>(cfg.scanIntervalMs), ini.c_str());
    cfg.minIntervalMs = GetPrivateProfileIntA("DrinkBreak", "MinIntervalMs", static_cast<int>(cfg.minIntervalMs), ini.c_str());
    cfg.calmMs = GetPrivateProfileIntA("DrinkBreak", "CalmMs", static_cast<int>(cfg.calmMs), ini.c_str());
    cfg.standMs = GetPrivateProfileIntA("DrinkBreak", "StandMs", static_cast<int>(cfg.standMs), ini.c_str());
    cfg.pedCooldownMs =
        static_cast<uint32_t>(GetPrivateProfileIntA("DrinkBreak", "PedCooldownSec", static_cast<int>(cfg.pedCooldownMs / 1000), ini.c_str())) * 1000u;
    cfg.areaCooldownMs =
        static_cast<uint32_t>(GetPrivateProfileIntA("DrinkBreak", "AreaCooldownSec", static_cast<int>(cfg.areaCooldownMs / 1000), ini.c_str())) * 1000u;
    cfg.areaCellM = ReadFloat("DrinkBreak", "AreaCellM", cfg.areaCellM, ini);
    cfg.minRangeM = ReadFloat("DrinkBreak", "MinRangeM", cfg.minRangeM, ini);
    cfg.maxRangeM = ReadFloat("DrinkBreak", "MaxRangeM", cfg.maxRangeM, ini);
    cfg.clipMode = static_cast<uint8_t>(GetPrivateProfileIntA("DrinkBreak", "Clip", cfg.clipMode, ini.c_str()));
    cfg.Clamp();

    lively::GalleryConfig gcfg{};
    gcfg.autoSelect = cfg.autoSelect;
    gcfg.shopperEnabled = GetPrivateProfileIntA("Shopper", "Enabled", 1, ini.c_str()) != 0;
    gcfg.cleanerEnabled = GetPrivateProfileIntA("StreetCleaner", "Enabled", 1, ini.c_str()) != 0;
    gcfg.snackEnabled = GetPrivateProfileIntA("SnackBreak", "Enabled", 1, ini.c_str()) != 0;
    gcfg.rainEnabled = GetPrivateProfileIntA("RainWalker", "Enabled", 1, ini.c_str()) != 0;
    gcfg.pauseEnabled = GetPrivateProfileIntA("StreetPause", "Enabled", 1, ini.c_str()) != 0;
    gcfg.vendingEnabled = GetPrivateProfileIntA("VendingUse", "Enabled", 1, ini.c_str()) != 0;
    gcfg.roadworkEnabled = GetPrivateProfileIntA("Roadwork", "Enabled", 1, ini.c_str()) != 0;
    gcfg.buskerEnabled = GetPrivateProfileIntA("Busker", "Enabled", 1, ini.c_str()) != 0;
    gcfg.minRangeM = cfg.minRangeM;
    gcfg.maxRangeM = cfg.maxRangeM;
    g_gallery.Configure(gcfg);
    return cfg;
}

void LogStats(const char* tag) {
    if (!g_game.log) return;
    auto st = g_scheduler.Stats();
    std::fprintf(g_game.log,
                 "stats(%s): scans=%u cand=%u elig=%u auto=%u done=%u int=%u preRef=%u rec=%u resets=%u cd=%u/%u",
                 tag, st.scans, st.candidates, st.eligible, st.autoStarted, st.completed, st.interrupted,
                 st.prePerformRefused, st.recovered, st.worldResets, st.activePedCooldowns, st.activeAreaCooldowns);
    for (size_t i = 0; i < lively::probe::kReasonCount; ++i) {
        if (st.skipped[i])
            std::fprintf(g_game.log, " skip[%s]=%u", lively::probe::ReasonName(static_cast<lively::Reason>(i)), st.skipped[i]);
    }
    std::fprintf(g_game.log, "\n");
    std::fflush(g_game.log);
}

void OpenLog(const std::string& path, const char* status) {
    g_game.log = std::fopen(path.c_str(), "w");
    if (!g_game.log) return;
    std::fprintf(g_game.log, "LivelyPeds: %s, enabled=%d auto=%d debug=%d, previous tick %08X\n", status, g_enabled,
                 g_scheduler.AutoEnabled(), g_debug, static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_previous)));
    std::fflush(g_game.log);
}

void Install(HMODULE self) {
    char path[MAX_PATH] = {};
    DWORD length = GetModuleFileNameA(self, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return;
    std::string stem(path, length);
    stem.resize(stem.find_last_of('.'));
    auto cfg = ReadConfig(stem + ".ini");
    g_scheduler.Configure(cfg);
    if (!g_enabled) return;
    const char* status = !SupportedGame() ? "unsupported game" : !InstallTick() ? "tick call not found" : "ready";
    if (std::strcmp(status, "ready")) g_enabled = false;  // nothing would run a started sip
    OpenLog(stem + ".log", status);
}

std::string HostPath(const hotreload::HotReloadContext* ctx, const char* name) {
    char dir[MAX_PATH] = {};
    WideCharToMultiByte(CP_ACP, 0, ctx->configDir, -1, dir, MAX_PATH, nullptr, nullptr);
    return std::string(dir) + name;
}

}  // namespace

void lively::NativeGame::Log(const probe::State& s) {
    if (!log) return;
    std::fprintf(log,
                 "seq=%u ped=%u:%04x/%d clip=%s phase=%d end=%d prepare=%u stand=%u slot=%u time=%.3f/%.3f loaded=%d "
                 "blocker=%s drink=%d out=%d made=%u removed=%u gone=%u\n",
                 s.sequence, s.owner, s.netId, s.handle, probe::ClipName(s.clip), int(s.phase), int(s.end), s.prepareMs,
                 s.standMs, s.slotMs, s.clipTime, s.clipTotal, s.loadedAtStart, s.blocker[0] ? s.blocker : "-", s.drink, s.drinkOut,
                 s.drinksMade, s.drinksRemoved, s.drinksGone);
    std::fflush(log);
}

extern "C" {

__declspec(dllexport) int __cdecl LivelyPedsStartV1(const lively::probe::Start* in) {
    if (!g_enabled || !g_debug || !in || in->size != sizeof(*in) || in->clip > lively::Clip::VendDrink ||
        in->standMs > 10000 || in->fault > lively::probe::Fault::KeepDrink) return 0;
    return g_scheduler.Start(in->handle, in->clip, in->standMs, in->allowUnannounced != 0, in->fault);
}

__declspec(dllexport) int __cdecl LivelyPedsGetStateV1(lively::probe::State* out) {
    if (!g_enabled || !g_debug || !out || out->size != sizeof(*out)) return 0;
    *out = g_scheduler.State();
    out->size = sizeof(*out);
    return 1;
}

// What switching the mod off does, without switching it off.
__declspec(dllexport) int __cdecl LivelyPedsCancelV1() { return g_enabled && g_debug && g_scheduler.Cancel(); }

__declspec(dllexport) int __cdecl LivelyPedsGetStatsV1(lively::probe::Stats* out) {
    if (!g_enabled || !g_debug || !out || out->size != sizeof(*out)) return 0;
    *out = g_scheduler.Stats();
    out->size = sizeof(*out);
    return 1;
}

__declspec(dllexport) int __cdecl LivelyPedsSetAutoV1(int enabled) {
    if (!g_enabled || !g_debug) return 0;
    g_scheduler.SetAuto(enabled != 0);
    g_gallery.SetAuto(enabled != 0);
    return 1;
}

__declspec(dllexport) int __cdecl LivelyPedsResetV1() {
    if (!g_enabled || !g_debug) return 0;
    g_gallery.Reset();
    return g_scheduler.Reset();
}

__declspec(dllexport) int __cdecl LivelyPedsShopperStartV1(const lively::probe::ShopperStart* in) {
    if (!g_enabled || !g_debug || !in || in->size != sizeof(*in) || in->carryMs > 60000 ||
        in->fault > lively::probe::RoutineFault::KeepClaim) return 0;
    EnsureModCallback();
    return g_gallery.GetShopper().Start(in->handle, in->carryMs, in->allowUnannounced != 0, in->fault);
}

__declspec(dllexport) int __cdecl LivelyPedsShopperStateV1(lively::probe::ShopperState* out) {
    if (!g_enabled || !g_debug || !out || out->size != sizeof(*out)) return 0;
    *out = g_gallery.GetShopper().State();
    out->size = sizeof(*out);
    return 1;
}

__declspec(dllexport) int __cdecl LivelyPedsShopperCancelV1() {
    return g_enabled && g_debug && g_gallery.GetShopper().Cancel();
}

__declspec(dllexport) int __cdecl LivelyPedsCleanerStartV1(const lively::probe::CleanerStart* in) {
    if (!g_enabled || !g_debug || !in || in->size != sizeof(*in) || in->standMs > 10000 ||
        in->fault > lively::probe::RoutineFault::KeepClaim) return 0;
    EnsureModCallback();
    return g_gallery.GetCleaner().Start(in->handle, in->spotId, in->standMs, in->allowUnannounced != 0, in->fault);
}

__declspec(dllexport) int __cdecl LivelyPedsCleanerStateV1(lively::probe::CleanerState* out) {
    if (!g_enabled || !g_debug || !out || out->size != sizeof(*out)) return 0;
    *out = g_gallery.GetCleaner().State();
    out->size = sizeof(*out);
    return 1;
}

__declspec(dllexport) int __cdecl LivelyPedsCleanerCancelV1() {
    return g_enabled && g_debug && g_gallery.GetCleaner().Cancel();
}

// Development only: DevHotReload.asi calls these on the game thread and owns the tick.
__declspec(dllexport) uint32_t __cdecl HotReloadGetApiVersion() { return hotreload::kApiVersion; }

__declspec(dllexport) bool __cdecl HotReloadInit(const hotreload::HotReloadContext* ctx) {
    if (!ctx || ctx->apiVersion != hotreload::kApiVersion || !SupportedGame()) return false;
    g_scheduler.Configure(ReadConfig(HostPath(ctx, "LivelyPeds.ini")));
    OpenLog(HostPath(ctx, "LivelyPeds.log"), "hot reload");
    return true;
}

__declspec(dllexport) void __cdecl HotReloadOnConfigChanged(const hotreload::HotReloadContext* ctx) {
    if (!ctx) return;
    auto cfg = ReadConfig(HostPath(ctx, "LivelyPeds.ini"));
    if (!g_enabled) {
        g_gallery.Disable();
        g_spots.Reset();
        g_scheduler.Disable();
        LogStats("disabled");
    } else {
        g_scheduler.Configure(cfg);
    }
}

__declspec(dllexport) void __cdecl HotReloadTick() {
    if (g_enabled) {
        EnsureModCallback();
        g_scheduler.Tick();
        int32_t drinkH = g_scheduler.State().phase != lively::Phase::Idle ? g_scheduler.State().handle : -1;
        g_gallery.Tick(drinkH);
    }
}

// The DLL goes after this. The game's own code runs both tasks, so one that is no longer ours may stay.
__declspec(dllexport) void __cdecl HotReloadShutdown() {
    g_enabled = false;
    g_gallery.Disable();
    g_spots.Reset();
    if (g_modCbRegistered) {
        g_game.SetModDataCallback(lively::kSpotModTag, nullptr);
        g_modCbRegistered = false;
    }
    g_scheduler.Disable();
    LogStats("shutdown");
    if (g_game.log) std::fclose(g_game.log);
    g_game.log = nullptr;
}

}  // extern "C"

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        if (!hotreload::IsBeingLoadedByHost() && !hotreload::IsDeferredToHost(self)) Install(self);
    }
    // No work on detach: it may not be the game thread. A standalone copy is never unloaded before the game closes.
    return TRUE;
}
