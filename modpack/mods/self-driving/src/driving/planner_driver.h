#pragma once

#include "config.h"
#include "drive/RoadGeometry.h"
#include "planner.h"
#include "self_driving_api.h"

#include <cstdint>
#include <vector>

namespace drive {
struct Api;
}

namespace selfdrive {

struct DriveTarget {
    float x{};
    float y{};
    bool valid{};
};

// The GPS keeps the route stable. The driver follows its latest one.
struct PlannerDriverState {
    uint32_t lastRoutePlanMs{};
    bool hasRoute{};               // false: a straight line until the GPS has one
    drive::RoadPoint routeTarget{};
    float routeReach{-1.f};
    uint32_t routeSinceMs{};       // unchanged while the GPS stays on one route
    std::vector<drive::RoadPoint> route;
    planner::DriverPtr planner{planner::sd_new()};
    float lateralErrorM{};
};

// Whether both are one route: points passed are dropped, and come back when the car goes back along it. More may
// also appear at the far end.
bool ContinuesRoute(const std::vector<drive::RoadPoint>& current, const std::vector<drive::RoadPoint>& next);

// The route ends at a closed road and the car is there: at its end, or held up just before it.
bool AtClosedRoad(const PlannerDriverState& state, drive::RoadPoint position, float speedMps);

// Both driver-seat and passenger trips use the same commands and status.
api::Status TickLivePlannerDriver(sa::CVehicle* vehicle, int vehicleHandle, api::Mode mode,
                                  const DriveTarget& target, const Config& config,
                                  PlannerDriverState& state, const drive::Api* driveApi,
                                  uint32_t nowMs, bool forceRouteRefresh);

}  // namespace selfdrive
