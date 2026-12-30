#include <windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include "host.h"
#include "hooks.h"
#include "PlayerSteering.h"
#include "gps/Gps.h"
#include "gps/GpsLogic.h"

namespace selfdrive::host {
void Log(const char* fmt, ...) {
    wchar_t path[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, path);
    if (!n || n + 16 >= MAX_PATH) return;
    wcscpy(path + n, L"SelfDriving.log");
    if (FILE* f = _wfopen(path, L"a")) {
        va_list args;
        va_start(args, fmt);
        std::vfprintf(f, fmt, args);
        va_end(args);
        std::fputc('\n', f);
        std::fclose(f);
    }
}

namespace {
using namespace sa;
using hooks::Patch;
namespace gps = coop::gps;
constexpr uintptr_t kCarInput = 0x6AD690;
constexpr uintptr_t kDrawBlips = 0x588050;
constexpr uintptr_t kCarSlot = 0x871180, kMonsterSlot = 0x871838;
bool radar = false;
gps::logic::ArrivalTracker arrival;

// One local car, never a remote mirror or a traffic vehicle. A cancelled
// command stays cancelled until Release, even for a one-frame manual tap.
struct Command {
    int handle = -1;
    bool active = false;
    uint64_t updated = 0;
    drive::ControlOverride control{};
} command;

bool CanDelegate(CVehicle* car) {
    if (!car || car->Status() != 0 || !car->Driver() || car->Driver() != FindPlayerPed(0) ||
        car != Call<0x56E0D0, CVehicle*>(0, false) || !(car->VehicleFlagsLo() & 16) ||
        (Field<uint8_t>(car, 0x42D) & 2)) return false;
    const int type = car->VehicleSubClass();
    if (type != VEHICLE_TYPE_AUTOMOBILE && type != VEHICLE_TYPE_MTRUCK) return false;
    const auto slot = reinterpret_cast<uintptr_t>(car->vtable) + 0x60;
    if (slot != (type == VEHICLE_TYPE_AUTOMOBILE ? kCarSlot : kMonsterSlot)) return false;
    constexpr uintptr_t pad = addr::Pads;
    return PlayerControlsEnabled() && !Ref<uint8_t>(pad + 0x118) && // forced braking
           !Ref<int16_t>(pad + 0x1E) && !Ref<int16_t>(pad + 0x20) && // exit, gas
           !Ref<int16_t>(pad + 0x1C) && !Ref<int16_t>(pad + 0x0C) && // brake, handbrake
           std::abs(int(Ref<int16_t>(pad))) <= 24;
}

void __fastcall Input(CVehicle* car, void* edx, uint8_t player) {
    CoopFullSteerCar = nullptr;
    using Original = void(__fastcall*)(CVehicle*, void*, uint8_t);
    reinterpret_cast<Original>(kCarInput)(car, edx, player);
    if (player || !command.active || GetVehicleRef(car) != command.handle) return;
    if (!CanDelegate(car) || (car->VehicleFlagsLo() & 0x20)) {
        command.active = false;
        return;
    }
    if (GetTickCount64() - command.updated > 250) return;
    const auto& c = command.control;
    float lock = car->SteeringLockRad();
    car->SteerAngle() = std::clamp(c.steerAngle, -lock, lock);
    car->GasPedal() = std::clamp(c.gasPedal, -1.f, 1.f);
    car->BrakePedal() = std::clamp(c.brakePedal, 0.f, 1.f);
    if (c.handbrake) car->VehicleFlagsLo() |= 0x20;
    CoopFullSteerCar = car;
}

int __cdecl Submit(int handle, const drive::ControlOverride* control) {
    if (!control || handle < 0 || (!command.active && handle == command.handle)) return 0;
    auto* car = GetVehicle(handle);
    if (!IsVehicleValid(car) || !CanDelegate(car) ||
        Ref<uintptr_t>(reinterpret_cast<uintptr_t>(car->vtable) + 0x60) != uintptr_t(&Input)) return 0;
    command = {handle, true, GetTickCount64(), *control};
    return 1;
}

void __cdecl Release(int handle) {
    if (handle >= 0 && command.handle != handle) return;
    CoopFullSteerCar = nullptr;
    command = {};
}

void __cdecl Blips() {
    if (InGameplay()) gps::DrawRoute(nullptr, nullptr);
    Call<kDrawBlips>();
}
} // namespace

Services Install(const Config& cfg, uintptr_t image) {
    auto site = [image](uintptr_t address) { return image + (address - 0x400000); };
    radar = false;
    // Never let the planner drive a provisional straight line on a relocated map.
    if (Ref<uint8_t>(site(0x491483)) != 0xB9 || Ref<uint32_t>(site(0x491484)) != 0x96F050) {
        Log("Standalone disabled: ThePaths moved");
        return {};
    }
    if (cfg.drawGps) {
        Patch draw[] = {Patch::Branch(site(0x58AA2D), 0xE9, site(kDrawBlips), uintptr_t(&Blips))};
        radar = hooks::Install(draw);
        if (!radar) Log("Radar disabled: conflict at 0x58AA2D");
    }
    auto factor = Patch::Branch(site(coop::kPlayerSteerFactorAt), 0xE8, 0, uintptr_t(&CoopPlayerSteerStub));
    factor.size = 6;
    std::memcpy(factor.before.data(), coop::kPlayerSteerFactorCode, 6);
    factor.after[5] = 0x90;
    Patch controls[] = {Patch::Pointer(site(kCarSlot), kCarInput, uintptr_t(&Input)),
                        Patch::Pointer(site(kMonsterSlot), kCarInput, uintptr_t(&Input)), factor};
    if (!hooks::Install(controls)) {
        Log("Driver disabled: input or steering conflict (0x871180, 0x871838, 0x6B2A2E)");
        return {nullptr, true};
    }
    Log("Standalone: controls installed, radar=%d", int(radar));
    static const drive::Api api{sizeof(drive::Api), drive::Version, sizeof(drive::RoadPoint),
        gps::CopyWaypointRoute, gps::PlanRoadRouteNow, gps::FindNearestRoadPoint, Submit, Release};
    return {&api, true};
}

void TickGps(const Config& cfg, bool reset) {
    if (reset) {
        gps::Reset();
        arrival.Reset();
        Release(-1);
        return;
    }
    gps::Process(true, radar, gps::logic::kRed);
    if (!cfg.autoClearWaypoint) return;
    auto* me = FindPlayerPed(0);
    auto* car = me->VehicleIfIn();
    auto pos = car ? car->GetPosition() : me->GetPosition();
    auto& pin = Ref<int32_t>(addr::MenuManager + 0x2C);
    gps::logic::ArrivalInput in{};
    in.hasLocalWaypoint = GetMapWaypoint(in.wpPos.x, in.wpPos.y);
    in.localBlipHandle = pin;
    in.playerPos = {pos.x, pos.y};
    in.inVehicle = car != nullptr;
    in.inInterior = me->AreaCode() || Ref<int32_t>(0xB72914);
    in.inCutscene = Ref<uint8_t>(0xB5F851) != 0;
    in.nowMs = GetTickCount64();
    in.otherLevel = car && gps::WaypointOnOtherLevel(pos, in.wpPos);
    if (gps::logic::StepWaypointArrival(arrival, in)) {
        Call<0x587CE0>(pin);
        pin = 0;
    }
}
} // namespace selfdrive::host
