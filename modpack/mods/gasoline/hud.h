#pragma once
#include "VehicleFuelApi.h"
#include "config.h"
#include "fuel_sim.h"

namespace gasoline {

struct ColorRGBA {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t a = 255;
};

// Pure helper (unit-testable without GTA): computes dashboard fuel bar color or static INI color.
ColorRGBA ComputeFuelBarColor(const Config& cfg, int32_t fuelVal);

// Draws fuel gauge, icons, canister badge, prompts, toasts, and 3D marine/air markers.
void RenderHud(const Config& cfg, const HudState& hud, const fuel::Api* api);

// Releases cached RenderWare HUD icon textures cleanly on shutdown / hot-reload.
void ShutdownHud();

}  // namespace gasoline
