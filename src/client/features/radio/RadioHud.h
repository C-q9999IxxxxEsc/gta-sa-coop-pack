#pragma once
// Compact animated radio HUD popup and GTA V-style TAB circular radio wheel with mouse-wheel stereo volume control.
#include <cstdint>
#include <string>

namespace coop::radio_hud {

// Registers all 14 full-color station logo medallions with ui::Renderer.
void InitIcons();

// Shows or refreshes the top-center radio popup card with station logo, song/subtitle, LIVE badge, and optional volume.
void Show(int8_t station, const std::string& subtitle, bool liveStream = false, uint32_t holdMs = 3200,
          int volumePct = 100, bool showVolume = false);

// Updates subtitle on an already-visible popup without restarting its timer.
void UpdateSubtitle(int8_t station, const std::string& subtitle, bool liveStream = false);

void Hide();

// Per-frame state passed from Radio.cpp into the TAB Radio Wheel.
struct WheelContext {
    bool canOpen = false;         // local player is in a car with a civilian radio
    bool canControl = false;      // true if driver (false if passenger of a remote player)
    int8_t activeStation = 13;    // currently playing station (1..13)
    std::string activeSong;       // currently playing song title (shown when hovering activeStation)
    bool liveStream = false;      // true if passenger is hearing driver's streamed User Track Player
    int volumePct = 100;          // current car stereo volume (0..130)
};

// Actions emitted by the Radio Wheel on release / scroll.
struct WheelOutput {
    int8_t pickStation = -1;      // >= 1 if the user selected a station on wheel release/click
    int volumeDeltaPct = 0;       // non-zero if mouse wheel adjusted volume while TAB was held
};

// True while the TAB Radio Wheel is actively open (used to suppress GTA's default wheel retune & vital stats).
bool WheelOpen();

// Updates and renders both the TAB Radio Wheel and the top-center popup card (called from SharedRadio::OnRender).
WheelOutput RenderAndUpdateWheel(const WheelContext& ctx);

// Force-closes the wheel and releases mouse capture (called on Reset / shutdown / exiting car).
void CloseWheel();

}  // namespace coop::radio_hud
