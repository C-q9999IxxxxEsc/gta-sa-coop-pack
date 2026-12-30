#pragma once
// Included only in the pack's instrumented SelfDriving ASI. Observe the
// private session without putting a test ABI or synthetic inputs in releases.
#include "self_driving_probe.h"
#include <utility>

namespace selfdrive {
namespace {
uint32_t g_probeKeys = 0;
DWORD g_probeTick = 0;

void FilterShortcuts(Shortcuts& input) {
    const auto keys = std::exchange(g_probeKeys, 0);
    if (g_probeTick && GetTickCount() - g_probeTick < 500) {
        input = {true, bool(keys & probe::kAutoDrive), bool(keys & probe::kHurry)};
    }
}
} // namespace

extern "C" {
__declspec(dllexport) void __cdecl SelfDrivingPressKeysV1(uint32_t keys) {
    g_probeKeys |= keys;
    g_probeTick = GetTickCount();
}

__declspec(dllexport) int __cdecl SelfDrivingGetPlannerStateV1(probe::PlannerState* out) {
    if (!out || out->size != sizeof(*out)) return 0;
    const auto& driver = g_session.driver;
    planner::State planner;
    planner::sd_state(driver.planner.get(), &planner);
    *out = {};
    out->size = sizeof(*out);
    out->enabled = 1;
    out->active = planner.active;
    out->feasible = planner.feasible;
    out->candidateCount = planner.candidates;
    out->actorCount = planner.actors;
    out->objectCount = planner.objects;
    out->contactRiskCount = planner.contacts;
    out->routeNodes = uint32_t(driver.route.size());
    out->lastPlanMs = planner.plannedMs;
    out->targetSpeedMps = g_session.last.targetSpeedMps;
    out->lateralErrorM = driver.lateralErrorM;
    out->selectedProfile = planner.profile;
    out->selectedPathFamily = planner.family;
    out->selectedTargetSpeedMps = planner.targetSpeed;
    return 1;
}

__declspec(dllexport) int __cdecl SelfDrivingGetSessionStateV1(probe::SessionState* out) {
    if (!out || out->size != sizeof(*out)) return 0;
    *out = {sizeof(*out), uint8_t(g_session.phase), g_session.hurry, 0,
            g_session.last.inControl, g_session.vehHandle, uint32_t(g_session.driver.route.size())};
    return 1;
}
}
} // namespace selfdrive
