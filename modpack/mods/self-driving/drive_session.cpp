#include "drive_session.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cmath>
#include <utility>

#include "game_sa.h"
#include "hud.h"
#include "ini_text.h"
#include "planner_driver.h"
#include "recorder.h"
#include "waypoint.h"
#include "../../../src/client/shared/api/VehicleDriveApi.h"

namespace selfdrive {
namespace {

using namespace sa;

constexpr uint32_t kGreen = 0x8ED498, kAmber = 0xE8C266, kOrange = 0xE8A848;
constexpr uint32_t kRecordAfterTakeoverMs = 10000;

enum class Phase : uint8_t {
    Off = 0,
    Passenger,  // driven for another mod through the API
    Driving,    // the player's own car
    Stopping,   // arrived, braking to a stop
    TakenOver,  // the player drives, only the recording continues
};

struct Session {
    Phase phase = Phase::Off;
    int vehHandle = -1;
    bool hurry = false;
    bool refreshRoute = false;
    bool roadClosed = false;  // why it stops
    DriveTarget target{};
    PlannerDriverState driver{};
    PlannerStepResult last{};
    Takeover takeover = Takeover::None;
    uint32_t takenOverMs = 0;
};

struct Key {
    bool down = false;
    bool Pressed(int vk, bool focused) {
        const bool now = vk > 0 && focused && (GetAsyncKeyState(vk) & 0x8000) != 0;
        const bool pressed = now && !down;
        down = now;
        return pressed;
    }
};

Config g_cfg;
Session g_session;
RideRecorder g_recorder;
HudToast g_toast;
bool g_running = false;
CPed* g_lastPlayer = nullptr;
uint32_t g_lastMs = 0;
Key g_autoKey, g_hurryKey, g_recordKey;
uint32_t g_probeKeys = 0;
DWORD g_probeTick = 0;

const drive::Api* g_npcApi = nullptr;
const drive::Api* g_playerApi = nullptr;

void BindDriveApis() {
    if (g_npcApi || g_playerApi) return;
    HMODULE coop = GetModuleHandleW(L"coop.asi");
    if (!coop) coop = GetModuleHandleW(L"coop.dll");
    if (!coop) return;
    g_npcApi = drive::Bind(reinterpret_cast<drive::GetApi>(GetProcAddress(coop, "CoopGetVehicleDriveApiV1")));
    g_playerApi = drive::Bind(reinterpret_cast<drive::GetApi>(GetProcAddress(coop, "CoopGetPlayerDriveApiV1")));
}

const drive::Api* SessionApi() { return g_session.phase == Phase::Passenger ? g_npcApi : g_playerApi; }

void Toast(const char* text, uint32_t color, uint32_t ms = 2200) { g_toast = {text, color, TimeMs() + ms}; }

void ArmRecorder() { g_recorder.Arm(size_t(g_cfg.maxLogMiB) * 1024 * 1024); }

void EndSession(const char* message = nullptr, uint32_t color = kAmber) {
    if (g_session.phase == Phase::Off) return;
    g_recorder.EndTrip();
    if (const auto* api = SessionApi()) api->clearControlOverride(g_session.vehHandle);
    g_session = Session{};
    if (message) Toast(message, color);
}

void Step(CVehicle* vehicle, RideDriveMode mode, uint32_t now) {
    g_session.last = TickLivePlannerDriver(vehicle, g_session.vehHandle, mode, g_session.target, g_cfg,
                                           g_recorder.Enabled() ? &g_recorder : nullptr, g_session.driver,
                                           SessionApi(), now, g_session.refreshRoute, g_session.takeover);
    g_session.refreshRoute = false;
}

// The arrival radius ignores height, so a pin under a bridge must not end the trip on top of it.
bool DestinationOnOtherLevel(CVehicle* vehicle) {
    const auto& driver = g_session.driver;
    return driver.hasRoute && !driver.route.empty() &&
           std::fabs(vehicle->GetPosition().z - driver.route.back().z) > drive::kDeckTolerance;
}

bool AtClosedRoad(CVehicle* vehicle) {
    const CVector pos = vehicle->GetPosition();
    return selfdrive::AtClosedRoad(g_session.driver, {pos.x, pos.y, pos.z}, vehicle->MoveSpeed().Length() * 50.f);
}

float DistanceToTarget(CVehicle* vehicle) {
    const CVector pos = vehicle->GetPosition();
    return WaypointDistance(pos.x, pos.y, g_session.target.x, g_session.target.y);
}

void SetTarget(float x, float y) {
    g_session.target = {x, y, true};
    ResetPlannerDriverState(g_session.driver);
    g_session.refreshRoute = true;
}

void TakeOver(Takeover how, uint32_t now) {
    if (!g_recorder.Recording()) {
        EndSession("AI DRIVE OFF - MANUAL CONTROL");
        return;
    }
    if (g_playerApi) g_playerApi->clearControlOverride(g_session.vehHandle);
    g_session.phase = Phase::TakenOver;
    g_session.takeover = how;
    g_session.takenOverMs = now;
    Toast("AI DRIVE OFF - RECORDING 10 S MORE", kAmber);
}

void StartPlayerDrive(CPed* me) {
    CVehicle* vehicle = me->InVehicle() ? me->Vehicle() : nullptr;
    if (!vehicle || !IsVehicleValid(vehicle) || vehicle->Driver() != me) return;
    EndSession();
    float x{}, y{};
    const CVector pos = vehicle->GetPosition();
    const int type = vehicle->VehicleSubClass();
    const char* error = nullptr;
    if (!g_playerApi) error = "AI DRIVE REQUIRES UPDATED COOP.ASI";
    else if (type != VEHICLE_TYPE_AUTOMOBILE && type != VEHICLE_TYPE_MTRUCK) error = "AI DRIVE REQUIRES A CAR";
    else if (!GetMapWaypoint(x, y)) error = "SET A MAP WAYPOINT FIRST";
    else if (HasArrivedAtWaypoint(WaypointDistance(pos.x, pos.y, x, y), g_cfg.arrivalRadius)) error = "ALREADY AT WAYPOINT";
    if (error) {
        Toast(error, kAmber);
        return;
    }
    g_session.phase = Phase::Driving;
    g_session.vehHandle = GetVehicleRef(vehicle);
    SetTarget(x, y);
}

// Follow changes to the map pin. Returns false when the trip ended.
bool UpdateWaypoint(CVehicle* vehicle) {
    float x{}, y{};
    const bool present = GetMapWaypoint(x, y);
    switch (ClassifyWaypointState(present, true, DistanceToTarget(vehicle), g_cfg.arrivalRadius,
                                  g_cfg.waypointAutoClearGraceRadius)) {
        case WaypointState::Present:
            if (WaypointDistance(x, y, g_session.target.x, g_session.target.y) > 15.f) {
                SetTarget(x, y);
                g_session.phase = Phase::Driving;
                g_session.roadClosed = false;
            }
            return true;
        case WaypointState::MissingAutoClearedAtArrival:
            g_session.phase = Phase::Stopping;
            return true;
        default:
            if (g_session.phase == Phase::Stopping) return true;
            EndSession("WAYPOINT CLEARED - AI DRIVE OFF");
            return false;
    }
}

void TickPlayerSession(CPed* me, uint32_t now, bool hurryPressed) {
    CVehicle* vehicle = GetVehicle(g_session.vehHandle);
    if (!vehicle || !IsVehicleValid(vehicle) || !me->InVehicle() || me->Vehicle() != vehicle ||
        vehicle->Driver() != me || vehicle->Health() <= 250.f) {
        EndSession(g_session.phase == Phase::TakenOver ? nullptr : "AI DRIVE OFF");
        return;
    }
    if (hurryPressed && g_session.phase == Phase::Driving) g_session.hurry = !g_session.hurry;
    const auto driveMode = g_session.hurry ? RideDriveMode::DrivingHurry : RideDriveMode::DrivingNormal;

    if (g_session.phase == Phase::TakenOver) {
        if (now - g_session.takenOverMs >= kRecordAfterTakeoverMs || !g_recorder.Enabled()) EndSession();
        else Step(vehicle, driveMode, now);
        return;
    }

    if (!UpdateWaypoint(vehicle)) return;
    if (g_session.phase == Phase::Driving && !DestinationOnOtherLevel(vehicle) &&
        HasArrivedAtWaypoint(DistanceToTarget(vehicle), g_cfg.arrivalRadius)) {
        g_session.phase = Phase::Stopping;
    } else if (g_session.phase == Phase::Driving && AtClosedRoad(vehicle)) {
        g_session.phase = Phase::Stopping;
        g_session.roadClosed = true;
    }
    const bool stopping = g_session.phase == Phase::Stopping;
    if (stopping) g_recorder.EndTrip();
    Step(vehicle, stopping ? RideDriveMode::HoldStopped : driveMode, now);

    if (!g_session.last.usingDirectPhysics) TakeOver(Takeover::ManualInput, now);
    else if (stopping && vehicle->MoveSpeed().Length() * 50.f < .25f) {
        EndSession(g_session.roadClosed ? "ROAD CLOSED - CAN'T GET CLOSER" : "ARRIVED - AI DRIVE OFF");
    }
}

HudPanel BuildPanel() {
    HudPanel panel;
    const bool recording = g_recorder.Recording();
    if (g_session.phase == Phase::TakenOver) {
        panel.title = "MANUAL - REC";
        return panel;
    }
    if (g_session.phase != Phase::Driving && g_session.phase != Phase::Stopping) return panel;
    CVehicle* vehicle = GetVehicle(g_session.vehHandle);
    if (!vehicle) return panel;
    panel.title = recording ? "AI DRIVE - REC" : "AI DRIVE";
    panel.badgeColor = g_session.hurry ? kAmber : kGreen;
    if (g_session.phase == Phase::Stopping) {
        panel.badge = "STOPPING";
    } else {
        panel.badge = (g_session.hurry ? "HURRY " : "EN ROUTE ") +
                      std::to_string(int(DistanceToTarget(vehicle) + .5f)) + "m";
        if (g_cfg.hurryKey)
            panel.actions.emplace_back(ini::KeyLabel(g_cfg.hurryKey), g_session.hurry ? "Slow Down" : "Hurry Up!");
    }
    panel.actions.emplace_back(ini::KeyLabel(g_cfg.autoDriveKey), "Take Control");
    return panel;
}

// In co-op the world keeps running behind the map, so hold the car while the player moves the pin.
void HoldWhileInMenu() {
    if (g_session.phase == Phase::Off) return;
    g_recorder.Pause();
    if (g_session.phase == Phase::TakenOver) return;
    if (const auto* api = SessionApi()) {
        const drive::ControlOverride hold{0.f, 0.f, 1.f, 1u, {}};
        api->setControlOverride(g_session.vehHandle, &hold);
    }
}

uint8_t __cdecl ApiRunning() { return g_running && g_cfg.enabled; }

uint8_t __cdecl ApiAvailable() {
    BindDriveApis();
    return g_npcApi != nullptr;
}

void __cdecl ApiArrival(float* radius, float* graceRadius) {
    *radius = g_cfg.arrivalRadius;
    *graceRadius = g_cfg.waypointAutoClearGraceRadius;
}

void __cdecl ApiDrive(const api::Command* command, api::Status* out) {
    *out = {};
    if (!ApiRunning() || !ApiAvailable()) return;
    CVehicle* vehicle = GetVehicle(command->vehHandle);
    if (!vehicle || !IsVehicleValid(vehicle)) return;
    if (g_session.phase != Phase::Passenger || g_session.vehHandle != command->vehHandle) {
        EndSession();
        g_session.phase = Phase::Passenger;
        g_session.vehHandle = command->vehHandle;
    }
    if (command->newTrip) ResetPlannerDriverState(g_session.driver);
    g_session.target = {command->targetX, command->targetY, command->hasTarget != 0};
    g_session.refreshRoute = command->refreshRoute != 0;
    Step(vehicle, static_cast<RideDriveMode>(command->mode), command->nowMs);

    const auto& step = g_session.last;
    out->inControl = step.usingDirectPhysics;
    out->onGpsRoute = step.usingGpsRoute;
    out->handbrake = step.handbrake;
    out->recording = g_recorder.Recording();
    out->destinationOnOtherLevel = DestinationOnOtherLevel(vehicle);
    out->atClosedRoad = AtClosedRoad(vehicle);
    out->routeNodes = uint32_t(g_session.driver.route.size());
    out->steerAngle = step.steerAngle;
    out->gasPedal = step.gasPedal;
    out->brakePedal = step.brakePedal;
    out->targetSpeedMps = step.targetSpeedMps;
}

void __cdecl ApiEndTrip() {
    if (g_session.phase == Phase::Passenger) g_recorder.EndTrip();
}

void __cdecl ApiRelease(int32_t vehHandle) {
    if (g_session.phase == Phase::Passenger && g_session.vehHandle == vehHandle) EndSession();
}

const api::Api kApi = {sizeof(api::Api), api::kVersion, &ApiRunning, &ApiAvailable, &ApiArrival,
                       &ApiDrive,        &ApiEndTrip,   &ApiRelease};

static_assert(uint32_t(api::Mode::Hold) == uint32_t(RideDriveMode::HoldStopped) &&
              uint32_t(api::Mode::Normal) == uint32_t(RideDriveMode::DrivingNormal) &&
              uint32_t(api::Mode::Hurry) == uint32_t(RideDriveMode::DrivingHurry) &&
              uint32_t(api::Mode::PulledOver) == uint32_t(RideDriveMode::PulledOver));

}  // namespace

void InitDriving(const Config& cfg) {
    g_cfg = cfg;
    g_session = Session{};
    g_recorder.Stop();
    g_npcApi = g_playerApi = nullptr;
    g_running = true;
    if (cfg.enabled && cfg.debugLogging) ArmRecorder();
}

void ReloadDrivingConfig(const Config& cfg) {
    const bool armedByConfig = g_cfg.enabled && g_cfg.debugLogging;
    g_cfg = cfg;
    if (!cfg.enabled) EndSession();
    if (!cfg.enabled || (armedByConfig && !cfg.debugLogging)) g_recorder.Stop();
    else if (!armedByConfig && cfg.debugLogging) ArmRecorder();
}

void ShutdownDriving() {
    EndSession();
    g_recorder.Stop();
    g_running = false;
}

void TickDriving() {
    if (!g_cfg.enabled) return;
    BindDriveApis();
    if (MenuActive()) HoldWhileInMenu();
    if (!InGameplay()) return;

    const uint32_t now = TimeMs();
    CPed* me = FindPlayerPed(0);
    const bool reset = !me || !IsPedValid(me) || !me->IsAlive() || me != g_lastPlayer || now < g_lastMs;
    g_lastPlayer = me;
    g_lastMs = now;
    if (reset) {
        EndSession();
        return;
    }

    HWND window = static_cast<HWND>(GameWindow());
    const uint32_t probed = std::exchange(g_probeKeys, 0);
    const bool probing = g_probeTick && GetTickCount() - g_probeTick < 500;  // test windows are unfocused
    const bool focused = probing || (window && GetForegroundWindow() == window);
    const bool controls = focused && PlayerControlsEnabled();
    const auto pressed = [&](Key& key, int vk, uint32_t probe) {
        return ((key.Pressed(vk, focused) && !probing) || (probed & probe)) && controls;
    };
    const bool autoPressed = pressed(g_autoKey, g_cfg.autoDriveKey, probe::kAutoDrive);
    const bool hurryPressed = pressed(g_hurryKey, g_cfg.hurryKey, probe::kHurry);

    // Works on foot too, so a trip can be recorded from its first moment.
    if (pressed(g_recordKey, g_cfg.debugLoggingKey, probe::kRecord)) {
        if (g_recorder.Enabled()) g_recorder.Stop();
        else ArmRecorder();
        Toast(g_recorder.Enabled() ? "DRIVE LOG ON" : "DRIVE LOG OFF", kGreen);
    }
    if (const char* error = g_recorder.TakeError()) Toast(error, kOrange, 3200);
    if (g_session.phase == Phase::Passenger) return;  // its owner calls ApiDrive

    const bool aiDrives = g_session.phase == Phase::Driving || g_session.phase == Phase::Stopping;
    if (aiDrives && !controls) EndSession("AI DRIVE OFF");
    else if (aiDrives && autoPressed) TakeOver(Takeover::Shortcut, now);
    else if (autoPressed) StartPlayerDrive(me);
    if (g_session.phase != Phase::Off) TickPlayerSession(me, now, hurryPressed);
}

void RenderDriving() {
    if (g_running && g_cfg.enabled) DrawHud(BuildPanel(), g_toast);
}

const api::Api* GetDrivingApi() { return &kApi; }

int GetPlannerProbeState(probe::PlannerState* out) {
    if (!out || out->size != sizeof(probe::PlannerState)) return 0;
    const auto& step = g_session.last;
    *out = {};
    out->size = sizeof(*out);
    out->enabled = 1u;
    out->active = step.usingPlanner ? 1u : 0u;
    out->status = step.plannerStatus;
    out->feasible = out->active && out->status == 0 ? 1u : 0u;
    out->candidateCount = step.plannerCandidates;
    out->actorCount = step.plannerActors;
    out->objectCount = step.plannerObjects;
    const auto& worlds = g_session.driver.planner.history;
    out->stopLineCount = worlds.empty() ? 0 : uint16_t(worlds.back().stopLines.size());
    out->contactRiskCount = step.plannerContactRisks;
    out->routeNodes = uint32_t(g_session.driver.route.size());
    out->lastPlanMs = g_session.driver.planner.lastPlanMs;
    out->targetSpeedMps = step.targetSpeedMps;
    out->lateralErrorM = step.plannerLateralErrorM;
    out->selectedProfile = step.plannerSelectedProfile;
    out->selectedPathFamily = step.plannerSelectedPathFamily;
    out->selectedTargetSpeedMps = step.plannerSelectedTargetSpeedMps;
    return 1;
}

int GetSessionProbeState(probe::SessionState* out) {
    if (!out || out->size != sizeof(probe::SessionState)) return 0;
    *out = {sizeof(*out), uint8_t(g_session.phase), g_session.hurry, g_recorder.Recording(),
            g_session.last.usingDirectPhysics, g_session.vehHandle,
            uint32_t(g_session.driver.route.size())};
    return 1;
}

void PressProbeKeys(uint32_t keys) {
    g_probeKeys |= keys;
    g_probeTick = GetTickCount();
}

}  // namespace selfdrive
