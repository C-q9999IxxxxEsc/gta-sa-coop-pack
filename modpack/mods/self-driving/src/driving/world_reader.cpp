#include "world_reader.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <span>

namespace selfdrive {
namespace {

// CEntity::GetColModel (1.0 US 0x535300). CColModel starts with its bounding box.
uint8_t* CollisionModel(sa::CEntity* entity) { return sa::CallMethod<0x535300, uint8_t*>(entity); }

planner::Body ReadBody(sa::CEntity* entity, int handle = -1) {
    planner::Body out;
    out.handle = handle;
    out.model = entity->ModelIndex();
    out.position = entity->GetPosition();
    out.right = entity->GetRight();
    out.forward = entity->GetForward();
    out.up = entity->GetUp();
    if (const auto* model = CollisionModel(entity)) out.bounds = sa::Field<planner::Bounds>(model, 0);
    return out;
}

planner::Body ReadMoving(sa::CPhysical* entity, int handle = -1) {
    auto out = ReadBody(entity, handle);
    out.velocity = entity->MoveSpeed();
    out.spin = entity->TurnSpeed();
    return out;
}

// tHandlingData, layout from gta-reversed/plugin-sdk, size 0xE0.
planner::Handling ReadHandling(const void* h) {
    const auto* transmission = static_cast<const uint8_t*>(h) + 0x2C;
    planner::Handling out;
    out.drag = sa::Field<float>(h, 0x10);
    out.traction = sa::Field<float>(h, 0x28);
    std::copy_n(&sa::Field<planner::Gear>(transmission, 0), std::size(out.gears), out.gears);
    out.drive = sa::Field<uint8_t>(transmission, 0x48);
    out.gearCount = sa::Field<uint8_t>(transmission, 0x4A);
    // CalculateDriveAcceleration (0x6D0708) reads the transmission's copy.
    out.flags = sa::Field<uint32_t>(transmission, 0x4C);
    out.engineAcceleration = sa::Field<float>(transmission, 0x50);
    out.engineInertia = sa::Field<float>(transmission, 0x54);
    out.maxVelocity = sa::Field<float>(transmission, 0x58);
    out.maxReverseVelocity = sa::Field<float>(transmission, 0x60);
    out.brake = sa::Field<float>(h, 0x94);
    out.brakeBias = sa::Field<float>(h, 0x98);
    out.steeringLock = sa::Field<float>(h, 0xA0);
    out.tractionLoss = sa::Field<float>(h, 0xA4);
    out.tractionBias = sa::Field<float>(h, 0xA8);
    return out;
}

// CCollisionData: counts at 0x00, pointers from 0x08.
planner::Collision ReadCollision(sa::CEntity* entity) {
    const auto* model = CollisionModel(entity);
    const auto* data = model ? sa::Field<const uint8_t*>(model, 0x2C) : nullptr;  // CColModel::m_pColData
    if (!data) return {};
    planner::Collision out;
    out.spheres = sa::Field<const planner::Sphere*>(data, 0x08);
    out.boxes = sa::Field<const planner::Box*>(data, 0x0C);
    out.vertices = sa::Field<const int16_t(*)[3]>(data, 0x14);
    out.triangles = sa::Field<const uint16_t(*)[4]>(data, 0x18);
    out.sphereCount = sa::Field<uint16_t>(data, 0x00);
    out.boxCount = sa::Field<uint16_t>(data, 0x02);
    out.triangleCount = sa::Field<uint16_t>(data, 0x04);
    const bool valid = out.sphereCount <= 1024 && out.boxCount <= 1024 && out.triangleCount <= 8192 &&
                       (!out.sphereCount || out.spheres) && (!out.boxCount || out.boxes) &&
                       (!out.triangleCount || (out.vertices && out.triangles));
    return valid ? out : planner::Collision{};
}

template <class T, class F>
void ForEach(sa::CPoolHeader* pool, size_t stride, F visit) {
    if (!pool || !pool->objects || !pool->byteMap || pool->size <= 0 || pool->size > 4096) return;
    for (int i = 0; i < pool->size; ++i)
        if (pool->byteMap[i] >= 0) visit(reinterpret_cast<T*>(pool->objects + i * stride));
}

void ReadObjects(sa::CVector center, planner::Scan* scan) {
    constexpr float kRange = 60.f;
    constexpr int16_t kMax = 512;
    enum : uint8_t { kBuilding = 1, kObject = 4, kDummy = 5 };
    // CWorld::FindObjectsKindaColliding (0x568B80). Its sector query at 0x565000 includes each model's bound radius in
    // the 3D test.
    sa::CEntity* objects[kMax]{};
    int16_t count = 0;
    sa::Call<0x568B80>(&center, kRange, false, &count, kMax, objects, true, false, false, true, true);
    if (count >= kMax) planner::sd_objects_full(scan);
    for (auto* entity : std::span(objects, std::clamp<int16_t>(count, 0, kMax))) {
        constexpr uint32_t kUsesCollision = 1;
        if (!entity || !(entity->Flags() & kUsesCollision)) continue;
        const auto type = entity->Type();
        if (type != kBuilding && type != kObject && type != kDummy) continue;
        const auto body = type == kObject ? ReadMoving(static_cast<sa::CPhysical*>(entity)) : ReadBody(entity);
        const auto collision = ReadCollision(entity);
        planner::sd_add_object(scan, &body, type == kBuilding, type == kObject, &collision);
    }
}

}  // namespace

planner::Vehicle ReadVehicle(sa::CVehicle* vehicle) {
    planner::Vehicle out;
    out.body = ReadMoving(vehicle, sa::GetVehicleRef(vehicle));
    if (const void* handling = vehicle->HandlingData()) out.handling = ReadHandling(handling);
    out.neutralHandling = sa::Field<uint32_t>(vehicle, 0x38C) & 8u;
    out.status = vehicle->Status();
    out.steer = vehicle->SteerAngle();
    out.gas = vehicle->GasPedal();
    out.brake = vehicle->BrakePedal();
    out.gear = sa::Field<uint8_t>(vehicle, 0x4B4);
    const auto type = vehicle->VehicleSubClass();
    out.bike = vehicle->IsBike() || type == sa::VEHICLE_TYPE_QUAD;  // short-wheelbase traffic
    out.automobile = type == sa::VEHICLE_TYPE_AUTOMOBILE || type == sa::VEHICLE_TYPE_MTRUCK;
    if (out.automobile) {
        // CAutomobile::m_fIntertiaValue1/2, verified in gta-reversed, used by the transmission.
        out.inertiaRatio = sa::Field<float>(vehicle, 0x808);
        out.inertiaSmooth = sa::Field<float>(vehicle, 0x80C);
    }
    auto* driver = vehicle->Driver();
    out.hasDriver = driver != nullptr;
    out.player = driver && driver->IsPlayer();
    return out;
}

void ReadSurroundings(sa::CVehicle* ego, planner::Scan* scan) {
    ForEach<sa::CVehicle>(sa::VehiclePool(), sa::addr::VehiclePoolElemSize, [&](sa::CVehicle* vehicle) {
        if (vehicle == ego) return;
        const auto record = ReadVehicle(vehicle);
        planner::sd_add_vehicle(scan, &record);
    });
    ForEach<sa::CPed>(sa::PedPool(), sa::addr::PedPoolElemSize, [&](sa::CPed* ped) {
        if (ped->InVehicle() || !ped->IsAlive()) return;
        const auto body = ReadMoving(ped, sa::GetPedRef(ped));
        planner::sd_add_person(scan, &body, ped->IsPlayer());
    });
    ReadObjects(ego->GetPosition(), scan);
}

float GroundBelow(sa::CVector p) {
    // CWorld::FindGroundZFor3DCoord (0x5696C0) only tests buildings.
    bool found = false;
    const float ground = sa::Call<0x5696C0, float>(p.x, p.y, p.z, &found, static_cast<sa::CEntity**>(nullptr));
    return found ? ground : std::numeric_limits<float>::quiet_NaN();
}

}  // namespace selfdrive
