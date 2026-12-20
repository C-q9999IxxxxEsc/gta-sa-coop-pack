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

enum class WaypointState : uint8_t {
    Present = 0,
    MissingManualClear,
    MissingAutoClearedAtArrival,
};

// Pure helpers (unit-testable without GTA SA).
// disposition values match pedrob::PedDisposition (0 = Idle, 1 = Friendly).
bool CanOfferRide(bool playerInVehicle, bool targetInVehicle, bool targetIsDriver, bool hasFreeSeat,
                  uint8_t disposition);

DriverResponse EvaluateDriverResponse(int32_t pedType, bool isGang, bool isAlliedGang, bool allowCops,
                                      bool allowRivalGangs);

float RideDistance2D(float ax, float ay, float bx, float by);

bool HasArrivedAtWaypoint(float dist2D, float thresholdMeters = 18.0f);

// Distinguishes manual waypoint clearing from GPS auto-clear upon arrival (issue #20 compatibility).
WaypointState ClassifyWaypointState(bool hasWaypoint, bool hadDestination, float distToLastDest,
                                    float arrivalRadiusMeters, float autoClearGraceRadiusMeters);

// Lifecycle called by dllmain / DevHotReload.
void InitRide(const Config& cfg);
void ReloadRideConfig(const Config& cfg);
void ShutdownRide();

// Called once per game tick to lazily bind to PedRobbery.asi (handles arbitrary load order & hot-reload).
void TickHostBinding();

bool IsBoundToHost();

// Read-only probe snapshot for live gameplay tests.
int GetProbeState(probe::State* out);
int GetProbePlan(probe::Plan* out);
int GetPlannerProbeState(probe::PlannerState* out);

}  // namespace askride
