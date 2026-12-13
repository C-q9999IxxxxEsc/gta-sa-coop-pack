#pragma once
// Full-color 128x128 anti-aliased GTA San Andreas radio station medallion logos rendered as managed D3D9 sprites.
#include <cstdint>

namespace coop::radio_logos {

constexpr int kSpriteBase = 0x52414400;  // 'RAD\0' + stationId (0..13)

// Generates and registers all 14 station logo sprites with ui::Renderer. Safe to call multiple times.
void Init();
int SpriteId(int8_t station);

}  // namespace coop::radio_logos
