#include "ride.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "planner_driver.h"
#include "ride_incidents.h"
#include "game_sa.h"
#include "../ped-robbery/ped_robbery_api.h"
#include "../../../src/client/shared/api/VehicleDriveApi.h"

namespace askride {

using namespace sa;

bool CanOfferRide(bool playerInVehicle, bool targetInVehicle, bool targetIsDriver, bool hasFreeSeat,
                  uint8_t disposition) {
    if (playerInVehicle || !targetInVehicle || !targetIsDriver || !hasFreeSeat) return false;
    return disposition == 0 || disposition == 1;  // Idle or Friendly
}

DriverResponse EvaluateDriverResponse(int32_t pedType, bool isGang, bool isAlliedGang, bool allowCops,
                                      bool allowRivalGangs) {
    if (pedType == PED_TYPE_COP && !allowCops) return DriverResponse::RefuseCop;
    if (isGang && !isAlliedGang && !allowRivalGangs) return DriverResponse::RefuseRivalGang;
    return DriverResponse::Accept;
}

float RideDistance2D(float ax, float ay, float bx, float by) {
    return std::hypot(bx - ax, by - ay);
}

bool HasArrivedAtWaypoint(float dist2D, float thresholdMeters) {
    return dist2D >= 0.0f && dist2D <= thresholdMeters;
}

WaypointState ClassifyWaypointState(bool hasWaypoint, bool hadDestination, float distToLastDest,
                                    float arrivalRadiusMeters, float autoClearGraceRadiusMeters) {
    if (hasWaypoint) return WaypointState::Present;
    float grace = std::max(arrivalRadiusMeters, autoClearGraceRadiusMeters);
    if (hadDestination && grace > 0.0f && distToLastDest >= 0.0f && distToLastDest <= grace) {
        return WaypointState::MissingAutoClearedAtArrival;
    }
    return WaypointState::MissingManualClear;
}

namespace {

constexpr uint32_t kActionAskRide = 1;
constexpr uint8_t kFlashNone = 0;
constexpr uint8_t kFlashHurry = 1;
constexpr uint8_t kFlashPullOver = 2;
constexpr uint8_t kFlashExit = 3;

struct ActiveRide {
    RidePhase phase = RidePhase::None;
    int driverHandle = -1;
    int vehHandle = -1;
    int seatIdx = 0;
    int32_t driverPedType = PED_TYPE_CIVMALE;
    bool hurry = false;
    bool playerDriving = false;
    DriveTarget dest{};
    PlannerDriverState plannerDriver{};
    PlannerStepResult lastStep{};
    float lastDistToDest = 0.0f;
    uint32_t startedMs = 0;
    uint32_t lastActionMs = 0;
    uint8_t flashSlot = kFlashNone;
    uint32_t flashUntilMs = 0;
};

Config g_cfg;
ActiveRide g_ride;
RideRecorder g_recorder;

const pedrob::api::HostApi* g_host = nullptr;
uint32_t g_extToken = 0;
DWORD g_lastBindAttemptTick = 0;

const drive::Api* g_driveApi = nullptr;
const drive::Api* g_playerDriveApi = nullptr;
bool g_driveApiResolved = false;

bool g_prevCustomHurryDown = false;
bool g_prevCustomPullOverDown = false;
bool g_prevCustomExitDown = false;
bool g_prevLoggingDown = false;
bool g_prevAutoDriveDown = false;

void ArmRecording() {
    g_recorder.Arm(size_t(g_cfg.maxLogMiB) * 1024 * 1024);
}

void EnsureDriveApi() {
    if (g_driveApiResolved) return;
    HMODULE coop = GetModuleHandleW(L"coop.asi");
    if (!coop) coop = GetModuleHandleW(L"coop.dll");
    if (!coop) return;
    auto fn = reinterpret_cast<drive::GetApi>(GetProcAddress(coop, "CoopGetVehicleDriveApiV1"));
    g_driveApi = drive::Bind(fn);
    g_playerDriveApi = drive::Bind(reinterpret_cast<drive::GetApi>(GetProcAddress(coop, "CoopGetPlayerDriveApiV1")));
    g_driveApiResolved = true;
}

PlannerStepResult TickRidePlanner(CVehicle* vehicle, int vehicleHandle, CPed* driver, CPed* playerPed,
                                  RideDriveMode mode, uint32_t nowMs, bool forceRouteRefresh) {
    EnsureDriveApi();
    return TickLivePlannerDriver(vehicle, vehicleHandle, driver, playerPed, mode, g_ride.dest, g_cfg,
                                 g_recorder.Enabled() ? &g_recorder : nullptr, g_ride.plannerDriver,
                                 g_ride.playerDriving ? g_playerDriveApi : g_driveApi, nowMs, forceRouteRefresh);
}

pedrob::api::SpeechIds GetSpeechIds() {
    pedrob::api::SpeechIds sp{37, 36, 227, 214, 226, 319, 39};
    if (g_host && g_host->getHostSpeechIds) g_host->getHostSpeechIds(&sp);
    return sp;
}

const char* DriverSpeakerName(int32_t pedType) {
    if (pedType == PED_TYPE_CIVMALE || pedType == PED_TYPE_CIVFEMALE) return "Driver";
    if (g_host && g_host->speakerNameForPedType) return g_host->speakerNameForPedType(pedType);
    return "Driver";
}

void ReleaseActiveRide() {
    if (g_ride.phase != RidePhase::None) g_recorder.Stop();
    EnsureDriveApi();
    if (g_ride.playerDriving) {
        if (g_playerDriveApi) g_playerDriveApi->clearControlOverride(g_ride.vehHandle);
    } else if (g_ride.vehHandle >= 0) {
        CVehicle* veh = GetVehicle(g_ride.vehHandle);
        CPed* me = FindPlayerPed(0);
        ReleaseDriverToTraffic(veh, g_ride.vehHandle, me, g_driveApi);
    }
    g_ride = ActiveRide{};
}

void CopyStr(char* dst, size_t dstSize, const char* src) {
    if (!dst || dstSize == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    std::snprintf(dst, dstSize, "%s", src);
}

void FormatKeyForHud(int vk, char* outBuf, size_t bufSize) {
    if (g_host && g_host->formatKeyLabel) {
        g_host->formatKeyLabel(vk, outBuf, static_cast<uint32_t>(bufSize));
        return;
    }
    CopyStr(outBuf, bufSize, KeyLabel(vk).c_str());
}

void PushHudAction(pedrob::api::HudOverride& ov, int vk, const char* explicitKeyLabel, const char* label,
                   bool enabled, bool justPressed) {
    if (ov.actionCount >= pedrob::api::kMaxHudActions) return;
    pedrob::api::HudActionDesc& a = ov.actions[ov.actionCount++];
    a.vk = vk;
    if (explicitKeyLabel) {
        CopyStr(a.keyLabel, sizeof(a.keyLabel), explicitKeyLabel);
    } else {
        FormatKeyForHud(vk, a.keyLabel, sizeof(a.keyLabel));
    }
    CopyStr(a.label, sizeof(a.label), label);
    a.enabled = enabled ? 1 : 0;
    a.danger = 0;
    a.justPressed = justPressed ? 1 : 0;
}

void TriggerArrival(CPed* me, CPed* driver, CVehicle* veh, uint32_t now) {
    g_recorder.Stop();
    g_ride.phase = RidePhase::Arrived;
    g_ride.lastStep = TickRidePlanner(veh, g_ride.vehHandle, driver, me, RideDriveMode::HoldStopped, now, true);
    if (g_ride.playerDriving) return;

    pedrob::api::SpeechIds sp = GetSpeechIds();
    if (g_host) {
        if (g_host->saySafe) g_host->saySafe(driver, sp.defuse, sp.greet);
        if (g_host->showSubtitle) {
            g_host->showSubtitle(DriverSpeakerName(g_ride.driverPedType), "Here we are! Watch yourself out there.",
                                 0xE8C266, now, 3000);
        }
        if (g_host->showFeedback) {
            g_host->showFeedback("ARRIVED AT DESTINATION!", 0x7ED97E, now, 3200);
        }
    }
}

bool SampleCustomPress(int vk, bool focused, bool& prevDown) {
    if (vk <= 0) {
        prevDown = false;
        return false;
    }
    bool down = focused && ((GetAsyncKeyState(vk) & 0x8000) != 0);
    bool pressed = down && !prevDown;
    prevDown = down;
    return pressed;
}

uint8_t __cdecl ExtQueryAction(const pedrob::api::TargetContext* ctx, pedrob::api::ActionOffer* outOffer) {
    if (!ctx || !outOffer || !g_cfg.enabled || g_ride.phase != RidePhase::None) return 0;

    // Only offer rides from locally owned (or single-player) drivers whose vehicle has a free passenger seat.
    if (ctx->coopOwnership != 0 && ctx->coopOwnership != 1) return 0;
    CVehicle* veh = static_cast<CVehicle*>(ctx->targetVehicle);
    bool hasFreeSeat = veh && IsVehicleValid(veh) && veh->IsRoadRideable() && veh->DoorLock() != 2 &&
                       veh->FindFreePassengerSeat() >= 0;

    if (!CanOfferRide(ctx->playerInVehicle != 0, ctx->targetInVehicle != 0, ctx->targetIsDriver != 0, hasFreeSeat,
                      ctx->disposition)) {
        return 0;
    }

    outOffer->actionId = kActionAskRide;
    if (g_cfg.askRideKey == kUseHostKey) {
        outOffer->keySlot = pedrob::api::KeySlotDefuse;
        outOffer->customVk = 0;
        outOffer->replacesHostSlot = 1;
    } else {
        outOffer->keySlot = pedrob::api::KeySlotCustom;
        outOffer->customVk = g_cfg.askRideKey;
        outOffer->replacesHostSlot = 1;
    }
    outOffer->enabled = 1;
    outOffer->danger = 0;
    outOffer->requireOwnership = 1;
    CopyStr(outOffer->label, sizeof(outOffer->label), "Ask for Ride");
    return 1;
}

void __cdecl ExtOnAction(const pedrob::api::TargetContext* ctx, uint32_t actionId) {
    if (!ctx || actionId != kActionAskRide || !g_cfg.enabled || !g_host) return;

    CPed* me = static_cast<CPed*>(ctx->playerPed);
    CPed* ped = static_cast<CPed*>(ctx->targetPed);
    if (!me || me->InVehicle() || !ped || !ped->InVehicle()) return;

    CVehicle* veh = ped->Vehicle();
    uint32_t now = ctx->nowMs;
    if (!veh || !IsVehicleValid(veh) || veh->Driver() != ped || !veh->IsRoadRideable() || veh->DoorLock() == 2) {
        g_host->showFeedback("CANNOT RIDE IN THIS VEHICLE", 0xE8A848, now, 2000);
        return;
    }

    int seat = veh->FindFreePassengerSeat();
    if (seat < 0) {
        g_host->showFeedback("NO FREE PASSENGER SEAT", 0xE8A848, now, 2000);
        return;
    }

    pedrob::api::SpeechIds sp = GetSpeechIds();
    int32_t pt = ctx->targetPedType;
    g_host->saySafe(me, sp.greet, sp.defuse);

    DriverResponse resp = EvaluateDriverResponse(pt, ctx->targetIsGang != 0, ctx->targetIsAlliedGang != 0,
                                                 g_cfg.allowCops, g_cfg.allowRivalGangs);
    if (resp == DriverResponse::RefuseCop) {
        g_host->showSubtitle("CJ", "Hey officer, any chance of a lift?", 0x8ED498, now, 2200);
        g_host->queueNpcReply(ctx->targetHandle, pt, sp.defuse, "Sorry citizen, this ain't a taxi!", now, 1100, 1);
        g_host->showFeedback("OFFICER REFUSED RIDE", 0xE8A848, now, 2200);
        return;
    }
    if (resp == DriverResponse::RefuseRivalGang) {
        g_host->showSubtitle("CJ", "Yo, mind giving me a lift?", 0x8ED498, now, 2200);
        g_host->queueNpcReply(ctx->targetHandle, pt, sp.antagonize, "Do I look like your chauffeur, fool?!", now, 1100, 1);
        g_host->showFeedback("RIVAL GANG REFUSED RIDE", 0xE8A848, now, 2200);
        return;
    }

    int carHandle = GetVehicleRef(veh);
    int meHandle = ctx->playerHandle >= 0 ? ctx->playerHandle : GetPedRef(me);
    if (carHandle < 0 || meHandle < 0) return;

    EnsureDriveApi();
    veh->MarkOwnedByPlayer();
    g_host->setPedDisposition(ctx->targetHandle, 1);  // Friendly
    ScriptCmd(op::TASK_LOOK_AT_CHAR).I(ctx->targetHandle).I(meHandle).I(4500).Run();
    ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(carHandle).F(0.0f).Run();
    ScriptCmd(op::TASK_ENTER_CAR_AS_PASSENGER).I(meHandle).I(carHandle).I(10000).I(seat).Run();

    g_ride = ActiveRide{};
    g_ride.phase = RidePhase::Boarding;
    g_ride.driverHandle = ctx->targetHandle;
    g_ride.vehHandle = carHandle;
    g_ride.seatIdx = seat;
    g_ride.driverPedType = pt;
    g_ride.startedMs = now;
    g_ride.lastActionMs = now;  // Debounce cancel right after asking for a ride.

    TickRidePlanner(veh, carHandle, ped, me, RideDriveMode::HoldStopped, now, true);

    float wpX = 0.0f, wpY = 0.0f;
    bool hasWp = GetMapWaypoint(wpX, wpY);
    g_host->showSubtitle("CJ", "Hey, mind giving me a lift?", 0x8ED498, now, 2200);
    g_host->queueNpcReply(ctx->targetHandle, pt, sp.greet,
                          hasWp ? "Sure, hop in! I'll take you right to your marker."
                                : "Sure, hop in! Mark where you wanna go on the map.",
                          now, 1100, 1);
    g_host->showFeedback(hasWp ? "HOP IN! HEADING TO WAYPOINT" : "HOP IN! (SET WAYPOINT ON MAP)", 0x8ED498, now, 2800);
}

bool StartPlayerDrive(CPed* me, uint32_t now) {
    auto* veh = me && me->InVehicle() ? me->Vehicle() : nullptr;
    if (!veh || !IsVehicleValid(veh) || veh->Driver() != me) return false;
    EnsureDriveApi();
    float x{}, y{};
    const auto pos = veh->GetPosition();
    const char* error = nullptr;
    if (!g_playerDriveApi) error = "AI DRIVE REQUIRES UPDATED COOP.ASI";
    else if (veh->VehicleSubClass() != VEHICLE_TYPE_AUTOMOBILE && veh->VehicleSubClass() != VEHICLE_TYPE_MTRUCK)
        error = "AI DRIVE REQUIRES A CAR";
    else if (!GetMapWaypoint(x, y)) error = "SET A MAP WAYPOINT FIRST";
    else if (HasArrivedAtWaypoint(RideDistance2D(pos.x, pos.y, x, y), g_cfg.arrivalRadius))
        error = "ALREADY AT WAYPOINT";
    if (error) {
        g_host->showFeedback(error, 0xE8C266, now, 2200);
        return false;
    }
    g_ride = ActiveRide{};
    g_ride.playerDriving = true;
    g_ride.driverHandle = GetPedRef(me);
    g_ride.vehHandle = GetVehicleRef(veh);
    g_ride.phase = RidePhase::Driving;
    g_ride.startedMs = g_ride.lastActionMs = now;
    // Let the common waypoint handler adopt the destination and request a fresh GPS route.
    return true;
}

uint8_t __cdecl ExtOnTick(const pedrob::api::FrameInput* input, pedrob::api::HudOverride* outHud) {
    if (!input || !outHud || !g_host) return 0;

    bool focused = input->focused != 0;
    bool customHurryPressed = SampleCustomPress(g_cfg.hurryKey, focused, g_prevCustomHurryDown);
    bool customPullOverPressed = SampleCustomPress(g_cfg.pullOverKey, focused, g_prevCustomPullOverDown);
    bool customExitPressed = SampleCustomPress(g_cfg.exitKey, focused, g_prevCustomExitDown);
    bool loggingPressed = SampleCustomPress(g_cfg.debugLoggingKey, focused, g_prevLoggingDown);
    bool autoPressed = SampleCustomPress(g_cfg.autoDriveKey, focused, g_prevAutoDriveDown);

    // Handle the shortcut on foot too, so the first driving frame can be recorded.
    if (g_cfg.enabled && loggingPressed && input->controlsOk) {
        if (g_recorder.Enabled()) g_recorder.Stop();
        else ArmRecording();
        g_host->showFeedback(g_recorder.Enabled() ? "RIDE LOG ON - ONE TRIP" : "RIDE LOG OFF",
                             0x8ED498, input->nowMs, 2200);
    }
    if (const char* error = g_recorder.TakeError())
        g_host->showFeedback(error, 0xE8A848, input->nowMs, 3200);

    if (!g_cfg.enabled) return 0;
    CPed* me = static_cast<CPed*>(input->playerPed);
    uint32_t now = input->nowMs;
    bool controlsOk = input->controlsOk != 0;
    if (g_ride.playerDriving && (autoPressed || !controlsOk)) {
        ReleaseActiveRide();
        g_host->showFeedback("AI DRIVE OFF", 0xE8C266, now, 1800);
        return 0;
    }
    if (g_ride.phase == RidePhase::None && !(autoPressed && controlsOk && StartPlayerDrive(me, now))) return 0;
    EnsureDriveApi();

    bool hurryPressed = (g_cfg.hurryKey == kUseHostKey) ? (input->greetPressed != 0) : customHurryPressed;
    bool pullOverPressed = (g_cfg.pullOverKey == kUseHostKey) ? (input->antagonizePressed != 0) : customPullOverPressed;
    bool exitPressed = (g_cfg.exitKey == kUseHostKey) ? (input->defusePressed != 0) : customExitPressed;

    int hurryVk = (g_cfg.hurryKey == kUseHostKey) ? input->greetKey : g_cfg.hurryKey;
    int pullOverVk = (g_cfg.pullOverKey == kUseHostKey) ? input->antagonizeKey : g_cfg.pullOverKey;
    int exitVk = (g_cfg.exitKey == kUseHostKey) ? input->defuseKey : g_cfg.exitKey;

    CPed* driver = GetPed(g_ride.driverHandle);
    CVehicle* veh = GetVehicle(g_ride.vehHandle);
    if (!me || !driver || !IsPedValid(driver) || !driver->IsAlive() || !veh || !IsVehicleValid(veh) ||
        veh->Health() <= 250.0f || veh->Driver() != driver || (g_ride.playerDriving && driver != me)) {
        bool wasSeated = (g_ride.phase != RidePhase::Boarding && g_ride.phase != RidePhase::Exiting);
        ReleaseActiveRide();
        if (wasSeated) {
            g_host->showFeedback("RIDE ENDED", 0xE8A848, now, 2200);
        }
        return 0;
    }

    // Keep SA:COOP's ambient ped system from stealing our driver while the ride is active.
    if (!g_ride.playerDriving && g_host->excludeAmbientPed) g_host->excludeAmbientPed(g_ride.driverHandle);

    CVector mePos = me->GetPosition();
    CVector carPos = veh->GetPosition();
    pedrob::api::SpeechIds sp = GetSpeechIds();

    if (g_ride.phase == RidePhase::Boarding) {
        if (me->InVehicle() && me->Vehicle() == veh) {
            float wpX = 0.0f, wpY = 0.0f;
            if (GetMapWaypoint(wpX, wpY)) {
                float dist2D = RideDistance2D(carPos.x, carPos.y, wpX, wpY);
                g_ride.dest = {wpX, wpY, carPos.z, true};
                ResetPlannerDriverState(g_ride.plannerDriver);
                if (!HasArrivedAtWaypoint(dist2D, g_cfg.arrivalRadius)) {
                    g_ride.phase = RidePhase::Driving;
                    RideDriveMode mode = g_ride.hurry ? RideDriveMode::DrivingHurry : RideDriveMode::DrivingNormal;
                    TickRidePlanner(veh, g_ride.vehHandle, driver, me, mode, now, true);
                    g_host->saySafe(me, sp.greet, sp.defuse);
                    g_host->showSubtitle("CJ", "Take me to the spot I marked on the map.", 0x8ED498, now, 2200);
                    g_host->queueNpcReply(g_ride.driverHandle, g_ride.driverPedType, sp.greet,
                                          "You got it! Sit back and relax.", now, 1100, 1);
                    g_host->showFeedback("DRIVING TO WAYPOINT", 0x8ED498, now, 2400);
                } else {
                    g_ride.phase = RidePhase::Arrived;
                    TickRidePlanner(veh, g_ride.vehHandle, driver, me, RideDriveMode::HoldStopped, now, true);
                    g_host->showFeedback("ALREADY AT WAYPOINT - MARK NEW SPOT", 0xE8C266, now, 2800);
                }
            } else {
                g_ride.phase = RidePhase::WaitingForWaypoint;
                g_ride.dest = DriveTarget{};
                TickRidePlanner(veh, g_ride.vehHandle, driver, me, RideDriveMode::HoldStopped, now, true);
                g_host->showFeedback("OPEN MAP (ESC) TO SET DESTINATION", 0xE8C266, now, 3200);
            }
        } else {
            uint32_t boardTimeoutMs = static_cast<uint32_t>(g_cfg.boardingTimeoutSeconds * 1000.0f);
            if (me->InVehicle() || (carPos - mePos).Length() > 22.0f || now - g_ride.startedMs > boardTimeoutMs) {
                ReleaseActiveRide();
                g_host->showFeedback("RIDE CANCELLED", 0xD8D4C8, now, 1800);
                return 0;
            }
            TickRidePlanner(veh, g_ride.vehHandle, driver, me, RideDriveMode::HoldStopped, now, false);

            outHud->active = 1;
            outHud->armedMode = 0;
            CopyStr(outHud->targetTitle, sizeof(outHud->targetTitle), "RIDE");
            CopyStr(outHud->statusBadge, sizeof(outHud->statusBadge), "BOARDING");
            outHud->statusColor = 0x8ED498;
            outHud->actionCount = 0;
            PushHudAction(*outHud, exitVk, nullptr, "Cancel Ride", true,
                          now < g_ride.flashUntilMs && g_ride.flashSlot == kFlashExit);

            if (controlsOk && exitPressed && now - g_ride.lastActionMs >= 450) {
                g_ride.lastActionMs = now;
                int meHandle = input->playerHandle >= 0 ? input->playerHandle : GetPedRef(me);
                if (meHandle >= 0) ScriptCmd(op::CLEAR_CHAR_TASKS).I(meHandle).Run();
                ReleaseActiveRide();
                g_host->showFeedback("RIDE CANCELLED", 0xD8D4C8, now, 1800);
                return 0;
            }
            return 1;
        }
    }

    // CJ must remain seated in the driver's vehicle for WaitingForWaypoint / Driving / PulledOver / Arrived / Exiting.
    if (!me->InVehicle() || me->Vehicle() != veh) {
        ReleaseActiveRide();
        return 0;
    }

    // Exiting: strictly hold vehicle braked while CJ steps out (never re-accelerate mid-exit).
    if (g_ride.phase == RidePhase::Exiting) {
        TickRidePlanner(veh, g_ride.vehHandle, driver, me, RideDriveMode::HoldStopped, now, false);
        outHud->active = 1;
        outHud->armedMode = 0;
        CopyStr(outHud->targetTitle, sizeof(outHud->targetTitle), "RIDE");
        CopyStr(outHud->statusBadge, sizeof(outHud->statusBadge), "STOPPING");
        outHud->statusColor = 0x8ED498;
        outHud->actionCount = 0;
        return 1;
    }

    // Poll pause-menu map waypoint (read-only) so CJ can set or update destination anytime via ESC -> Map.
    float wpX = 0.0f, wpY = 0.0f;
    bool hasWp = GetMapWaypoint(wpX, wpY);
    float distToLastDest = g_ride.dest.valid ? RideDistance2D(carPos.x, carPos.y, g_ride.dest.x, g_ride.dest.y) : -1.0f;
    WaypointState wpState = ClassifyWaypointState(hasWp, g_ride.dest.valid, distToLastDest, g_cfg.arrivalRadius,
                                                  g_cfg.waypointAutoClearGraceRadius);

    bool forceRouteRefresh = false;
    if (wpState == WaypointState::Present) {
        bool changed = !g_ride.dest.valid || RideDistance2D(wpX, wpY, g_ride.dest.x, g_ride.dest.y) > 15.0f;
        if (changed) {
            float dist2D = RideDistance2D(carPos.x, carPos.y, wpX, wpY);
            g_ride.dest = {wpX, wpY, carPos.z, true};
            ResetPlannerDriverState(g_ride.plannerDriver);
            forceRouteRefresh = true;
            if (!HasArrivedAtWaypoint(dist2D, g_cfg.arrivalRadius)) {
                bool wasDriving = (g_ride.phase == RidePhase::Driving || g_ride.phase == RidePhase::PulledOver);
                g_ride.phase = RidePhase::Driving;
                if (!g_ride.playerDriving) {
                    g_host->saySafe(me, sp.greet, sp.defuse);
                    g_host->showSubtitle("CJ",
                                         wasDriving ? "Change of plans - head to the new spot on the map."
                                                    : "Take me to the spot I marked on the map.",
                                         0x8ED498, now, 2200);
                    g_host->queueNpcReply(g_ride.driverHandle, g_ride.driverPedType, sp.greet,
                                          "You got it! Heading there now.", now, 1100, 1);
                    g_host->showFeedback(wasDriving ? "DESTINATION UPDATED" : "DRIVING TO WAYPOINT", 0x8ED498, now, 2400);
                }
            }
        }
    } else if (g_ride.phase == RidePhase::Driving || g_ride.phase == RidePhase::PulledOver) {
        if (wpState == WaypointState::MissingAutoClearedAtArrival && g_ride.phase == RidePhase::Driving) {
            // Issue #20 compatibility: map waypoint auto-cleared right as we reached the destination.
            g_ride.dest.valid = false;
            TriggerArrival(me, driver, veh, now);
        } else if (g_ride.playerDriving) {
            ReleaseActiveRide();
            g_host->showFeedback("WAYPOINT CLEARED - AI DRIVE OFF", 0xE8C266, now, 2200);
            return 0;
        } else {
            g_ride.phase = RidePhase::WaitingForWaypoint;
            g_ride.dest = DriveTarget{};
            TickRidePlanner(veh, g_ride.vehHandle, driver, me, RideDriveMode::HoldStopped, now, true);
            g_host->showFeedback("WAYPOINT CLEARED - MARK NEW SPOT", 0xE8C266, now, 2400);
        }
    }

    float distToDest = g_ride.dest.valid ? RideDistance2D(carPos.x, carPos.y, g_ride.dest.x, g_ride.dest.y) : 0.0f;
    g_ride.lastDistToDest = distToDest;
    PlannerStepResult stepRes{};

    if (g_ride.phase == RidePhase::Driving) {
        const auto& route = g_ride.plannerDriver.cachedRoute;
        bool otherLevel = g_ride.plannerDriver.routeLocked && !route.empty() &&
                          std::fabs(carPos.z - route.back().z) > drive::kDeckTolerance;
        if (!otherLevel && HasArrivedAtWaypoint(distToDest, g_cfg.arrivalRadius)) {
            TriggerArrival(me, driver, veh, now);
        } else {
            RideDriveMode mode = g_ride.hurry ? RideDriveMode::DrivingHurry : RideDriveMode::DrivingNormal;
            stepRes = TickRidePlanner(veh, g_ride.vehHandle, driver, me, mode, now, forceRouteRefresh);
            g_ride.lastStep = stepRes;
        }
    } else {
        RideDriveMode holdMode = (g_ride.phase == RidePhase::PulledOver)
                                     ? RideDriveMode::PulledOver : RideDriveMode::HoldStopped;
        g_ride.lastStep = TickRidePlanner(veh, g_ride.vehHandle, driver, me, holdMode, now, false);
    }

    // Build Ride HUD panel (keeps PedRobbery's RobKey 'R' untouched so the car radio still works).
    outHud->active = 1;
    outHud->armedMode = 0;
    const char* title = g_ride.playerDriving ? (g_recorder.Recording() ? "AI DRIVE [REC]" : "AI DRIVE")
                                             : (g_recorder.Recording() ? "RIDE [REC]" : "RIDE");
    CopyStr(outHud->targetTitle, sizeof(outHud->targetTitle), title);
    outHud->actionCount = 0;

    bool flashHurry = (now < g_ride.flashUntilMs && g_ride.flashSlot == kFlashHurry);
    bool flashPullOver = (now < g_ride.flashUntilMs && g_ride.flashSlot == kFlashPullOver);
    bool flashExit = (now < g_ride.flashUntilMs && g_ride.flashSlot == kFlashExit);

    if (g_ride.playerDriving) {
        const bool arrived = g_ride.phase == RidePhase::Arrived;
        if (!g_ride.lastStep.usingDirectPhysics || (arrived && veh->MoveSpeed().Length() * 50.f < .25f)) {
            const bool stopped = arrived && g_ride.lastStep.usingDirectPhysics;
            ReleaseActiveRide();
            outHud->active = 0;
            g_host->showFeedback(stopped ? "ARRIVED - AI DRIVE OFF" : "AI DRIVE OFF - MANUAL CONTROL",
                                 0xE8C266, now, 2200);
            return 0;
        }
        if (hurryPressed && !arrived && now - g_ride.lastActionMs >= 300) {
            g_ride.hurry = !g_ride.hurry;
            g_ride.lastActionMs = now;
        }
        outHud->statusColor = g_ride.hurry ? 0xE8C266 : 0x8ED498;
        if (arrived) {
            CopyStr(outHud->statusBadge, sizeof(outHud->statusBadge), "STOPPING");
        } else {
            std::snprintf(outHud->statusBadge, sizeof(outHud->statusBadge), "%s %dm",
                          g_ride.hurry ? "HURRY" : "EN ROUTE", static_cast<int>(distToDest + .5f));
            PushHudAction(*outHud, hurryVk, nullptr, g_ride.hurry ? "Slow Down" : "Hurry Up!", true, hurryPressed);
        }
        PushHudAction(*outHud, g_cfg.autoDriveKey, nullptr, "Take Control", true, false);
        return 1;
    }

    if (g_ride.phase == RidePhase::Driving) {
        char badge[36];
        std::snprintf(badge, sizeof(badge), "%s %dm", g_ride.hurry ? "HURRY" : "EN ROUTE",
                      static_cast<int>(distToDest + 0.5f));
        outHud->statusColor = g_ride.hurry ? 0xE8C266 : 0x8ED498;
        CopyStr(outHud->statusBadge, sizeof(outHud->statusBadge), badge);
        PushHudAction(*outHud, hurryVk, nullptr, g_ride.hurry ? "Slow Down" : "Hurry Up!", true, flashHurry);
        PushHudAction(*outHud, pullOverVk, nullptr, "Pull Over", true, flashPullOver);
        PushHudAction(*outHud, 0, "ESC", "Change Map Marker", true, false);
        PushHudAction(*outHud, exitVk, nullptr, "Stop & Get Out", true, flashExit);
    } else if (g_ride.phase == RidePhase::PulledOver) {
        CopyStr(outHud->statusBadge, sizeof(outHud->statusBadge), "PULLED OVER");
        outHud->statusColor = 0xE8C266;
        PushHudAction(*outHud, pullOverVk, nullptr, "Resume Ride", true, flashPullOver);
        PushHudAction(*outHud, 0, "ESC", "Change Map Marker", true, false);
        PushHudAction(*outHud, exitVk, nullptr, "Get Out", true, flashExit);
    } else if (g_ride.phase == RidePhase::Arrived) {
        CopyStr(outHud->statusBadge, sizeof(outHud->statusBadge), "ARRIVED");
        outHud->statusColor = 0x7ED97E;
        PushHudAction(*outHud, 0, "ESC", "Mark New Destination", true, false);
        PushHudAction(*outHud, exitVk, nullptr, "Get Out", true, flashExit);
    } else {
        CopyStr(outHud->statusBadge, sizeof(outHud->statusBadge), "SET DESTINATION");
        outHud->statusColor = 0xE8C266;
        PushHudAction(*outHud, 0, "ESC", "Mark Spot on Map", true, false);
        PushHudAction(*outHud, exitVk, nullptr, "Get Out", true, flashExit);
    }

    if (controlsOk && now - g_ride.lastActionMs >= 300) {
        if (hurryPressed && g_ride.phase == RidePhase::Driving) {
            g_ride.lastActionMs = now;
            g_ride.flashSlot = kFlashHurry;
            g_ride.flashUntilMs = now + 200;
            g_ride.hurry = !g_ride.hurry;
            RideDriveMode mode = g_ride.hurry ? RideDriveMode::DrivingHurry : RideDriveMode::DrivingNormal;
            TickRidePlanner(veh, g_ride.vehHandle, driver, me, mode, now, false);
            g_host->saySafe(me, g_ride.hurry ? sp.antagonize : sp.defuse, sp.greet);
            g_host->showSubtitle("CJ", g_ride.hurry ? "Step on it! I'm in a hurry!" : "Easy now, slow it down a bit.",
                                 0x8ED498, now, 2200);
            g_host->queueNpcReply(g_ride.driverHandle, g_ride.driverPedType, sp.greet,
                                  g_ride.hurry ? "Hold on tight, I'm punching it!" : "Alright, taking it nice and easy.",
                                  now, 1000, 1);
            g_host->showFeedback(g_ride.hurry ? "DRIVER HURRYING!" : "NORMAL CRUISE SPEED", 0xE8C266, now, 2000);
        } else if (pullOverPressed && (g_ride.phase == RidePhase::Driving || g_ride.phase == RidePhase::PulledOver)) {
            g_ride.lastActionMs = now;
            g_ride.flashSlot = kFlashPullOver;
            g_ride.flashUntilMs = now + 200;
            if (g_ride.phase == RidePhase::Driving) {
                g_ride.phase = RidePhase::PulledOver;
                TickRidePlanner(veh, g_ride.vehHandle, driver, me, RideDriveMode::PulledOver, now, false);
                g_host->saySafe(me, sp.defuse, sp.greet);
                g_host->showSubtitle("CJ", "Hold up - pull over right here for a second.", 0x8ED498, now, 2200);
                g_host->queueNpcReply(g_ride.driverHandle, g_ride.driverPedType, sp.defuse,
                                      "Alright, pulling over. Say when you're ready.", now, 1000, 1);
                g_host->showFeedback("PULLED OVER", 0xE8C266, now, 2000);
            } else if (g_ride.dest.valid && !HasArrivedAtWaypoint(distToDest, g_cfg.arrivalRadius)) {
                g_ride.phase = RidePhase::Driving;
                ResetPlannerDriverState(g_ride.plannerDriver);
                RideDriveMode mode = g_ride.hurry ? RideDriveMode::DrivingHurry : RideDriveMode::DrivingNormal;
                TickRidePlanner(veh, g_ride.vehHandle, driver, me, mode, now, true);
                g_host->saySafe(me, sp.greet, sp.defuse);
                g_host->showSubtitle("CJ", "Alright, let's get rolling again.", 0x8ED498, now, 2200);
                g_host->queueNpcReply(g_ride.driverHandle, g_ride.driverPedType, sp.greet,
                                      "Back on the road!", now, 1000, 1);
                g_host->showFeedback("RESUMING RIDE", 0x8ED498, now, 2000);
            }
        } else if (exitPressed) {
            g_recorder.Stop();
            g_ride.lastActionMs = now;
            g_ride.flashSlot = kFlashExit;
            g_ride.flashUntilMs = now + 200;
            g_ride.phase = RidePhase::Exiting;
            g_ride.dest = DriveTarget{};
            TickRidePlanner(veh, g_ride.vehHandle, driver, me, RideDriveMode::HoldStopped, now, true);
            int meHandle = input->playerHandle >= 0 ? input->playerHandle : GetPedRef(me);
            if (meHandle >= 0) ScriptCmd(op::TASK_LEAVE_CAR).I(meHandle).I(g_ride.vehHandle).Run();
            g_host->saySafe(me, sp.defuse, sp.greet);
            g_host->showSubtitle("CJ", "Appreciate the lift! Catch you later.", 0x8ED498, now, 2200);
            g_host->queueNpcReply(g_ride.driverHandle, g_ride.driverPedType, sp.defuse,
                                  "Anytime! Take it easy.", now, 1000, 1);
            g_host->showFeedback("THANKS FOR THE RIDE", 0x8ED498, now, 2200);
        }
    }

    return 1;
}

void __cdecl ExtOnReset() {
    if (g_ride.phase != RidePhase::None) g_recorder.Stop();
    EnsureDriveApi();
    const auto* api = g_ride.playerDriving ? g_playerDriveApi : g_driveApi;
    if (api && api->clearControlOverride && g_ride.vehHandle >= 0) {
        api->clearControlOverride(g_ride.vehHandle);
    }
    g_ride = ActiveRide{};
    g_prevCustomHurryDown = false;
    g_prevCustomPullOverDown = false;
    g_prevCustomExitDown = false;
}

void __cdecl ExtOnHostShutdown() {
    // PedRobbery.asi is unloading (e.g. DevHotReload); release any active ride and drop the host pointer.
    ReleaseActiveRide();
    g_host = nullptr;
    g_extToken = 0;
    g_lastBindAttemptTick = 0;
}

const pedrob::api::Extension g_extension = {
    sizeof(pedrob::api::Extension),
    pedrob::api::kVersion,
    "ask-for-ride",
    &ExtQueryAction,
    &ExtOnAction,
    &ExtOnTick,
    &ExtOnReset,
    &ExtOnHostShutdown,
};

bool StartsWithInsensitive(const wchar_t* s, const wchar_t* prefix) {
    if (!s || !prefix) return false;
    size_t plen = wcslen(prefix);
    return _wcsnicmp(s, prefix, plen) == 0;
}

const pedrob::api::HostApi* DiscoverHostApi() {
    // Fast path: standalone release binary scripts/PedRobbery.asi.
    if (HMODULE mod = GetModuleHandleW(L"PedRobbery.asi")) {
        auto fn = reinterpret_cast<pedrob::api::GetHostApiFn>(GetProcAddress(mod, "PedRobberyGetHostApiV1"));
        if (const pedrob::api::HostApi* api = pedrob::api::BindHostApi(fn)) return api;
    }

    // Fallback: DevHotReload.asi shadow-copied DLL (e.g. PedRobbery.0001.dll).
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return nullptr;

    const pedrob::api::HostApi* found = nullptr;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        do {
            if (!StartsWithInsensitive(me.szModule, L"PedRobbery")) continue;
            auto fn = reinterpret_cast<pedrob::api::GetHostApiFn>(GetProcAddress(me.hModule, "PedRobberyGetHostApiV1"));
            if (const pedrob::api::HostApi* api = pedrob::api::BindHostApi(fn)) {
                found = api;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

void UnbindFromHost() {
    if (g_host && g_extToken != 0 && g_host->unregisterExtension) {
        g_host->unregisterExtension(g_extToken);
    }
    g_host = nullptr;
    g_extToken = 0;
}

}  // namespace

void InitRide(const Config& cfg) {
    g_cfg = cfg;
    g_recorder.Stop();
    if (cfg.enabled && cfg.debugLogging) ArmRecording();
    g_prevLoggingDown = false;
    g_prevAutoDriveDown = false;
    g_ride = ActiveRide{};
    g_prevCustomHurryDown = false;
    g_prevCustomPullOverDown = false;
    g_prevCustomExitDown = false;
    g_lastBindAttemptTick = 0;
    g_driveApi = nullptr;
    g_playerDriveApi = nullptr;
    g_driveApiResolved = false;
}

void ReloadRideConfig(const Config& cfg) {
    const bool wasArmedByConfig = g_cfg.enabled && g_cfg.debugLogging;
    g_cfg = cfg;
    if (!cfg.enabled || (wasArmedByConfig && !cfg.debugLogging))
        g_recorder.Stop();
    else if (!wasArmedByConfig && cfg.debugLogging)
        ArmRecording();
    if ((!g_cfg.enabled || (g_ride.playerDriving && !g_cfg.autoDriveKey)) && g_ride.phase != RidePhase::None) {
        ReleaseActiveRide();
    }
}

void ShutdownRide() {
    ReleaseActiveRide();
    UnbindFromHost();
}

void TickHostBinding() {
    if (!g_cfg.enabled) {
        if (g_ride.phase != RidePhase::None) ReleaseActiveRide();
        return;
    }

    // While the player opens ESC -> Map in co-op (world keeps ticking while PedRobbery hides its HUD),
    // keep the physics hold override alive so GTA's stock AI never drives off during waypoint selection.
    if (g_ride.phase != RidePhase::None && g_ride.vehHandle >= 0 && MenuActive()) {
        g_recorder.Pause();
        EnsureDriveApi();
        const auto* api = g_ride.playerDriving ? g_playerDriveApi : g_driveApi;
        if (api && api->setControlOverride) {
            drive::ControlOverride hold{};
            hold.steerAngle = 0.0f;
            hold.gasPedal = 0.0f;
            hold.brakePedal = 1.0f;
            hold.handbrake = 1u;
            api->setControlOverride(g_ride.vehHandle, &hold);
        }
    }

    if (g_host && g_extToken != 0) return;

    DWORD tick = GetTickCount();
    if (g_lastBindAttemptTick != 0 && (tick - g_lastBindAttemptTick) < 500) return;
    g_lastBindAttemptTick = tick;

    const pedrob::api::HostApi* api = DiscoverHostApi();
    if (!api || !api->registerExtension) return;

    uint32_t token = api->registerExtension(&g_extension);
    if (token != 0) {
        g_host = api;
        g_extToken = token;
    }
}

bool IsBoundToHost() { return g_host != nullptr && g_extToken != 0; }

int GetProbeState(probe::State* out) {
    if (!out || out->size != sizeof(probe::State)) return 0;
    std::memset(out, 0, sizeof(probe::State));
    out->size = sizeof(probe::State);
    out->boundToHost = IsBoundToHost() ? 1u : 0u;
    out->phase = static_cast<uint8_t>(g_ride.phase);
    // These fields remain in the V1 probe ABI for compatibility with existing
    // probe clients; the live planner has no legacy recovery-stage counters.
    out->recoveryStage = 0;
    out->primaryThreat = g_ride.lastStep.staticGuardActive ? 1u : 0u;
    out->usingDirectPhysics = g_ride.lastStep.usingDirectPhysics ? 1u : 0u;
    out->usingGpsRoute = g_ride.lastStep.usingGpsRoute ? 1u : 0u;
    out->hurry = g_ride.hurry ? 1u : 0u;
    out->handbrake = g_ride.lastStep.handbrake ? 1u : 0u;
    out->driverHandle = g_ride.driverHandle;
    out->vehHandle = g_ride.vehHandle;
    out->routeNodes = static_cast<uint32_t>(g_ride.plannerDriver.cachedRoute.size());
    out->repositionCount = 0;
    out->reverseCount = 0;
    out->distToDest = g_ride.lastDistToDest;
    out->steerAngle = g_ride.lastStep.steerAngle;
    out->gasPedal = g_ride.lastStep.gasPedal;
    out->brakePedal = g_ride.lastStep.brakePedal;
    out->targetSpeedMps = g_ride.lastStep.targetSpeedMps;
    return 1;
}

int GetPlannerProbeState(probe::PlannerState* out) {
    if (!out || out->size != sizeof(probe::PlannerState)) return 0;
    std::memset(out, 0, sizeof(*out));
    out->size = sizeof(*out);
    out->enabled = 1u;
    out->active = g_ride.lastStep.usingPlanner ? 1u : 0u;
    out->status = g_ride.lastStep.plannerStatus;
    out->feasible = out->active && out->status == 0 ? 1u : 0u;
    out->candidateCount = g_ride.lastStep.plannerCandidates;
    out->actorCount = g_ride.lastStep.plannerActors;
    out->objectCount = g_ride.lastStep.plannerObjects;
    out->contactRiskCount = g_ride.lastStep.plannerContactRisks;
    out->routeNodes = static_cast<uint32_t>(g_ride.plannerDriver.cachedRoute.size());
    out->lastPlanMs = g_ride.plannerDriver.planner.lastPlanMs;
    out->targetSpeedMps = g_ride.lastStep.targetSpeedMps;
    out->lateralErrorM = g_ride.lastStep.plannerLateralErrorM;
    out->selectedProfile = g_ride.lastStep.plannerSelectedProfile;
    out->selectedPathFamily = g_ride.lastStep.plannerSelectedPathFamily;
    out->selectedTargetSpeedMps = g_ride.lastStep.plannerSelectedTargetSpeedMps;
    return 1;
}

}  // namespace askride
