#include "planner_driver.h"

#include "game/game_sa.h"
#include "drive/VehicleDriveApi.h"
#include "world_reader.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace selfdrive {
namespace {

float Dist2D(drive::RoadPoint a, drive::RoadPoint b) {
    return std::hypot(b.x - a.x, b.y - a.y);
}

void AdoptRoute(PlannerDriverState& state, std::vector<drive::RoadPoint>&& route,
                const DriveTarget& target, float reach, uint32_t nowMs, bool force) {
    if (reach >= 1.f && reach != drive::kRoadClosed && Dist2D(route.back(), {target.x, target.y}) > 3.f &&
        Dist2D(route.back(), {target.x, target.y}) < 95.f) {
        route.push_back({target.x, target.y, route.back().z});
    }
    const bool same = !force && state.hasRoute && ContinuesRoute(state.route, route);
    state.route = std::move(route);
    state.routeTarget = {target.x, target.y};
    state.routeReach = reach;
    state.hasRoute = true;
    if (same) return;
    state.routeSinceMs = nowMs;
    planner::sd_change_route(state.planner.get());
}

void RefreshRouteFromGps(const sa::CVector& pose, const DriveTarget& target,
                         PlannerDriverState& state, const drive::Api* driveApi,
                         uint32_t nowMs, bool forceRefresh) {
    if (state.hasRoute && Dist2D(state.routeTarget, {target.x, target.y}) > 15.f) {
        state.hasRoute = false;
        state.route.clear();
    }

    constexpr uint32_t kMaxPoints = 512;
    drive::RoadPoint points[kMaxPoints];
    uint32_t count = 0;
    float reach = -1.f;

    if (driveApi->copyWaypointRoute) {
        drive::RouteMeta meta{};
        count = driveApi->copyWaypointRoute(points, kMaxPoints, &meta);
        if (!meta.active || std::hypot(meta.targetX - target.x, meta.targetY - target.y) >= 35.f) count = 0;
        reach = meta.reach;
    }

    if (count < 2 && driveApi->planRoadRoute &&
        (forceRefresh || nowMs < state.lastRoutePlanMs || nowMs - state.lastRoutePlanMs >= 1000)) {
        state.lastRoutePlanMs = nowMs;
        count = driveApi->planRoadRoute(pose.x, pose.y, pose.z, target.x, target.y, points, kMaxPoints, &reach);
    }

    if (count >= 2) {
        AdoptRoute(state, {points, points + count}, target, reach, nowMs, forceRefresh);
    } else if (!state.hasRoute) {
        // Keep a straight provisional route until the first GPS route is available.
        if (state.route.size() < 2) state.route = {{pose.x, pose.y, pose.z}, {target.x, target.y, pose.z}};
    }
}

float ForwardSpeedMps(sa::CVehicle* vehicle) {
    const auto forward = vehicle->GetForward();
    const auto velocity = vehicle->MoveSpeed() * 50.f;
    const float length = std::hypot(forward.x, forward.y);
    if (length <= 1e-4f) return velocity.y;
    return velocity.x * (forward.x / length) + velocity.y * (forward.y / length);
}

}  // namespace

bool ContinuesRoute(const std::vector<drive::RoadPoint>& current, const std::vector<drive::RoadPoint>& next) {
    if (current.size() < 2 || next.size() < 2) return false;
    auto same = [](const drive::RoadPoint& a, const drive::RoadPoint& b) { return a.x == b.x && a.y == b.y && a.z == b.z; };
    auto startsWithin = [&](const std::vector<drive::RoadPoint>& part, const std::vector<drive::RoadPoint>& whole) {
        for (size_t first = 0; first + 1 < whole.size(); ++first) {
            const size_t shared = std::min(whole.size() - first, part.size());
            size_t i = 0;
            while (i < shared && same(whole[first + i], part[i])) ++i;
            if (i == shared) return true;
        }
        return false;
    };
    return startsWithin(next, current) || startsWithin(current, next);
}

bool AtClosedRoad(const PlannerDriverState& state, drive::RoadPoint position, float speedMps) {
    const auto& route = state.route;
    if (!state.hasRoute || state.routeReach != drive::kRoadClosed || route.size() < 2) return false;
    const auto at = drive::MatchRoad(position, route, 0, route.size());
    if (at.distance > 15.f) return false;
    float left = Dist2D(at.point, route[at.segment + 1]);
    for (size_t i = at.segment + 1; i + 1 < route.size() && left <= 15.f; ++i) left += Dist2D(route[i], route[i + 1]);
    return left <= 3.f || (left <= 15.f && speedMps < .5f);
}

api::Status TickLivePlannerDriver(sa::CVehicle* vehicle, int vehicleHandle, api::Mode mode,
                                  const DriveTarget& target, const Config& config,
                                  PlannerDriverState& state, const drive::Api* driveApi,
                                  uint32_t nowMs, bool forceRouteRefresh) {
    api::Status result{};
    if (!vehicle || vehicleHandle < 0 || !driveApi || !driveApi->setControlOverride) return result;
    if (target.valid && (mode == api::Mode::Normal || mode == api::Mode::Hurry)) {
        RefreshRouteFromGps(vehicle->GetPosition(), target, state, driveApi, nowMs, forceRouteRefresh);
        const auto ego = ReadVehicle(vehicle);
        planner::Trip trip{};
        trip.route = state.route.data();
        trip.routeLength = state.route.size();
        trip.reach = state.routeReach;
        trip.revision = state.routeSinceMs;
        trip.targetX = target.x;
        trip.targetY = target.y;
        trip.settings = &config.planner;
        trip.nowMs = nowMs;
        trip.hurry = mode == api::Mode::Hurry;
        trip.force = forceRouteRefresh;
        trip.context = vehicle;
        trip.scan = [](void* car, planner::Scan* scan) { ReadSurroundings(static_cast<sa::CVehicle*>(car), scan); };
        trip.ground = GroundBelow;
        planner::Pedals pedals;
        planner::sd_step(state.planner.get(), &trip, &ego, &pedals);
        state.lateralErrorM = pedals.lateralError;
        result.onGpsRoute = state.hasRoute;
        result.targetSpeedMps = pedals.targetSpeed;
        result.steerAngle = pedals.steer;
        result.gasPedal = pedals.gas;
        result.brakePedal = pedals.brake;
        result.handbrake = pedals.handbrake;
    } else {
        planner::sd_change_route(state.planner.get());
        state.lateralErrorM = 0.f;
        result.brakePedal = 1.f;
        result.handbrake = std::fabs(ForwardSpeedMps(vehicle)) < 0.25f;
    }
    const drive::ControlOverride control{result.steerAngle, result.gasPedal, result.brakePedal, result.handbrake, {}};
    result.inControl = driveApi->setControlOverride(vehicleHandle, &control) != 0;
    if (!result.inControl) planner::sd_was_ignored(state.planner.get());
    return result;
}

}  // namespace selfdrive
