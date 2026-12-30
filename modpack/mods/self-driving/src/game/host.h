#pragma once
#include "config.h"
#include "drive/VehicleDriveApi.h"

namespace selfdrive::host {
void Log(const char* fmt, ...);
// Only the permanently loaded ASI may own game hooks. Never a reloadable DLL.
struct Services {
    const drive::Api* player;
    bool gps;
};
// Tests supply an in-memory image; production always uses the fixed 1.0 US base.
Services Install(const Config& cfg, uintptr_t image = 0x400000);
void TickGps(const Config& cfg, bool reset);
}
