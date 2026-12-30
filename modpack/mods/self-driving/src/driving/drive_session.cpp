#include "drive_session.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cmath>

#include "game/game_sa.h"
#include "game/host.h"
#include "gps/waypoint.h"
#include "hud/hud.h"
#include "hud/vision.h"
#include "ini_text.h"
#include "planner_driver.h"

namespace selfdrive {
namespace {

using namespace sa;

constexpr uint32_t kGreen = 0x8ED498, kAmber = 0xE8C266;

enum class Phase : uint8_t {
    Off = 0,
    Passenger,  // driven for another mod through the API
    Driving,    // the player's own car
    Stopping,   // arrived, braking to a stop
};

struct Session {
    Phase phase = Phase::Off;
    int vehHandle = -1;
    bool hurry = false;
    bool refreshRoute = false;
    bool roadClosed = false;  // why it stops
    DriveTarget target{};
    PlannerDriverState driver{};
    api::Status last{};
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
HudToast g_toast;
bool g_running = false;
CPed* g_lastPlayer = nullptr;
uint32_t g_lastMs = 0;
Key g_autoKey, g_hurryKey, g_overlayKey;
int g_overlay = 0;
struct Shortcuts {
    bool focused, drive, hurry;
};

const drive::Api* g_npcApi = nullptr;
const drive::Api* g_playerApi = nullptr;

bool g_permanent = false, g_bound = false, g_standalone = false;

void BindDriveApis(bool gameTick) {
    if (g_bound || !g_running || !g_cfg.enabled) return;
    HMODULE coop = GetModuleHandleW(L"coop.asi");
    if (!coop) coop = GetModuleHandleW(L"coop.dll");
    if (!coop) {
        // The ASI loader may load us before coop.asi. Decide only on the first game tick.
        if (!gameTick) return;
        g_bound = true;
        if (g_permanent) {
            const auto local = host::Install(g_cfg);
            g_playerApi = local.player;
            g_standalone = local.gps;
        }
        return;
    }
    g_bound = true;
    g_npcApi = drive::Bind(reinterpret_cast<drive::GetApi>(GetProcAddress(coop, "CoopGetVehicleDriveApiV1")));
    g_playerApi = drive::Bind(reinterpret_cast<drive::GetApi>(GetProcAddress(coop, "CoopGetPlayerDriveApiV1")));
    host::Log("SA:COOP owns GPS and controls: player V1=%d, NPC V1=%d", int(!!g_playerApi), int(!!g_npcApi));
}

const drive::Api* SessionApi() { return g_session.phase == Phase::Passenger ? g_npcApi : g_playerApi; }

void Toast(const char* text) { g_toast = {text, kAmber, TimeMs() + 2200}; }

void EndSession(const char* message = nullptr) {
    if (g_session.phase == Phase::Off) return;
    if (const auto* api = SessionApi()) api->clearControlOverride(g_session.vehHandle);
    g_session = Session{};
    if (message) Toast(message);
}

void Step(CVehicle* vehicle, api::Mode mode, uint32_t now) {
    g_session.last = TickLivePlannerDriver(vehicle, g_session.vehHandle, mode, g_session.target, g_cfg,
                                           g_session.driver, SessionApi(), now, g_session.refreshRoute);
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
    g_session.driver = {};
    g_session.refreshRoute = true;
}

void TakeOver() { EndSession("AI DRIVE OFF - MANUAL CONTROL"); }

void StartPlayerDrive(CPed* me) {
    CVehicle* vehicle = me->VehicleIfIn();
    if (!vehicle || !IsVehicleValid(vehicle) || vehicle->Driver() != me) return;
    EndSession();
    float x{}, y{};
    const CVector pos = vehicle->GetPosition();
    const int type = vehicle->VehicleSubClass();
    const char* error = nullptr;
    if (!g_playerApi) error = "AI DRIVE UNAVAILABLE - CHECK SELFDRIVING.LOG";
    else if (type != VEHICLE_TYPE_AUTOMOBILE && type != VEHICLE_TYPE_MTRUCK) error = "AI DRIVE REQUIRES A CAR";
    else if (!GetMapWaypoint(x, y)) error = "SET A MAP WAYPOINT FIRST";
    else if (HasArrivedAtWaypoint(WaypointDistance(pos.x, pos.y, x, y), g_cfg.arrivalRadius)) error = "ALREADY AT WAYPOINT";
    if (error) {
        Toast(error);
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
    if (!vehicle || !IsVehicleValid(vehicle) || me->VehicleIfIn() != vehicle ||
        vehicle->Driver() != me || vehicle->Health() <= 250.f) {
        EndSession("AI DRIVE OFF");
        return;
    }
    if (hurryPressed && g_session.phase == Phase::Driving) g_session.hurry = !g_session.hurry;
    const auto driveMode = g_session.hurry ? api::Mode::Hurry : api::Mode::Normal;

    if (!UpdateWaypoint(vehicle)) return;
    if (g_session.phase == Phase::Driving && !DestinationOnOtherLevel(vehicle) &&
        HasArrivedAtWaypoint(DistanceToTarget(vehicle), g_cfg.arrivalRadius)) {
        g_session.phase = Phase::Stopping;
    } else if (g_session.phase == Phase::Driving && AtClosedRoad(vehicle)) {
        g_session.phase = Phase::Stopping;
        g_session.roadClosed = true;
    }
    const bool stopping = g_session.phase == Phase::Stopping;
    Step(vehicle, stopping ? api::Mode::Hold : driveMode, now);

    if (!g_session.last.inControl) TakeOver();
    else if (stopping && vehicle->MoveSpeed().Length() * 50.f < .25f) {
        EndSession(g_session.roadClosed ? "ROAD CLOSED - CAN'T GET CLOSER" : "ARRIVED - AI DRIVE OFF");
    }
}

std::string Activity() {
    planner::State state;
    planner::sd_state(g_session.driver.planner.get(), &state);
    switch (state.activity) {
        case planner::Activity::Crawl: return "SQUEEZING ";
        case planner::Activity::Manoeuvre: return "TURNING ";
        case planner::Activity::Push: return "PUSHING ";
        default: return g_session.hurry ? "HURRY " : "EN ROUTE ";
    }
}

void NextOverlay() {
    static constexpr const char* kNames[] = {"VIEW: OFF", "VIEW: PATH", "VIEW: OPTIONS", "VIEW: EVERYTHING"};
    g_overlay = (g_overlay + 1) % int(std::size(kNames));
    Toast(kNames[g_overlay]);
}

HudPanel BuildPanel() {
    HudPanel panel;
    if (g_session.phase != Phase::Driving && g_session.phase != Phase::Stopping) return panel;
    CVehicle* vehicle = GetVehicle(g_session.vehHandle);
    if (!vehicle) return panel;
    panel.title = "AI DRIVE";
    panel.badgeColor = g_session.hurry ? kAmber : kGreen;
    if (g_session.phase == Phase::Stopping) {
        panel.badge = "STOPPING";
    } else {
        panel.badge = Activity() +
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
    if (const auto* api = SessionApi()) {
        const drive::ControlOverride hold{0.f, 0.f, 1.f, 1u, {}};
        api->setControlOverride(g_session.vehHandle, &hold);
    }
}

uint8_t __cdecl ApiRunning() { return g_running && g_cfg.enabled; }

uint8_t __cdecl ApiAvailable() {
    BindDriveApis(false);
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
    if (command->newTrip) g_session.driver = {};
    g_session.target = {command->targetX, command->targetY, command->hasTarget != 0};
    g_session.refreshRoute = command->refreshRoute != 0;
    Step(vehicle, command->mode, command->nowMs);

    *out = g_session.last;
    out->destinationOnOtherLevel = DestinationOnOtherLevel(vehicle);
    out->atClosedRoad = AtClosedRoad(vehicle);
    out->routeNodes = uint32_t(g_session.driver.route.size());
}

void __cdecl ApiReservedV1() {}

void __cdecl ApiRelease(int32_t vehHandle) {
    if (g_session.phase == Phase::Passenger && g_session.vehHandle == vehHandle) EndSession();
}

const api::Api kApi = {sizeof(api::Api), api::kVersion, &ApiRunning, &ApiAvailable, &ApiArrival,
                       &ApiDrive, &ApiReservedV1, &ApiRelease};

}  // namespace

void InitDriving(const Config& cfg, bool permanent) {
    g_permanent = permanent;
    g_bound = g_standalone = false;
    g_cfg = cfg;
    g_overlay = cfg.overlay;
    g_session = Session{};
    g_npcApi = g_playerApi = nullptr;
    g_running = true;
}

void ReloadDrivingConfig(const Config& cfg) {
    if (cfg.overlay != g_cfg.overlay) g_overlay = cfg.overlay;
    g_cfg = cfg;
    if (!cfg.enabled) EndSession();
}

void ShutdownDriving() {
    EndSession();
    g_running = false;
}

}  // namespace selfdrive

#ifdef SELFDRIVING_INPUT_FILTER
#include "driver_input_filter.h"
#endif

namespace selfdrive {
void TickDriving() {
    if (!g_cfg.enabled) return;
    BindDriveApis(true);
    if (MenuActive()) HoldWhileInMenu();
    if (!InGameplay()) return;

    const uint32_t now = TimeMs();
    CPed* me = FindPlayerPed(0);
    const bool reset = !me || !IsPedValid(me) || !me->IsAlive() || me != g_lastPlayer || now < g_lastMs;
    g_lastPlayer = me;
    g_lastMs = now;
    if (g_standalone) host::TickGps(g_cfg, reset);
    if (reset) {
        EndSession();
        return;
    }

    HWND window = static_cast<HWND>(GameWindow());
    const bool focused = window && GetForegroundWindow() == window;
    Shortcuts keys{focused, g_autoKey.Pressed(g_cfg.autoDriveKey, focused),
                   g_hurryKey.Pressed(g_cfg.hurryKey, focused)};
#ifdef SELFDRIVING_INPUT_FILTER
    FilterShortcuts(keys);
#endif
    const bool controls = keys.focused && PlayerControlsEnabled();
    const bool autoPressed = controls && keys.drive;
    const bool hurryPressed = controls && keys.hurry;
    if (g_overlayKey.Pressed(g_cfg.overlayKey, controls) && g_session.phase != Phase::Off) NextOverlay();

    if (g_session.phase == Phase::Passenger) return;  // its owner calls ApiDrive

    if (!controls) EndSession("AI DRIVE OFF");
    else if (autoPressed) {
        if (g_session.phase == Phase::Off) StartPlayerDrive(me);
        else TakeOver();
    }
    if (g_session.phase != Phase::Off) TickPlayerSession(me, now, hurryPressed);
}

void RenderDriving() {
    if (!g_running || !g_cfg.enabled) return;
    if (auto* car = GetVehicle(g_session.vehHandle); car && g_overlay && g_session.phase != Phase::Off)
        DrawVision(g_session.driver.planner.get(), car, g_overlay);
    DrawHud(BuildPanel(), g_toast);
}

const api::Api* GetDrivingApi() { return &kApi; }

}  // namespace selfdrive
