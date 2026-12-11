#pragma once
// Native GTA SA HUD toast banner for DevHotReload.asi.

#include <cstdint>
#include <string>

namespace hotreload {

void ShowHudToast(const std::string& text, uint32_t rgb, uint32_t nowMs, uint32_t durationMs = 3200);
void RenderHudToast(uint32_t nowMs);

}  // namespace hotreload
