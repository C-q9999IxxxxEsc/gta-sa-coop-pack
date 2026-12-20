#include "RideRecorder.h"

#include <cmath>
#include <iomanip>
#include <type_traits>

#include "features/waypoint/Gps.h"

namespace coop::test {
namespace {
using namespace game;
constexpr float kVehicles = 100.f, kPeds = 60.f, kObjects = 60.f;
constexpr int16_t kMaxObjects = 512;

void Number(std::ostream& out, double value) {
    out << (std::isfinite(value) ? value : 0.0);
}

void Vector(std::ostream& out, CVector v) {
    out << '[';
    Number(out, v.x);
    out << ',';
    Number(out, v.y);
    out << ',';
    Number(out, v.z);
    out << ']';
}

void Pose(std::ostream& out, CEntity* e) {
    out << "\"model\":" << e->ModelIndex() << ",\"pos\":";
    Vector(out, e->GetPosition());
    out << ",\"heading_rad\":";
    Number(out, e->GetHeading());
    if (auto* m = e->Matrix()) {
        out << ",\"forward\":";
        Vector(out, m->forward);
        out << ",\"right\":";
        Vector(out, m->right);
        out << ",\"up\":";
        Vector(out, m->up);
    }
}

void Motion(std::ostream& out, CPhysical* e) {
    Pose(out, e);
    out << ",\"vel_mps\":";
    Vector(out, e->MoveSpeed() * 50.f);
    out << ",\"turn_rad_s\":";
    Vector(out, e->TurnSpeed() * 50.f);
}

template<class T, class Emit>
void Nearby(std::ostream& out, CPoolHeader* pool, int stride, CVector origin, float radius, T* exclude, Emit emit) {
    if (!pool) {
        out << "null";
        return;
    }
    out << '[';
    bool first = true;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* e = reinterpret_cast<T*>(pool->objects + i * stride);
        if (e == exclude || (e->GetPosition() - origin).Length2D() > radius) continue;
        if constexpr (std::is_same_v<T, CPed>)
            if (e->InVehicle() || e->Health() <= 0.f) continue;
        if (!first) out << ',';
        first = false;
        emit(e);
    }
    out << ']';
}
}  // namespace

void RideRecorder::Start(const std::string& runId) {
    std::ifstream request("record-world.txt");
    if (!(request >> run) || run != runId) return;
    world.open("world.jsonl");
    routes.open("routes.jsonl");
    models.open("models.jsonl");
    for (auto* out : {&world, &routes, &models}) *out << std::setprecision(9);
}

void RideRecorder::Close() {
    if (!world.is_open()) return;
    world.close();
    routes.close();
    models.close();
}

void RideRecorder::Route(uint32_t now) {
    auto ids = gps::DebugRouteAddrs(false);
    if (!gps::DebugState().waypoint.active) ids.clear();
    if (route && ids == previous) return;
    std::vector<drive::RoadPoint> points(ids.size());
    drive::RouteMeta meta{};
    auto n = gps::CopyWaypointRoute(points.data(), static_cast<uint32_t>(points.size()), &meta);
    routes << "{\"run_id\":\"" << run << "\",\"route\":" << ++route << ",\"game_ms\":" << now
           << ",\"target\":[" << meta.targetX << ',' << meta.targetY << "],\"reach\":" << meta.reach
           << ",\"nodes\":[";
    for (uint32_t i = 0; i < n; ++i) {
        const auto& p = points[i];
        routes << (i ? "," : "") << "{\"id\":" << ids[i] << ",\"pos\":";
        Vector(routes, {p.x, p.y, p.z});
        if (i + 1 < n)
            routes << ",\"gps_offset_m\":" << p.laneOffset << ",\"gps_forward\":" << int(p.forwardLanes)
                   << ",\"gps_opposite\":" << int(p.oppositeLanes);
        routes << '}';
    }
    routes << "]}\n";
    previous = std::move(ids);
}

