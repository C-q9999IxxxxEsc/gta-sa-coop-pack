#include "planner_driver.h"

#include "game_sa.h"
#include "recorder.h"
#include "../../../src/client/shared/api/VehicleDriveApi.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace selfdrive {
namespace {

constexpr float kPi = 3.14159265358979323846f;

float Dist2D(drive::RoadPoint a, drive::RoadPoint b) {
    return std::hypot(b.x - a.x, b.y - a.y);
}

float Clamp(float value, float lo, float hi) {
    return std::max(lo, std::min(hi, value));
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
    ResetLivePlanner(state.planner);
}

void RefreshRouteFromGps(const PlannerVehiclePose& pose, const DriveTarget& target,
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

    if (driveApi && driveApi->copyWaypointRoute) {
        drive::RouteMeta meta{};
        count = driveApi->copyWaypointRoute(points, kMaxPoints, &meta);
        if (!meta.active || std::hypot(meta.targetX - target.x, meta.targetY - target.y) >= 35.f) count = 0;
        reach = meta.reach;
    }

    if (count < 2 && driveApi && driveApi->planRoadRoute &&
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

PlannerVehiclePose SampleVehiclePose(sa::CVehicle* vehicle) {
    PlannerVehiclePose pose{};
    const sa::CVector position = vehicle->GetPosition();
    const sa::CVector forward = vehicle->GetForward();
    const sa::CVector right = vehicle->GetRight();
    const sa::CVector velocity = vehicle->MoveSpeed() * 50.f;
    const float forwardLength = std::hypot(forward.x, forward.y);
    const float rightLength = std::hypot(right.x, right.y);
    pose.x = position.x;
    pose.y = position.y;
    pose.z = position.z;
    pose.fwdX = forwardLength > 1e-4f ? forward.x / forwardLength : 0.f;
    pose.fwdY = forwardLength > 1e-4f ? forward.y / forwardLength : 1.f;
    pose.fwdZ = Clamp(forward.z, -0.38f, 0.38f);
    pose.rightX = rightLength > 1e-4f ? right.x / rightLength : pose.fwdY;
    pose.rightY = rightLength > 1e-4f ? right.y / rightLength : -pose.fwdX;
    pose.speedMps = std::hypot(velocity.x, velocity.y);
    pose.forwardSpeedMps = velocity.x * pose.fwdX + velocity.y * pose.fwdY;
    pose.halfLength = vehicle->IsBike() ? 1.25f : 2.45f;
    return pose;
}

float RayDistToWorld(const sa::CVector& origin, const sa::CVector& direction, float range,
                     float vehicleZ, sa::CVehicle* vehicle) {
    const sa::CVector to = origin + direction * range;
    sa::CColPoint point{};
    sa::CEntity* hit = nullptr;
    if (!sa::ProcessLineOfSight(origin, to, point, hit, true, false, false, true, true,
                                static_cast<sa::CEntity*>(vehicle))) {
        return range;
    }
    if (hit && hit == static_cast<sa::CEntity*>(vehicle)) return range;
    if (IsDrivableGroundHit(point.normal.z, point.point.z, vehicleZ, false)) return range;
    return Clamp((point.point - origin).Length(), 0.f, range);
}

WhiskerReadings SampleWorldWhiskers(sa::CVehicle* vehicle, const PlannerVehiclePose& pose) {
    WhiskerReadings readings{};
    const float speed = std::max(0.f, pose.forwardSpeedMps);
    readings.frontRange = Clamp(9.5f + speed * 0.90f, 9.5f, 26.f);
    readings.rearRange = 6.5f;

    auto makeDirection = [&](float degreesRightOfForward, float slopeZ) {
        const float radians = degreesRightOfForward * (kPi / 180.f);
        const float cosine = std::cos(radians);
        const float sine = std::sin(radians);
        const float dx = pose.fwdX * cosine + pose.rightX * sine;
        const float dy = pose.fwdY * cosine + pose.rightY * sine;
        const float length = std::sqrt(dx * dx + dy * dy + slopeZ * slopeZ);
        return length > 1e-4f ? sa::CVector{dx / length, dy / length, slopeZ / length}
                              : sa::CVector{dx, dy, 0.f};
    };

    const float bumperZ = pose.z + 0.72f;
    const sa::CVector frontBase{pose.x + pose.fwdX * (pose.halfLength + 0.25f),
                                pose.y + pose.fwdY * (pose.halfLength + 0.25f),
                                bumperZ + pose.fwdZ * pose.halfLength};
    const sa::CVector rearBase{pose.x - pose.fwdX * (pose.halfLength + 0.25f),
                               pose.y - pose.fwdY * (pose.halfLength + 0.25f),
                               bumperZ - pose.fwdZ * pose.halfLength};
    const float innerRange = readings.frontRange * 0.85f;
    const float outerRange = readings.frontRange * 0.55f;
    readings.frontCenterDist = RayDistToWorld(frontBase, makeDirection(0.f, pose.fwdZ),
                                               readings.frontRange, pose.z, vehicle);
    readings.frontLeftInnerDist = RayDistToWorld(frontBase, makeDirection(-15.f, pose.fwdZ),
                                                  innerRange, pose.z, vehicle);
    readings.frontRightInnerDist = RayDistToWorld(frontBase, makeDirection(15.f, pose.fwdZ),
                                                   innerRange, pose.z, vehicle);
    readings.frontLeftOuterDist = RayDistToWorld(frontBase, makeDirection(-38.f, pose.fwdZ * 0.7f),
                                                  outerRange, pose.z, vehicle);
    readings.frontRightOuterDist = RayDistToWorld(frontBase, makeDirection(38.f, pose.fwdZ * 0.7f),
                                                   outerRange, pose.z, vehicle);
    readings.rearLeftDist = RayDistToWorld(rearBase, makeDirection(-162.f, -pose.fwdZ),
                                            readings.rearRange, pose.z, vehicle);
    readings.rearRightDist = RayDistToWorld(rearBase, makeDirection(162.f, -pose.fwdZ),
                                             readings.rearRange, pose.z, vehicle);
    return readings;
}

void ApplyControl(PlannerStepResult& result, int vehicleHandle, const drive::Api* driveApi) {
    drive::ControlOverride control{};
    control.steerAngle = result.steerAngle;
    control.gasPedal = result.gasPedal;
    control.brakePedal = result.brakePedal;
    control.handbrake = result.handbrake ? 1u : 0u;
    result.usingDirectPhysics = driveApi->setControlOverride(vehicleHandle, &control) != 0;
}

}  // namespace

bool IsDrivableGroundHit(float hitNormalZ, float hitZ, float vehicleZ, bool isVehicleEntity) {
    if (isVehicleEntity) return false;
    if (hitNormalZ > 0.62f) return true;
    return hitZ < vehicleZ - 0.15f;
}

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

void ResetPlannerDriverState(PlannerDriverState& state) {
    state = PlannerDriverState{};
}

PlannerStepResult TickLivePlannerDriver(sa::CVehicle* vehicle, int vehicleHandle, RideDriveMode mode,
                                        const DriveTarget& target,
                                        const Config& config, RideRecorder* recorder,
                                        PlannerDriverState& state, const drive::Api* driveApi,
                                        uint32_t nowMs, bool forceRouteRefresh, Takeover takeover) {
    PlannerStepResult result{};
    const bool driving = mode == RideDriveMode::DrivingNormal || mode == RideDriveMode::DrivingHurry;
    const bool canControl = driveApi && driveApi->setControlOverride;
    if (recorder && (!target.valid || !driving || !canControl)) {
        recorder->Pause();
        recorder = nullptr;
    }
    if (!vehicle || vehicleHandle < 0 || !canControl) return result;

    const PlannerVehiclePose pose = SampleVehiclePose(vehicle);
    if (!driving || !target.valid) {
        ResetLivePlanner(state.planner);
        result.brakePedal = 1.f;
        result.handbrake = std::fabs(pose.forwardSpeedMps) < 0.25f;
        ApplyControl(result, vehicleHandle, driveApi);
        return result;
    }

    RefreshRouteFromGps(pose, target, state, driveApi, nowMs, forceRouteRefresh);

    const auto planned = StepLivePlanner(
        vehicle, state.route, state.routeReach, state.routeSinceMs,
        target.x, target.y, mode == RideDriveMode::DrivingHurry,
        config.planner, state.planner, nowMs, forceRouteRefresh, recorder != nullptr);
    result.usingPlanner = true;
    result.usingGpsRoute = state.hasRoute;
    result.targetSpeedMps = planned.targetSpeedMps;
    result.plannerCandidates = planned.candidateCount;
    result.plannerActors = planned.actorCount;
    result.plannerObjects = planned.objectCount;
    result.plannerContactRisks = planned.contactRiskCount;
    result.plannerStatus = planned.planStatus;
    result.plannerSelectedProfile = planned.selectedProfile;
    result.plannerSelectedPathFamily = planned.selectedPathFamily;
    result.plannerSelectedTargetSpeedMps = planned.selectedTargetSpeedMps;
    result.plannerLateralErrorM = planned.lateralErrorM;
    result.takeover = takeover;
    if (takeover == Takeover::None) {
        result.steerAngle = static_cast<float>(planned.control.steerRad);
        result.gasPedal = static_cast<float>(planned.control.gas);
        result.brakePedal = static_cast<float>(planned.control.brake);
        result.handbrake = planned.control.handbrake;
        ApplyControl(result, vehicleHandle, driveApi);
    } else {
        // The recording holds the plan and what the player did instead.
        result.steerAngle = vehicle->SteerAngle();
        result.gasPedal = vehicle->GasPedal();
        result.brakePedal = vehicle->BrakePedal();
        result.handbrake = (vehicle->VehicleFlagsLo() & 0x20u) != 0;
    }
    // The car never received a rejected command.
    if (!result.usingDirectPhysics) state.planner.follow.prevDriveUnsaturated = false;
    if (result.handbrake) state.planner.follow.disturbanceEstMps2 = 0.f;
    if (recorder) {
        // Wall rays are recorded for diagnosis only.
        recorder->Observe(nowMs, pose.speedMps, config, state.planner, planned,
                          SampleWorldWhiskers(vehicle, pose), result);
    }
    return result;
}

}  // namespace selfdrive
