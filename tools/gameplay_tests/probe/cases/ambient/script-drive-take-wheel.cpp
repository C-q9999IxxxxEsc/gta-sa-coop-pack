#include <cmath>

#include "../../Scenario.h"
#include "common/lib/util/Util.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Script.h"

namespace coop::test {
namespace {

constexpr int OP_TASK_CAR_DRIVE_TO_COORD = 0x05D1;
constexpr int OP_TASK_CAR_DRIVE_WANDER = 0x05D2;
constexpr int TASK_CAR_DRIVE_TO_POINT = 710;
constexpr int TASK_CAR_DRIVE_WANDER = 711;
constexpr uint8_t STATUS_PHYSICS = 3;

// Straight, clear section of Grove Street heading west toward Ganton Rd.
constexpr game::CVector kCarStart{2440.0f, -1666.0f, 13.5f};
constexpr float kCarHeading = 90.0f;  // facing west (-X)
constexpr game::CVector kDriveTarget{2370.0f, -1666.0f, 13.5f};

bool HasTaskForVehicle(game::CPlayerPed* me, game::CVehicle* v, int taskType) {
    if (!me || !v || !me->Intelligence()) return false;
    void* mgr = (uint8_t*)me->Intelligence() + 4;
    void* task = game::CallMethod<0x681740, void*>(mgr, taskType);  // CTaskManager::FindActiveTaskByType
    return task && game::Field<game::CVehicle*>(task, 0x0C) == v;
}

}  // namespace

// Reproduces the "555 We Tip" (SCRASH3) script-drive handover stall in live GTA SA 1.0 US:
// 1) CJ rides in the passenger seat of a tracked NetVehicle whose driver seat is vacant (as after G_TAKE_WHEEL),
//    with player controls disabled (SET_PLAYER_CONTROL 0) as during the mission's garage drive.
// 2) Script assigns TASK_CAR_DRIVE_TO_COORD (710). TakeWheelForScript must move CJ into the driver seat, keep
//    the autopilot alive with STATUS_PHYSICS (3) instead of leaving STATUS_PLAYER (0) from CTaskSimpleCarSetPedInAsDriver,
//    and the car must actually drive forward toward the destination while controls remain disabled.
// 3) Repeats the handover with TASK_CAR_DRIVE_WANDER (711) to verify non-point script drive tasks are also rescued.
struct ScriptDriveTakeWheel final : Scenario {
    int vehHandle = -1;
    uint16_t netId = 0;
    uint8_t statusAfterSeat = 255;
    uint8_t carMissionAfterSeat = 0;
    uint8_t statusWander = 255;
    uint8_t carMissionWander = 0;
    bool controlsDisabled = false;
    bool sawDriverTask710 = false;
    bool sawDriverTask711 = false;
    float drivenDist = 0.0f;
    float maxSpeed = 0.0f;
    uint64_t phaseMs = 0;

    bool AllowInVehicle() const override { return true; }

    void ResetCar() {
        auto* me = game::FindPlayerPed(0);
        if (me && me->InVehicle()) {
            game::CVector p = kCarStart;
            game::script::Cmd(game::script::OP_WARP_CHAR_FROM_CAR_TO_COORD)
                .I(fixture.player)
                .F(p.x)
                .F(p.y + 3.0f)
                .F(p.z + 1.0f)
                .Run();
        }
        game::script::Cmd(game::script::OP_SET_CAR_COORDINATES)
            .I(vehHandle)
            .F(kCarStart.x)
            .F(kCarStart.y)
            .F(kCarStart.z)
            .Run();
        game::script::Cmd(game::script::OP_SET_CAR_HEADING).I(vehHandle).F(kCarHeading).Run();
        if (auto* v = game::GetVehicle(vehHandle)) {
            v->MoveSpeed() = {0.0f, 0.0f, 0.0f};
            v->TurnSpeed() = {0.0f, 0.0f, 0.0f};
        }
        game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR_AS_PASSENGER)
            .I(fixture.player)
            .I(vehHandle)
            .I(0)
            .Run();
    }

