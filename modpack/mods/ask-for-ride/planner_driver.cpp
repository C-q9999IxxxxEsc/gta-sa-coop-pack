#include "planner_driver.h"

#include "game_sa.h"
#include "ride_incidents.h"
#include "../../../src/client/shared/api/VehicleDriveApi.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace askride {
namespace {

constexpr float kPi = 3.14159265358979323846f;

float Dist2D(drive::RoadPoint a, drive::RoadPoint b) {
    return std::hypot(b.x - a.x, b.y - a.y);
}

float Clamp(float value, float lo, float hi) {
    return std::max(lo, std::min(hi, value));
}

drive::RoadMatch MatchRoute(const PlannerVehiclePose& pose, const std::vector<drive::RoadPoint>& path,
                            size_t hint) {
    drive::RoadPoint point{pose.x, pose.y, pose.z};
    auto match = drive::MatchRoad(point, path, hint > 3 ? hint - 3 : 0, hint + 14);
    if (match.distance > 22.f) match = drive::MatchRoad(point, path, 0, path.size());
    return match;
}

void CommitRoute(PlannerDriverState& state, std::vector<drive::RoadPoint>&& route,
                 const DriveTarget& target, float reach, uint32_t nowMs) {
    if (reach >= 1.f && route.size() >= 2 &&
        Dist2D(route.back(), {target.x, target.y}) > 3.f &&
        Dist2D(route.back(), {target.x, target.y}) < 95.f) {
        route.push_back({target.x, target.y, route.back().z});
    }
    state.cachedRoute = std::move(route);
    state.lastClosestSeg = 0;
    state.routeLocked = true;
    state.lockedRouteTarget = {target.x, target.y};
    state.lockedRouteReach = reach;
    state.routeLockedMs = nowMs;
    state.offRouteSinceMs = 0;
    ResetLivePlanner(state.planner);
}

void RefreshRouteFromGps(const PlannerVehiclePose& pose, const DriveTarget& target,
                         PlannerDriverState& state, const drive::Api* driveApi,
                         uint32_t nowMs, bool forceRefresh, bool& outUsedGps) {
    outUsedGps = false;
    if (!target.valid) {
        state.cachedRoute.clear();
        state.routeLocked = false;
        return;
    }

    if (state.routeLocked && state.cachedRoute.size() >= 2) {
        const float crossTrackError = MatchRoute(pose, state.cachedRoute, state.lastClosestSeg).distance;
        if (crossTrackError > 22.f) {
            if (state.offRouteSinceMs == 0) state.offRouteSinceMs = nowMs;
        } else {
            state.offRouteSinceMs = 0;
        }
    }

    constexpr uint32_t kMaxPoints = 512;
    drive::RoadPoint points[kMaxPoints];
    std::vector<drive::RoadPoint> candidate;
    float candidateReach = -1.f;

    if (driveApi && driveApi->copyWaypointRoute) {
        drive::RouteMeta meta{};
        const uint32_t count = driveApi->copyWaypointRoute(points, kMaxPoints, &meta);
        if (count >= 2 && meta.active &&
            std::hypot(meta.targetX - target.x, meta.targetY - target.y) < 35.f) {
            candidate.assign(points, points + count);
            candidateReach = meta.reach;
        }
    }

    const bool needFallbackPlan = candidate.size() < 2 &&
        (forceRefresh || !state.routeLocked || state.cachedRoute.size() < 2 ||
         state.lockedRouteReach < 1.f ||
         (state.offRouteSinceMs != 0 && nowMs >= state.offRouteSinceMs &&
          nowMs - state.offRouteSinceMs >= 500));
    if (needFallbackPlan && driveApi && driveApi->planRoadRoute &&
        (forceRefresh || nowMs < state.lastRoutePlanMs || nowMs - state.lastRoutePlanMs >= 1000)) {
        state.lastRoutePlanMs = nowMs;
        float reach = -1.f;
        const uint32_t count = driveApi->planRoadRoute(
            pose.x, pose.y, pose.z, target.x, target.y, points, kMaxPoints, &reach);
        if (count >= 2) {
            candidate.assign(points, points + count);
            candidateReach = reach;
        }
    }

    if (candidate.size() >= 2 &&
        ShouldAdoptNewRoute(pose, target, state, candidate, candidateReach, nowMs, forceRefresh)) {
        CommitRoute(state, std::move(candidate), target, candidateReach, nowMs);
        outUsedGps = true;
        return;
    }

    if (state.routeLocked && state.cachedRoute.size() >= 2) {
        outUsedGps = true;
    } else if (state.cachedRoute.size() < 2) {
        // Keep a straight provisional route until the first GPS route is available.
        state.cachedRoute = {{pose.x, pose.y, pose.z}, {target.x, target.y, pose.z}};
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

struct StaticGuardAssessment {
    float speedCapMps{100.f};
    bool hardStop{};
};

StaticGuardAssessment EvaluateStaticGuard(const WhiskerReadings& readings, bool reversing) {
    StaticGuardAssessment result{};
    if (reversing) {
        // The obstruction in front is why we are retreating. Guard the rear
        // rays in addition to the planner's swept vehicle footprint.
        result.hardStop = std::min(readings.rearLeftDist, readings.rearRightDist) < 2.8f;
        return result;
    }
    auto lowerCap = [&](float speed) { result.speedCapMps = std::min(result.speedCapMps, speed); };
    if (readings.frontCenterDist < 3.4f) {
        result.hardStop = true;
        lowerCap(0.f);
    } else if (readings.frontCenterDist < readings.frontRange - 0.25f) {
        lowerCap(std::sqrt(25.f * std::max(0.f, readings.frontCenterDist - 3.2f)));
    }

    const float minInner = std::min(readings.frontLeftInnerDist, readings.frontRightInnerDist);
    if (minInner < 2.8f) {
        result.hardStop = true;
        lowerCap(0.f);
    } else if (minInner < readings.frontRange * 0.72f) {
        lowerCap(std::sqrt(12.f * std::max(0.f, minInner - 2.6f)) + 2.5f);
    }
    return result;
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

bool ShouldAdoptNewRoute(const PlannerVehiclePose& pose, const DriveTarget& target,
                         const PlannerDriverState& state,
                         const std::vector<drive::RoadPoint>& candidate, float candidateReach,
                         uint32_t nowMs, bool forceRefresh) {
    if (candidate.size() < 2) return false;
    if (forceRefresh || !state.routeLocked || state.cachedRoute.size() < 2) return true;
    if (Dist2D(state.lockedRouteTarget, {target.x, target.y}) > 15.f) return true;

    const auto match = MatchRoute(pose, state.cachedRoute, state.lastClosestSeg);
    if (std::fabs(match.point.z - pose.z) > drive::kDeckTolerance &&
        MatchRoute(pose, candidate, 0).distance <= 12.f) return true;
    if (match.distance > 22.f && state.offRouteSinceMs != 0 && nowMs >= state.offRouteSinceMs &&
        nowMs - state.offRouteSinceMs >= 500) return true;
    if (nowMs >= state.routeLockedMs && nowMs - state.routeLockedMs < 3000) return false;

    const float currentEndToTarget = Dist2D(state.cachedRoute.back(), {target.x, target.y});
    const float candidateEndToTarget = Dist2D(candidate.back(), {target.x, target.y});
    const bool partialFrontier = (state.lockedRouteReach >= 0.f && state.lockedRouteReach < 0.95f) ||
                                 currentEndToTarget > 25.f;
    float remaining = Dist2D(match.point, state.cachedRoute[match.segment + 1]);
    for (size_t i = match.segment + 1; i + 1 < state.cachedRoute.size() && remaining < 260.f; ++i)
        remaining += Dist2D(state.cachedRoute[i], state.cachedRoute[i + 1]);
    if (partialFrontier &&
        (candidateEndToTarget + 15.f < currentEndToTarget ||
         (remaining < 260.f && candidateReach > state.lockedRouteReach + 0.04f))) {
        if (pose.forwardSpeedMps > 3.f) {
            const float dx = candidate[1].x - candidate[0].x;
            const float dy = candidate[1].y - candidate[0].y;
            const float length = std::hypot(dx, dy);
            if (length > 1e-3f && ((dx * pose.fwdX + dy * pose.fwdY) / length) < -0.35f)
                return false;
        }
        return true;
    }
    return false;
}

void ResetPlannerDriverState(PlannerDriverState& state) {
    state = PlannerDriverState{};
}

PlannerStepResult TickLivePlannerDriver(sa::CVehicle* vehicle, int vehicleHandle, sa::CPed* driver,
                                        sa::CPed* playerPed, RideDriveMode mode, const DriveTarget& target,
                                        const Config& config, RideRecorder* recorder,
                                        PlannerDriverState& state, const drive::Api* driveApi,
                                        uint32_t nowMs, bool forceRouteRefresh) {
    PlannerStepResult result{};
    const bool driving = mode == RideDriveMode::DrivingNormal || mode == RideDriveMode::DrivingHurry;
    if (recorder && (!target.valid || !driving || !driveApi || !driveApi->setControlOverride)) {
        recorder->Pause();
        recorder = nullptr;
    }
    if (!vehicle || vehicleHandle < 0) return result;

    const PlannerVehiclePose pose = SampleVehiclePose(vehicle);
    if (driveApi && driveApi->setControlOverride) {
        if (driving && target.valid) {
            bool usedGps = false;
            RefreshRouteFromGps(pose, target, state, driveApi, nowMs, forceRouteRefresh, usedGps);
            result.usingGpsRoute = usedGps;

            const auto planned = StepLivePlanner(
                vehicle, state.cachedRoute, state.lockedRouteReach, state.routeLockedMs,
                target.x, target.y, mode == RideDriveMode::DrivingHurry,
                config.planner, state.planner, nowMs, forceRouteRefresh, recorder != nullptr);
            result.usingPlanner = true;
            result.usingGpsRoute = state.cachedRoute.size() >= 2 && state.routeLocked;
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

            planning::ControlInput control = planned.control;
            WhiskerReadings whiskers{};
            if (config.planner.whiskerGuard || recorder)
                whiskers = SampleWorldWhiskers(vehicle, pose);
            StaticGuardAssessment guard{};
            if (config.planner.whiskerGuard) {
                const bool reversing = planned.hasFeasiblePlan &&
                    planned.selectedProfile == static_cast<uint8_t>(planning::SpeedProfileKind::ReverseEscape);
                guard = EvaluateStaticGuard(whiskers, reversing);
            }
            result.staticGuardActive = guard.hardStop ||
                (config.planner.whiskerGuard && guard.speedCapMps + 0.5f < planned.targetSpeedMps);
            if (guard.hardStop) {
                control.gas = 0.0;
                control.brake = 1.0;
                control.handbrake = std::fabs(pose.forwardSpeedMps) < 0.25f;
                result.targetSpeedMps = 0.f;
            } else if (config.planner.whiskerGuard &&
                       guard.speedCapMps + 0.5f < planned.targetSpeedMps) {
                control.gas = 0.0;
                const float excess = std::max(0.f, pose.forwardSpeedMps - guard.speedCapMps);
                control.brake = std::max(control.brake,
                    std::clamp(static_cast<double>(excess) / 5.0, 0.0, 0.8));
                result.targetSpeedMps = guard.speedCapMps;
            }

            result.steerAngle = static_cast<float>(control.steerRad);
            result.gasPedal = static_cast<float>(control.gas);
            result.brakePedal = static_cast<float>(control.brake);
            result.handbrake = control.handbrake;
            ApplyControl(result, vehicleHandle, driveApi);
            // A guard intervention or rejected override replaces the follower's drive command.
            if (result.staticGuardActive || !result.usingDirectPhysics)
                state.planner.follow.prevDriveUnsaturated = false;
            if (result.handbrake) state.planner.follow.disturbanceEstMps2 = 0.f;
            if (recorder) {
                recorder->Observe(nowMs, pose.speedMps, config,
                                  state.planner, planned, whiskers, guard.hardStop, result);
            }
            if (result.usingDirectPhysics) return result;
        } else {
            ResetLivePlanner(state.planner);
            result.steerAngle = 0.f;
            result.gasPedal = 0.f;
            result.brakePedal = 1.f;
            result.handbrake = std::fabs(pose.forwardSpeedMps) < 0.25f;
            result.targetSpeedMps = 0.f;
            ApplyControl(result, vehicleHandle, driveApi);
            if (result.usingDirectPhysics) return result;
        }
    }

    // A refused player command is a handoff. Never assign a traffic mission to CJ's car.
    if (driver && driver == playerPed) return result;

    // Keep the stock GTA fallback for installations where the co-op physics bridge is unavailable.
    if (!driving || !target.valid) {
        if (forceRouteRefresh || nowMs < state.lastFallbackCmdMs ||
            nowMs - state.lastFallbackCmdMs >= 450) {
            state.lastFallbackCmdMs = nowMs;
            sa::ScriptCmd(sa::op::SET_CAR_CRUISE_SPEED).I(vehicleHandle).F(0.f).Run();
        }
        return result;
    }

    if (forceRouteRefresh || nowMs < state.lastFallbackCmdMs ||
        nowMs - state.lastFallbackCmdMs >= 3000) {
        state.lastFallbackCmdMs = nowMs;
        float targetZ = target.fallbackZ;
        if (std::hypot(target.x - pose.x, target.y - pose.y) < 200.f) {
            bool found = false;
            const float groundZ = sa::FindGroundZFor3DCoord(target.x, target.y, 450.f, found);
            if (found) targetZ = groundZ;
        }
        const bool hurry = mode == RideDriveMode::DrivingHurry;
        sa::ScriptCmd(sa::op::CAR_GOTO_COORDINATES).I(vehicleHandle)
            .F(target.x).F(target.y).F(targetZ).Run();
        sa::ScriptCmd(sa::op::SET_CAR_DRIVING_STYLE).I(vehicleHandle)
            .I(hurry ? config.hurryDrivingStyle : config.normalDrivingStyle).Run();
        sa::ScriptCmd(sa::op::SET_CAR_CRUISE_SPEED).I(vehicleHandle)
            .F(hurry ? config.hurryCruiseSpeed : config.normalCruiseSpeed).Run();
    }
    return result;
}

void ReleaseDriverToTraffic(sa::CVehicle* vehicle, int vehicleHandle, sa::CPed* playerPed,
                            const drive::Api* driveApi) {
    if (driveApi && driveApi->clearControlOverride)
        driveApi->clearControlOverride(vehicleHandle);
    if (vehicleHandle < 0 || !vehicle || !sa::IsVehicleValid(vehicle)) return;
    if (vehicle->Driver() && vehicle->Driver() != playerPed) {
        sa::ScriptCmd(sa::op::CAR_WANDER_RANDOMLY).I(vehicleHandle).Run();
        sa::ScriptCmd(sa::op::SET_CAR_CRUISE_SPEED).I(vehicleHandle).F(14.f).Run();
        sa::ScriptCmd(sa::op::SET_CAR_DRIVING_STYLE).I(vehicleHandle).I(0).Run();
    }
}

}  // namespace askride
