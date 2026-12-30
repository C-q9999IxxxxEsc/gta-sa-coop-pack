#pragma once
#ifdef COOP_CLIENT
#include "shared/game/Game.h"
#else
#include "Types.h"
#endif

namespace drive {
// The session and both input hosts must agree on which vehicles can take commands.
inline bool SupportsPlayerDrive(game::CVehicle* v) {
    const int type = v->VehicleSubClass();
    return type == game::VEHICLE_TYPE_AUTOMOBILE || type == game::VEHICLE_TYPE_MTRUCK || v->IsBike();
}

inline bool HasDrivePower(game::CVehicle* v) {
    // Only pedal cycles can move without an engine. Respect fuel cutoffs and engine damage on motorcycles.
    return v->VehicleSubClass() == game::VEHICLE_TYPE_BMX ||
           ((v->VehicleFlagsLo() & 0x10u) && !(game::Field<uint8_t>(v, 0x42D) & 2));
}
}  // namespace drive
