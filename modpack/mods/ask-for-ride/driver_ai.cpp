#include "driver_ai.h"

#include <algorithm>
#include <cmath>

#include "game_sa.h"
#include "../../../src/client/shared/api/VehicleDriveApi.h"

namespace askride {

namespace {

constexpr float kPi = 3.14159265358979323846f;

float Dist2D(RoadPoint a, RoadPoint b) { return std::hypot(b.x - a.x, b.y - a.y); }

float Clamp(float v, float lo, float hi) { return std::max(lo, std::min(hi, v)); }

// 3-point Menger curvature: 2 * |cross(p1-p0, p2-p1)| / (|p1-p0| * |p2-p1| * |p2-p0|).
float MengerCurvature(RoadPoint p0, RoadPoint p1, RoadPoint p2) {
    float ax = p1.x - p0.x, ay = p1.y - p0.y;
    float bx = p2.x - p1.x, by = p2.y - p1.y;
    float cx = p2.x - p0.x, cy = p2.y - p0.y;
    float la = std::hypot(ax, ay);
    float lb = std::hypot(bx, by);
    float lc = std::hypot(cx, cy);
    float denom = la * lb * lc;
    if (denom < 1e-3f) return 0.0f;
    float area2 = std::fabs(ax * by - ay * bx);
    return 2.0f * area2 / denom;
}

// Builds a lane-offset polyline using each node's GTA SA lane geometry (from CCarPathLink::OneWayLaneOffset)
// scaled by baseLaneOffset/2.0 plus any dynamic overtaking shift. Tapers base offset smoothly near the destination.
std::vector<RoadPoint> BuildLaneOffsetPath(const std::vector<RoadPoint>& raw, float baseLaneOffset,
                                           float dynamicShift = 0.0f) {
    if (raw.size() < 2) return raw;
    const bool useBase = std::fabs(baseLaneOffset) >= 0.05f;
    if (!useBase && std::fabs(dynamicShift) < 0.05f) return raw;

    std::vector<float> remDist(raw.size(), 0.0f);
    for (size_t i = raw.size() - 1; i-- > 0;) {
        remDist[i] = remDist[i + 1] + Dist2D(raw[i], raw[i + 1]);
    }

    const float baseScale = baseLaneOffset * 0.5f;
    std::vector<RoadPoint> out(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        RoadPoint t{};
        if (i + 1 < raw.size()) {
            float dx = raw[i + 1].x - raw[i].x;
            float dy = raw[i + 1].y - raw[i].y;
            float l = std::hypot(dx, dy);
            if (l > 1e-4f) {
                t.x += dx / l;
                t.y += dy / l;
            }
        }
        if (i > 0) {
            float dx = raw[i].x - raw[i - 1].x;
            float dy = raw[i].y - raw[i - 1].y;
            float l = std::hypot(dx, dy);
            if (l > 1e-4f) {
                t.x += dx / l;
                t.y += dy / l;
            }
        }
        float tl = std::hypot(t.x, t.y);
        if (tl < 1e-4f) {
            out[i] = raw[i];
            continue;
        }
        t.x /= tl;
        t.y /= tl;
        // Right normal of forward tangent (tx, ty) in GTA XY (+Y north, +X east) is (ty, -tx).
        float rx = t.y;
        float ry = -t.x;
        // Taper offset smoothly to 0 over the final 35 m so the driver pulls cleanly toward the marker.
        float taper = Clamp(remDist[i] / 35.0f, 0.0f, 1.0f);
        float base = useBase ? (raw[i].laneOffset * baseScale) : 0.0f;
        float total = Clamp(base + dynamicShift, -4.8f, 6.8f) * taper;
        out[i] = raw[i];
        out[i].x = raw[i].x + rx * total;
        out[i].y = raw[i].y + ry * total;
    }
    return out;
}

// Static world lidar only (buildings, objects, dummies — NOT vehicles, which are handled by
// SampleDynamicObstacles with proper lateral lane-shift overtaking so we steer around traffic instead of braking).
float RayDistToWorld(const sa::CVector& origin, const sa::CVector& dir, float range, float vehicleZ,
                     sa::CVehicle* selfVeh) {
    sa::CVector to = origin + dir * range;
    sa::CColPoint cp{};
    sa::CEntity* hit = nullptr;
    if (sa::ProcessLineOfSight(origin, to, cp, hit, true, false, false, true, true,
                               static_cast<sa::CEntity*>(selfVeh))) {
        if (hit && hit == static_cast<sa::CEntity*>(selfVeh)) return range;
        if (IsDrivableGroundHit(cp.normal.z, cp.point.z, vehicleZ, false)) return range;
        float d = (cp.point - origin).Length();
        return Clamp(d, 0.0f, range);
    }
    return range;
}

VehiclePose SampleVehiclePose(sa::CVehicle* veh) {
    VehiclePose p{};
    sa::CVector pos = veh->GetPosition();
    sa::CVector fwd = veh->GetForward();
    sa::CVector right = veh->GetRight();
    sa::CVector up = veh->GetUp();
    sa::CVector vel = veh->MoveSpeed() * 50.0f;  // GTA units/50Hz tick -> m/s

    float fl = std::hypot(fwd.x, fwd.y);
    float rl = std::hypot(right.x, right.y);
    p.x = pos.x;
    p.y = pos.y;
    p.z = pos.z;
    p.fwdX = fl > 1e-4f ? fwd.x / fl : 0.0f;
    p.fwdY = fl > 1e-4f ? fwd.y / fl : 1.0f;
    p.fwdZ = Clamp(fwd.z, -0.38f, 0.38f);
    p.rightX = rl > 1e-4f ? right.x / rl : p.fwdY;
    p.rightY = rl > 1e-4f ? right.y / rl : -p.fwdX;
    p.upZ = up.z;
    p.vx = vel.x;
    p.vy = vel.y;
    p.forwardSpeedMps = vel.x * p.fwdX + vel.y * p.fwdY;
    p.maxSteerRad = veh->SteeringLockRad();
    p.isBike = veh->IsBike();
    p.wheelbase = p.isBike ? 1.45f : 2.65f;
    p.halfWidth = p.isBike ? 0.55f : 1.15f;
    p.halfLength = p.isBike ? 1.25f : 2.45f;
    return p;
}

WhiskerReadings SampleWorldWhiskers(sa::CVehicle* veh, const VehiclePose& pose) {
    WhiskerReadings w{};
    float spd = std::max(0.0f, pose.forwardSpeedMps);
    w.frontRange = Clamp(9.5f + spd * 0.90f, 9.5f, 26.0f);
    w.rearRange = 6.5f;

    auto makeDir = [&](float degRightOfFwd, float slopeZ) -> sa::CVector {
        float rad = degRightOfFwd * (kPi / 180.0f);
        float c = std::cos(rad);
        float s = std::sin(rad);
        float dx = pose.fwdX * c + pose.rightX * s;
        float dy = pose.fwdY * c + pose.rightY * s;
        float dz = slopeZ;
        float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        return len > 1e-4f ? sa::CVector{dx / len, dy / len, dz / len} : sa::CVector{dx, dy, 0.0f};
    };

    // Start rays at bumper height following road pitch; pIgnoreEntity guarantees selfVeh is skipped.
    float bumperZ = pose.z + 0.72f;
    sa::CVector frontBase{pose.x + pose.fwdX * (pose.halfLength + 0.25f),
                          pose.y + pose.fwdY * (pose.halfLength + 0.25f),
                          bumperZ + pose.fwdZ * pose.halfLength};
    sa::CVector rearBase{pose.x - pose.fwdX * (pose.halfLength + 0.25f),
                         pose.y - pose.fwdY * (pose.halfLength + 0.25f),
                         bumperZ - pose.fwdZ * pose.halfLength};

    float innerRange = w.frontRange * 0.85f;
    float outerRange = w.frontRange * 0.55f;

    w.frontCenterDist = RayDistToWorld(frontBase, makeDir(0.0f, pose.fwdZ), w.frontRange, pose.z, veh);
    w.frontLeftInnerDist = RayDistToWorld(frontBase, makeDir(-15.0f, pose.fwdZ), innerRange, pose.z, veh);
    w.frontRightInnerDist = RayDistToWorld(frontBase, makeDir(+15.0f, pose.fwdZ), innerRange, pose.z, veh);
    w.frontLeftOuterDist = RayDistToWorld(frontBase, makeDir(-38.0f, pose.fwdZ * 0.7f), outerRange, pose.z, veh);
    w.frontRightOuterDist = RayDistToWorld(frontBase, makeDir(+38.0f, pose.fwdZ * 0.7f), outerRange, pose.z, veh);

    w.rearLeftDist = RayDistToWorld(rearBase, makeDir(-162.0f, -pose.fwdZ), w.rearRange, pose.z, veh);
    w.rearRightDist = RayDistToWorld(rearBase, makeDir(+162.0f, -pose.fwdZ), w.rearRange, pose.z, veh);
    return w;
}

void SampleDynamicObstacles(sa::CVehicle* selfVeh, sa::CPed* driver, sa::CPed* playerPed, const VehiclePose& pose,
                            std::vector<DynamicObstacle>& out) {
    out.clear();
    // Wide 65 m vehicle scan so fast oncoming traffic closing at 35-50 m/s is detected ~1.5-2 s early.
    constexpr float kScanRadius = 65.0f;
    constexpr float kScanR2 = kScanRadius * kScanRadius;

    // 1. Scan nearby vehicles (including police cars with extra priority).
    if (sa::CPoolHeader* vpool = sa::VehiclePool()) {
        for (int i = 0; i < vpool->size; ++i) {
            if (vpool->byteMap[i] < 0) continue;
            auto* v = reinterpret_cast<sa::CVehicle*>(vpool->objects + static_cast<uintptr_t>(i) * sa::addr::VehiclePoolElemSize);
            if (!v || v == selfVeh) continue;
            sa::CVector p = v->GetPosition();
            float dx = p.x - pose.x;
            float dy = p.y - pose.y;
            if (dx * dx + dy * dy > kScanR2 || std::fabs(p.z - pose.z) > 6.0f) continue;

            sa::CVector vel = v->MoveSpeed() * 50.0f;
            DynamicObstacle obs{};
            obs.kind = v->IsPoliceVehicle() ? ObstacleKind::Police : ObstacleKind::Vehicle;
            auto heading = v->GetForward();
            obs.dirX = heading.x;
            obs.dirY = heading.y;
            obs.z = p.z;
            obs.x = p.x;
            obs.y = p.y;
            obs.vx = vel.x;
            obs.vy = vel.y;
            obs.radius = v->IsBike() ? 0.55f : 1.05f;  // realistic lateral half-width
            out.push_back(obs);
        }
    }

    // 2. Scan nearby on-foot pedestrians (and on-foot cops).
    if (sa::CPoolHeader* ppool = sa::PedPool()) {
        for (int i = 0; i < ppool->size; ++i) {
            if (ppool->byteMap[i] < 0) continue;
            auto* ped = reinterpret_cast<sa::CPed*>(ppool->objects + static_cast<uintptr_t>(i) * sa::addr::PedPoolElemSize);
            if (!ped || ped == driver || ped == playerPed || !ped->IsAlive() || ped->InVehicle()) continue;
            sa::CVector p = ped->GetPosition();
            float dx = p.x - pose.x;
            float dy = p.y - pose.y;
            if (dx * dx + dy * dy > kScanR2 || std::fabs(p.z - pose.z) > 4.5f) continue;

            sa::CVector vel = ped->MoveSpeed() * 50.0f;
            DynamicObstacle obs{};
            // An officer on foot still has a pedestrian footprint and crossing speed.
            obs.kind = ObstacleKind::Pedestrian;
            obs.z = p.z;
            obs.x = p.x;
            obs.y = p.y;
            obs.vx = vel.x;
            obs.vy = vel.y;
            obs.radius = 0.75f;
            out.push_back(obs);
        }
    }
}

drive::RoadMatch MatchRoute(const VehiclePose& pose, const std::vector<RoadPoint>& path, size_t hint) {
    RoadPoint p{pose.x, pose.y, pose.z};
    auto match = drive::MatchRoad(p, path, hint > 3 ? hint - 3 : 0, hint + 14);
    if (match.distance > 22.f) match = drive::MatchRoad(p, path, 0, path.size());
    return match;
}

void CommitRoute(DriverAiState& state, std::vector<RoadPoint>&& route, const DriveTarget& target, float reach,
                 uint32_t nowMs) {
    if (reach >= 1.f && route.size() >= 2 && Dist2D(route.back(), {target.x, target.y}) > 3.0f &&
        Dist2D(route.back(), {target.x, target.y}) < 95.0f) {
        route.push_back({target.x, target.y, route.back().z});
    }
    state.cachedRoute = std::move(route);
    state.traffic = {};
    state.lastClosestSeg = 0;
    state.routeLocked = true;
    state.lockedRouteTarget = {target.x, target.y};
    state.lockedRouteReach = reach;
    state.routeLockedMs = nowMs;
    state.offRouteSinceMs = 0;
    ResetLivePlanner(state.planner);
}

void RefreshRouteFromGps(const VehiclePose& pose, const DriveTarget& target, DriverAiState& state,
                         const drive::Api* driveApi, uint32_t nowMs, bool forceRefresh, bool& outUsedGps) {
    outUsedGps = false;
    if (!target.valid) {
        state.cachedRoute.clear();
        state.routeLocked = false;
        return;
    }

    // Track continuous off-route duration so brief lane shifts never trigger route thrashing,
    // while genuine off-course detours replan quickly (~0.5 s).
    if (state.routeLocked && state.cachedRoute.size() >= 2) {
        float cte = MatchRoute(pose, state.cachedRoute, state.lastClosestSeg).distance;
        if (cte > 22.0f) {
            if (state.offRouteSinceMs == 0) state.offRouteSinceMs = nowMs;
        } else {
            state.offRouteSinceMs = 0;
        }
    }

    constexpr uint32_t kMaxPoints = 512;
    RoadPoint pts[kMaxPoints];
    std::vector<RoadPoint> candidate;
    float candidateReach = -1.0f;

    // 1. Prefer live GPS waypoint route when available for the same target.
    if (driveApi && driveApi->copyWaypointRoute) {
        drive::RouteMeta meta{};
        uint32_t n = driveApi->copyWaypointRoute(pts, kMaxPoints, &meta);
        if (n >= 2 && meta.active && std::hypot(meta.targetX - target.x, meta.targetY - target.y) < 35.0f) {
            candidate.assign(pts, pts + n);
            candidateReach = meta.reach;
        }
    }

    // 2. If we don't have a locked route yet (or need replanning / frontier extension) and radar GPS
    //    didn't supply a candidate, call on-demand A* road planner from feat/waypoint-gps-fixes.
    bool needFallbackPlan = candidate.size() < 2 &&
                             (forceRefresh || !state.routeLocked || state.cachedRoute.size() < 2 || state.lockedRouteReach < 1.f ||
                             (state.offRouteSinceMs != 0 && nowMs >= state.offRouteSinceMs &&
                              (nowMs - state.offRouteSinceMs) >= 500));
    if (needFallbackPlan && driveApi && driveApi->planRoadRoute &&
        (forceRefresh || nowMs < state.lastRoutePlanMs || (nowMs - state.lastRoutePlanMs) >= 1000)) {
        state.lastRoutePlanMs = nowMs;
        float reach = -1.0f;
        uint32_t n = driveApi->planRoadRoute(pose.x, pose.y, pose.z, target.x, target.y, pts, kMaxPoints, &reach);
        if (n >= 2) {
            candidate.assign(pts, pts + n);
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
        // Ultimate fallback if no road graph is loaded yet: straight 2-point target (kept unlocked so
        // the first real GPS road route replaces it immediately).
        state.cachedRoute = {{pose.x, pose.y, pose.z}, {target.x, target.y, pose.z}};
    }
}

bool PerformEmergencyReposition(sa::CVehicle* veh, int vehHandle, const VehiclePose& pose,
                                const std::vector<RoadPoint>& route, size_t closestSeg, const drive::Api* driveApi) {
    if (!veh || vehHandle < 0) return false;

    float rx = pose.x, ry = pose.y, rz = pose.z;
    float headingRad = std::atan2(-pose.fwdX, pose.fwdY);
    bool haveSpot = false;

    // 1. Prefer a forward point on the active GPS road route (~8-20 m ahead) if available.
    if (route.size() >= 2) {
        size_t idx = std::min(closestSeg + 1, route.size() - 1);
        for (size_t i = idx; i < route.size(); ++i) {
            float d = std::hypot(route[i].x - pose.x, route[i].y - pose.y);
            if (d >= 4.0f && d <= 45.0f) {
                rx = route[i].x;
                ry = route[i].y;
                rz = route[i].z;
                if (i + 1 < route.size()) {
                    headingRad = std::atan2(-(route[i + 1].x - route[i].x), route[i + 1].y - route[i].y);
                } else if (i > 0) {
                    headingRad = std::atan2(-(route[i].x - route[i - 1].x), route[i].y - route[i - 1].y);
                }
                haveSpot = true;
                break;
            }
        }
    }

    // 2. Otherwise query the nearest valid drivable road node from GpsLogic.
    if (!haveSpot && driveApi && driveApi->nearestRoadPoint) {
        float nx = 0.0f, ny = 0.0f, nz = 0.0f, nh = 0.0f;
        if (driveApi->nearestRoadPoint(pose.x, pose.y, pose.z, &nx, &ny, &nz, &nh)) {
            rx = nx;
            ry = ny;
            rz = nz;
            headingRad = nh;
            haveSpot = true;
        }
    }

    if (!haveSpot) return false;

    bool foundGround = false;
    float gz = sa::FindGroundZFor3DCoord(rx, ry, rz + 2.0f, foundGround);
    float finalZ = foundGround ? (gz + 0.65f) : (rz + 0.65f);

    veh->MoveSpeed() = {0.0f, 0.0f, 0.0f};
    veh->TurnSpeed() = {0.0f, 0.0f, 0.0f};
    sa::ScriptCmd(sa::op::SET_CAR_COORDINATES).I(vehHandle).F(rx).F(ry).F(finalZ).Run();
    float headingDeg = headingRad * (180.0f / kPi);
    if (headingDeg < 0.0f) headingDeg += 360.0f;
    sa::ScriptCmd(sa::op::SET_CAR_HEADING).I(vehHandle).F(headingDeg).Run();
    return true;
}

}  // namespace

bool IsDrivableGroundHit(float hitNormalZ, float hitZ, float vehicleZ, bool isVehicleEntity) {
    if (isVehicleEntity) return false;
    // Ignore road slopes/hills/ramps (surface normal pointing largely upward, gentler than ~52 deg).
    if (hitNormalZ > 0.62f) return true;
    // Ignore low curb/pavement grazes below the vehicle's center height.
    if (hitZ < vehicleZ - 0.15f) return true;
    return false;
}

bool ShouldAdoptNewRoute(const VehiclePose& pose, const DriveTarget& target, const DriverAiState& state,
                         const std::vector<RoadPoint>& candidate, float candidateReach, uint32_t nowMs, bool forceRefresh) {
    if (candidate.size() < 2) return false;
    if (forceRefresh || !state.routeLocked || state.cachedRoute.size() < 2) return true;

    // 1. Always adopt when the destination itself moved noticeably.
    if (Dist2D(state.lockedRouteTarget, {target.x, target.y}) > 15.0f) return true;

    auto match = MatchRoute(pose, state.cachedRoute, state.lastClosestSeg);
    float cte = match.distance;
    if (std::fabs(match.point.z - pose.z) > drive::kDeckTolerance &&
        MatchRoute(pose, candidate, 0).distance <= 12.f) return true;

    // 2. Adopt quickly (~0.5 s) when genuinely off-route (> 22 m) so course corrections never lag.
    if (cte > 22.0f && state.offRouteSinceMs != 0 && nowMs >= state.offRouteSinceMs &&
        (nowMs - state.offRouteSinceMs) >= 500) {
        return true;
    }

    // Respect replan cooldown while on-route so 1 Hz GPS tie-breaks never make the driver switch streets mid-block.
    if (nowMs >= state.routeLockedMs && (nowMs - state.routeLockedMs) < 3000) return false;

    // 3. Frontier / endpoint extension: whenever our locked route ends short of the destination (> 25 m),
    //    adopt a forward candidate that reaches closer to the actual waypoint.
    float curEndToTarget = Dist2D(state.cachedRoute.back(), {target.x, target.y});
    float candEndToTarget = Dist2D(candidate.back(), {target.x, target.y});
    bool partialFrontier = (state.lockedRouteReach >= 0.0f && state.lockedRouteReach < 0.95f) || curEndToTarget > 25.0f;
    float rem = Dist2D(match.point, state.cachedRoute[match.segment + 1]);
    for (size_t i = match.segment + 1; i + 1 < state.cachedRoute.size() && rem < 260.f; ++i)
        rem += Dist2D(state.cachedRoute[i], state.cachedRoute[i + 1]);
    if (partialFrontier &&
        (candEndToTarget + 15.0f < curEndToTarget ||
         (rem < 260.0f && candidateReach > state.lockedRouteReach + 0.04f))) {
        // While moving forward, refuse a candidate whose initial direction reverses behind us.
        if (pose.forwardSpeedMps > 3.0f) {
            float dx = candidate[1].x - candidate[0].x;
            float dy = candidate[1].y - candidate[0].y;
            float l = std::hypot(dx, dy);
            if (l > 1e-3f && ((dx * pose.fwdX + dy * pose.fwdY) / l) < -0.35f) return false;
        }
        return true;
    }

    // Otherwise stay committed to the locked route.
    return false;
}

void ResetDriverAiState(DriverAiState& state) {
    state = DriverAiState{};
}

PurePursuitOutput ComputePurePursuit(const VehiclePose& pose, const std::vector<RoadPoint>& rawPath,
                                     const DriverAiSettings& settings, size_t hintSegment,
                                     float dynamicLaneShift) {
    PurePursuitOutput out{};
    if (rawPath.size() < 2) return out;

    auto path = BuildLaneOffsetPath(rawPath, settings.laneOffsetMeters, dynamicLaneShift);

    // 1. Find closest segment (biased near hintSegment to avoid snapping across loops/overpasses).
    auto match = MatchRoute(pose, path, hintSegment);
    size_t bestSeg = match.segment;
    RoadPoint bestProj = match.point;

    out.closestSegment = bestSeg;
    out.crossTrackError = match.distance;

    // 2. Adaptive speed-dependent lookahead distance Ld.
    float speedPos = std::max(0.0f, pose.forwardSpeedMps);
    float ld = Clamp(settings.minLookaheadMeters + settings.lookaheadTimeSec * speedPos, settings.minLookaheadMeters,
                     settings.maxLookaheadMeters);

    // 3. Walk forward along the lane-offset polyline by Ld to locate the Pure Pursuit target.
    float remaining = Dist2D(bestProj, path[bestSeg + 1]);
    for (size_t i = bestSeg + 1; i + 1 < path.size(); ++i) {
        remaining += Dist2D(path[i], path[i + 1]);
    }
    out.remainingPathDist = remaining;

    RoadPoint lookahead = path.back();
    float accum = 0.0f;
    RoadPoint cur = bestProj;
    for (size_t i = bestSeg; i + 1 < path.size(); ++i) {
        RoadPoint next = path[i + 1];
        float segLen = Dist2D(cur, next);
        if (accum + segLen >= ld && segLen > 1e-4f) {
            float frac = (ld - accum) / segLen;
            lookahead = {cur.x + (next.x - cur.x) * frac, cur.y + (next.y - cur.y) * frac, cur.z + (next.z - cur.z) * frac};
            break;
        }
        accum += segLen;
        cur = next;
    }
    out.lookaheadPoint = lookahead;

    // 4. Transform lookahead vector into GTA SA vehicle frame (+fwd = nose, +left = -right).
    float dx = lookahead.x - pose.x;
    float dy = lookahead.y - pose.y;
    float localFwd = dx * pose.fwdX + dy * pose.fwdY;
    float localLeft = -(dx * pose.rightX + dy * pose.rightY);
    float l2 = dx * dx + dy * dy;

    if (l2 > 0.25f) {
        if (localFwd < 0.25f) {
            // Target is beside or behind the car: command full turn toward the target side.
            float sign = (localLeft >= 0.0f) ? 1.0f : -1.0f;
            out.curvature = sign * 0.35f;
            out.steerAngleRad = sign * pose.maxSteerRad;
        } else {
            out.curvature = (2.0f * localLeft) / std::max(l2, 1.0f);
            float rawSteer = std::atan(pose.wheelbase * out.curvature);
            out.steerAngleRad = Clamp(rawSteer, -pose.maxSteerRad, pose.maxSteerRad);
        }
    }

    // 5. Scan upcoming road curvature over the braking lookahead window for proactive corner slowdown.
    float curveScanDist = Clamp(26.0f + speedPos * 2.5f, 26.0f, 82.0f);
    float walked = Dist2D(bestProj, path[bestSeg + 1]);
    float maxK = std::fabs(out.curvature) * 0.75f;
    for (size_t i = bestSeg + 1; i + 1 < path.size() && walked <= curveScanDist; ++i) {
        RoadPoint p0 = (i == bestSeg + 1) ? bestProj : path[i - 1];
        RoadPoint p1 = path[i];
        RoadPoint p2 = path[i + 1];
        float k = MengerCurvature(p0, p1, p2);
        // Slightly discount very distant corners so we brake smoothly as we approach rather than prematurely.
        float distWeight = 1.0f - 0.35f * Clamp(walked / curveScanDist, 0.0f, 1.0f);
        maxK = std::max(maxK, k * distWeight);
        walked += Dist2D(p1, p2);
    }
    out.maxAheadCurvature = maxK;

    return out;
}

ObstacleAssessment EvaluateObstacles(const VehiclePose& pose, const WhiskerReadings& whiskers,
                                     const std::vector<DynamicObstacle>& dynamics, const DriverAiSettings& settings,
                                     DriveMode mode) {
    ObstacleAssessment out{};
    const float vFwd = std::max(0.0f, pose.forwardSpeedMps);
    const bool hurry = (mode == DriveMode::DrivingHurry);

    auto lowerCap = [&](float cap, ObstacleKind kind) {
        if (cap < out.speedCapMps) {
            out.speedCapMps = std::max(0.0f, cap);
            out.primaryThreat = kind;
        }
    };

    // 1. Static world lidar whiskers (buildings, walls, poles, trees, barriers).
    if (whiskers.frontCenterDist < 3.4f) {
        out.hardStop = true;
        lowerCap(0.0f, ObstacleKind::StaticWall);
    } else if (whiskers.frontCenterDist < whiskers.frontRange - 0.25f) {
        float stopDist = std::max(0.0f, whiskers.frontCenterDist - 3.2f);
        lowerCap(std::sqrt(2.0f * settings.emergencyDecel * stopDist), ObstacleKind::StaticWall);
    }

    float minInner = std::min(whiskers.frontLeftInnerDist, whiskers.frontRightInnerDist);
    if (minInner < 2.8f) {
        out.hardStop = true;
        lowerCap(0.0f, ObstacleKind::StaticWall);
    } else if (minInner < whiskers.frontRange * 0.72f) {
        float stopDist = std::max(0.0f, minInner - 2.6f);
        lowerCap(std::sqrt(2.0f * settings.comfortDecel * stopDist) + 2.5f, ObstacleKind::StaticWall);
    }

    // Asymmetric static wall repulsion: push away from closer curbs/buildings.
    float leftSpace = std::min(whiskers.frontLeftInnerDist, whiskers.frontLeftOuterDist * 1.25f);
    float rightSpace = std::min(whiskers.frontRightInnerDist, whiskers.frontRightOuterDist * 1.25f);
    float sideDiff = leftSpace - rightSpace;  // > 0 means more space on LEFT -> bias LEFT (+)
    if (std::min(leftSpace, rightSpace) < 6.8f && std::fabs(sideDiff) > 0.7f) {
        float urgency = Clamp((6.8f - std::min(leftSpace, rightSpace)) / 5.5f, 0.0f, 1.0f);
        out.steerBiasRad += Clamp(sideDiff * 0.08f, -0.45f, 0.45f) * urgency;
    }

    // Helper: check whether shifting laterally by `shiftLeft` (+ left, - right) is clear of walls & other entities.
    auto isPassCorridorClear = [&](float shiftLeft, const DynamicObstacle* ignoreObs) -> bool {
        if (shiftLeft > 0.0f && (whiskers.frontLeftOuterDist < 3.8f || whiskers.frontLeftInnerDist < 5.5f)) {
            return false;
        }
        if (shiftLeft < 0.0f && (whiskers.frontRightOuterDist < 3.8f || whiskers.frontRightInnerDist < 5.5f)) {
            return false;
        }
        for (const DynamicObstacle& other : dynamics) {
            if (&other == ignoreObs) continue;
            float dx = other.x - pose.x;
            float dy = other.y - pose.y;
            float lf = dx * pose.fwdX + dy * pose.fwdY;
            float ll = -(dx * pose.rightX + dy * pose.rightY);
            float otherFwdSpd = other.vx * pose.fwdX + other.vy * pose.fwdY;
            float relativeSpeed = otherFwdSpd - vFwd;
            float margin = pose.halfWidth + other.radius + (other.kind == ObstacleKind::Pedestrian ? 1.35f : .45f);

            // Fast oncoming cars in the target passing lane: check out to 58 m using closing TTC (2.6 s).
            if (other.kind != ObstacleKind::Pedestrian && otherFwdSpd < -1.0f && lf > -4.0f && lf <= 58.0f) {
                float ttc = lf / std::max(1.0f, std::max(6.0f, vFwd) - otherFwdSpd);
                if (ttc < 2.6f && std::fabs(ll - shiftLeft) < margin + 0.35f) {
                    return false;
                }
            }

            float ahead = lf + relativeSpeed * .8f;
            if (std::max(lf, ahead) < -5.f || std::min(lf, ahead) > 30.f) continue;
            // Check the destination lane over the whole pass, including cars
            // closing from behind. Other cars queued in the original lane
            // only block the initial diagonal, not the clear lane alongside.
            float lateral = ll - (other.vx * pose.rightX + other.vy * pose.rightY) * .8f;
            if (std::min(ll, lateral) < shiftLeft + margin && std::max(ll, lateral) > shiftLeft - margin)
                return false;
            if (lf > 0 && lf < 10.f && ll > std::min(0.f, shiftLeft) - margin &&
                ll < std::max(0.f, shiftLeft) + margin) return false;
        }
        return true;
    };

    // 2. Dynamic entities (pedestrians, police, vehicles): prefer smooth overtaking around vehicles
    //    when an adjacent lane is clear, while still hard-stopping strictly for pedestrians.
    float bestShiftPriority = 0.0f;

    for (const DynamicObstacle& obs : dynamics) {
        float obsHalfLen = (obs.kind == ObstacleKind::Pedestrian) ? obs.radius : std::max(2.2f, obs.radius * 2.0f);
        float obsHalfW = obs.radius;

        // Track vehicles currently alongside us so we finish clearing them before drifting back into lane.
        if (obs.kind != ObstacleKind::Pedestrian) {
            float dx0 = obs.x - pose.x;
            float dy0 = obs.y - pose.y;
            float lf0 = dx0 * pose.fwdX + dy0 * pose.fwdY;
            float ll0 = -(dx0 * pose.rightX + dy0 * pose.rightY);
            // Hold through the gaps in a queue. Only start merging after the
            // rear bumper is past the last car, even at low speed.
            if (lf0 >= -(pose.halfLength + obsHalfLen + .5f) && lf0 <= 12.f &&
                std::fabs(ll0) < (pose.halfWidth + obsHalfW + 2.2f)) {
                if (ll0 > 0.2f) out.sideOccupiedLeft = true;
                else if (ll0 < -0.2f) out.sideOccupiedRight = true;
            }
        }

        // Pedestrians: actively try to swerve/lane-shift around them without hitting them;
        // if boxed in and unable to avoid, steer away evasively instead of stopping dead in front of them.
        if (obs.kind == ObstacleKind::Pedestrian) {
            float dx0 = obs.x - pose.x;
            float dy0 = obs.y - pose.y;
            float localFwd0 = dx0 * pose.fwdX + dy0 * pose.fwdY;
            float localLeft0 = -(dx0 * pose.rightX + dy0 * pose.rightY);
            float clearanceFwd0 = localFwd0 - pose.halfLength - obsHalfLen;
            float pedMargin = hurry ? 0.45f : 0.75f;
            float pedCorridorW = pose.halfWidth + obsHalfW + pedMargin;
            if (localFwd0 >= pose.halfLength * 0.6f && std::fabs(localLeft0) <= pedCorridorW &&
                clearanceFwd0 > -0.5f && clearanceFwd0 < 25.0f) {
                float passLeft = Clamp(std::max(2.7f, localLeft0 + pose.halfWidth + obsHalfW + 0.85f), 2.7f, 4.3f);
                float passRight = Clamp(std::max(2.5f, -localLeft0 + pose.halfWidth + obsHalfW + 0.80f), 2.5f, 4.0f);
                bool leftClear = isPassCorridorClear(+passLeft, &obs);
                bool rightClear = isPassCorridorClear(-passRight, &obs);

                bool canSwerve = false;
                float chosenShift = 0.0f;
                if (localLeft0 >= 0.0f) {
                    if (rightClear) {
                        canSwerve = true;
                        chosenShift = +passRight;
                    } else if (leftClear) {
                        canSwerve = true;
                        chosenShift = -passLeft;
                    }
                } else {
                    if (leftClear) {
                        canSwerve = true;
                        chosenShift = -passLeft;
                    } else if (rightClear) {
                        canSwerve = true;
                        chosenShift = +passRight;
                    }
                }

                if (canSwerve) {
                    float prio = (28.0f - std::max(0.0f, clearanceFwd0)) * 1.4f;
                    if (prio > bestShiftPriority) {
                        bestShiftPriority = prio;
                        out.desiredLaneShift = chosenShift;
                    }
                    float swerveSpeed = hurry ? 20.0f : 11.5f;
                    if (clearanceFwd0 < 5.5f && std::fabs(localLeft0) < (pose.halfWidth + obsHalfW)) {
                        swerveSpeed = hurry ? 14.0f : 7.5f;
                    }
                    lowerCap(swerveSpeed, ObstacleKind::Pedestrian);
                } else {
                    // Cannot cleanly lane-shift around them: still steer away to try to miss,
                    // but do NOT stop dead in front of them!
                    float awaySign = (localLeft0 >= 0.0f) ? -1.0f : 1.0f;
                    out.steerBiasRad += awaySign * (hurry ? 0.35f : 0.44f);
                    lowerCap(hurry ? 15.0f : 6.5f, ObstacleKind::Pedestrian);
                }
            }
            continue;
        }

        // First evaluate whether a vehicle ahead can be cleanly overtaken using a lane shift.
        bool overtakingThisVehicle = false;
        {
            float dx0 = obs.x - pose.x;
            float dy0 = obs.y - pose.y;
            float localFwd0 = dx0 * pose.fwdX + dy0 * pose.fwdY;
            float localLeft0 = -(dx0 * pose.rightX + dy0 * pose.rightY);
            float clearanceFwd0 = localFwd0 - pose.halfLength - obsHalfLen;
            float obsFwdSpeed0 = obs.vx * pose.fwdX + obs.vy * pose.fwdY;
            float lateralMargin0 = (obs.kind == ObstacleKind::Police) ? (hurry ? 0.45f : 0.65f) : (hurry ? 0.25f : 0.35f);
            float corridorHalfW0 = pose.halfWidth + obsHalfW + lateralMargin0;
            bool slowerAhead = (obsFwdSpeed0 < std::max(hurry ? 8.0f : 4.5f, vFwd - 1.5f));
            float minPassFwd = hurry ? 1.4f : 1.8f;
            float maxPassFwd = hurry ? 34.0f : 27.0f;

            bool oncomingHeadOn = (obsFwdSpeed0 < -1.0f);
            if (localFwd0 >= 0.2f && std::fabs(localLeft0) <= corridorHalfW0 && oncomingHeadOn &&
                clearanceFwd0 > 0.0f && clearanceFwd0 < 52.0f) {
                out.oncomingThreat = true;
            }

            if (localFwd0 >= 0.2f && std::fabs(localLeft0) <= corridorHalfW0 && slowerAhead &&
                clearanceFwd0 > minPassFwd && clearanceFwd0 < maxPassFwd) {
                float passLeftAmount = Clamp(std::max(3.2f, localLeft0 + pose.halfWidth + obsHalfW + 0.85f), 3.2f, 4.5f);
                float passRightAmount = Clamp(std::max(2.9f, -localLeft0 + pose.halfWidth + obsHalfW + 0.80f), 2.9f, 4.2f);
                bool leftClear = isPassCorridorClear(+passLeftAmount, &obs);
                bool rightClear = isPassCorridorClear(-passRightAmount, &obs);

                float chosenShift = 0.0f;  // laneOffset delta: negative = shift LEFT, positive = shift RIGHT
                if (oncomingHeadOn) {
                    // Never swerve further left into oncoming traffic — move right back into our own lane!
                    if (rightClear) {
                        overtakingThisVehicle = true;
                        chosenShift = +passRightAmount;
                    }
                } else if (localLeft0 >= 1.0f && rightClear) {
                    overtakingThisVehicle = true;
                    chosenShift = +passRightAmount;
                } else if (leftClear) {
                    overtakingThisVehicle = true;
                    chosenShift = -passLeftAmount;
                } else if (rightClear) {
                    overtakingThisVehicle = true;
                    chosenShift = +passRightAmount;
                }

                if (overtakingThisVehicle) {
                    float prio = (36.0f - clearanceFwd0) * ((obs.kind == ObstacleKind::Police) ? 1.2f : 1.0f);
                    if (prio > bestShiftPriority) {
                        bestShiftPriority = prio;
                        out.desiredLaneShift = chosenShift;
                    }
                    // Keep rolling smoothly around the obstacle instead of braking to a stop.
                    float passSpeed = hurry ? ((obs.kind == ObstacleKind::Police) ? 18.0f : 24.0f)
                                            : ((obs.kind == ObstacleKind::Police) ? 12.0f : 14.5f);
                    if (clearanceFwd0 < 4.8f && std::fabs(localLeft0) < (pose.halfWidth + obsHalfW) * 0.8f) {
                        float closeFloor = hurry ? 10.0f : 6.0f;
                        passSpeed = std::min(passSpeed, std::max(closeFloor, std::sqrt(2.0f * settings.comfortDecel * clearanceFwd0)));
                    }
                    lowerCap(std::max(passSpeed, obsFwdSpeed0 + (hurry ? 7.5f : 4.5f)), obs.kind);
                }
            }
        }
        if (overtakingThisVehicle) continue;

        for (int sample = 0; sample < 2; ++sample) {
            float dt = (sample == 0) ? 0.0f : 0.55f;
            float ox = obs.x + obs.vx * dt;
            float oy = obs.y + obs.vy * dt;
            float dx = ox - pose.x;
            float dy = oy - pose.y;
            float localFwd = dx * pose.fwdX + dy * pose.fwdY;
            float localLeft = -(dx * pose.rightX + dy * pose.rightY);

            if (localFwd < 0.2f) continue;

            float clearanceFwd = localFwd - pose.halfLength - obsHalfLen;
            float obsFwdSpeed = obs.vx * pose.fwdX + obs.vy * pose.fwdY;
            float obsSpeedMag = std::hypot(obs.vx, obs.vy);

            // Realistic lane-width corridors so adjacent-lane traffic never causes phantom braking.
            float lateralMargin = hurry ? 0.25f : 0.35f;
            float followGap = hurry ? (2.4f + vFwd * 0.25f) : (3.6f + vFwd * 0.38f);
            float stopGap = hurry ? 1.6f : 2.0f;

            if (obs.kind == ObstacleKind::Police) {
                lateralMargin = hurry ? 0.45f : 0.65f;
                followGap = hurry ? (3.5f + vFwd * 0.35f) : (5.0f + vFwd * 0.50f);
                stopGap = hurry ? 2.2f : 2.8f;
            }

            float corridorHalfW = pose.halfWidth + obsHalfW + lateralMargin;
            if (std::fabs(localLeft) > corridorHalfW) continue;
            if (clearanceFwd > 28.0f) continue;

            // Vehicles & Police: never hard-stop for a car sitting beside our doors/fenders in an adjacent lane.
            if (localFwd < pose.halfLength + 0.5f) continue;

            // If another vehicle is only grazing our lateral margin beside our front corner (outside our actual
            // bumper width, or overlapping side-by-side rather than directly ahead), nudge away instead of stalling.
            float physicalOverlapW = pose.halfWidth + obsHalfW;
            if (obs.kind == ObstacleKind::Vehicle &&
                (std::fabs(localLeft) >= physicalOverlapW - 0.05f ||
                 (clearanceFwd < -0.6f && std::fabs(localLeft) > 1.55f))) {
                if (clearanceFwd < 4.5f) {
                    float awaySign = (localLeft >= 0.0f) ? -1.0f : 1.0f;  // car on left (+) -> nudge right (-)
                    out.steerBiasRad += awaySign * 0.18f;
                }
                continue;
            }

            // Passing side is blocked (or vehicle is too close / already fast) -> follow cleanly or stop.
            if (clearanceFwd <= stopGap) {
                out.hardStop = true;
                lowerCap(0.0f, obs.kind);
                if (obsSpeedMag > 0.8f) out.yieldingToMover = true;
            } else if (clearanceFwd <= followGap) {
                float decel = hurry ? settings.emergencyDecel : settings.comfortDecel;
                float brakeV = std::sqrt(2.0f * decel * std::max(0.0f, clearanceFwd - stopGap));
                float targetV = std::min(brakeV + std::max(0.0f, obsFwdSpeed), std::max(0.0f, obsFwdSpeed) + (hurry ? 2.2f : 1.2f));
                lowerCap(targetV, obs.kind);
                if (obsFwdSpeed > 1.2f) out.yieldingToMover = true;
            } else {
                float closing = vFwd - std::max(0.0f, obsFwdSpeed);
                if (closing > 0.8f) {
                    float decel = hurry ? settings.emergencyDecel : settings.comfortDecel;
                    float safeApproach = std::sqrt(std::max(0.0f, obsFwdSpeed * obsFwdSpeed +
                                                                      2.0f * decel * (clearanceFwd - followGap)));
                    lowerCap(safeApproach, obs.kind);
                }
            }
        }
    }

    // Never bias static wall steering into an adjacent wall detected by outer whiskers.
    if (out.steerBiasRad > 0.0f && whiskers.frontLeftOuterDist < 3.4f) out.steerBiasRad = 0.0f;
    if (out.steerBiasRad < 0.0f && whiskers.frontRightOuterDist < 3.4f) out.steerBiasRad = 0.0f;
    out.steerBiasRad = Clamp(out.steerBiasRad, -0.55f, 0.55f);

    return out;
}

float ComputeTargetSpeed(DriveMode mode, const PurePursuitOutput& pursuit, const ObstacleAssessment& obs,
                         const DriverAiSettings& settings) {
    if (mode == DriveMode::HoldStopped || mode == DriveMode::PulledOver || obs.hardStop) {
        return 0.0f;
    }

    const bool hurry = (mode == DriveMode::DrivingHurry);
    float target = hurry ? settings.hurryCruiseSpeed : settings.normalCruiseSpeed;

    // 1. Curvature / cornering lateral acceleration cap: v = sqrt(a_lat_max / kappa).
    float maxLat = hurry ? settings.hurryMaxLatAccel : settings.normalMaxLatAccel;
    float effKappa = std::max(pursuit.maxAheadCurvature, std::fabs(pursuit.curvature));
    if (effKappa > 0.004f) {
        float vCorner = std::sqrt(maxLat / effKappa);
        vCorner = std::max(hurry ? 8.5f : 5.5f, vCorner);
        target = std::min(target, vCorner);
    }

    // 2. Smooth arrival braking ramp (later, punchier braking when hurrying).
    float arrivalWindow = hurry ? 38.0f : 55.0f;
    if (pursuit.remainingPathDist < arrivalWindow) {
        float brakeDist = std::max(0.0f, pursuit.remainingPathDist - std::max(4.0f, settings.arrivalRadius * 0.45f));
        float decel = hurry ? settings.emergencyDecel : settings.comfortDecel;
        float vArrive = std::sqrt(2.0f * decel * brakeDist);
        target = std::min(target, std::max(hurry ? 4.5f : 3.5f, vArrive));
    }

    // 3. Obstacle speed cap.
    target = std::min(target, obs.speedCapMps);

    return std::max(0.0f, target);
}

void ComputeLongitudinalControl(float currentSpeedMps, float targetSpeedMps, float steerAbsNorm, bool hardStop,
                                bool holdStopped, float& outGas, float& outBrake, bool& outHandbrake, bool aggressive) {
    outGas = 0.0f;
    outBrake = 0.0f;
    outHandbrake = false;

    if (holdStopped || hardStop || targetSpeedMps <= 0.25f) {
        float absSpd = std::fabs(currentSpeedMps);
        if (absSpd > 1.2f) {
            outBrake = Clamp(0.55f + absSpd * 0.08f, 0.55f, 1.0f);
            outHandbrake = false;
        } else {
            outBrake = 1.0f;
            outHandbrake = true;
        }
        return;
    }

    float err = targetSpeedMps - currentSpeedMps;
    if (err > 0.35f) {
        // Reduce throttle smoothly under heavy steering to avoid RWD fishtailing (less attenuation when hurrying).
        float turnAtten = 1.0f - (aggressive ? 0.22f : 0.42f) * Clamp(steerAbsNorm, 0.0f, 1.0f);
        float rawGas = aggressive ? Clamp(0.45f + err * 0.22f, 0.45f, 1.0f) * turnAtten
                                  : Clamp(0.24f + err * 0.15f, 0.24f, 1.0f) * turnAtten;
        outGas = Clamp(rawGas, aggressive ? 0.35f : 0.18f, 1.0f);
        outBrake = 0.0f;
    } else if (err < -(aggressive ? 2.2f : 1.4f)) {
        outGas = 0.0f;
        outBrake = Clamp((-err - 0.8f) * (aggressive ? 0.22f : 0.18f), 0.0f, 1.0f);
    } else {
        // Gentle cruise feathering inside deadband.
        outGas = (targetSpeedMps > 2.0f) ? (aggressive ? 0.24f : 0.14f) : 0.0f;
        outBrake = 0.0f;
    }
}

ActuatorOutput StepAutonomousDriver(DriveMode mode, const VehiclePose& pose, const std::vector<RoadPoint>& path,
                                    const WhiskerReadings& whiskers, const std::vector<DynamicObstacle>& dynamics,
                                    const DriverAiSettings& settings, DriverAiState& state, uint32_t nowMs) {
    ActuatorOutput out{};
    const bool hurry = (mode == DriveMode::DrivingHurry);

    float dtSec = 0.033f;
    if (state.lastTickMs != 0 && nowMs >= state.lastTickMs) {
        dtSec = Clamp(static_cast<float>(nowMs - state.lastTickMs) / 1000.0f, 0.005f, 0.15f);
    }
    state.lastTickMs = nowMs;

    float steerRate = hurry ? std::max(settings.maxSteerRateRadPerSec, 5.2f) : settings.maxSteerRateRadPerSec;
    auto smoothSteer = [&](float desired) {
        float maxDelta = steerRate * dtSec;
        float clamped = Clamp(desired, -pose.maxSteerRad, pose.maxSteerRad);
        float stepped = Clamp(clamped, state.prevSteerRad - maxDelta, state.prevSteerRad + maxDelta);
        state.prevSteerRad = stepped;
        return stepped;
    };

    // 1. Stopped / pulled-over modes: hold vehicle smoothly with handbrake once stationary.
    if (mode == DriveMode::HoldStopped || mode == DriveMode::PulledOver) {
        state.traffic = {};
        state.recoveryStage = RecoveryStage::Normal;
        state.progressInit = false;
        state.flippedSinceMs = 0;
        state.yieldingSinceMs = 0;
        out.steerAngleRad = smoothSteer(0.0f);
        ComputeLongitudinalControl(pose.forwardSpeedMps, 0.0f, 0.0f, false, true, out.gasPedal, out.brakePedal,
                                   out.handbrake, false);
        out.targetSpeedMps = 0.0f;
        out.stage = RecoveryStage::Normal;
        return out;
    }

    // 2. Evaluate Obstacle Avoidance first so any smooth overtaking lane shift feeds INTO Pure Pursuit
    //    (instead of Pure Pursuit fighting a raw steer bias back into the obstacle).
    ObstacleAssessment obs = EvaluateObstacles(pose, whiskers, dynamics, settings, mode);
    auto& plan = state.traffic;
    if (nowMs >= plan.nextMs || plan.nextMs - nowMs > 120)
        PlanTraffic(pose, BuildLaneOffsetPath(path, settings.laneOffsetMeters, 0.0f), state.lastClosestSeg,
                    dynamics, hurry, nowMs, plan, whiskers, settings.laneOffsetMeters);
    if (plan.evaluated && plan.trace.shift != 0 && !obs.hardStop) {
        obs.desiredLaneShift = plan.trace.shift;
        obs.speedCapMps = std::min(obs.speedCapMps, plan.trace.speedCap);
    } else if (plan.decision != Decision::Cruise) {
        obs.desiredLaneShift = 0;
        obs.speedCapMps = std::min(obs.speedCapMps, plan.trace.speedCap);
    }
    out.primaryThreat = obs.primaryThreat;

    if (obs.oncomingThreat && state.activeLaneShift < -0.2f && obs.desiredLaneShift <= 0.0f) {
        // Oncoming car approaching while we're out in the left lane: abort left-lane hold immediately!
        state.laneShiftHoldUntilMs = nowMs;
    }

    if (std::fabs(obs.desiredLaneShift) > 0.1f) {
        float step = (hurry ? 16.0f : 13.0f) * dtSec;
        state.activeLaneShift = Clamp(obs.desiredLaneShift, state.activeLaneShift - step, state.activeLaneShift + step);
        state.laneShiftHoldUntilMs = nowMs + (hurry ? 700u : 900u);
    } else if (!obs.oncomingThreat &&
               ((state.activeLaneShift < -0.2f && obs.sideOccupiedRight) ||
                (state.activeLaneShift > 0.2f && obs.sideOccupiedLeft))) {
        // Still passing alongside the vehicle: hold our lane shift until cleanly past it.
        // A fixed delay at highway speed wastes most of the next open stretch.
        // Leave another 2 m beyond bumper clearance, capped for slow traffic.
        auto marginMs = static_cast<uint32_t>(2000.f / std::max(6.f, pose.forwardSpeedMps));
        state.laneShiftHoldUntilMs = nowMs + marginMs;
    } else if (nowMs >= state.laneShiftHoldUntilMs) {
        float returnStep = (obs.oncomingThreat ? 14.0f : (hurry ? 6.5f : 3.2f)) * dtSec;
        if (state.activeLaneShift > returnStep) state.activeLaneShift -= returnStep;
        else if (state.activeLaneShift < -returnStep) state.activeLaneShift += returnStep;
        else state.activeLaneShift = 0.0f;
    }

    PurePursuitOutput pp = ComputePurePursuit(pose, path, settings, state.lastClosestSeg, state.activeLaneShift);
    auto& trace = plan.trace;
    trace.laneShift = state.activeLaneShift;
    trace.lookX = pp.lookaheadPoint.x;
    trace.lookY = pp.lookaheadPoint.y;
    trace.rays[0] = whiskers.frontLeftOuterDist;
    trace.rays[1] = whiskers.frontLeftInnerDist;
    trace.rays[2] = whiskers.frontCenterDist;
    trace.rays[3] = whiskers.frontRightInnerDist;
    trace.rays[4] = whiskers.frontRightOuterDist;
    trace.rays[5] = whiskers.rearLeftDist;
    trace.rays[6] = whiskers.rearRightDist;
    state.lastClosestSeg = pp.closestSegment;

    // 3. Flipped-car watchdog -> immediate emergency road reposition after flippedTimeoutSeconds.
    if (pose.upZ < 0.30f) {
        if (state.flippedSinceMs == 0) state.flippedSinceMs = nowMs;
        uint32_t flippedMs = (nowMs >= state.flippedSinceMs) ? (nowMs - state.flippedSinceMs) : 0;
        if (settings.enableEmergencyReposition &&
            flippedMs >= static_cast<uint32_t>(settings.flippedTimeoutSeconds * 1000.0f) &&
            (state.lastRepositionMs == 0 || (nowMs - state.lastRepositionMs) >= 6000)) {
            state.recoveryStage = RecoveryStage::EmergencyReposition;
            state.lastRepositionMs = nowMs;
            state.flippedSinceMs = 0;
            state.progressInit = false;
            state.consecutiveRecoveryCycles = 0;
            out.stage = RecoveryStage::EmergencyReposition;
            out.requestEmergencyReposition = true;
            out.brakePedal = 1.0f;
            out.handbrake = true;
            return out;
        }
    } else {
        state.flippedSinceMs = 0;
    }

    // 4. Reverse-until-clear Stuck Recovery:
    //    drives smoothly backwards (steering the nose toward the road, or straight back once aligned)
    //    until BOTH static walls AND dynamic vehicles ahead are genuinely clear, then hands directly
    //    back to Normal Pure Pursuit (no blind open-loop ForwardSwing into curbs).
    auto isFrontClearToDrive = [&](uint32_t elapsedMs) -> bool {
        float minInner = std::min(whiskers.frontLeftInnerDist, whiskers.frontRightInnerDist);
        if (obs.hardStop || whiskers.frontCenterDist < 7.0f || minInner < 4.8f) return false;
        for (const auto& ob : dynamics) {
            if (ob.kind == ObstacleKind::Pedestrian) continue;
            if (std::fabs(ob.z - pose.z) > drive::kDeckTolerance) continue;
            float dx = ob.x - pose.x, dy = ob.y - pose.y;
            float lf = dx * pose.fwdX + dy * pose.fwdY;
            if (lf <= 0.f) continue;
            float ll = -(dx * pose.rightX + dy * pose.rightY);
            float obHalfLen = std::max(2.2f, ob.radius * 2.0f);
            float clearance = lf - pose.halfLength - obHalfLen;
            if (clearance < 6.0f && std::fabs(ll) < pose.halfWidth + ob.radius + 0.45f) {
                return false;
            }
        }
        // Also ensure our nose is reasonably pointed toward the road (unless we've already backed up 2.2 s).
        if (elapsedMs < 2200 && std::fabs(pp.steerAngleRad) >= pose.maxSteerRad * 0.72f) return false;
        return true;
    };

    auto computeReverseSteer = [&]() -> float {
        // In GTA SA reverse (gas < 0), negative steer (-) swings the nose LEFT (+) and positive (+) swings RIGHT (-).
        if (std::fabs(pp.steerAngleRad) >= 0.22f) {
            return Clamp(-pp.steerAngleRad * 1.15f, -pose.maxSteerRad * 0.62f, pose.maxSteerRad * 0.62f);
        }
        float leftClear = whiskers.frontLeftInnerDist + whiskers.frontLeftOuterDist;
        float rightClear = whiskers.frontRightInnerDist + whiskers.frontRightOuterDist;
        float closerSide = std::min(whiskers.frontLeftInnerDist, whiskers.frontRightInnerDist);
        if (closerSide < 6.0f && std::fabs(leftClear - rightClear) > 2.5f) {
            return (leftClear > rightClear ? -1.0f : 1.0f) * pose.maxSteerRad * 0.50f;
        }
        // Already aligned with the road and open on both sides -> back straight out cleanly!
        return 0.0f;
    };

    auto rearBlocked = [&] {
        if (std::min(whiskers.rearLeftDist, whiskers.rearRightDist) < 2.f) return true;
        // The world rays intentionally exclude cars and pedestrians. Check
        // behind even on the first frame of a reverse, before applying gas.
        for (const auto& ob : dynamics) {
            if (std::fabs(ob.z - pose.z) > drive::kDeckTolerance) continue;
            float dx = ob.x - pose.x, dy = ob.y - pose.y;
            float back = -(dx * pose.fwdX + dy * pose.fwdY);
            if (back < 0.f) continue;
            float side = dx * pose.rightX + dy * pose.rightY;
            float halfLength = ob.kind == ObstacleKind::Pedestrian ? ob.radius : 2.2f;
            float closing = ob.vx * pose.fwdX + ob.vy * pose.fwdY - pose.forwardSpeedMps;
            if (back - .5f * std::max(0.f, closing) < pose.halfLength + halfLength + 1.5f &&
                std::fabs(side) < pose.halfWidth + ob.radius + .5f) return true;
        }
        return false;
    };

    if (state.recoveryStage == RecoveryStage::Reversing) {
        uint32_t elapsed = (nowMs >= state.recoveryStageStartMs) ? (nowMs - state.recoveryStageStartMs) : 0;
        bool doneReversing = (elapsed >= 500 && isFrontClearToDrive(elapsed)) || rearBlocked() || elapsed >= 3400;
        if (doneReversing) {
            state.recoveryStage = RecoveryStage::Normal;
            state.anchorMs = nowMs;
            ++state.consecutiveRecoveryCycles;
        } else {
            out.stage = RecoveryStage::Reversing;
            out.steerAngleRad = smoothSteer(computeReverseSteer());
            out.gasPedal = -0.78f;
            out.brakePedal = 0.0f;
            out.handbrake = false;
            out.targetSpeedMps = -6.0f;
            return out;
        }
    }

    if (state.recoveryStage == RecoveryStage::ForwardSwing) {
        state.recoveryStage = RecoveryStage::Normal;
    }

    // 5. Fast progress watchdog while in Normal driving mode.
    if (settings.stuckTimeoutSeconds > 0.0f) {
        if (!state.progressInit) {
            state.progressInit = true;
            state.anchorX = pose.x;
            state.anchorY = pose.y;
            state.anchorMs = nowMs;
            state.consecutiveRecoveryCycles = 0;
        } else {
            float moved = std::hypot(pose.x - state.anchorX, pose.y - state.anchorY);
            if (moved >= settings.stuckMinProgressMeters) {
                state.anchorX = pose.x;
                state.anchorY = pose.y;
                state.anchorMs = nowMs;
                state.consecutiveRecoveryCycles = 0;
                state.yieldingSinceMs = 0;
            } else {
                // Brief patience when yielding to moving traffic before initiating recovery.
                bool politeYield = false;
                uint32_t yieldLimitMs = hurry ? 500u : 1400u;
                bool waiting = plan.decision == Decision::Queue || plan.decision == Decision::Yield ||
                               (obs.hardStop && (obs.primaryThreat == ObstacleKind::Vehicle ||
                                                 obs.primaryThreat == ObstacleKind::Police));
                if (waiting) yieldLimitMs = hurry ? 6500u : 9500u;
                if (waiting || obs.yieldingToMover) {
                    if (state.yieldingSinceMs == 0) state.yieldingSinceMs = nowMs;
                    if (nowMs >= state.yieldingSinceMs && (nowMs - state.yieldingSinceMs) < yieldLimitMs) {
                        politeYield = true;
                        state.anchorMs = nowMs;
                    }
                } else {
                    state.yieldingSinceMs = 0;
                }

                uint32_t stuckMs = (nowMs >= state.anchorMs) ? (nowMs - state.anchorMs) : 0;
                float effStuckSec = hurry ? std::min(settings.stuckTimeoutSeconds, 1.2f) : settings.stuckTimeoutSeconds;
                uint32_t timeoutMs = static_cast<uint32_t>(effStuckSec * 1000.0f);
                if (!politeYield && stuckMs >= timeoutMs && !rearBlocked()) {
                    if (state.consecutiveRecoveryCycles >= 2 && settings.enableEmergencyReposition &&
                        (state.lastRepositionMs == 0 || (nowMs - state.lastRepositionMs) >= 6000)) {
                        state.recoveryStage = RecoveryStage::EmergencyReposition;
                        state.lastRepositionMs = nowMs;
                        state.progressInit = false;
                        state.consecutiveRecoveryCycles = 0;
                        out.stage = RecoveryStage::EmergencyReposition;
                        out.requestEmergencyReposition = true;
                        out.brakePedal = 1.0f;
                        out.handbrake = true;
                        return out;
                    }

                    // Enter reverse-until-clear recovery: steer nose smoothly toward the road / open side.
                    state.recoveryStage = RecoveryStage::Reversing;
                    state.recoveryStageStartMs = nowMs;
                    out.stage = RecoveryStage::Reversing;
                    out.steerAngleRad = smoothSteer(computeReverseSteer());
                    out.gasPedal = -0.78f;
                    out.brakePedal = 0.0f;
                    out.handbrake = false;
                    out.targetSpeedMps = -6.0f;
                    return out;
                }
            }
        }
    }

    // 6. Normal fused steering (Pure Pursuit + Obstacle Avoidance bias) and Speed Controller.
    float desiredSteer = Clamp(pp.steerAngleRad + obs.steerBiasRad, -pose.maxSteerRad, pose.maxSteerRad);
    // Reduce maximum steering authority smoothly at highway speed to keep the car planted.
    float spdFactor = Clamp(1.0f - std::max(0.0f, pose.forwardSpeedMps - (hurry ? 18.0f : 14.0f)) * 0.020f, 0.50f, 1.0f);
    desiredSteer = Clamp(desiredSteer, -pose.maxSteerRad * spdFactor, pose.maxSteerRad * spdFactor);

    out.steerAngleRad = smoothSteer(desiredSteer);
    out.targetSpeedMps = ComputeTargetSpeed(mode, pp, obs, settings);

    float steerAbsNorm = (pose.maxSteerRad > 1e-3f) ? (std::fabs(out.steerAngleRad) / pose.maxSteerRad) : 0.0f;
    ComputeLongitudinalControl(pose.forwardSpeedMps, out.targetSpeedMps, steerAbsNorm, obs.hardStop, false,
                               out.gasPedal, out.brakePedal, out.handbrake, hurry);
    out.stage = RecoveryStage::Normal;
    return out;
}

RuntimeStepResult TickRuntimeDriver(sa::CVehicle* veh, int vehHandle, sa::CPed* driver, sa::CPed* playerPed,
                                    DriveMode mode, const DriveTarget& target, const DriverAiSettings& settings,
                                    DriverAiState& state, const drive::Api* driveApi, uint32_t nowMs,
                                    bool forceRouteRefresh) {
    RuntimeStepResult res{};
    auto* recorder = settings.recorder;
    if (recorder && (!settings.planner.enabled || !target.valid ||
        (mode != DriveMode::DrivingNormal && mode != DriveMode::DrivingHurry) ||
        !driveApi || !driveApi->setControlOverride)) {
        recorder->Pause();
        recorder = nullptr;
    }
    if (!veh || vehHandle < 0) return res;

    VehiclePose pose = SampleVehiclePose(veh);

    // Preferred path: direct physics autonomous controller via CoopGetVehicleDriveApiV1.
    if (driveApi && driveApi->setControlOverride) {
        if (mode == DriveMode::DrivingNormal || mode == DriveMode::DrivingHurry) {
            RefreshRouteFromGps(pose, target, state, driveApi, nowMs, forceRouteRefresh, res.usingGpsRoute);
        }

        if (settings.planner.enabled) {
            if (mode == DriveMode::DrivingNormal || mode == DriveMode::DrivingHurry) {
                const auto planned = StepLivePlanner(
                    veh, state.cachedRoute, state.lockedRouteReach, state.routeLockedMs, target.x, target.y,
                    mode == DriveMode::DrivingHurry, settings.planner, state.planner, nowMs, forceRouteRefresh,
                    recorder != nullptr);
                res.usingExperimentalPlanner = true;
                res.usingGpsRoute = state.cachedRoute.size() >= 2 && state.routeLocked;
                res.stage = RecoveryStage::Normal;
                res.targetSpeedMps = planned.targetSpeedMps;
                res.plannerCandidates = planned.candidateCount;
                res.plannerActors = planned.actorCount;
                res.plannerObjects = planned.objectCount;
                res.plannerContactRisks = planned.contactRiskCount;
                res.plannerStatus = planned.planStatus;
                res.plannerSelectedProfile = planned.selectedProfile;
                res.plannerSelectedPathFamily = planned.selectedPathFamily;
                res.plannerSelectedTargetSpeedMps = planned.selectedTargetSpeedMps;
                res.plannerLateralErrorM = planned.lateralErrorM;

                planning::ControlInput control = planned.control;
                WhiskerReadings whiskers{};
                if (settings.planner.whiskerGuard || recorder)
                    whiskers = SampleWorldWhiskers(veh, pose);
                const auto staticGuard = settings.planner.whiskerGuard
                    ? EvaluateObstacles(pose, whiskers, {}, settings, mode) : ObstacleAssessment{};
                if (staticGuard.hardStop) {
                    control.gas = 0.0;
                    control.brake = 1.0;
                    control.handbrake = std::fabs(pose.forwardSpeedMps) < 0.25f;
                    res.primaryThreat = ObstacleKind::StaticWall;
                    res.targetSpeedMps = 0.f;
                } else if (settings.planner.whiskerGuard && staticGuard.speedCapMps + 0.5f < planned.targetSpeedMps) {
                    // Keep the LOS whiskers as an independent guard for static
                    // geometry outside the sampled collision primitives.
                    control.gas = 0.0;
                    const float excess = std::max(0.f, pose.forwardSpeedMps - staticGuard.speedCapMps);
                    const double guardBrake = std::clamp(static_cast<double>(excess) / 5.0, 0.0, 0.8);
                    control.brake = std::max(control.brake, guardBrake);
                    res.primaryThreat = ObstacleKind::StaticWall;
                    res.targetSpeedMps = staticGuard.speedCapMps;
                }

                res.steerAngle = static_cast<float>(control.steerRad);
                res.gasPedal = static_cast<float>(control.gas);
                res.brakePedal = static_cast<float>(control.brake);
                res.handbrake = control.handbrake;
                drive::ControlOverride ctrl{};
                ctrl.steerAngle = res.steerAngle;
                ctrl.gasPedal = res.gasPedal;
                ctrl.brakePedal = res.brakePedal;
                ctrl.handbrake = res.handbrake ? 1u : 0u;
                res.usingDirectPhysics = driveApi->setControlOverride(vehHandle, &ctrl) != 0;
                if (recorder) {
                    recorder->Observe(nowMs, std::hypot(pose.vx, pose.vy), settings, state.planner,
                                      planned, whiskers, staticGuard.hardStop, res);
                }
                if (res.usingDirectPhysics) return res;
            } else {
                ResetLivePlanner(state.planner);
            }
        }

        WhiskerReadings whiskers{};
        std::vector<DynamicObstacle> dynamics;
        if (mode == DriveMode::DrivingNormal || mode == DriveMode::DrivingHurry) {
            whiskers = SampleWorldWhiskers(veh, pose);
            SampleDynamicObstacles(veh, driver, playerPed, pose, dynamics);
        }

        ActuatorOutput act = StepAutonomousDriver(mode, pose, state.cachedRoute, whiskers, dynamics, settings, state, nowMs);
        res.stage = act.stage;
        res.primaryThreat = act.primaryThreat;
        res.steerAngle = act.steerAngleRad;
        res.gasPedal = act.gasPedal;
        res.brakePedal = act.brakePedal;
        res.handbrake = act.handbrake;
        res.targetSpeedMps = act.targetSpeedMps;

        if (act.requestEmergencyReposition) {
            res.repositioned = PerformEmergencyReposition(veh, vehHandle, pose, state.cachedRoute, state.lastClosestSeg, driveApi);
            state.recoveryStage = RecoveryStage::Normal;
            state.routeLocked = false;
            state.lastClosestSeg = 0;
            state.lastRoutePlanMs = 0;
        }

        drive::ControlOverride ctrl{};
        ctrl.steerAngle = act.steerAngleRad;
        ctrl.gasPedal = act.gasPedal;
        ctrl.brakePedal = act.brakePedal;
        ctrl.handbrake = act.handbrake ? 1u : 0u;

        if (driveApi->setControlOverride(vehHandle, &ctrl)) {
            res.usingDirectPhysics = true;
            return res;
        }
    }

    // Fallback when coop.asi drive bridge is absent (standalone SP without coop.asi): basic SCM commands.
    if (mode == DriveMode::HoldStopped || mode == DriveMode::PulledOver || !target.valid) {
        if (forceRouteRefresh || nowMs < state.lastFallbackCmdMs || (nowMs - state.lastFallbackCmdMs) >= 450) {
            state.lastFallbackCmdMs = nowMs;
            sa::ScriptCmd(sa::op::SET_CAR_CRUISE_SPEED).I(vehHandle).F(0.0f).Run();
        }
        return res;
    }

    if (forceRouteRefresh || nowMs < state.lastFallbackCmdMs || (nowMs - state.lastFallbackCmdMs) >= 3000) {
        state.lastFallbackCmdMs = nowMs;
        bool hurry = (mode == DriveMode::DrivingHurry);
        float targetZ = target.fallbackZ;
        if (std::hypot(target.x - pose.x, target.y - pose.y) < 200.0f) {
            bool found = false;
            float gz = sa::FindGroundZFor3DCoord(target.x, target.y, 450.0f, found);
            if (found) targetZ = gz;
        }
        sa::ScriptCmd(sa::op::CAR_GOTO_COORDINATES).I(vehHandle).F(target.x).F(target.y).F(targetZ).Run();
        sa::ScriptCmd(sa::op::SET_CAR_DRIVING_STYLE).I(vehHandle).I(hurry ? settings.hurryDrivingStyle : settings.normalDrivingStyle).Run();
        sa::ScriptCmd(sa::op::SET_CAR_CRUISE_SPEED).I(vehHandle).F(hurry ? settings.hurryCruiseSpeed : settings.normalCruiseSpeed).Run();
    }
    return res;
}

void ReleaseDriverToTraffic(sa::CVehicle* veh, int vehHandle, sa::CPed* playerPed, const drive::Api* driveApi) {
    if (driveApi && driveApi->clearControlOverride) {
        driveApi->clearControlOverride(vehHandle);
    }
    if (vehHandle < 0 || !veh || !sa::IsVehicleValid(veh)) return;
    if (veh->Driver() && veh->Driver() != playerPed) {
        sa::ScriptCmd(sa::op::CAR_WANDER_RANDOMLY).I(vehHandle).Run();
        sa::ScriptCmd(sa::op::SET_CAR_CRUISE_SPEED).I(vehHandle).F(14.0f).Run();
        sa::ScriptCmd(sa::op::SET_CAR_DRIVING_STYLE).I(vehHandle).I(0).Run();
    }
}

}  // namespace askride
