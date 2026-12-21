#include "planner_runtime.h"

#include "game_sa.h"
#include "path_geometry.h"
#include "../../../src/client/shared/api/VehicleDriveApi.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace askride {
namespace {

namespace p = planning;
constexpr float kLaneWidthM = 4.2f;
constexpr float kVehicleRangeM = 70.f;
constexpr float kPedestrianRangeM = 60.f;
constexpr float kObjectRangeM = 60.f;
constexpr int kMaxVehicleActors = 64;
constexpr int kMaxPedestrianActors = 96;
constexpr int16_t kMaxObjectActors = 512;
constexpr int kMaxRoadNodes = 96;

float Length2D(float x, float y) { return std::hypot(x, y); }
bool Finite(float v) { return std::isfinite(v); }

p::Vec3 ToVec3(const sa::CVector& v) { return {v.x, v.y, v.z}; }

bool ReadBounds(sa::CEntity* entity, p::Bounds& out, bool building = false) {
    if (!entity) return false;
    // CEntity::GetColModel, GTA SA 1.0 US 0x535300; CColModel starts with
    // its local bounding box at offsets 0x00 (min) and 0x0C (max).
    void* col = sa::CallMethod<0x535300, void*>(entity);
    if (!col) return false;
    const auto lo = sa::Field<sa::CVector>(col, 0x00);
    const auto hi = sa::Field<sa::CVector>(col, 0x0C);
    if (!Finite(lo.x) || !Finite(lo.y) || !Finite(lo.z) ||
        !Finite(hi.x) || !Finite(hi.y) || !Finite(hi.z) ||
        hi.x <= lo.x || hi.y <= lo.y || hi.z <= lo.z) return false;
    const float sx = hi.x - lo.x, sy = hi.y - lo.y, sz = hi.z - lo.z;
    if (!building && (sx > 60.f || sy > 60.f || sz > 60.f)) return false;
    out = {ToVec3(lo), ToVec3(hi)};
    return true;
}

std::optional<std::vector<p::SolidPart>> ReadSolidParts(sa::CEntity* entity) {
    if (!entity) return {};
    void* col = sa::CallMethod<0x535300, void*>(entity);
    auto* data = col ? sa::Field<uint8_t*>(col, 0x2C) : nullptr;  // CColModel::m_pColData
    if (!data) return {};

    // CCollisionData counts and arrays (GTA SA 1.0 US):
    // spheres/boxes/triangles at 0x00/0x02/0x04, then pointers at 0x08..0x18.
    const uint16_t sphereCount = sa::Field<uint16_t>(data, 0x00);
    const uint16_t boxCount = sa::Field<uint16_t>(data, 0x02);
    const uint16_t triangleCount = sa::Field<uint16_t>(data, 0x04);
    if (sphereCount > 1024 || boxCount > 1024 || triangleCount > 8192) return {};
    const auto* spheres = sa::Field<const uint8_t*>(data, 0x08);
    const auto* boxes = sa::Field<const uint8_t*>(data, 0x0C);
    const auto* vertices = sa::Field<const int16_t*>(data, 0x14);
    const auto* triangles = sa::Field<const uint16_t*>(data, 0x18);
    if ((sphereCount && !spheres) || (boxCount && !boxes) ||
        (triangleCount && (!vertices || !triangles))) return {};

    std::vector<p::SolidPart> parts;
    parts.reserve(static_cast<size_t>(sphereCount) + boxCount + std::min<uint16_t>(triangleCount, 128));
    auto addPart = [&](p::Vec3 center, p::Vec3 half, float yaw) {
        if (!Finite(center.x) || !Finite(center.y) || !Finite(center.z) ||
            !Finite(half.x) || !Finite(half.y) || !Finite(half.z) ||
            half.x <= 0.f || half.y <= 0.f || half.z <= 0.f ||
            half.x > 24.f || half.y > 24.f || half.z > 24.f) return;
        parts.push_back({center, half, yaw});
    };

    for (uint16_t i = 0; i < sphereCount; ++i) {
        const auto* sphere = spheres + static_cast<size_t>(i) * 0x14;
        const p::Vec3 center = ToVec3(sa::Field<sa::CVector>(sphere, 0x00));
        const float radius = sa::Field<float>(sphere, 0x0C);
        if (Finite(radius) && radius > 0.f && radius <= 24.f)
            addPart(center, {radius, radius, radius}, 0.f);
    }

    for (uint16_t i = 0; i < boxCount; ++i) {
        const auto* box = boxes + static_cast<size_t>(i) * 0x1C;
        const auto lo = sa::Field<sa::CVector>(box, 0x00);
        const auto hi = sa::Field<sa::CVector>(box, 0x0C);
        if (!Finite(lo.x) || !Finite(lo.y) || !Finite(lo.z) ||
            !Finite(hi.x) || !Finite(hi.y) || !Finite(hi.z) ||
            hi.x <= lo.x || hi.y <= lo.y || hi.z <= lo.z) continue;
        const p::Vec3 minimum = ToVec3(lo), maximum = ToVec3(hi);
        addPart({(minimum.x + maximum.x) * .5f, (minimum.y + maximum.y) * .5f,
                 (minimum.z + maximum.z) * .5f},
                {(maximum.x - minimum.x) * .5f, (maximum.y - minimum.y) * .5f,
                 (maximum.z - minimum.z) * .5f}, 0.f);
    }

    // Triangles have quantized local vertices and four uint16 fields each
    // (three indices plus surface/light). Use upright proxies for steep faces;
    // horizontal road/ground triangles are deliberately not obstacles.
    for (uint16_t i = 0; i < triangleCount; ++i) {
        const auto* triangle = triangles + static_cast<size_t>(i) * 4;
        std::array<p::Vec3,3> pts{};
        for (int j = 0; j < 3; ++j) {
            const size_t index = static_cast<size_t>(triangle[j]) * 3;
            pts[j] = {vertices[index] / 128.f, vertices[index + 1] / 128.f,
                      vertices[index + 2] / 128.f};
        }
        p::geometry::WallParts(pts, [&](const p::SolidPart& wall) {
            addPart(wall.center, wall.half, wall.yaw);
        });
    }

    return parts;
}

p::Pose ReadPose(sa::CEntity* entity, bool keepBasis = false) {
    p::Pose pose{};
    const auto position = entity->GetPosition();
    auto forward = entity->GetForward();
    auto right = entity->GetRight();
    auto up = entity->GetUp();
    if (keepBasis)
        return {ToVec3(position), std::atan2(-forward.x, forward.y), ToVec3(right), ToVec3(forward), ToVec3(up)};
    const float fl = Length2D(forward.x, forward.y);
    const float rl = Length2D(right.x, right.y);
    if (fl > .001f) {
        forward.x /= fl;
        forward.y /= fl;
    } else {
        forward = {0.f, 1.f, 0.f};
    }
    if (rl > .001f) {
        right.x /= rl;
        right.y /= rl;
    } else {
        right = {1.f, 0.f, 0.f};
    }
    pose.position = ToVec3(position);
    pose.headingRad = std::atan2(-forward.x, forward.y);
    pose.forward = ToVec3(forward);
    pose.right = ToVec3(right);
    pose.up = ToVec3(up);
    return pose;
}

p::Motion ReadMotion(sa::CPhysical* entity, const p::Pose& pose) {
    p::Motion motion{};
    motion.pose = pose;
    motion.velocityMps = ToVec3(entity->MoveSpeed() * 50.f);
    motion.angularVelocityRadS = ToVec3(entity->TurnSpeed() * 50.f);
    return motion;
}

p::Bounds FallbackVehicleBounds(bool bike) {
    return bike ? p::Bounds{{-.55f, -1.35f, -.8f}, {.55f, 1.35f, .8f}}
                : p::Bounds{{-1.05f, -2.55f, -.9f}, {1.05f, 2.45f, .9f}};
}

p::Bounds FallbackPedBounds() { return {{-.35f, -.35f, -.9f}, {.35f, .35f, .9f}}; }

void ReadVehicleHandling(sa::CVehicle* vehicle, p::VehicleProfile& profile) {
    auto* h = static_cast<uint8_t*>(vehicle->HandlingData());
    if (!h) return;

    // tHandlingData layout from gta-reversed/plugin-sdk, size 0xE0.
    // These are runtime values after cHandlingDataMgr::ConvertDataToGameUnits.
    const float brake = sa::Field<float>(h, 0x94);
    const float brakeBias = sa::Field<float>(h, 0x98);
    const float traction = sa::Field<float>(h, 0x28);
    const float tractionLoss = sa::Field<float>(h, 0xA4);
    const float tractionBias = sa::Field<float>(h, 0xA8);
    const float steeringLock = sa::Field<float>(h, 0xA0);
    const float drag = sa::Field<float>(h, 0x10);
    const auto* transmission = h + 0x2C;
    const uint8_t driveType = sa::Field<uint8_t>(transmission, 0x48);
    const uint8_t gearCount = sa::Field<uint8_t>(transmission, 0x4A);
    // CalculateDriveAcceleration (0x6D0708) reads the transmission's copy.
    const uint32_t handlingFlags = sa::Field<uint32_t>(transmission, 0x4C);
    const float engineAcceleration = sa::Field<float>(transmission, 0x50);
    const float engineInertia = sa::Field<float>(transmission, 0x54);
    const float maxVelocity = sa::Field<float>(transmission, 0x58);
    const float maxReverseVelocity = sa::Field<float>(transmission, 0x60);

    if (Finite(brake) && brake > 0.f && brake <= .01f) {
        profile.brakeCoefficient = brake;
        profile.maxBrakingMps2 = brake * 10000.f;
    }
    if (Finite(brakeBias) && brakeBias >= 0.f && brakeBias <= 1.f)
        profile.brakeBias = brakeBias;
    if (Finite(traction) && traction > 0.f && traction <= 3.f)
        profile.tractionMultiplier = traction;
    if (Finite(tractionLoss) && tractionLoss > 0.f && tractionLoss <= 1.f)
        profile.tractionLoss = tractionLoss;
    if (Finite(tractionBias) && tractionBias > 0.f && tractionBias < 1.f)
        profile.tractionBias = tractionBias;
    // ProcessCarWheelPair (0x6A5159): NPC_NEUTRAL_HANDL uses equal
    // brake and traction shares except for player and remote-controlled cars.
    if (vehicle->Status() != 0 && vehicle->Status() != 8 &&
        (sa::Field<uint32_t>(vehicle, 0x38C) & 8u)) {
        profile.brakeBias = profile.tractionBias = .5f;
    }
    if (Finite(steeringLock) && steeringLock >= 10.f && steeringLock <= 70.f)
        profile.steeringLockRad = steeringLock * .0174532925f;
    if (Finite(drag) && drag >= 0.f && drag <= 100.f)
        profile.dragMultiplier = drag;

    if (Finite(engineAcceleration) && engineAcceleration > 0.f && engineAcceleration <= .01f &&
        Finite(engineInertia) && engineInertia >= 0.f && engineInertia <= 150.f &&
        Finite(maxVelocity) && maxVelocity > 0.f && Finite(maxReverseVelocity) &&
        maxReverseVelocity < 0.f && gearCount >= 1 && gearCount < profile.transmissionGears.size() &&
        (driveType == 'F' || driveType == 'R' || driveType == '4')) {
        profile.engineAcceleration = engineAcceleration;
        profile.engineInertia = engineInertia;
        profile.maxVelocityMps = maxVelocity * 50.f;
        profile.maxReverseVelocityMps = maxReverseVelocity * 50.f;
        profile.driveType = driveType;
        profile.gearCount = gearCount;
        profile.boostMultiplier = (handlingFlags & 1u) ? 5 : (handlingFlags & 2u) ? 4 : 3;
        for (size_t i = 0; i <= gearCount; ++i) {
            const auto* gear = transmission + i * 0x0C;
            auto& out = profile.transmissionGears[i];
            out.maxVelocityMps = sa::Field<float>(gear, 0x00) * 50.f;
            out.changeUpMps = sa::Field<float>(gear, 0x04) * 50.f;
            out.changeDownMps = sa::Field<float>(gear, 0x08) * 50.f;
        }
    }
}

p::Vehicle SampleVehicle(sa::CVehicle* vehicle, bool ego) {
    p::Vehicle out{};
    if (!vehicle) return out;
    out.handle = sa::GetVehicleRef(vehicle);
    out.profile.modelId = vehicle->ModelIndex();
    p::Bounds bounds{};
    if (!ReadBounds(vehicle, bounds)) bounds = FallbackVehicleBounds(vehicle->IsBike());
    out.profile.bounds = bounds;
    out.profile.subclass = vehicle->VehicleSubClass();
    const float length = bounds.max.y - bounds.min.y;
    const float wheelbase = vehicle->IsBike()
        ? std::clamp(length * .62f, 1.0f, 2.2f)
        : std::clamp(length * .63f, 2.0f, 4.3f);
    out.profile.wheelbaseM = wheelbase;
    out.profile.rearAxleYM = std::clamp(bounds.min.y * .62f, -3.8f, -0.5f);
    out.profile.steeringLockRad = vehicle->SteeringLockRad();
    ReadVehicleHandling(vehicle, out.profile);
    out.profile.massKg = sa::Field<float>(vehicle, 0x8C);
    out.profile.estimatedRadiusM = std::max(bounds.max.x - bounds.min.x,
                                              bounds.max.y - bounds.min.y) * .5f;
    out.motion = ReadMotion(vehicle, ReadPose(vehicle));
    out.steerRad = vehicle->SteerAngle();
    out.gas = vehicle->GasPedal();
    out.brake = vehicle->BrakePedal();
    out.health = vehicle->Health();
    out.hasDriver = vehicle->Driver() != nullptr;
    out.siren = vehicle->SirenOn();
    out.status = vehicle->Status();
    if (out.profile.gearCount) {
        const auto gear = sa::Field<uint8_t>(vehicle, 0x4B4);
        if (gear <= *out.profile.gearCount) out.gear = gear;
        // CAutomobile fields (1.0 US; verified layout in gta-reversed):
        // m_fIntertiaValue1/2 at 0x808/0x80C, used by the transmission.
        if (out.profile.subclass == sa::VEHICLE_TYPE_AUTOMOBILE ||
            out.profile.subclass == sa::VEHICLE_TYPE_MTRUCK) {
            const float ratio = sa::Field<float>(vehicle, 0x808);
            const float smooth = sa::Field<float>(vehicle, 0x80C);
            if (Finite(ratio) && ratio >= -10.f && ratio <= 10.f)
                out.transmissionInertiaRatio = ratio;
            if (Finite(smooth) && smooth >= 0.f && smooth <= 1.f)
                out.transmissionAccelSmooth = smooth;
        }
    }
    (void)ego;
    return out;
}

p::Pedestrian SamplePedestrian(sa::CPed* ped) {
    p::Pedestrian out{};
    if (!ped) return out;
    out.handle = sa::GetPedRef(ped);
    out.model.modelId = ped->ModelIndex();
    p::Bounds bounds{};
    out.model.bounds = ReadBounds(ped, bounds) ? bounds : FallbackPedBounds();
    out.motion = ReadMotion(ped, ReadPose(ped));
    out.player = ped->IsPlayer();
    return out;
}

bool ProjectRoute(const std::vector<drive::RoadPoint>& route, const p::Vec3& ego,
                  size_t& segment, float& fraction, p::Vec3& projected,
                  float& distanceXY, float& lateral, float& elevation) {
    if (route.size() < 2) return false;
    float best = std::numeric_limits<float>::max();
    bool found = false;
    for (size_t i = 0; i + 1 < route.size(); ++i) {
        const auto& a = route[i];
        const auto& b = route[i + 1];
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float len2 = dx * dx + dy * dy;
        if (len2 < .01f) continue;
        const float t = std::clamp(((ego.x - a.x) * dx + (ego.y - a.y) * dy) / len2, 0.f, 1.f);
        const float x = a.x + t * dx, y = a.y + t * dy, z = a.z + t * (b.z - a.z);
        const float d = Length2D(ego.x - x, ego.y - y);
        const float dz = std::abs(ego.z - z);
        const float score = d + (dz > drive::kDeckTolerance ? 50.f : 0.f);
        if (score >= best) continue;
        best = score;
        segment = i;
        fraction = t;
        projected = {x, y, z};
        distanceXY = d;
        elevation = ego.z - z;
        const float len = std::sqrt(len2);
        // Signed distance to the right of the directed GPS segment.
        lateral = ((ego.x - x) * dy - (ego.y - y) * dx) / len;
        found = true;
    }
    return found && std::abs(elevation) <= drive::kDeckTolerance;
}

}  // namespace

