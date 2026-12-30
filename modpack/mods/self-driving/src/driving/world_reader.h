#pragma once
// Copies vehicles, people and scenery out of the game for the planner.
#include "planner.h"

namespace selfdrive {

planner::Vehicle ReadVehicle(sa::CVehicle* vehicle);
// Everything around `ego`, which is not listed itself.
void ReadSurroundings(sa::CVehicle* ego, planner::Scan* scan);
float GroundBelow(sa::CVector point);

}  // namespace selfdrive
