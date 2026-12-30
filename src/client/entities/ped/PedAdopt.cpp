#include "entities/ped/PedAdopt.h"

namespace coop::pedadopt {

uint32_t RefreshAdoptGraceMs(uint32_t currentTimeTill, uint32_t nowMs, uint32_t graceMs) {
    if (static_cast<int32_t>(currentTimeTill - nowMs) >= static_cast<int32_t>(graceMs)) return currentTimeTill;
    return nowMs + graceMs;
}

bool ManagePedWouldRemoveOffscreen(float distM, float mult, bool onScreen, uint32_t timeTillMs, uint32_t nowMs) {
    return distM > 25.0f * mult && !onScreen && nowMs > timeTillMs;
}

bool CanAutoRecruitOnAdopt(bool asked, uint8_t pedType, uint8_t gang2Type, bool hasPlayer, bool hasPlayerData,
                           bool groupClosed) {
    return asked && pedType == gang2Type && hasPlayer && hasPlayerData && !groupClosed;
}

}  // namespace coop::pedadopt