void BuildLiveRoadAhead(p::WorldSnapshot& world, const std::vector<drive::RoadPoint>& route,
                        float routeReach, uint32_t routeVersion, float targetX, float targetY) {
    if (route.size() < 2) return;
    size_t segment = 0;
    float fraction = 0.f, distance = 0.f, lateral = 0.f, elevation = 0.f;
    p::Vec3 projected{};
    if (!ProjectRoute(route, world.ego.motion.pose.position, segment, fraction, projected,
                      distance, lateral, elevation)) return;

    p::RoadAhead road{};
    road.routeVersion = routeVersion;
    road.revision = routeVersion;
    road.target = {targetX, targetY};
    road.reach = routeReach;
    road.match = p::RoadMatch{static_cast<uint32_t>(segment), projected, fraction, distance, lateral, elevation};
    const size_t end = std::min(route.size(), segment + static_cast<size_t>(kMaxRoadNodes));
    road.waypoints.reserve(end - segment);
    float available = 0.f;
    for (size_t i = segment; i < end; ++i) {
        const auto& point = route[i];
        p::Waypoint waypoint{};
        waypoint.nodeId = static_cast<uint32_t>(i - segment + 1);
        waypoint.position = {point.x, point.y, point.z};
        if (i + 1 < end) {
            const auto& next = route[i + 1];
            const float dx = next.x - point.x, dy = next.y - point.y;
            const float length = std::hypot(dx, dy);
            if (length > .01f) {
                p::RoadLink link{};
                link.destinationId = waypoint.nodeId + 1;
                link.end = {next.x, next.y, next.z};
                link.linkId = static_cast<int>(i);
                link.lengthM = length;
                link.direction = p::Vec2{dx / length, dy / length};
                const int forward = std::clamp(static_cast<int>(point.forwardLanes), 0, 7);
                const int opposite = std::clamp(static_cast<int>(point.oppositeLanes), 0, 7);
                if (forward > 0) {
                    // RoadPoint::laneOffset is the verified CCarPathLink lane-0
                    // offset, except on one-way links where it is the center lane.
                    float base = point.laneOffset;
                    if (opposite == 0) base -= static_cast<float>(forward / 2) * kLaneWidthM;
                    const p::Vec2 right{dy / length, -dx / length};
                    std::vector<p::Lane> lanes;
                    lanes.reserve(static_cast<size_t>(forward + opposite));
                    // Mirror the inner lane about the GPS centerline, including the median.
                    auto addLanes = [&](int count, int direction) {
                        for (int lane = 0; lane < count; ++lane) {
                            const float offset = direction * (base + lane * kLaneWidthM);
                            lanes.push_back({lane, direction,
                                             {point.x + right.x * offset, point.y + right.y * offset},
                                             offset});
                        }
                    };
                    addLanes(forward, 1);
                    addLanes(opposite, -1);
                    link.lanes = std::move(lanes);
                }
                waypoint.exits.push_back(std::move(link));
                available += length;
            }
        }
        road.waypoints.push_back(std::move(waypoint));
    }
    if (!road.waypoints.empty() && segment + 1 < route.size()) {
        const float firstLength = std::hypot(route[segment + 1].x - route[segment].x,
                                             route[segment + 1].y - route[segment].y);
        available = std::max(0.f, available - fraction * firstLength);
    }
    road.availableM = std::max(0.f, available);
    road.truncated = end < route.size() || routeReach < .999f;
    world.road = std::move(road);
}

