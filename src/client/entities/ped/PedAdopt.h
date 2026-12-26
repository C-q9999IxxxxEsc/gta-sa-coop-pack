#pragma once
#include <cstdint>

namespace coop::pedadopt {

// Street-ped grace period matching GTA SA CPopulation::AddPed (ms).
// Prevents CPopulation::ManagePed (0x611FC0) from deleting an adopted off-screen ped > 25 m away on frame 1
// while still allowing normal off-screen cleanup once the grace window elapses or past far removal distance.
inline constexpr uint32_t kAdoptGraceMs = 20000u;

// Refresh CPed::m_nTimeTillWeNeedThisPed (+0x54C) to at least nowMs + graceMs without shortening a longer timer.
uint32_t RefreshAdoptGraceMs(uint32_t currentTimeTill, uint32_t nowMs, uint32_t graceMs = kAdoptGraceMs);

// Mirrors GTA SA 1.0 US CPopulation::ManagePed (0x61213B..0x612168) medium-range off-screen removal check.
bool ManagePedWouldRemoveOffscreen(float distM, float mult, bool onScreen, uint32_t timeTillMs, uint32_t nowMs);

// Guard for HandleOwner auto-recruit after Adopt (requires non-null player and playerData).
bool CanAutoRecruitOnAdopt(bool asked, uint8_t pedType, uint8_t gang2Type, bool hasPlayer, bool hasPlayerData,
                           bool groupClosed);

}  // namespace coop::pedadopt
