#pragma once
// The one car being driven: by the player's shortcut, or for another mod through the API.
#include "config.h"
#include "self_driving_api.h"

namespace selfdrive {

void InitDriving(const Config& cfg, bool permanent = false);
void ReloadDrivingConfig(const Config& cfg);
void ShutdownDriving();
void TickDriving();
void RenderDriving();

const api::Api* GetDrivingApi();

}  // namespace selfdrive