bool LiveVehicleInRange(const p::WorldSnapshot& world, const std::vector<drive::RoadPoint>& route,
                        p::Vec3 position) {
    const auto origin = world.ego.motion.pose.position;
    if (!Finite(position.z) ||
        !(Length2D(position.x - origin.x, position.y - origin.y) <= world.coverage.vehiclesM)) return false;
    if (std::abs(position.z - origin.z) <= 5.f) return true;

    // On hills, also admit traffic near the upcoming road deck. MatchRoad
    // penalizes other decks; compare at the same origin height as the lattice.
    const auto& road = world.road;
    if (!road.match || road.waypoints.size() < 2) return false;
    const size_t first = road.match->segmentIndex;
    const drive::RoadPoint actor{position.x, position.y, position.z - road.match->elevationErrorM};
    const auto match = drive::MatchRoad(actor, route, first, first + road.waypoints.size() - 1);
    return match.distance <= 4.f * kLaneWidthM;
}

namespace {

bool InRange(const p::Vec3& a, const p::Vec3& b, float range) {
    return std::abs(a.z - b.z) <= 5.f && Length2D(a.x - b.x, a.y - b.y) <= range;
}

p::WorldSnapshot SampleWorld(sa::CVehicle* egoVehicle, const std::vector<drive::RoadPoint>& route,
                             float routeReach, uint32_t routeVersion, float targetX, float targetY,
                             uint32_t frame, uint32_t nowMs, float rangeM) {
    p::WorldSnapshot world{};
    world.frame = frame;
    world.gameMs = nowMs;
    world.elapsedMs = nowMs;
    world.ego = SampleVehicle(egoVehicle, true);
    const auto origin = world.ego.motion.pose.position;
    BuildLiveRoadAhead(world, route, routeReach, routeVersion, targetX, targetY);
    world.coverage.vehiclesM = std::min(kVehicleRangeM, rangeM);
    world.coverage.pedestriansM = std::min(kPedestrianRangeM, rangeM);
    world.coverage.objectsM = kObjectRangeM;

    if (auto* pool = sa::VehiclePool(); pool && pool->objects && pool->byteMap &&
        pool->size > 0 && pool->size <= 4096) {
        for (int i = 0; i < pool->size && world.vehicles.size() < kMaxVehicleActors; ++i) {
            if (pool->byteMap[i] < 0) continue;
            auto* actor = reinterpret_cast<sa::CVehicle*>(
                pool->objects + static_cast<size_t>(i) * sa::addr::VehiclePoolElemSize);
            if (actor == egoVehicle || !sa::IsVehicleValid(actor)) continue;
            const auto pos = actor->GetPosition();
            p::Vec3 actorPos{pos.x, pos.y, pos.z};
            if (!LiveVehicleInRange(world, route, actorPos)) continue;
            const int handle = sa::GetVehicleRef(actor);
            if (handle < 0) continue;
            world.vehicles.push_back(SampleVehicle(actor, false));
        }
    }

    if (auto* pool = sa::PedPool(); pool && pool->objects && pool->byteMap &&
        pool->size > 0 && pool->size <= 4096) {
        for (int i = 0; i < pool->size && world.pedestrians.size() < kMaxPedestrianActors; ++i) {
            if (pool->byteMap[i] < 0) continue;
            auto* actor = reinterpret_cast<sa::CPed*>(
                pool->objects + static_cast<size_t>(i) * sa::addr::PedPoolElemSize);
            if (!sa::IsPedValid(actor) || actor->InVehicle() || !actor->IsAlive()) continue;
            const auto pos = actor->GetPosition();
            if (!InRange(origin, {pos.x, pos.y, pos.z}, std::min(kPedestrianRangeM, rangeM))) continue;
            const int handle = sa::GetPedRef(actor);
            if (handle < 0) continue;
            world.pedestrians.push_back(SamplePedestrian(actor));
        }
    }

    // CWorld::FindObjectsKindaColliding (1.0 US 0x568B80). Its sector
    // query at 0x565000 includes each model's bound radius in the 3D test.
    sa::CEntity* objects[kMaxObjectActors]{};
    int16_t count = 0;
    sa::CVector center{origin.x, origin.y, origin.z};
    sa::Call<0x568B80>(&center, kObjectRangeM, false, &count, kMaxObjectActors,
                       objects, true, false, false, true, true);
    count = std::clamp<int16_t>(count, 0, kMaxObjectActors);
    world.coverage.objectsAtCapacity = count == kMaxObjectActors;
    world.objects.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        sa::CEntity* entity = objects[i];
        if (!entity || (entity->Type() != 1 && entity->Type() != 4 && entity->Type() != 5) ||
            !(entity->Flags() & 1u)) continue;
        const bool building = entity->Type() == 1;
        // A lamp's origin can be over 5 m above us while its base is on the
        // road ahead. Let the lattice and rollout test solid heights against
        // the local road deck and vehicle footprint after the range query.
        p::Bounds bounds{};
        const bool hasBounds = ReadBounds(entity, bounds, building);
        if (!building && !hasBounds) continue;
        if (!building) {
            const float sx = bounds.max.x - bounds.min.x;
            const float sy = bounds.max.y - bounds.min.y;
            const float sz = bounds.max.z - bounds.min.z;
            if (sx > 24.f || sy > 24.f || sz > 24.f) continue;
        }
        p::WorldObject object{};
        object.model.modelId = entity->ModelIndex();
        if (hasBounds && !building) object.model.bounds = bounds;
        object.pose = ReadPose(entity, building);
        if (building && hasBounds && !p::geometry::BoundsInRange(object.pose, bounds, origin, kObjectRangeM))
            continue;
        object.entityType = entity->Type();
        object.collisionEnabled = true;
        object.solids = ReadSolidParts(entity);
        if (building && !object.solids) object.solids = std::vector<p::SolidPart>{};
        if (entity->Type() == 4) {
            auto* physical = static_cast<sa::CPhysical*>(entity);
            object.velocityMps = ToVec3(physical->MoveSpeed() * 50.f);
        }
        world.objects.push_back(std::move(object));
    }
    return world;
}

