#pragma once
// Arrival rules shared by driver-seat AI and passenger rides.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace selfdrive {

enum class WaypointState : uint8_t { Present = 0, MissingManualClear, MissingAutoClearedAtArrival };

inline float WaypointDistance(float ax, float ay, float bx, float by) { return std::hypot(bx - ax, by - ay); }

inline bool HasArrivedAtWaypoint(float distance, float radius) { return distance >= 0.0f && distance <= radius; }

// The co-op client clears the pin itself on arrival (issue #20). Far from it, the player cleared it.
inline WaypointState ClassifyWaypointState(bool hasWaypoint, bool hadDestination, float distToLastDest,
                                           float arrivalRadius, float autoClearGraceRadius) {
    if (hasWaypoint) return WaypointState::Present;
    const float grace = std::max(arrivalRadius, autoClearGraceRadius);
    return hadDestination && grace > 0.0f && HasArrivedAtWaypoint(distToLastDest, grace)
               ? WaypointState::MissingAutoClearedAtArrival
               : WaypointState::MissingManualClear;
}

}  // namespace selfdrive
