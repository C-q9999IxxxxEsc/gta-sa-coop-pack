#pragma once
#include "driving/planner.h"

namespace selfdrive {

// Draws what the driver of this car sees and plans into the finished picture. `overlay` as in the INI.
void DrawVision(const planner::Driver* driver, sa::CVehicle* car, int overlay);

}  // namespace selfdrive