p::AxlePhysics PhysicsFor(const p::Vehicle& ego) {
    return p::WithVehicleProfile(p::AdmiralAxlePhysics(), ego.profile);
}

p::GenerationConfig MakePathConfig(const PlannerSettings& settings) {
    p::GenerationConfig cfg{};
    cfg.previewSeconds = settings.horizonSec;
    cfg.localPreviewM = std::clamp(settings.horizonSec * settings.normalSpeedMps + 8.f, 36.f, 56.f);
    cfg.roadsideM = settings.roadsideSearchM > 0.f ? settings.roadsideSearchM : 5.4f;
    cfg.roadsideCandidateOffsetM = settings.roadsideCandidateOffsetM;
    cfg.transitionM = {6.f, 11.f, 16.f};
    cfg.clearanceM = 0.18f;
    cfg.allowOccupiedBypass = true;
    return cfg;
}

p::PredictionConfig MakePredictionConfig(const PlannerSettings& settings) {
    p::PredictionConfig cfg{};
    cfg.model = p::PredictionModel::RoadGuided;
    cfg.horizonSec = std::max(3.0f, settings.horizonSec);
    cfg.dtSec = .20f;
    cfg.maxRangeM = settings.predictionRangeM;
    cfg.includeVehicles = true;
    cfg.includePedestrians = true;
    return cfg;
}