void RideRecorder::Model(CEntity* e) {
    if (!seen.insert(e->ModelIndex()).second) return;
    models << "{\"run_id\":\"" << run << "\",\"model\":" << e->ModelIndex() << ",\"bounds\":";
    // CEntity::GetColModel, local min/max about the entity origin (1.0 US 45306B..453098).
    if (auto* col = CallMethod<0x535300, void*>(e)) {
        models << '[';
        Vector(models, Field<CVector>(col, 0));
        models << ',';
        Vector(models, Field<CVector>(col, 12));
        models << ']';
    } else models << "null";
    if (e->IsVehicle()) {
        auto* v = static_cast<CVehicle*>(e);
        models << ",\"subclass\":" << v->VehicleSubClass() << ",\"mass_kg\":" << v->Mass();
        // 1.0 US 6B2693, 6B280C, 6B29B2, 6A51C1..6A5208, 6D6C9E. Braking
        // is the converted handling coefficient, not measured stopping performance.
        if (auto* h = Field<void*>(v, 0x384)) {
            models << ",\"steering_lock_deg\":";
            Number(models, Field<float>(h, 0xA0));
            models << ",\"traction_multiplier\":";
            Number(models, Field<float>(h, 0x28));
            models << ",\"traction_loss\":";
            Number(models, Field<float>(h, 0xA4));
            models << ",\"traction_bias\":";
            Number(models, Field<float>(h, 0xA8));
            models << ",\"brake_coefficient\":";
            Number(models, Field<float>(h, 0x94));
            models << ",\"brake_bias\":";
            Number(models, Field<float>(h, 0x98));
            const float brake = Field<float>(h, 0x94);
            models << ",\"max_braking_mps2\":";
            Number(models, brake * 10000.f);
            models << ",\"drag_multiplier\":";
            Number(models, Field<float>(h, 0x10));
            auto* transmission = static_cast<uint8_t*>(h) + 0x2C;
            models << ",\"engine_acceleration\":";
            Number(models, Field<float>(transmission, 0x50));
            models << ",\"engine_inertia\":";
            Number(models, Field<float>(transmission, 0x54));
            models << ",\"max_velocity_mps\":";
            Number(models, Field<float>(transmission, 0x58) * 50.f);
            models << ",\"max_reverse_velocity_mps\":";
            Number(models, Field<float>(transmission, 0x60) * 50.f);
            const auto driveType = Field<uint8_t>(transmission, 0x48);
            const auto gearCount = Field<uint8_t>(transmission, 0x4A);
            const auto handlingFlags = Field<uint32_t>(h, 0xD0);
            models << ",\"drive_type\":" << int(driveType)
                   << ",\"gear_count\":" << int(gearCount)
                   << ",\"boost_multiplier\":" << ((handlingFlags & 1u) ? 5 : (handlingFlags & 2u) ? 4 : 3)
                   << ",\"transmission_gears\":[";
            for (int gear = 0; gear < 6; ++gear) {
                const auto* data = transmission + gear * 0x0C;
                models << (gear ? ",[" : "[");
                Number(models, Field<float>(data, 0x00) * 50.f);
                models << ',';
                Number(models, Field<float>(data, 0x04) * 50.f);
                models << ',';
                Number(models, Field<float>(data, 0x08) * 50.f);
                models << ']';
            }
            models << ']';
        }
    }
    models << "}\n";
}