    void Plan() override {
        fixture.QuietStreet();
        fixture.Teleport({kCarStart.x, kCarStart.y + 3.0f, kCarStart.z});

        Setup("spawn", "spawn vehicle, register NetVehicle, seat CJ as passenger", 10000, [this] {
            if (vehHandle < 0) {
                game::CVector spot = kCarStart;
                if (!fixture.Stream({445}) || !fixture.Ground(spot)) return false;
                vehHandle = fixture.Vehicle(445, spot);
                if (!Expect(vehHandle >= 0, "car spawn failed")) return false;
                game::script::Cmd(game::script::OP_SET_CAR_HEADING).I(vehHandle).F(kCarHeading).Run();
            }
            auto* me = game::FindPlayerPed(0);
            auto* v = game::GetVehicle(vehHandle);
            if (!me || !v) return Expect(false, "lost player or vehicle");
            if (!Vehicles::Instance().Find(v)) {
                if (!me->InVehicle() || me->Vehicle() != v)
                    game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(vehHandle).Run();
                return false;
            }
            netId = Vehicles::Instance().Find(v)->netId;
            // Move CJ to passenger seat with empty driver seat (post-yield handover state).
            ResetCar();
            if (!Expect(me->InVehicle() && me->Vehicle() == v && v->Driver() != me,
                        "failed to seat CJ as passenger"))
                return false;
            // Disable player controls as SCRASH3 ("555 We Tip") does during the garage drive.
            game::script::Cmd(game::script::OP_SET_PLAYER_CONTROL).I(0).I(0).Run();
            controlsDisabled = true;
            // Set initial autopilot state and assign TASK_CAR_DRIVE_TO_COORD while CJ rides as passenger.
            v->VehicleFlagsLo() |= 0x20u;  // simulate engaged handbrake during handover
            v->BrakePedal() = 1.0f;
            game::script::Cmd(OP_TASK_CAR_DRIVE_TO_COORD)
                .I(fixture.player)
                .I(vehHandle)
                .F(kDriveTarget.x)
                .F(kDriveTarget.y)
                .F(kDriveTarget.z)
                .F(15.0f)
                .I(0)
                .I(0)
                .I(2)
                .Run();
            phaseMs = NowMs();
            Record("assigned TASK_CAR_DRIVE_TO_COORD while passenger");
            return true;
        });

        Wait("take-wheel-710", "TakeWheelForScript seats CJ at wheel with STATUS_PHYSICS and cleared handbrake",
             3000, [this] {
                 auto* me = game::FindPlayerPed(0);
                 auto* v = game::GetVehicle(vehHandle);
                 if (!me || !v) return Expect(false, "lost player or vehicle");
                 if (v->Driver() != me) return false;
                 sawDriverTask710 = HasTaskForVehicle(me, v, TASK_CAR_DRIVE_TO_POINT);
                 statusAfterSeat = v->Status();
                 carMissionAfterSeat = game::Field<uint8_t>(v, 0x3BA);
                 if (!Expect(statusAfterSeat == STATUS_PHYSICS,
                             "vehicle status was not STATUS_PHYSICS (3) after taking wheel"))
                     return false;
                 if (!Expect((v->VehicleFlagsLo() & 0x20u) == 0,
                             "handbrake stayed engaged after taking wheel"))
                     return false;
                 phaseMs = NowMs();
                 Record("seated as driver with STATUS_PHYSICS");
                 return true;
             });

        Wait("drive-progress-710", "scripted car drives at least 15m west while controls remain disabled",
             8000, [this] {
                 auto* me = game::FindPlayerPed(0);
                 auto* v = game::GetVehicle(vehHandle);
                 if (!me || !v) return Expect(false, "lost player or vehicle");
                 auto pos = v->GetPosition();
                 float dx = kCarStart.x - pos.x;
                 float dist = std::hypot(pos.x - kCarStart.x, pos.y - kCarStart.y);
                 float spd = v->MoveSpeed().Length() * 50.0f;
                 if (dist > drivenDist) drivenDist = dist;
                 if (spd > maxSpeed) maxSpeed = spd;
                 // Fail fast if status reverted to STATUS_PLAYER (0) while car mission is active.
                 if (game::Field<uint8_t>(v, 0x3BA) != 0 && v->Status() == 0 && NowMs() - phaseMs > 250) {
                     return Expect(false, "vehicle reverted to STATUS_PLAYER (0) while autopilot active");
                 }
                 if (dx >= 15.0f && dist >= 15.0f) {
                     Record("driven 15m under script autopilot");
                     return true;
                 }
                 return false;
             });

        Wait("take-wheel-711", "TASK_CAR_DRIVE_WANDER also moves CJ to driver seat with STATUS_PHYSICS",
             4000, [this] {
                 auto* me = game::FindPlayerPed(0);
                 auto* v = game::GetVehicle(vehHandle);
                 if (!me || !v) return Expect(false, "lost player or vehicle");
                 if (!sawDriverTask711) {
                     ResetCar();
                     v->VehicleFlagsLo() |= 0x20u;
                     game::script::Cmd(OP_TASK_CAR_DRIVE_WANDER)
                         .I(fixture.player)
                         .I(vehHandle)
                         .F(15.0f)
                         .I(2)
                         .Run();
                     sawDriverTask711 = true;
                     Record("assigned TASK_CAR_DRIVE_WANDER while passenger");
                     return false;
                 }
                 if (v->Driver() != me) return false;
                 statusWander = v->Status();
                 carMissionWander = game::Field<uint8_t>(v, 0x3BA);
                 if (!Expect(statusWander == STATUS_PHYSICS,
                             "vehicle status was not STATUS_PHYSICS (3) for TASK_CAR_DRIVE_WANDER"))
                     return false;
                 Record("seated as driver for TASK_CAR_DRIVE_WANDER");
                 return true;
             });
    }

