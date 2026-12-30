#pragma once
// Use the client's native types when GPS is compiled into SA:COOP.
#ifdef COOP_CLIENT
#include "shared/game/Types.h"
#else
#include "game_sa.h"

namespace game {
using namespace selfdrive::sa;
using CPlayerPed = CPed;
struct CVector2D { float x = 0, y = 0; };
struct CRGBA { uint8_t r = 255, g = 255, b = 255, a = 255; };
}
#endif
