#pragma once
// Pack-only loader adapter. Shadow copies must never install lasting hooks.
#include "hot_reload_api.h"

static bool ManagedByLoader(HMODULE self) {
    return hotreload::IsBeingLoadedByHost() || hotreload::IsDeferredToHost(self);
}

extern "C" {
__declspec(dllexport) uint32_t __cdecl HotReloadGetApiVersion() { return hotreload::kApiVersion; }

__declspec(dllexport) bool __cdecl HotReloadInit(const hotreload::HotReloadContext* ctx) {
    if (!ctx || ctx->apiVersion != hotreload::kApiVersion || !IsSupportedExecutable()) return false;
    const auto cfg = selfdrive::LoadConfigFromDir(ctx->configDir);
    selfdrive::InitDriving(cfg);
    if (ctx->logFn) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "Init gen=%u enabled=%d speed=%.0f/%.0f",
                      ctx->generation, cfg.enabled ? 1 : 0, cfg.planner.normalSpeedMps, cfg.planner.hurrySpeedMps);
        ctx->logFn("SelfDriving", msg);
    }
    return true;
}

__declspec(dllexport) void __cdecl HotReloadOnConfigChanged(const hotreload::HotReloadContext* ctx) {
    if (!ctx) return;
    const auto cfg = selfdrive::LoadConfigFromDir(ctx->configDir);
    selfdrive::ReloadDrivingConfig(cfg);
    if (ctx->logFn) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "Config reloaded enabled=%d speed=%.0f/%.0f arrival=%.1fm",
                      cfg.enabled ? 1 : 0, cfg.planner.normalSpeedMps, cfg.planner.hurrySpeedMps, cfg.arrivalRadius);
        ctx->logFn("SelfDriving", msg);
    }
}

__declspec(dllexport) void __cdecl HotReloadTick() { selfdrive::TickDriving(); }
__declspec(dllexport) void __cdecl HotReloadRenderHud() { selfdrive::RenderDriving(); }
__declspec(dllexport) void __cdecl HotReloadShutdown() { selfdrive::ShutdownDriving(); }
}
