#pragma once
#include <cstddef>
#include <cstdint>

#include "VehicleFuelApi.h"

namespace gasoline {

struct Station2D {
    float x, y;
};

struct Station3D {
    float x, y, z;
    float iconZ;
};

// All 18 San Andreas ground gas stations (from Gasoline Mod.txt / Gas Close blip.txt).
const Station2D* GroundStations(size_t& count);

// All 4 San Andreas airport refueling zones (from Gasoline Mod.txt / GasStationPlane.txt).
const Station3D* AirStations(size_t& count);

// All 7 San Andreas marine refueling docks (from Gasoline Mod.txt / GasStationBoat.txt).
const Station3D* BoatStations(size_t& count);

constexpr float kPumpVehicleRadius = 5.0f;
constexpr float kPumpFootRadius = 3.0f;
constexpr float kAirZoneRadius = 30.0f;
constexpr float kBoatZoneRadius = 30.0f;
constexpr float kAirMarkerRadius = 200.0f;
constexpr float kBoatMarkerRadius = 100.0f;

constexpr float kNearbyMinDist = 170.0f;
constexpr float kNearbyMaxDist = 1000.0f;
constexpr float kNearbyClearDist = 150.0f;

bool InAirRefuelZone(fuel::Position pos);
bool InBoatRefuelZone(fuel::Position pos);

// Mirrors Gas Close blip.txt: finds the closest ground station in [170 m, 1000 m] using 2D distance.
// Returns index [0..17] or -1 if a station is already closer than 170 m or none within 1000 m.
int FindNearbyLowFuelStation(fuel::Position pos, float* outDist = nullptr);

float Distance2D(float x1, float y1, float x2, float y2);
float Distance3D(fuel::Position a, fuel::Position b);

}  // namespace gasoline
