#pragma once
// Passenger ride state machine and PedRobbery.asi extension integration.
#include <cstdint>

#include "ask_for_ride_probe.h"
#include "config.h"

namespace askride {

enum class RidePhase : uint8_t {
    None = 0,
    Boarding,
    WaitingForWaypoint,
    Driving,
    PulledOver,
    Arrived,
    Exiting,
};

enum class DriverResponse : uint8_t {
    Accept = 0,
    RefuseCop,
    RefuseRivalGang,
};

// Pure helpers (unit-testable without GTA SA).
// disposition values match pedrob::PedDisposition (0 = Idle, 1 = Friendly).
bool CanOfferRide(bool playerInVehicle, bool targetInVehicle, bool targetIsDriver, bool hasFreeSeat,
                  uint8_t disposition);

DriverResponse EvaluateDriverResponse(int32_t pedType, bool isGang, bool isAlliedGang, bool allowCops,
                                      bool allowRivalGangs);

// Lifecycle called by dllmain / DevHotReload.
void InitRide(const Config& cfg);
void ReloadRideConfig(const Config& cfg);
void ShutdownRide();

// Called once per game tick to lazily bind to PedRobbery.asi (handles arbitrary load order & hot-reload).
void TickHostBinding();

bool IsBoundToHost();

// Read-only probe snapshot for live gameplay tests.
int GetProbeState(probe::State* out);

}  // namespace askride