    void Observe() override {
        if (auto* v = game::GetVehicle(vehHandle)) {
            auto pos = v->GetPosition();
            float dist = std::hypot(pos.x - kCarStart.x, pos.y - kCarStart.y);
            float spd = v->MoveSpeed().Length() * 50.0f;
            if (dist > drivenDist) drivenDist = dist;
            if (spd > maxSpeed) maxSpeed = spd;
        }
    }

    void Reset() override {
        if (controlsDisabled) {
            game::script::Cmd(game::script::OP_SET_PLAYER_CONTROL).I(0).I(1).Run();
            controlsDisabled = false;
        }
    }

    void Details(std::ostream& out) const override {
        auto* v = game::GetVehicle(vehHandle);
        out << ",\"net_id\":" << netId
            << ",\"veh_status\":" << (v ? int(v->Status()) : -1)
            << ",\"car_mission\":" << (v ? int(game::Field<uint8_t>(v, 0x3BA)) : -1)
            << ",\"status_after_seat\":" << int(statusAfterSeat)
            << ",\"mission_after_seat\":" << int(carMissionAfterSeat)
            << ",\"status_wander\":" << int(statusWander)
            << ",\"mission_wander\":" << int(carMissionWander)
            << ",\"task710_on_driver\":" << int(sawDriverTask710)
            << ",\"handbrake\":" << (v ? int((v->VehicleFlagsLo() & 0x20u) != 0) : -1);
    }

    void Metrics(std::ostream& out) const override {
        out << ",\"driven_m\":" << drivenDist << ",\"max_speed_mps\":" << maxSpeed;
    }
};

static Registration<ScriptDriveTakeWheel> scriptDriveTakeWheel(__FILE__);

}  // namespace coop::test