p::TrajectoryConfig MakeTrajectoryConfig(const PlannerSettings& settings, bool hurry) {
    p::TrajectoryConfig cfg{};
    cfg.horizonSec = settings.horizonSec;
    cfg.dtSec = .10f;
    cfg.desiredSpeedMps = hurry ? settings.hurrySpeedMps : settings.normalSpeedMps;
    cfg.comfortLatAccelMps2 = settings.maxLateralAccelMps2;
    cfg.maxLatAccelMps2 = std::max(cfg.maxLatAccelMps2, settings.maxLateralAccelMps2);
    cfg.comfortBrakeMps2 = 9.5f;
    cfg.emergencyBrakeMps2 = 9.0f;
    cfg.maxAccelMps2 = 3.5f;
    cfg.followStandstillGapM = 1.5f;
    cfg.followTimeHeadwaySec = 0.35f;
    cfg.hardUncSigmaScale = 0.20f;
    cfg.softUncSigmaScale = 0.50f;
    cfg.maxTrackingErrorM = 3.0f;
    cfg.hardVehicleMarginM = settings.hardVehicleMarginM;
    cfg.hardPedMarginM = settings.hardPedMarginM;
    cfg.clearanceRecoveryM = settings.clearanceRecoveryM;
    cfg.reverseOnStaticStall = settings.hardStaticObstacles && settings.clearanceRecoveryM > 0.f;
    cfg.hardPredictedCollisions = settings.hardPredictedCollisions;
    cfg.hardStaticObstacles = settings.hardStaticObstacles;
    cfg.hardTrackingCutoff = settings.hardTrackingCutoff;
    cfg.previousTailPenalty = settings.previousTailPenalty;
    cfg.wLane = settings.laneCenteringWeight;
    cfg.softDynamicBufferM = settings.dynamicRiskBufferM;
    cfg.wDynamicRisk = settings.dynamicRiskWeight;
    cfg.wComfort = settings.comfortWeight;
    cfg.wSpeed = settings.speedWeight;
    cfg.wStaticBuffer = settings.staticBufferWeight;
    cfg.wOpposingLane = 0.8f;
    cfg.hardPedUncertaintyScale = 1.f;
    // At a standstill the built-in EmergencyStop profile is always collision
    // free. Give hard-feasible progress enough weight that a cautious slow
    // bypass can beat repeatedly choosing that safe-but-stationary candidate.
    cfg.wProgress = settings.progressWeight;
    cfg.checkTerminalStop = false;
    return cfg;
}

