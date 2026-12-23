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

#include "../ped-robbery/ped_robbery_api.h"
#include "../self-driving/game_sa.h"
#include "../self-driving/ini_text.h"
#include "../self-driving/self_driving_api.h"
#include "../self-driving/waypoint.h"

namespace askride {

using namespace selfdrive::sa;
using selfdrive::ClassifyWaypointState;
using selfdrive::HasArrivedAtWaypoint;
using selfdrive::WaypointDistance;
using selfdrive::WaypointState;
using selfdrive::api::Mode;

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

namespace {

constexpr uint32_t kActionAskRide = 1;
constexpr uint8_t kFlashNone = 0;
constexpr uint8_t kFlashHurry = 1;
constexpr uint8_t kFlashPullOver = 2;
constexpr uint8_t kFlashExit = 3;

struct Destination {
    float x = 0.0f;
    float y = 0.0f;
    bool valid = false;
};

struct ActiveRide {
    RidePhase phase = RidePhase::None;
    int driverHandle = -1;
    int vehHandle = -1;
    int seatIdx = 0;
    int32_t driverPedType = PED_TYPE_CIVMALE;
    bool hurry = false;
    Destination dest{};
    bool newTrip = true;  // sent with the next command
    selfdrive::api::Status car{};
    float lastDistToDest = 0.0f;
    uint32_t startedMs = 0;
    uint32_t lastActionMs = 0;
    uint8_t flashSlot = kFlashNone;
    uint32_t flashUntilMs = 0;
};

Config g_cfg;
ActiveRide g_ride;

const pedrob::api::HostApi* g_host = nullptr;
uint32_t g_extToken = 0;
DWORD g_lastBindAttemptTick = 0;

const selfdrive::api::Api* g_drivingApi = nullptr;
DWORD g_lastDrivingLookup = 0;

bool g_prevCustomHurryDown = false;
bool g_prevCustomPullOverDown = false;
bool g_prevCustomExitDown = false;

// Calls accept with each loaded copy of an export until it returns true. DevHotReload.asi loads
// shadow copies such as PedRobbery.0001.dll.
template <class Fn, class Accept>
void FindExport(const wchar_t* stem, const char* symbol, Accept&& accept) {
    if (HMODULE mod = GetModuleHandleW((std::wstring(stem) + L".asi").c_str())) {
        if (accept(reinterpret_cast<Fn>(GetProcAddress(mod, symbol)))) return;
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return;
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Module32FirstW(snap, &entry); more; more = Module32NextW(snap, &entry)) {
        if (_wcsnicmp(entry.szModule, stem, wcslen(stem)) == 0 &&
            accept(reinterpret_cast<Fn>(GetProcAddress(entry.hModule, symbol)))) {
            break;
        }
    }
    CloseHandle(snap);
}

// SelfDriving.asi, or null while it is missing, disabled or being reloaded.
const selfdrive::api::Api* Driving() {
    HMODULE owner = nullptr;
    if (g_drivingApi &&
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(g_drivingApi), &owner) &&
        g_drivingApi->running()) {
        return g_drivingApi;
    }
    g_drivingApi = nullptr;
    const DWORD tick = GetTickCount();
    if (g_lastDrivingLookup != 0 && tick - g_lastDrivingLookup < 500) return nullptr;
    g_lastDrivingLookup = tick;
    FindExport<selfdrive::api::GetApi>(L"SelfDriving", "SelfDrivingGetApiV1", [](selfdrive::api::GetApi get) {
        g_drivingApi = selfdrive::api::Bind(get);
        return g_drivingApi != nullptr;
    });
    return g_drivingApi;
}

void DriveCar(Mode mode, uint32_t now, bool refreshRoute) {
    g_ride.car = {};
    const auto* driving = Driving();
    if (!driving) return;
    const selfdrive::api::Command command{g_ride.vehHandle, mode, g_ride.dest.x, g_ride.dest.y, now,
                                          g_ride.dest.valid, g_ride.newTrip, refreshRoute, 0};
    driving->drive(&command, &g_ride.car);
    g_ride.newTrip = false;
}

Mode DriveMode() { return g_ride.hurry ? Mode::Hurry : Mode::Normal; }

void EndRecording() {
    if (const auto* driving = Driving()) driving->endTrip();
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
    if (g_ride.vehHandle >= 0) {
        if (const auto* driving = Driving()) driving->release(g_ride.vehHandle);
        CVehicle* veh = GetVehicle(g_ride.vehHandle);
        if (veh && IsVehicleValid(veh) && veh->Driver() && veh->Driver() != FindPlayerPed(0)) {
            ScriptCmd(op::CAR_WANDER_RANDOMLY).I(g_ride.vehHandle).Run();
            ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(g_ride.vehHandle).F(14.0f).Run();
            ScriptCmd(op::SET_CAR_DRIVING_STYLE).I(g_ride.vehHandle).I(0).Run();
        }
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
    CopyStr(outBuf, bufSize, ini::KeyLabel(vk).c_str());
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

void TriggerArrival(CPed* driver, uint32_t now, bool roadClosed = false) {
    EndRecording();
    g_ride.phase = RidePhase::Arrived;
    DriveCar(Mode::Hold, now, true);

    pedrob::api::SpeechIds sp = GetSpeechIds();
    if (g_host) {
        if (g_host->saySafe) g_host->saySafe(driver, sp.defuse, sp.greet);
        if (g_host->showSubtitle) {
            g_host->showSubtitle(DriverSpeakerName(g_ride.driverPedType),
                                 roadClosed ? "Road's closed. This is as close as I can get you."
                                            : "Here we are! Watch yourself out there.",
                                 0xE8C266, now, 3000);
        }
        if (g_host->showFeedback) {
            if (roadClosed) g_host->showFeedback("ROAD CLOSED - CAN'T GET CLOSER", 0xE8C266, now, 3200);
            else g_host->showFeedback("ARRIVED AT DESTINATION!", 0x7ED97E, now, 3200);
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

    const auto* driving = Driving();
    if (!driving || !driving->available()) {
        g_host->showFeedback(driving ? "RIDES REQUIRE UPDATED COOP.ASI" : "RIDES REQUIRE SELFDRIVING.ASI", 0xE8A848, now, 2200);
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

    DriveCar(Mode::Hold, now, true);

    float wpX = 0.0f, wpY = 0.0f;
    bool hasWp = GetMapWaypoint(wpX, wpY);
    g_host->showSubtitle("CJ", "Hey, mind giving me a lift?", 0x8ED498, now, 2200);
    g_host->queueNpcReply(ctx->targetHandle, pt, sp.greet,
                          hasWp ? "Sure, hop in! I'll take you right to your marker."
                                : "Sure, hop in! Mark where you wanna go on the map.",
                          now, 1100, 1);
    g_host->showFeedback(hasWp ? "HOP IN! HEADING TO WAYPOINT" : "HOP IN! (SET WAYPOINT ON MAP)", 0x8ED498, now, 2800);
}

uint8_t __cdecl ExtOnTick(const pedrob::api::FrameInput* input, pedrob::api::HudOverride* outHud) {
    if (!input || !outHud || !g_host) return 0;

    bool focused = input->focused != 0;
    bool customHurryPressed = SampleCustomPress(g_cfg.hurryKey, focused, g_prevCustomHurryDown);
    bool customPullOverPressed = SampleCustomPress(g_cfg.pullOverKey, focused, g_prevCustomPullOverDown);
    bool customExitPressed = SampleCustomPress(g_cfg.exitKey, focused, g_prevCustomExitDown);

    if (!g_cfg.enabled || g_ride.phase == RidePhase::None) return 0;
    CPed* me = static_cast<CPed*>(input->playerPed);
    uint32_t now = input->nowMs;
    bool controlsOk = input->controlsOk != 0;

    bool hurryPressed = (g_cfg.hurryKey == kUseHostKey) ? (input->greetPressed != 0) : customHurryPressed;
    bool pullOverPressed = (g_cfg.pullOverKey == kUseHostKey) ? (input->antagonizePressed != 0) : customPullOverPressed;
    bool exitPressed = (g_cfg.exitKey == kUseHostKey) ? (input->defusePressed != 0) : customExitPressed;

    int hurryVk = (g_cfg.hurryKey == kUseHostKey) ? input->greetKey : g_cfg.hurryKey;
    int pullOverVk = (g_cfg.pullOverKey == kUseHostKey) ? input->antagonizeKey : g_cfg.pullOverKey;
    int exitVk = (g_cfg.exitKey == kUseHostKey) ? input->defuseKey : g_cfg.exitKey;

    CPed* driver = GetPed(g_ride.driverHandle);
    CVehicle* veh = GetVehicle(g_ride.vehHandle);
    if (!me || !driver || !IsPedValid(driver) || !driver->IsAlive() || !veh || !IsVehicleValid(veh) ||
        veh->Health() <= 250.0f || veh->Driver() != driver) {
        bool wasSeated = (g_ride.phase != RidePhase::Boarding && g_ride.phase != RidePhase::Exiting);
        ReleaseActiveRide();
        if (wasSeated) {
            g_host->showFeedback("RIDE ENDED", 0xE8A848, now, 2200);
        }
        return 0;
    }

    // Keep SA:COOP's ambient ped system from stealing our driver while the ride is active.
    if (g_host->excludeAmbientPed) g_host->excludeAmbientPed(g_ride.driverHandle);

    CVector mePos = me->GetPosition();
    CVector carPos = veh->GetPosition();
    pedrob::api::SpeechIds sp = GetSpeechIds();
    float arrivalRadius = 18.0f, graceRadius = 45.0f;
    if (const auto* driving = Driving()) driving->arrival(&arrivalRadius, &graceRadius);

    if (g_ride.phase == RidePhase::Boarding) {
        if (me->InVehicle() && me->Vehicle() == veh) {
            float wpX = 0.0f, wpY = 0.0f;
            if (GetMapWaypoint(wpX, wpY)) {
                float dist2D = WaypointDistance(carPos.x, carPos.y, wpX, wpY);
                g_ride.dest = {wpX, wpY, true};
                g_ride.newTrip = true;
                if (!HasArrivedAtWaypoint(dist2D, arrivalRadius)) {
                    g_ride.phase = RidePhase::Driving;
                    DriveCar(DriveMode(), now, true);
                    g_host->saySafe(me, sp.greet, sp.defuse);
                    g_host->showSubtitle("CJ", "Take me to the spot I marked on the map.", 0x8ED498, now, 2200);
                    g_host->queueNpcReply(g_ride.driverHandle, g_ride.driverPedType, sp.greet,
                                          "You got it! Sit back and relax.", now, 1100, 1);
                    g_host->showFeedback("DRIVING TO WAYPOINT", 0x8ED498, now, 2400);
                } else {
                    g_ride.phase = RidePhase::Arrived;
                    DriveCar(Mode::Hold, now, true);
                    g_host->showFeedback("ALREADY AT WAYPOINT - MARK NEW SPOT", 0xE8C266, now, 2800);
                }
            } else {
                g_ride.phase = RidePhase::WaitingForWaypoint;
                g_ride.dest = Destination{};
                DriveCar(Mode::Hold, now, true);
                g_host->showFeedback("OPEN MAP (ESC) TO SET DESTINATION", 0xE8C266, now, 3200);
            }
        } else {
            uint32_t boardTimeoutMs = static_cast<uint32_t>(g_cfg.boardingTimeoutSeconds * 1000.0f);
            if (me->InVehicle() || (carPos - mePos).Length() > 22.0f || now - g_ride.startedMs > boardTimeoutMs) {
                ReleaseActiveRide();
                g_host->showFeedback("RIDE CANCELLED", 0xD8D4C8, now, 1800);
                return 0;
            }
            DriveCar(Mode::Hold, now, false);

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
        DriveCar(Mode::Hold, now, false);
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
    float distToLastDest = g_ride.dest.valid ? WaypointDistance(carPos.x, carPos.y, g_ride.dest.x, g_ride.dest.y) : -1.0f;
    WaypointState wpState = ClassifyWaypointState(hasWp, g_ride.dest.valid, distToLastDest, arrivalRadius,
                                                  graceRadius);

    bool forceRouteRefresh = false;
    if (wpState == WaypointState::Present) {
        bool changed = !g_ride.dest.valid || WaypointDistance(wpX, wpY, g_ride.dest.x, g_ride.dest.y) > 15.0f;
        if (changed) {
            float dist2D = WaypointDistance(carPos.x, carPos.y, wpX, wpY);
            g_ride.dest = {wpX, wpY, true};
            g_ride.newTrip = true;
            forceRouteRefresh = true;
            if (!HasArrivedAtWaypoint(dist2D, arrivalRadius)) {
                bool wasDriving = (g_ride.phase == RidePhase::Driving || g_ride.phase == RidePhase::PulledOver);
                g_ride.phase = RidePhase::Driving;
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
    } else if (g_ride.phase == RidePhase::Driving || g_ride.phase == RidePhase::PulledOver) {
        if (wpState == WaypointState::MissingAutoClearedAtArrival && g_ride.phase == RidePhase::Driving) {
            // Issue #20 compatibility: map waypoint auto-cleared right as we reached the destination.
            g_ride.dest.valid = false;
            TriggerArrival(driver, now);
        } else {
            g_ride.phase = RidePhase::WaitingForWaypoint;
            g_ride.dest = Destination{};
            DriveCar(Mode::Hold, now, true);
            g_host->showFeedback("WAYPOINT CLEARED - MARK NEW SPOT", 0xE8C266, now, 2400);
        }
    }

    float distToDest = g_ride.dest.valid ? WaypointDistance(carPos.x, carPos.y, g_ride.dest.x, g_ride.dest.y) : 0.0f;
    g_ride.lastDistToDest = distToDest;

    if (g_ride.phase == RidePhase::Driving) {
        if (!g_ride.car.destinationOnOtherLevel && HasArrivedAtWaypoint(distToDest, arrivalRadius)) {
            TriggerArrival(driver, now);
        } else {
            DriveCar(DriveMode(), now, forceRouteRefresh);
            if (g_ride.car.atClosedRoad) TriggerArrival(driver, now, true);
        }
    } else {
        DriveCar(g_ride.phase == RidePhase::PulledOver ? Mode::PulledOver : Mode::Hold, now, false);
    }

    // Build Ride HUD panel (keeps PedRobbery's RobKey 'R' untouched so the car radio still works).
    outHud->active = 1;
    outHud->armedMode = 0;
    const char* title = g_ride.car.recording ? "RIDE - REC" : "RIDE";
    CopyStr(outHud->targetTitle, sizeof(outHud->targetTitle), title);
    outHud->actionCount = 0;

    bool flashHurry = (now < g_ride.flashUntilMs && g_ride.flashSlot == kFlashHurry);
    bool flashPullOver = (now < g_ride.flashUntilMs && g_ride.flashSlot == kFlashPullOver);
    bool flashExit = (now < g_ride.flashUntilMs && g_ride.flashSlot == kFlashExit);

    if (!g_ride.car.inControl) {
        ReleaseActiveRide();
        outHud->active = 0;
        g_host->showFeedback("RIDE ENDED - LOST CONTROL OF THE CAR", 0xE8A848, now, 2200);
        return 0;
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
            DriveCar(DriveMode(), now, false);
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
                DriveCar(Mode::PulledOver, now, false);
                g_host->saySafe(me, sp.defuse, sp.greet);
                g_host->showSubtitle("CJ", "Hold up - pull over right here for a second.", 0x8ED498, now, 2200);
                g_host->queueNpcReply(g_ride.driverHandle, g_ride.driverPedType, sp.defuse,
                                      "Alright, pulling over. Say when you're ready.", now, 1000, 1);
                g_host->showFeedback("PULLED OVER", 0xE8C266, now, 2000);
            } else if (g_ride.dest.valid && !HasArrivedAtWaypoint(distToDest, arrivalRadius)) {
                g_ride.phase = RidePhase::Driving;
                g_ride.newTrip = true;
                DriveCar(DriveMode(), now, true);
                g_host->saySafe(me, sp.greet, sp.defuse);
                g_host->showSubtitle("CJ", "Alright, let's get rolling again.", 0x8ED498, now, 2200);
                g_host->queueNpcReply(g_ride.driverHandle, g_ride.driverPedType, sp.greet,
                                      "Back on the road!", now, 1000, 1);
                g_host->showFeedback("RESUMING RIDE", 0x8ED498, now, 2000);
            }
        } else if (exitPressed) {
            EndRecording();
            g_ride.lastActionMs = now;
            g_ride.flashSlot = kFlashExit;
            g_ride.flashUntilMs = now + 200;
            g_ride.phase = RidePhase::Exiting;
            g_ride.dest = Destination{};
            DriveCar(Mode::Hold, now, true);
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
    // A new game: the old handles mean nothing, so only give up control.
    if (g_ride.vehHandle >= 0) {
        if (const auto* driving = Driving()) driving->release(g_ride.vehHandle);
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

const pedrob::api::HostApi* DiscoverHostApi() {
    const pedrob::api::HostApi* api = nullptr;
    FindExport<pedrob::api::GetHostApiFn>(L"PedRobbery", "PedRobberyGetHostApiV1", [&](pedrob::api::GetHostApiFn get) {
        api = pedrob::api::BindHostApi(get);
        return api != nullptr;
    });
    return api;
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
    g_ride = ActiveRide{};
    g_prevCustomHurryDown = false;
    g_prevCustomPullOverDown = false;
    g_prevCustomExitDown = false;
    g_lastBindAttemptTick = 0;
    g_drivingApi = nullptr;
    g_lastDrivingLookup = 0;
}

void ReloadRideConfig(const Config& cfg) {
    g_cfg = cfg;
    if (!g_cfg.enabled && g_ride.phase != RidePhase::None) ReleaseActiveRide();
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
    out->usingDirectPhysics = g_ride.car.inControl;
    out->usingGpsRoute = g_ride.car.onGpsRoute;
    out->hurry = g_ride.hurry ? 1u : 0u;
    out->handbrake = g_ride.car.handbrake;
    out->driverHandle = g_ride.driverHandle;
    out->vehHandle = g_ride.vehHandle;
    out->routeNodes = g_ride.car.routeNodes;
    out->distToDest = g_ride.lastDistToDest;
    out->steerAngle = g_ride.car.steerAngle;
    out->gasPedal = g_ride.car.gasPedal;
    out->brakePedal = g_ride.car.brakePedal;
    out->targetSpeedMps = g_ride.car.targetSpeedMps;
    return 1;
}

}  // namespace askride
