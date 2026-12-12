#pragma once
// Compact animated radio station & now-playing popup HUD with custom vector SVG station icons.
#include <cstdint>
#include <string>

namespace coop::radio_hud {

void InitIcons();
// Show or refresh the radio popup. holdMs controls how long it stays fully visible before fading out.
void Show(int8_t station, const std::string& subtitle, bool liveStream = false, uint32_t holdMs = 3200);
// Update subtitle in-place without resetting the timer (e.g. when a track finishes loading right after retune).
void UpdateSubtitle(int8_t station, const std::string& subtitle, bool liveStream = false);
void Hide();
void Render();

}  // namespace coop::radio_hud