p::FollowConfig MakeFollowConfig(const PlannerSettings& settings) {
    p::FollowConfig cfg{};
    cfg.crossTrackGain = settings.followCrossTrackGain;
    cfg.headingGain = settings.followHeadingGain;
    cfg.steerRateRadS = 7.5f;
    cfg.speedKp = settings.followSpeedKp;
    cfg.steerThrottleAtten = 0.10f;
    return cfg;
}

float SelectedGrade(const p::Vehicle& ego, const p::DrivingPlan& plan) {
    // ReadPose normalizes XY separately but preserves the matrix's forward.z
    // (sin of pitch). Use the current pitch even when the path is a flat fan.
    const float pitchSin = ego.motion.pose.forward.z;
    if (Finite(pitchSin) && std::abs(pitchSin) < .5f && ego.motion.pose.up.z > .8f)
        return std::clamp(pitchSin / std::sqrt(1.f - pitchSin*pitchSin), -.35f, .35f);
    const auto* selected = plan.Selected();
    if (!selected || selected->trajectory.samples.size() < 2) return 0.f;
    const auto& a = selected->trajectory.samples[0];
    const auto& b = selected->trajectory.samples[1];
    const float horizontal = Length2D(b.position.x - a.position.x, b.position.y - a.position.y);
    const float signedRun = plan.gear == p::Gear::Reverse ? -horizontal : horizontal;
    return horizontal > .001f ? std::clamp((b.position.z - a.position.z) / signedRun, -.35f, .35f) : 0.f;
}

