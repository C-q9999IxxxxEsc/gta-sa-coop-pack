#pragma once

namespace coop::discord {

// Default Discord Application ID and Rich Presence art asset key baked into builds.
// Override per-instance via [discord] app_id / large_image in coop/coop.ini if needed.
inline constexpr const char* kDefaultAppId = "1582738014659018774";
inline constexpr const char* kDefaultLargeImage = "sa_coop_logo";

// Default Rich Presence button linking to the modpack repository.
inline constexpr const char* kDefaultButtonLabel = "GitHub / Download";
inline constexpr const char* kDefaultButtonUrl = "https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack";

// Called from Core's CommonFrame (runs in both main menu and active gameplay).
void Update();

// Forces an immediate re-evaluation (e.g. after toggling Discord in F9 settings).
void NotifyConfigChanged();

// Clears Discord activity, closes the IPC pipe, and stops the worker thread.
void Shutdown();

}  // namespace coop::discord
