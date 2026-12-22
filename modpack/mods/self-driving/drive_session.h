#pragma once
// The one car being driven: by the player's shortcut, or for another mod through the API.
#include "config.h"
#include "self_driving_api.h"
#include "self_driving_probe.h"

namespace selfdrive {

void InitDriving(const Config& cfg);
void ReloadDrivingConfig(const Config& cfg);
void ShutdownDriving();
void TickDriving();
void RenderDriving();

const api::Api* GetDrivingApi();
int GetPlannerProbeState(probe::PlannerState* out);
int GetSessionProbeState(probe::SessionState* out);
void PressProbeKeys(uint32_t keys);

}  // namespace selfdrive