void ApplyMetrics(PlannerRuntimeOutput& out, PlannerRuntimeState& state) {
    out.candidateCount = state.candidateCount;
    out.actorCount = state.actorCount;
    out.objectCount = state.objectCount;
    out.contactRiskCount = state.contactRiskCount;
    out.planStatus = state.planStatus;
    out.selectedProfile = state.selectedProfile;
    out.selectedPathFamily = state.selectedPathFamily;
    out.selectedTargetSpeedMps = state.selectedTargetSpeedMps;
    out.targetSpeedMps = state.targetSpeedMps;
    out.lateralErrorM = state.lateralErrorM;
    out.headingErrorRad = state.headingErrorRad;
}

}  // namespace

void ResetLivePlanner(PlannerRuntimeState& state) {
    state = PlannerRuntimeState{};
}

PlannerRuntimeOutput StepLivePlanner(sa::CVehicle* vehicle, const std::vector<drive::RoadPoint>& route,
                                     float routeReach, uint32_t routeVersion, float targetX, float targetY,
                                     bool hurry, const PlannerSettings& settings, PlannerRuntimeState& state,
                                     uint32_t nowMs, bool forceReplan, bool recording) {
    PlannerRuntimeOutput out{};
    const auto currentEgo = SampleVehicle(vehicle, true);
    out.control.steerRad = currentEgo.steerRad;
    out.control.brake = 1.0;
    out.control.handbrake = currentEgo.motion.SpeedMps() < .25f;
    if (!vehicle || currentEgo.handle < 0) {
        ApplyMetrics(out, state);
        return out;
    }

    const bool routeChanged = routeVersion != state.routeVersion;
    const bool modeChanged = state.haveMode && state.lastModeHurry != hurry;
    const bool intervalElapsed = nowMs < state.lastPlanMs ||
        (nowMs - state.lastPlanMs) >= settings.replanIntervalMs;
    const auto trajectoryConfig = MakeTrajectoryConfig(settings, hurry);
    const auto physics = PhysicsFor(currentEgo);
    const bool replan = forceReplan || routeChanged || modeChanged || !state.hasPlan || intervalElapsed ||
                        state.supervisor.NeedsReplan(currentEgo, nowMs, trajectoryConfig, physics);
    if (replan) {
        const bool changedContext = routeChanged || modeChanged || forceReplan || nowMs < state.lastPlanMs;
        const bool keepPreviousPlan = state.hasPlan && !changedContext;
        if (routeChanged || nowMs < state.lastPlanMs) state.history.clear();
        if (changedContext) state.follow = {};
        auto world = SampleWorld(vehicle, route, routeReach, routeVersion, targetX, targetY,
                                 ++state.frame, nowMs, settings.predictionRangeM);
        state.supervisor.Observe(world);
        std::vector<const p::WorldSnapshot*> history;
        history.reserve(state.history.size());
        for (const auto& past : state.history) history.push_back(&past);
        const auto predictionConfig = MakePredictionConfig(settings);
        auto prediction = p::PredictWorld(world, history, predictionConfig);
        const auto pathConfig = MakePathConfig(settings);
        state.plan = state.supervisor.Plan(world, prediction, pathConfig, trajectoryConfig, physics,
                                           keepPreviousPlan ? &state.plan : nullptr);
        state.planStatus = static_cast<uint8_t>(state.plan.status);
        state.candidateCount = static_cast<uint32_t>(state.plan.candidates.size());
        state.actorCount = static_cast<uint32_t>(prediction.actors.size());
        state.objectCount = static_cast<uint32_t>(world.objects.size());
        state.contactRiskCount = 0;
        for (const auto& candidate : state.plan.candidates) {
            if (candidate.feasibility.firstDynamicCollisionS >= 0.f ||
                candidate.feasibility.firstStaticCollisionS >= 0.f) ++state.contactRiskCount;
        }
        state.lastPlanMs = nowMs;
        state.routeVersion = routeVersion;
        state.lastModeHurry = hurry;
        state.haveMode = true;
        state.hasPlan = true;
        state.history.push_back(std::move(world));
        while (state.history.size() > 5) state.history.erase(state.history.begin());
        out.replanned = true;
        if (recording) {
            out.recordedPrediction = std::move(prediction);
            out.recordedTrajectory = trajectoryConfig;
            out.recordedPath = pathConfig;
            out.recordedPredict = predictionConfig;
        }
    }

    const auto* selected = state.plan.Selected();
    if (selected) {
        state.selectedProfile = static_cast<uint8_t>(selected->trajectory.profile);
        state.selectedPathFamily = static_cast<uint8_t>(selected->trajectory.pathId.family);
        state.selectedTargetSpeedMps = selected->trajectory.targetSpeedMps;
    } else {
        state.selectedProfile = 255;
        state.selectedPathFamily = 255;
        state.selectedTargetSpeedMps = 0.f;
    }
    const auto output = state.plan.Output();
    out.hasFeasiblePlan = output.valid;
    if (out.hasFeasiblePlan) {
        const auto followed = p::FollowPlan(currentEgo, output, nowMs, SelectedGrade(currentEgo, state.plan),
                                            state.follow, physics, MakeFollowConfig(settings));
        out.control = followed.control;
        out.planExpired = followed.planExpired;
        state.follow = followed.nextState;
        state.targetSpeedMps = followed.targetSpeedMps;
        state.lateralErrorM = followed.lateralErrorM;
        state.headingErrorRad = followed.headingErrorRad;
    } else {
        // Never execute the planner's minimum-violation fallback in live play.
        // Hold the brakes while the next bounded replan looks for a feasible path.
        out.control.steerRad = std::clamp(currentEgo.steerRad, -.65f, .65f);
        out.control.gas = 0.0;
        out.control.brake = 1.0;
        out.control.handbrake = currentEgo.motion.SpeedMps() < .25f;
        state.follow = {};
        state.targetSpeedMps = 0.f;
        state.lateralErrorM = 0.f;
        state.headingErrorRad = 0.f;
    }
    ApplyMetrics(out, state);
    return out;
}

}  // namespace askride