void RideRecorder::Vehicle(CVehicle* v) {
    Model(v);
    world << "{\"id\":" << GetVehicleRef(v) << ',';
    Motion(world, v);
    world << ",\"speed_mps\":";
    Number(world, v->MoveSpeed().Length2D() * 50.f);
    world << ",\"health\":";
    Number(world, v->Health());
    world << ",\"driver\":" << int(v->Driver() != nullptr) << ",\"siren\":" << int(v->SirenOn())
          << ",\"steer_rad\":";
    Number(world, v->SteerAngle());
    world << ",\"gas\":";
    Number(world, v->GasPedal());
    world << ",\"brake\":";
    Number(world, v->BrakePedal());
    world << ",\"status\":" << int(v->Status());
    world << ",\"gear\":" << int(Field<uint8_t>(v, 0x4B4));
    if (v->VehicleSubClass() == 0 || v->VehicleSubClass() == 1) {
        world << ",\"transmission_inertia_ratio\":";
        Number(world, Field<float>(v, 0x808));
        world << ",\"transmission_accel_smooth\":";
        Number(world, Field<float>(v, 0x80C));
    }
    // 42E9E2..42EB43: packed CCarPathLink addresses and signed lane indices.
    // Raw hints only: even an occupied vehicle may not be following these links.
    if (v->Driver())
        world << ",\"autopilot_raw\":{\"link\":" << Field<uint16_t>(v, 0x3A4)
              << ",\"next_link\":" << Field<uint16_t>(v, 0x3A6)
              << ",\"lane\":" << int(Field<int8_t>(v, 0x3B7))
              << ",\"next_lane\":" << int(Field<int8_t>(v, 0x3B8)) << '}';
    world << '}';
}

void RideRecorder::Sample(uint32_t now, uint32_t elapsed, CVehicle* car, const askride::probe::State& ride,
                          const askride::probe::Plan* plan) {
    if (!world.is_open() || !car || (frame && elapsed == lastTime)) return;
    // Keep every distinct game tick. Dropping even one brake pulse changes a rollout.
    lastTime = elapsed;
    Route(now);
    world << "{\"version\":1,\"run_id\":\"" << run << "\",\"frame\":" << frame++
          << ",\"game_ms\":" << now << ",\"elapsed_ms\":" << elapsed << ",\"dt_s\":";
    Number(world, game::TimeStep()/50.f);
    world
          << ",\"route\":" << route
          << ",\"phase\":" << int(ride.phase) << ",\"repositions\":" << ride.repositionCount << ",\"ego\":";
    Vehicle(car);
    world << ",\"command\":{\"steer_rad\":";
    Number(world, ride.steerAngle);
    world << ",\"gas\":";
    Number(world, ride.gasPedal);
    world << ",\"brake\":";
    Number(world, ride.brakePedal);
    world << ",\"handbrake\":" << int(ride.handbrake) << ",\"target_mps\":";
    Number(world, ride.targetSpeedMps);
    world << ",\"recovery\":" << int(ride.recoveryStage);
    if (plan) {
        world << ",\"decision\":" << plan->decision << ",\"rays_m\":[";
        for (int i = 0; i < 7; ++i) world << (i ? "," : "") << plan->rays[i];
        world << ']';
    }
    auto here = car->GetPosition();
    world << "},\"vehicles\":";
    Nearby(world, VehiclePool(), kVehiclePoolElemSize, here, kVehicles, car, [this](CVehicle* v) { Vehicle(v); });
    world << ",\"pedestrians\":";
    Nearby<CPed>(world, PedPool(), kPedPoolElemSize, here, kPeds, nullptr, [this](CPed* p) {
        Model(p);
        world << "{\"id\":" << GetPedRef(p) << ',';
        Motion(world, p);
        world << ",\"player\":" << int(p->IsPlayer()) << '}';
    });

    // Match the live planner's bounding-sphere query, including IPL dummies.
    CEntity* objects[kMaxObjects]{};
    int16_t count = 0;
    Call<0x568B80>(&here, kObjects, false, &count, kMaxObjects, objects, true, false, false, true, true);
    world << ",\"objects\":[";
    for (int i = 0; i < count; ++i) {
        auto* e = objects[i];
        Model(e);
        world << (i ? "," : "") << "{\"type\":" << int(e->Type()) << ",\"collision\":" << (e->Flags() & 1u) << ',';
        Pose(world, e);
        if (e->IsObject()) {
            world << ",\"vel_mps\":";
            Vector(world, static_cast<CObject*>(e)->MoveSpeed() * 50.f);
        }
        world << '}';
    }
    world << "],\"coverage\":{\"vehicles_m\":" << kVehicles << ",\"pedestrians_m\":" << kPeds
          << ",\"objects_m\":" << kObjects << ",\"objects_at_capacity\":" << int(count == kMaxObjects) << "}}\n";
}
}  // namespace coop::test
