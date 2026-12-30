#pragma once
// The road route to the map target on the radar while driving (Gps.cpp).
#include <cstddef>
#include <cstdint>
#include <vector>

#include "drive/VehicleDriveApi.h"
#include "game/Types.h"

namespace coop::gps {

void Reset();
void Process(bool ready, bool enabled, game::CRGBA localColour);

struct RouteState {
    bool active = false;
    size_t nodes = 0;
    game::CVector2D target{};
    game::CRGBA colour{};
    uint32_t drawnFrames = 0;
    float reach = -1.0f;
    size_t closedNodes = 0;  // of the grey part behind a closed road
};

struct State {
    RouteState quest;
    RouteState waypoint;
    uint32_t bothDrawnFrames = 0;
};

// Waypoints' hook of CRadar::DrawBlips calls it before the blips, so the routes lie under them. The map waypoint route
// (own, else the partner's latest) and the active quest/mission route coexist when both are set. remote: the other
// players' waypoint the route goes to when this player has none of its own (the one set last), null for none;
// remoteColour: the colour its player chose for its mark, null for none (a red route).
void DrawRoute(const game::CVector2D* remote, const game::CRGBA* remoteColour);

// Read-only snapshot of active GPS routes and draw counters (for gameplay tests and diagnostics).
State DebugState();

// Snapshot of CNodeAddress entries for the active quest (quest=true) or waypoint (quest=false) route.
std::vector<uint32_t> DebugRouteAddrs(bool quest);

// Read-only road-routing bridge for VehicleDriveApi (used by SelfDriving.asi).
uint32_t CopyWaypointRoute(drive::RoadPoint* outPoints, uint32_t capacity, drive::RouteMeta* outMeta);
uint32_t PlanRoadRouteNow(float fromX, float fromY, float fromZ, float toX, float toY, drive::RoadPoint* outPoints,
                          uint32_t capacity, float* outReach);
int FindNearestRoadPoint(float x, float y, float z, float* outX, float* outY, float* outZ, float* outHeadingRad);
bool WaypointOnOtherLevel(game::CVector from, game::CVector2D target);

}  // namespace coop::gps
