#include "interaction.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_map>

#include "game_sa.h"
#include "../../../src/client/shared/api/AmbientPedApi.h"

namespace pedrob {

using namespace sa;

PedProfile ProfileForPedType(int32_t pedType) {
    switch (pedType) {
        case PED_TYPE_DEALER:
            return {"DRUG DEALER", 45, 20, 65, 150, 480, false};
        case PED_TYPE_GANG1:
            return {"BALLAS", 35, 15, 80, 45, 220, false};
        case PED_TYPE_GANG2:
            return {"GROVE STREET", 35, 15, 80, 45, 220, false};
        case PED_TYPE_GANG3:
            return {"VAGOS", 35, 15, 80, 45, 220, false};
        case PED_TYPE_GANG4:
            return {"SAN FIERRO RIFA", 35, 15, 80, 45, 220, false};
        case PED_TYPE_GANG5:
            return {"DA NANG BOYS", 35, 15, 80, 45, 220, false};
        case PED_TYPE_GANG6:
            return {"MAFIA", 35, 15, 80, 55, 240, false};
        case PED_TYPE_GANG7:
            return {"TRIADS", 35, 15, 80, 55, 240, false};
        case PED_TYPE_GANG8:
            return {"AZTECAS", 35, 15, 80, 45, 220, false};
        case PED_TYPE_GANG9:
        case PED_TYPE_GANG10:
            return {"GANG MEMBER", 35, 15, 80, 45, 220, false};
        case PED_TYPE_COP:
            return {"POLICE OFFICER", 10, 0, 95, 35, 120, true};
        case PED_TYPE_MEDIC:
            return {"PARAMEDIC", 80, 50, 15, 35, 110, false};
        case PED_TYPE_FIREMAN:
            return {"FIREFIGHTER", 75, 45, 25, 35, 110, false};
        case PED_TYPE_CRIMINAL:
            return {"HUSTLER", 45, 20, 70, 65, 240, false};
        case PED_TYPE_BUM:
            return {"DRIFTER", 88, 65, 10, 5, 28, false};
        case PED_TYPE_PROSTITUTE:
            return {"STRANGER", 82, 55, 15, 25, 125, false};
        case PED_TYPE_CIVMALE:
        case PED_TYPE_CIVFEMALE:
        default:
            return {"STRANGER", 76, 48, 22, 18, 125, false};
    }
}

int ClassifyWeapon(int32_t weaponType) {
    // 0 = unarmed/harmless, 1 = melee threat, 2 = firearm/explosive threat
    if (weaponType <= 1 || weaponType == 14 || weaponType == 15 || weaponType == 40 ||
        weaponType == 43 || weaponType == 44 || weaponType == 45 || weaponType == 46) {
        return 0;
    }
    if ((weaponType >= 2 && weaponType <= 13) || weaponType == 41 || weaponType == 42) {
        return 1;
    }
    if (weaponType >= 16 && weaponType <= 39) {
        return 2;
    }
    return 0;
}

bool IsGangPedType(int32_t pedType) {
    return pedType >= PED_TYPE_GANG1 && pedType <= PED_TYPE_GANG10;
}

bool IsAlliedGangType(int32_t pedType, bool lowriderCompleted) {
    if (pedType == PED_TYPE_GANG2) return true;  // Grove Street Families
    if (pedType == PED_TYPE_GANG8 && lowriderCompleted) return true;  // Varrios Los Aztecas after Lowrider
    return false;
}

const char* TalkOptionLabel(int32_t pedType, PedDisposition state, bool alreadyAsked, bool targetInVehicle) {
    if (state == PedDisposition::Agitated) return targetInVehicle ? "Keep Driving" : "Back Off";
    if (state == PedDisposition::Idle) return targetInVehicle ? "Ask Traffic" : "Small Talk";
    switch (pedType) {
        case PED_TYPE_MEDIC:
            return alreadyAsked ? "Thank Medic" : "Ask for Checkup";
        case PED_TYPE_BUM:
            return alreadyAsked ? "Wish Well" : "Give $5";
        case PED_TYPE_COP:
            return "Ask Officer";
        case PED_TYPE_FIREMAN:
            return "Thank for Service";
        case PED_TYPE_DEALER:
            return "Ask About Product";
        case PED_TYPE_CRIMINAL:
            return "Ask for Score";
        case PED_TYPE_PROSTITUTE:
            return "Flirt";
        default:
            if (targetInVehicle) return alreadyAsked ? "Small Talk" : "Ask About Ride";
            return alreadyAsked ? "Small Talk" : "Ask Rumor";
    }
}

int32_t FindSweetMissionCounterOffset(const uint8_t* scriptSpace, size_t size) {
    if (!scriptSpace || size < 16) return -1;
    // Pattern in main.scm Sweet launcher:
    //   0038: $flag_sweet_mission_counter == 6
    //   ...
    //   00BA: text_styled 'SWEET_6' 1000 2
    static constexpr uint8_t kSweet6Sig[10] = {0xBA, 0x00, 0x09, 'S', 'W', 'E', 'E', 'T', '_', '6'};
    for (size_t pos = 0; pos + sizeof(kSweet6Sig) <= size; ++pos) {
        if (std::memcmp(scriptSpace + pos, kSweet6Sig, sizeof(kSweet6Sig)) != 0) continue;
        size_t backStart = pos > 64 ? pos - 64 : 0;
        for (size_t q = pos; q-- > backStart;) {
            if (q + 7 > pos) continue;
            if (scriptSpace[q] != 0x38 || scriptSpace[q + 1] != 0x00 || scriptSpace[q + 2] != 0x02) continue;
            uint16_t varOff = static_cast<uint16_t>(scriptSpace[q + 3]) |
                              static_cast<uint16_t>(static_cast<uint16_t>(scriptSpace[q + 4]) << 8);
            bool matchesSix = false;
            if (scriptSpace[q + 5] == 0x04 && scriptSpace[q + 6] == 6) {
                matchesSix = true;
            } else if (q + 8 <= pos && scriptSpace[q + 5] == 0x05 && scriptSpace[q + 6] == 6 && scriptSpace[q + 7] == 0) {
                matchesSix = true;
            } else if (q + 10 <= pos && scriptSpace[q + 5] == 0x01 && scriptSpace[q + 6] == 6 &&
                       scriptSpace[q + 7] == 0 && scriptSpace[q + 8] == 0 && scriptSpace[q + 9] == 0) {
                matchesSix = true;
            }
            if (matchesSix && varOff >= 4 && varOff + 4 <= size) {
                return static_cast<int32_t>(varOff);
            }
        }
    }
    return -1;
}

float ScoreTargetCandidate(float camToPedDist, float playerToPedDist, float maxRange, float forwardDot) {
    if (playerToPedDist > maxRange || camToPedDist <= 0.25f) return -1.0f;
    // Require target to be within ~21 degrees of the camera aim ray.
    if (forwardDot < 0.93f) return -1.0f;
    float angularPenalty = (1.0f - forwardDot) * 45.0f;
    return angularPenalty + playerToPedDist * 0.22f;
}

bool CanTalkFromVehicle(float speedMetersPerSec, float maxSpeedMps) {
    return maxSpeedMps > 0.0f && speedMetersPerSec >= 0.0f && speedMetersPerSec <= maxSpeedMps;
}

bool CanTalkToDriver(bool targetInVehicle, bool isDriver, float targetVehSpeedMps, float maxSpeedMps) {
    return targetInVehicle && isDriver && CanTalkFromVehicle(targetVehSpeedMps, maxSpeedMps);
}

bool CanOfferRide(bool playerInVehicle, bool targetInVehicle, bool hasFreeSeat, PedDisposition state) {
    if (playerInVehicle || !targetInVehicle || !hasFreeSeat) return false;
    return state == PedDisposition::Idle || state == PedDisposition::Friendly;
}

float RideDistance2D(float ax, float ay, float bx, float by) {
    return std::hypot(bx - ax, by - ay);
}

bool HasArrivedAtWaypoint(float dist2D, float thresholdMeters) {
    return dist2D >= 0.0f && dist2D <= thresholdMeters;
}

float ScoreInCarCandidate(float playerToPedDist, float maxRange, float forwardDot) {
    if (maxRange <= 0.0f || playerToPedDist > maxRange || playerToPedDist < 0.5f) return -1.0f;
    float viewBonus = std::max(0.0f, forwardDot) * 0.85f;
    return std::max(0.0f, playerToPedDist - viewBonus);
}

namespace {

struct TrackedPed {
    PedDisposition state = PedDisposition::Idle;
    int greetCount = 0;
    int talkCount = 0;
    int antagonizeCount = 0;
    bool specialTalkDone = false;
    bool cashDropped = false;
    bool shakenDown = false;
    bool handsUp = false;
    bool decisionOverridden = false;
    uint32_t dropCashAtMs = 0;
    uint32_t lastHandsUpRefreshMs = 0;
    uint32_t lastAimedMs = 0;
    uint32_t pendingReplyMs = 0;
    uint16_t pendingReplyCtx = 0;
    std::string pendingReplySpeaker;
    std::string pendingReplySubtitle;
    uint32_t lastInteractionMs = 0;
};

Config g_cfg;
HudModel g_hud;
std::unordered_map<int, TrackedPed> g_peds;

uint32_t g_rngState = 0x9E3779B9u;
uint32_t g_lastTimeMs = 0;
CPed* g_lastPlayerPed = nullptr;

int g_stickyHandle = -1;
uint32_t g_stickyMs = 0;
uint32_t g_lastActionMs = 0;

ActionKind g_flashKind = ActionKind::Greet;
uint32_t g_flashUntilMs = 0;

std::string g_feedbackText;
uint32_t g_feedbackColor = 0xF2EEE4;
uint32_t g_feedbackUntilMs = 0;

std::string g_subtitleSpeaker;
std::string g_subtitleText;
uint32_t g_subtitleSpeakerColor = 0xE8C266;
uint32_t g_subtitleUntilMs = 0;

int g_witnessHandle = -1;
uint32_t g_pendingWantedMs = 0;
uint32_t g_lastFighterScanMs = 0;

bool g_sweetCounterScanned = false;
int32_t g_sweetCounterOffset = -1;

bool g_prevRobDown = false;
bool g_prevGreetDown = false;
bool g_prevAntagDown = false;
bool g_prevDefuseDown = false;

// Optional SA:COOP interop resolved dynamically from coop.asi / coop.dll (null in single-player).
using CoopGetPedOwnershipFn = int(__cdecl*)(void*);
using CoopRequestPedOwnershipFn = int(__cdecl*)(void*);

CoopGetPedOwnershipFn g_coopGetOwnership = nullptr;
CoopRequestPedOwnershipFn g_coopRequestOwnership = nullptr;
const ambient::Api* g_ambient = nullptr;
bool g_coopResolved = false;

struct PendingCoopAction {
    bool active = false;
    int handle = -1;
    ActionKind kind = ActionKind::Greet;
    int weapClass = 0;
    uint32_t expireMs = 0;
};
PendingCoopAction g_pendingAction;

enum class RidePhase : uint8_t {
    None = 0,
    Boarding,
    WaitingForWaypoint,
    Driving,
    Arrived,
};

struct ActiveRide {
    RidePhase phase = RidePhase::None;
    int driverHandle = -1;
    int vehHandle = -1;
    int seatIdx = 0;
    int32_t driverPedType = PED_TYPE_CIVMALE;
    bool hurry = false;
    bool hasDest = false;
    float destX = 0.0f;
    float destY = 0.0f;
    uint32_t startedMs = 0;
    uint32_t lastDriveCmdMs = 0;
    uint32_t lastHoldCmdMs = 0;
};
ActiveRide g_ride;

void EnsureCoopInterop() {
    if (g_coopResolved) return;
    HMODULE coop = GetModuleHandleW(L"coop.asi");
    if (!coop) coop = GetModuleHandleW(L"coop.dll");
    if (!coop) return;
    g_coopGetOwnership = reinterpret_cast<CoopGetPedOwnershipFn>(GetProcAddress(coop, "CoopGetPedOwnership"));
    g_coopRequestOwnership = reinterpret_cast<CoopRequestPedOwnershipFn>(GetProcAddress(coop, "CoopRequestPedOwnership"));
    g_ambient = ambient::Bind(reinterpret_cast<ambient::GetApi>(GetProcAddress(coop, "CoopGetAmbientPedApiV1")));
    g_coopResolved = true;
}

// Returns: 0 = offline/local, 1 = locally owned co-op ped, 2 = transferable remote mirror, 3 = non-transferable/player.
int GetCoopOwnership(CPed* ped) {
    EnsureCoopInterop();
    if (!g_coopGetOwnership) return 0;
    return g_coopGetOwnership(ped);
}

int RequestCoopOwnership(CPed* ped) {
    EnsureCoopInterop();
    if (!g_coopRequestOwnership) return 1;
    return g_coopRequestOwnership(ped);
}

// Authoritative focus check that works cleanly with SA:COOP's multi_instance=1 & run_in_background=1.
bool IsWindowFocused() {
    HWND gw = static_cast<HWND>(GameWindow());
    if (gw) return GetForegroundWindow() == gw;
    return IsForeground();
}

uint32_t NextRand() {
    uint32_t x = g_rngState ^ (TimeMs() * 2654435761u);
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rngState = x ? x : 0xA5A5A5A5u;
    return g_rngState;
}

int RandRange(int lo, int hi) {
    if (hi <= lo) return lo;
    return lo + static_cast<int>(NextRand() % static_cast<uint32_t>(hi - lo + 1));
}

bool RollPct(int pct) {
    if (pct <= 0) return false;
    if (pct >= 100) return true;
    return RandRange(1, 100) <= pct;
}

void ShowFeedback(const std::string& text, uint32_t colorRgb, uint32_t now, uint32_t durationMs = 2800) {
    g_feedbackText = text;
    g_feedbackColor = colorRgb;
    g_feedbackUntilMs = now + durationMs;
}

const char* SpeakerNameForPedType(int32_t pedType) {
    switch (pedType) {
        case PED_TYPE_DEALER: return "Dealer";
        case PED_TYPE_GANG1: return "Ballas";
        case PED_TYPE_GANG2: return "Grove Street";
        case PED_TYPE_GANG3: return "Vagos";
        case PED_TYPE_GANG4: return "Rifa";
        case PED_TYPE_GANG5: return "Da Nang Boys";
        case PED_TYPE_GANG6: return "Mafia";
        case PED_TYPE_GANG7: return "Triads";
        case PED_TYPE_GANG8: return "Aztecas";
        case PED_TYPE_GANG9:
        case PED_TYPE_GANG10: return "Gang Member";
        case PED_TYPE_COP: return "Officer";
        case PED_TYPE_MEDIC: return "Paramedic";
        case PED_TYPE_FIREMAN: return "Firefighter";
        case PED_TYPE_CRIMINAL: return "Hustler";
        case PED_TYPE_BUM: return "Drifter";
        default: return "Stranger";
    }
}

void ShowSubtitle(const std::string& speaker, const std::string& line, uint32_t speakerRgb,
                  uint32_t now, uint32_t durationMs = 2800) {
    if (!g_cfg.enableSubtitles || line.empty()) return;
    g_subtitleSpeaker = speaker;
    g_subtitleText = line;
    g_subtitleSpeakerColor = speakerRgb;
    g_subtitleUntilMs = now + durationMs;
}

void QueueNpcReply(TrackedPed& tp, int32_t pedType, uint16_t ctx, const char* replyLine,
                   uint32_t now, uint32_t delayMs = 1200, bool targetInVehicle = false) {
    tp.pendingReplyMs = now + delayMs;
    tp.pendingReplyCtx = ctx;
    if (targetInVehicle && (pedType == PED_TYPE_CIVMALE || pedType == PED_TYPE_CIVFEMALE)) {
        tp.pendingReplySpeaker = "Driver";
    } else {
        tp.pendingReplySpeaker = SpeakerNameForPedType(pedType);
    }
    tp.pendingReplySubtitle = replyLine ? replyLine : "";
}

void SaySafe(CPed* ped, uint16_t primaryCtx, uint16_t fallbackCtx = 0xFFFF) {
    if (!g_cfg.enableSpeech || !ped) return;
    if (PedSay(ped, primaryCtx, 0) < 0 && fallbackCtx != 0xFFFF) {
        PedSay(ped, fallbackCtx, 0);
    }
}

void ResetAll() {
    g_peds.clear();
    g_stickyHandle = -1;
    g_stickyMs = 0;
    g_lastActionMs = 0;
    g_flashUntilMs = 0;
    g_feedbackText.clear();
    g_feedbackUntilMs = 0;
    g_subtitleSpeaker.clear();
    g_subtitleText.clear();
    g_subtitleUntilMs = 0;
    g_witnessHandle = -1;
    g_pendingWantedMs = 0;
    g_lastFighterScanMs = 0;
    g_sweetCounterScanned = false;
    g_sweetCounterOffset = -1;
    g_pendingAction = PendingCoopAction{};
    g_ride = ActiveRide{};
    g_hud = HudModel{};
}

bool IsLowriderCompleted() {
    if (!g_sweetCounterScanned) {
        g_sweetCounterScanned = true;
        constexpr size_t kMainScmScanBytes = 200000;
        g_sweetCounterOffset = FindSweetMissionCounterOffset(
            reinterpret_cast<const uint8_t*>(addr::ScriptSpace), kMainScmScanBytes);
    }
    if (g_sweetCounterOffset < 0) return false;
    return Ref<int32_t>(addr::ScriptSpace + static_cast<uintptr_t>(g_sweetCounterOffset)) >= 7;
}

bool IsAlliedGangPed(CPed* ped) {
    if (!ped) return false;
    int32_t pt = ped->PedType();
    if (IsAlliedGangType(pt, IsLowriderCompleted())) return true;
    // Also respect any gang ped whose live acquaintance flags mark PLAYER1 (bit 0) as respected/liked.
    if (pt >= PED_TYPE_GANG1 && pt <= PED_TYPE_GANG10) {
        uint32_t friendly = ped->AcquaintanceRespect() | ped->AcquaintanceLike();
        if ((friendly & 1u) != 0) return true;
    }
    return false;
}

void EngageHostileFight(CPed* ped, int handle, int meHandle, TrackedPed& tp) {
    tp.state = PedDisposition::Hostile;
    tp.handsUp = false;
    tp.decisionOverridden = true;
    // Skip CLEAR_CHAR_TASKS while seated in a car so TASK_KILL_CHAR_ON_FOOT cleanly exits the vehicle first.
    if (!ped || !ped->InVehicle()) {
        ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
    }
    // Empty decision maker prevents GTA SA's EVENT_GUN_AIMED_AT from interrupting a fighter into raised hands.
    ScriptCmd(op::SET_CHAR_DECISION_MAKER).I(handle).I(kEmptyDecisionMaker).Run();
    ScriptCmd(op::TASK_KILL_CHAR_ON_FOOT).I(handle).I(meHandle).Run();
}

// Eligibility check independent of distance/LOS.
// Allows transferable SA:COOP remote street mirrors (which are spawned via CREATE_CHAR with CreatedBy()==PED_MISSION),
// while still protecting real story/mission NPCs and remote player peds.
// Also accepts drivers in stopped or slow-moving vehicles so CJ can talk to them on foot or car-to-car.
bool IsEligiblePed(CPed* me, CPed* ped) {
    if (!ped || ped == me || !IsPedValid(ped) || !ped->IsAlive()) return false;
    if (ped->InVehicle()) {
        CVehicle* veh = ped->Vehicle();
        if (!veh) return false;
        if (me->InVehicle() && me->Vehicle() == veh) return false;
        float speedMps = veh->MoveSpeed().Length() * 50.0f;
        if (!CanTalkToDriver(true, veh->Driver() == ped, speedMps, g_cfg.inCarMaxSpeed)) return false;
    }
    if (ped->AreaCode() != me->AreaCode()) return false;

    int32_t pt = ped->PedType();
    if (pt <= PED_TYPE_PLAYER_UNUSED) return false;
    if (pt == PED_TYPE_SPECIAL || pt == PED_TYPE_MISSION1) return false;

    int own = GetCoopOwnership(ped);
    if (own == 3) return false;                    // remote player, mission mirror, or non-transferable mirror
    if (own == 2) return true;                     // transferable co-op street mirror (will be adopted via G_PED_OWNER)
    if (own == 4) return ped->InVehicle();         // remote ambient driver mirror (talkable on connected client)

    // Single-player or local ped: skip script/mission-owned NPCs so story missions cannot soft-lock.
    if (ped->CreatedBy() == PED_MISSION) return false;
    return true;
}

bool IsInteractablePed(CPed* me, CPed* ped, float maxRange) {
    if (!IsEligiblePed(me, ped)) return false;

    CVector mePos = me->GetPosition();
    CVector pedPos = ped->GetPosition();
    if ((pedPos - mePos).Length() > maxRange) return false;

    CVector from{mePos.x, mePos.y, mePos.z + 0.65f};
    CVector to{pedPos.x, pedPos.y, pedPos.z + 0.65f};
    return LineOfSightClear(from, to);
}

bool IsPlayerAiming(CPed* me, CPad* pad) {
    if (pad->NewState.RightShoulder1 != 0) return true;
    uint16_t cm = cam::Mode();
    if (cm == 7 || cm == 8 || cm == 53 || cm == 55 || cm == 65) return true;
    CEntity* targeted = me->TargetedObject();
    if (targeted && targeted->IsPed()) return true;
    return false;
}

CPed* FindAimedPed(CPed* me, float maxRange, uint32_t now) {
    // 1. Native GTA SA lock-on target (unarmed RMB or joypad lock-on).
    CEntity* locked = me->TargetedObject();
    if (locked && locked->IsPed()) {
        CPed* ped = static_cast<CPed*>(locked);
        if (IsInteractablePed(me, ped, maxRange)) return ped;
    }

    // 2. Native 3rd-person free-aim crosshair target.
    CPed* mouseTarget = me->MouseTargetPed();
    if (mouseTarget && IsInteractablePed(me, mouseTarget, maxRange)) {
        return mouseTarget;
    }

    // 3. Camera aim-ray cone scan across PedPool.
    CPoolHeader* pool = PedPool();
    if (!pool) return nullptr;

    CVector camPos = cam::Source();
    CVector camFwd = cam::Front().Normalized();
    CVector mePos = me->GetPosition();

    CPed* best = nullptr;
    float bestScore = 1e9f;

    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        CPed* ped = reinterpret_cast<CPed*>(pool->objects + static_cast<uintptr_t>(i) * addr::PedPoolElemSize);
        if (!IsEligiblePed(me, ped)) continue;

        CVector pedPos = ped->GetPosition();
        float playerDist = (pedPos - mePos).Length();
        if (playerDist > maxRange) continue;

        CVector pedChest{pedPos.x, pedPos.y, pedPos.z + 0.35f};
        CVector toPed = pedChest - camPos;
        float camDist = toPed.Length();
        if (camDist < 0.3f) continue;

        float dot = (toPed * (1.0f / camDist)).Dot(camFwd);
        float score = ScoreTargetCandidate(camDist, playerDist, maxRange, dot);
        if (score < 0.0f || score >= bestScore) continue;

        CVector from{mePos.x, mePos.y, mePos.z + 0.65f};
        CVector to{pedPos.x, pedPos.y, pedPos.z + 0.65f};
        if (!LineOfSightClear(from, to)) continue;

        bestScore = score;
        best = ped;
    }

    if (best) return best;

    // 4. Short sticky grace window so the HUD doesn't flicker while a held-up ped shifts.
    if (g_stickyHandle >= 0 && now - g_stickyMs <= 350) {
        CPed* prev = GetPed(g_stickyHandle);
        if (prev && IsInteractablePed(me, prev, maxRange + 2.0f)) {
            CVector toPed = (prev->GetPosition() - camPos).Normalized();
            if (toPed.Dot(camFwd) > 0.72f) return prev;
        }
    }

    return nullptr;
}

CPed* FindNearbyPedFromVehicle(CPed* me, float maxRange, uint32_t now) {
    if (maxRange <= 0.0f) return nullptr;
    CPoolHeader* pool = PedPool();
    if (!pool) return nullptr;

    CVector mePos = me->GetPosition();
    CVector camFwd = cam::Front().Normalized();

    CPed* best = nullptr;
    float bestScore = 1e9f;

    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        CPed* ped = reinterpret_cast<CPed*>(pool->objects + static_cast<uintptr_t>(i) * addr::PedPoolElemSize);
        if (!IsEligiblePed(me, ped)) continue;

        CVector pedPos = ped->GetPosition();
        CVector delta = pedPos - mePos;
        float dist = delta.Length();
        if (dist > maxRange || dist < 0.5f) continue;

        float dot = (delta * (1.0f / dist)).Dot(camFwd);
        float score = ScoreInCarCandidate(dist, maxRange, dot);
        if (score < 0.0f || score >= bestScore) continue;

        CVector from{mePos.x, mePos.y, mePos.z + 0.85f};
        CVector to{pedPos.x, pedPos.y, pedPos.z + 0.65f};
        if (!LineOfSightClear(from, to)) continue;

        bestScore = score;
        best = ped;
    }

    if (best) return best;

    if (g_stickyHandle >= 0 && now - g_stickyMs <= 400) {
        CPed* prev = GetPed(g_stickyHandle);
        if (prev && IsEligiblePed(me, prev) && (prev->GetPosition() - mePos).Length() <= maxRange + 1.5f) {
            return prev;
        }
    }
    return nullptr;
}

void DropRobberyCash(CPed* me, CPed* ped, int totalAmount) {
    if (totalAmount <= 0) return;
    CVector pedPos = ped->GetPosition();
    CVector toMe = me->GetPosition() - pedPos;
    toMe.z = 0.0f;
    CVector dir = toMe.Length2D() > 0.05f ? toMe.Normalized() : CVector{0.0f, 1.0f, 0.0f};
    CVector right{-dir.y, dir.x, 0.0f};

    int stacks = totalAmount >= 140 ? 3 : (totalAmount >= 55 ? 2 : 1);
    int remaining = totalAmount;
    for (int i = 0; i < stacks; ++i) {
        int share = (i == stacks - 1) ? remaining : std::max(1, remaining / (stacks - i));
        remaining -= share;
        float lateral = (static_cast<float>(i) - 0.5f * static_cast<float>(stacks - 1)) * 0.42f;
        float forward = 0.62f + 0.14f * static_cast<float>(i % 2);
        CVector spot{
            pedPos.x + dir.x * forward + right.x * lateral,
            pedPos.y + dir.y * forward + right.y * lateral,
            pedPos.z - 0.35f,
        };
        SpawnMoneyPickup(spot, share);
    }
}

void HandleWitnesses(CPed* me, CPed* victim, uint32_t now) {
    if (!g_cfg.enableWanted && g_cfg.witnessRange <= 0.0f) return;

    CPoolHeader* pool = PedPool();
    if (!pool) return;

    int meHandle = GetPedRef(me);
    CVector victimPos = victim->GetPosition();
    CVector victimEye{victimPos.x, victimPos.y, victimPos.z + 0.75f};

    bool copSaw = false;
    int panickedCount = 0;
    int bestWitness = -1;
    float bestWitnessDist = 1e9f;

    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        CPed* other = reinterpret_cast<CPed*>(pool->objects + static_cast<uintptr_t>(i) * addr::PedPoolElemSize);
        if (!other || other == me || other == victim || !other->IsAlive() || other->InVehicle()) continue;
        if (other->AreaCode() != me->AreaCode()) continue;

        int32_t pt = other->PedType();
        if (pt <= PED_TYPE_PLAYER_UNUSED || pt == PED_TYPE_SPECIAL) continue;
        int own = GetCoopOwnership(other);
        if (own == 3) continue;
        if (own != 2 && other->CreatedBy() == PED_MISSION) continue;

        CVector oPos = other->GetPosition();
        float dist = (oPos - victimPos).Length();

        if (pt == PED_TYPE_COP && dist <= g_cfg.copSightRange) {
            CVector eye{oPos.x, oPos.y, oPos.z + 0.75f};
            if (LineOfSightClear(eye, victimEye)) {
                copSaw = true;
                break;
            }
            continue;
        }

        if (dist <= g_cfg.witnessRange && dist > 1.2f) {
            CVector eye{oPos.x, oPos.y, oPos.z + 0.75f};
            if (!LineOfSightClear(eye, victimEye)) continue;

            int oHandle = GetPedRef(other);
            if (oHandle >= 0 && panickedCount < 3) {
                ++panickedCount;
                if (own != 2) {
                    SaySafe(other, g_cfg.speechPanic);
                    ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(oHandle).I(meHandle).F(45.0f).I(14000).Run();
                }
                if (dist < bestWitnessDist) {
                    bestWitnessDist = dist;
                    bestWitness = oHandle;
                }
            }
        }
    }

    if (!g_cfg.enableWanted) return;

    if (copSaw) {
        if (WantedLevel() < 1) {
            ScriptCmd(op::ALTER_WANTED_LEVEL_NO_DROP).I(0).I(1).Run();
        }
        ShowFeedback("COP WITNESSED ROBBERY!", 0xE0544A, now, 3200);
        g_pendingWantedMs = 0;
        g_witnessHandle = -1;
    } else if (bestWitness >= 0 && g_pendingWantedMs == 0 && WantedLevel() < 1) {
        if (RollPct(g_cfg.witnessWantedChance)) {
            g_witnessHandle = bestWitness;
            g_pendingWantedMs = now + 4000;
            ShowFeedback("WITNESS SPOTTED!", 0xE8A848, now, 3000);
        }
    }
}

void StartHoldUp(CPed* me, CPed* ped, int handle, TrackedPed& tp, uint32_t now, int weapClass) {
    int meHandle = GetPedRef(me);
    int32_t pt = ped->PedType();
    PedProfile prof = ProfileForPedType(pt);

    SaySafe(me, g_cfg.speechRob, g_cfg.speechRobAlt);
    static constexpr const char* kCjRob[] = {
        "Hands up! Empty your pockets!",
        "Don't move! Hand over the cash!",
        "Stick 'em up! Give me what you got!",
    };
    ShowSubtitle("CJ", kCjRob[RandRange(0, 2)], 0x8ED498, now, 2200);

    int complyPct = (weapClass >= 2) ? prof.complyGunPct : prof.complyMeleePct;
    if (tp.state == PedDisposition::Fleeing) complyPct = std::min(complyPct, 42);

    if (RollPct(complyPct)) {
        tp.state = PedDisposition::HeldUp;
        tp.handsUp = true;
        tp.lastAimedMs = now;
        tp.lastHandsUpRefreshMs = now;
        tp.dropCashAtMs = now + 1050;
        static constexpr const char* kComply[] = {
            "Alright, alright! Take it, just don't shoot!",
            "Here, take my money! Please don't hurt me!",
            "Okay! Dropping it right now, man!",
        };
        QueueNpcReply(tp, pt, g_cfg.speechRobbed, kComply[RandRange(0, 2)], now, 950);

        ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
        ScriptCmd(op::TASK_TURN_CHAR_TO_FACE_CHAR).I(handle).I(meHandle).Run();
        ScriptCmd(op::TASK_HANDS_UP).I(handle).I(12000).Run();

        ShowFeedback("HOLDING UP...", 0xE8C266, now, 1400);
        return;
    }

    // Resistance or panic!
    tp.handsUp = false;
    ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
    if (prof.isCop && g_cfg.enableWanted && WantedLevel() < 1) {
        ScriptCmd(op::ALTER_WANTED_LEVEL_NO_DROP).I(0).I(1).Run();
    }

    if (RollPct(prof.resistPct)) {
        SaySafe(ped, g_cfg.speechAntagonize, g_cfg.speechRobbed);
        EngageHostileFight(ped, handle, meHandle, tp);
        const char* resistLine = prof.isCop ? "Drop the weapon! You're going down!" : "You picked the wrong one, fool!";
        QueueNpcReply(tp, pt, g_cfg.speechAntagonize, resistLine, now, 850);
        ShowFeedback(prof.isCop ? "OFFICER FIGHTING BACK!" : "TARGET RESISTED!", 0xE0544A, now, 2600);
    } else {
        tp.state = PedDisposition::Fleeing;
        SaySafe(ped, g_cfg.speechPanic, g_cfg.speechRobbed);
        ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(handle).I(meHandle).F(55.0f).I(16000).Run();
        QueueNpcReply(tp, pt, g_cfg.speechPanic, "Somebody help! He's crazy!", now, 800);
        ShowFeedback("TARGET FLED!", 0xE8A848, now, 2400);
    }
}

void DoRobAction(CPed* me, CPed* ped, int handle, TrackedPed& tp, uint32_t now, int weapClass) {
    if (ped->InVehicle()) return;
    if (IsAlliedGangPed(ped)) {
        ShowFeedback("CANNOT ROB YOUR OWN GANG", 0x8ED498, now, 2000);
        return;
    }

    int meHandle = GetPedRef(me);
    int32_t pt = ped->PedType();
    PedProfile prof = ProfileForPedType(pt);

    if (tp.state == PedDisposition::HeldUp) {
        // Hurry the cash drop.
        SaySafe(me, g_cfg.speechRob, g_cfg.speechRobAlt);
        ShowSubtitle("CJ", "Hurry it up! Drop the cash right now!", 0x8ED498, now, 2000);
        if (tp.dropCashAtMs > now + 200) tp.dropCashAtMs = now + 200;
        ShowFeedback("EMPTY YOUR POCKETS!", 0xE8C266, now, 1500);
        return;
    }

    if (tp.state == PedDisposition::Robbed && !tp.shakenDown) {
        // Shake down for a hidden stash (risky!).
        tp.shakenDown = true;
        SaySafe(me, g_cfg.speechRob, g_cfg.speechRobAlt);
        ShowSubtitle("CJ", "I know you're holding out. Give me the rest!", 0x8ED498, now, 2200);
        if (RollPct(45)) {
            int bonus = RandRange(std::max(8, prof.minCash / 2), std::max(25, prof.maxCash / 3));
            DropRobberyCash(me, ped, bonus);
            tp.state = PedDisposition::Empty;
            QueueNpcReply(tp, pt, g_cfg.speechRobbed, "Okay! That's really everything I got!", now, 950);
            char buf[48];
            std::snprintf(buf, sizeof(buf), "HIDDEN STASH +$%d!", bonus);
            ShowFeedback(buf, 0x7ED97E, now, 2800);
        } else {
            tp.handsUp = false;
            ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
            if (RollPct(prof.resistPct)) {
                SaySafe(ped, g_cfg.speechAntagonize);
                EngageHostileFight(ped, handle, meHandle, tp);
                QueueNpcReply(tp, pt, g_cfg.speechAntagonize, "That's it! I'm done with this!", now, 850);
                ShowFeedback("THEY SNAPPED!", 0xE0544A, now, 2400);
            } else {
                tp.state = PedDisposition::Fleeing;
                SaySafe(ped, g_cfg.speechPanic);
                ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(handle).I(meHandle).F(55.0f).I(15000).Run();
                QueueNpcReply(tp, pt, g_cfg.speechPanic, "I don't have anything else! Leave me alone!", now, 850);
                ShowFeedback("NOTHING LEFT - FLED!", 0xE8A848, now, 2400);
            }
        }
        return;
    }

    if (tp.state == PedDisposition::Empty) {
        ShowFeedback("POCKETS ARE EMPTY", 0xB8B4A8, now, 1800);
        return;
    }

    StartHoldUp(me, ped, handle, tp, now, weapClass);
}

void DoGreetAction(CPed* me, CPed* ped, int handle, TrackedPed& tp, uint32_t now) {
    int meHandle = GetPedRef(me);
    int32_t pt = ped->PedType();
    bool nonGang = !IsGangPedType(pt);
    bool targetInCar = ped->InVehicle();
    SaySafe(me, g_cfg.speechGreet, g_cfg.speechDefuse);

    if (tp.state == PedDisposition::Idle || tp.state == PedDisposition::Friendly) {
        ++tp.greetCount;
        tp.state = PedDisposition::Friendly;
        if (!targetInCar) {
            ScriptCmd(op::TASK_TURN_CHAR_TO_FACE_CHAR).I(handle).I(meHandle).Run();
        }
        ScriptCmd(op::TASK_LOOK_AT_CHAR).I(handle).I(meHandle).I(4000).Run();

        if (pt == PED_TYPE_COP) {
            ShowSubtitle("CJ", "How's it going, officer?", 0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechGreet, "Keep out of trouble.", now, 1150, targetInCar);
            ShowFeedback("GREETED OFFICER", 0xD8D4C8, now, 1800);
        } else if (!nonGang) {
            bool allied = IsAlliedGangPed(ped);
            const char* cjLine = targetInCar
                                     ? (allied ? "Yo homie! Nice ride you got there!" : "What's up? Nice whip.")
                                     : (allied ? "What's up, homie? Everything good?" : "Hey, what's happening?");
            const char* npcLine = targetInCar
                                      ? (allied ? "Appreciate it, CJ! Holding it down." : "Yeah, we're cool. Keep it moving.")
                                      : (allied ? "All good, CJ. Holding down the block!" : "Yeah, we're cool. Keep it moving.");
            ShowSubtitle("CJ", cjLine, 0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechGreet, npcLine, now, 1150, targetInCar);
            ShowFeedback(tp.greetCount == 1 ? (targetInCar ? "GREETED DRIVER" : "GREETED") : "CHATTING...",
                         0xD8D4C8, now, 1800);
        } else if (tp.greetCount == 1) {
            if (targetInCar) {
                static constexpr const char* kCjDriverGreet[] = {
                    "Hey! Nice ride you got there.",
                    "Traffic's crazy today, huh?",
                    "Watch the road out there, pal!",
                };
                static constexpr const char* kDriverGreet[] = {
                    "Thanks man! Just trying to beat the traffic.",
                    "Tell me about it! Los Santos drivers are nuts.",
                    "Appreciate it! Stay safe out there.",
                };
                int idx = RandRange(0, 2);
                ShowSubtitle("CJ", kCjDriverGreet[idx], 0x8ED498, now, 2200);
                QueueNpcReply(tp, pt, g_cfg.speechGreet, kDriverGreet[idx], now, 1150, true);
                ShowFeedback("GREETED DRIVER", 0xD8D4C8, now, 1800);
            } else if (me->InVehicle()) {
                static constexpr const char* kCjCarGreet[] = {
                    "Yo! Nice day for a cruise, huh?",
                    "Hey out there! How's it going?",
                    "What's up! Just rolling through.",
                };
                static constexpr const char* kNpcCarGreet[] = {
                    "Sweet ride, man! Take it easy.",
                    "Hey there! Watch the curb!",
                    "Doing alright! Nice wheels!",
                };
                int idx = RandRange(0, 2);
                ShowSubtitle("CJ", kCjCarGreet[idx], 0x8ED498, now, 2200);
                QueueNpcReply(tp, pt, g_cfg.speechGreet, kNpcCarGreet[idx], now, 1150);
                ShowFeedback("GREETED STRANGER", 0xD8D4C8, now, 1800);
            } else {
                static constexpr const char* kCjGreet[] = {
                    "Hey there, how's it going?",
                    "What's up? Nice day out here.",
                    "Hey, how you doing today?",
                };
                static constexpr const char* kNpcGreet[] = {
                    "Hey! Doing alright, thanks.",
                    "Not too bad, man. Take it easy.",
                    "Doing fine, how about yourself?",
                };
                ShowSubtitle("CJ", kCjGreet[RandRange(0, 2)], 0x8ED498, now, 2200);
                QueueNpcReply(tp, pt, g_cfg.speechGreet, kNpcGreet[RandRange(0, 2)], now, 1150);
                ShowFeedback("GREETED STRANGER", 0xD8D4C8, now, 1800);
            }
        } else if (tp.greetCount == 2) {
            static constexpr const char* kCjComp[] = {
                "Hey, looking sharp today!",
                "I dig your style, for real.",
                "You're carrying yourself well out here.",
            };
            static constexpr const char* kNpcComp[] = {
                "Aw, appreciate that! Made my day.",
                "Hey, thanks man! You too.",
                "Well thank you! Nice to hear something good.",
            };
            ShowSubtitle("CJ", kCjComp[RandRange(0, 2)], 0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechGreet, kNpcComp[RandRange(0, 2)], now, 1150, targetInCar);
            ShowFeedback("COMPLIMENTED!", 0x8ED498, now, 2000);
        } else {
            static constexpr const char* kCjJoke[] = {
                "Wild drivers out here in Los Santos, right?",
                "You always look this busy, or just today?",
                "Can't catch a break in this city, huh?",
            };
            static constexpr const char* kNpcJoke[] = {
                "Haha, tell me about it! Crazy town.",
                "Man, you ain't lying. Los Santos never sleeps!",
                "Heh, gotta laugh or you'll lose your mind here.",
            };
            static constexpr const char* kBanter[] = {
                "SHARED A LAUGH",
                "GOOD VIBES!",
                "FRIENDLY BANTER",
            };
            int idx = RandRange(0, 2);
            ShowSubtitle("CJ", kCjJoke[idx], 0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechGreet, kNpcJoke[idx], now, 1200, targetInCar);
            ShowFeedback(kBanter[idx], 0x8ED498, now, 2000);
        }
    } else if (tp.state == PedDisposition::Agitated) {
        tp.state = PedDisposition::Friendly;
        tp.antagonizeCount = 0;
        ShowSubtitle("CJ", "My bad, didn't mean nothing by it.", 0x8ED498, now, 2200);
        QueueNpcReply(tp, pt, g_cfg.speechDefuse, "Alright, alright... forget about it.", now, 1150, targetInCar);
        ShowFeedback(nonGang ? "APOLOGY ACCEPTED" : "TENSION EASED", 0x8ED498, now, 2000);
    }
}

void DoTalkAction(CPed* me, CPed* ped, int handle, TrackedPed& tp, uint32_t now) {
    int meHandle = GetPedRef(me);
    int32_t pt = ped->PedType();
    PedProfile prof = ProfileForPedType(pt);
    bool targetInCar = ped->InVehicle();

    if (tp.state == PedDisposition::Agitated) {
        // Warn an agitated non-gang ped to back off / keep driving.
        SaySafe(me, g_cfg.speechAntagonize);
        ShowSubtitle("CJ", targetInCar ? "Keep driving before things get ugly." : "Walk away before things get ugly.",
                     0x8ED498, now, 2200);
        if (RollPct(60) || GetCoopOwnership(ped) == 4) {
            tp.antagonizeCount = 0;
            if (targetInCar) {
                tp.state = PedDisposition::Idle;
                QueueNpcReply(tp, pt, g_cfg.speechDefuse, "Fine, I'm pulling off! Relax!", now, 1000, true);
                ShowFeedback("DRIVER BACKED DOWN", 0x8ED498, now, 2200);
            } else {
                tp.state = PedDisposition::Fleeing;
                ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
                ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(handle).I(meHandle).F(35.0f).I(10000).Run();
                QueueNpcReply(tp, pt, g_cfg.speechDefuse, "Fine! I don't want any trouble.", now, 1000);
                ShowFeedback("THEY BACKED DOWN", 0x8ED498, now, 2200);
            }
        } else {
            SaySafe(ped, g_cfg.speechAntagonize);
            EngageHostileFight(ped, handle, meHandle, tp);
            QueueNpcReply(tp, pt, g_cfg.speechAntagonize,
                          targetInCar ? "Alright, I'm stepping out! Let's go!" : "Make me walk away, punk!",
                          now, 900, targetInCar);
            ShowFeedback(targetInCar ? "DRIVER STEPPING OUT!" : "PROVOKED INTO FIGHT!", 0xE0544A, now, 2400);
        }
        return;
    }

    ++tp.talkCount;
    if (!targetInCar) {
        ScriptCmd(op::TASK_TURN_CHAR_TO_FACE_CHAR).I(handle).I(meHandle).Run();
    }
    ScriptCmd(op::TASK_LOOK_AT_CHAR).I(handle).I(meHandle).I(4500).Run();

    if (tp.state == PedDisposition::Idle) {
        tp.state = PedDisposition::Friendly;
        SaySafe(me, g_cfg.speechGreet, g_cfg.speechDefuse);
        if (targetInCar) {
            static constexpr const char* kCjTraffic[] = {
                "How's the traffic looking ahead?",
                "Busy roads out here today, huh?",
                "Where you headed in this traffic?",
            };
            static constexpr const char* kDriverTraffic[] = {
                "Backed up for blocks, man. Classic Los Santos.",
                "Everybody drives like a maniac out here.",
                "Just trying to get across town in one piece.",
            };
            int idx = RandRange(0, 2);
            ShowSubtitle("CJ", kCjTraffic[idx], 0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechGreet, kDriverTraffic[idx], now, 1200, true);
            ShowFeedback("CHATTING ABOUT TRAFFIC", 0xD8D4C8, now, 2000);
            return;
        }
        static constexpr const char* kCjChat[] = {
            "How's the neighborhood treating you?",
            "Anything interesting going on around here?",
            "Quiet day out on the streets, huh?",
        };
        static constexpr const char* kNpcChat[] = {
            "Just trying to get through the day, man.",
            "Same old, same old around this block.",
            "Keeping my head down and staying out of trouble.",
        };
        static constexpr const char* kSmallTalk[] = {
            "CHATTING ABOUT WEATHER",
            "STRUCK UP A CHAT",
            "CASUAL SMALL TALK",
        };
        int idx = RandRange(0, 2);
        ShowSubtitle("CJ", kCjChat[idx], 0x8ED498, now, 2200);
        QueueNpcReply(tp, pt, g_cfg.speechGreet, kNpcChat[idx], now, 1200);
        ShowFeedback(kSmallTalk[idx], 0xD8D4C8, now, 2000);
        return;
    }

    // Friendly non-gang archetype-specific dialogue options!
    SaySafe(me, g_cfg.speechGreet, g_cfg.speechDefuse);

    switch (pt) {
        case PED_TYPE_MEDIC: {
            if (!tp.specialTalkDone) {
                tp.specialTalkDone = true;
                ShowSubtitle("CJ", "Hey doc, think you can patch me up?", 0x8ED498, now, 2200);
                float maxHp = std::max(100.0f, me->MaxHealth());
                if (me->Health() < maxHp - 1.0f) {
                    me->Health() = std::min(maxHp, me->Health() + 15.0f);
                    QueueNpcReply(tp, pt, g_cfg.speechGreet, "Hold still... there, that should patch you up.", now, 1150);
                    ShowFeedback("PARAMEDIC PATCHED YOU UP +15 HP", 0x7ED97E, now, 2800);
                } else {
                    QueueNpcReply(tp, pt, g_cfg.speechGreet, "You look fit as a fiddle to me!", now, 1150);
                    ShowFeedback("MEDIC: LOOKING HEALTHY!", 0x8ED498, now, 2200);
                }
            } else {
                ShowSubtitle("CJ", "Thanks again for looking out, doc.", 0x8ED498, now, 2200);
                QueueNpcReply(tp, pt, g_cfg.speechGreet, "No problem. Stay safe out there.", now, 1150);
                ShowFeedback("MEDIC: STAY SAFE OUT THERE", 0x8ED498, now, 2000);
            }
            return;
        }
        case PED_TYPE_BUM: {
            if (!tp.specialTalkDone) {
                CPlayerInfo* pinfo = PlayerInfo(0);
                if (pinfo && pinfo->money >= 5) {
                    pinfo->money -= 5;
                    tp.specialTalkDone = true;
                    ShowSubtitle("CJ", "Here, take five bucks. Get yourself something to eat.", 0x8ED498, now, 2200);
                    QueueNpcReply(tp, pt, g_cfg.speechGreet, "Bless you, man! Thank you so much!", now, 1200);
                    ShowFeedback("GAVE $5 - DRIFTER GRATEFUL!", 0x7ED97E, now, 2600);
                } else {
                    ShowSubtitle("CJ", "Sorry man, I'm flat broke myself.", 0x8ED498, now, 2200);
                    QueueNpcReply(tp, pt, g_cfg.speechDefuse, "It's alright... tough times out here.", now, 1150);
                    ShowFeedback("NOT ENOUGH CASH ($5)", 0xE8A848, now, 2000);
                }
            } else {
                ShowSubtitle("CJ", "Take care of yourself out here, alright?", 0x8ED498, now, 2200);
                QueueNpcReply(tp, pt, g_cfg.speechGreet, "Appreciate you, brother. Stay blessed!", now, 1150);
                ShowFeedback("DRIFTER: BLESS YOU, MAN!", 0x8ED498, now, 2000);
            }
            return;
        }
        case PED_TYPE_COP: {
            static constexpr const char* kCopLines[] = {
                "OFFICER: KEEP IT MOVING",
                "OFFICER: ALL QUIET ON THIS BEAT",
                "OFFICER: STAY OUT OF TROUBLE",
            };
            static constexpr const char* kCopSubs[] = {
                "Keep it moving, citizen. Nothing to see here.",
                "All quiet on this beat so far. Keep it that way.",
                "Stay out of trouble and we won't have a problem.",
            };
            int idx = RandRange(0, 2);
            ShowSubtitle("CJ", "Quiet shift today, officer?", 0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechGreet, kCopSubs[idx], now, 1150);
            ShowFeedback(kCopLines[idx], 0xD8D4C8, now, 2400);
            return;
        }
        case PED_TYPE_FIREMAN: {
            static constexpr const char* kFireLines[] = {
                "FIREFIGHTER: JUST DOING OUR JOB!",
                "FIREFIGHTER: APPRECIATE IT!",
            };
            static constexpr const char* kFireSubs[] = {
                "Just doing our job, pal! Stay safe.",
                "Appreciate that! Someone's gotta keep this city standing.",
            };
            int idx = RandRange(0, 1);
            ShowSubtitle("CJ", "Appreciate what you guys do out here.", 0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechGreet, kFireSubs[idx], now, 1150);
            ShowFeedback(kFireLines[idx], 0x8ED498, now, 2200);
            return;
        }
        case PED_TYPE_DEALER: {
            static constexpr const char* kDealerLines[] = {
                "DEALER: KEEP YOUR VOICE DOWN...",
                "DEALER: ONLY DEALING REGULARS",
                "DEALER: EYES ON THE CORNERS",
            };
            static constexpr const char* kDealerSubs[] = {
                "Keep your voice down, man... cops are everywhere.",
                "I only deal with regulars. Move along.",
                "Keep your eyes on the corners if you're hanging around here.",
            };
            int idx = RandRange(0, 2);
            ShowSubtitle("CJ", "You holding anything good?", 0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechGreet, kDealerSubs[idx], now, 1150);
            ShowFeedback(kDealerLines[idx], 0xE8C266, now, 2400);
            return;
        }
        case PED_TYPE_CRIMINAL: {
            static constexpr const char* kHustlerLines[] = {
                "TIP: DEALERS CARRY HEAVY CASH",
                "TIP: CHECK QUIET ALLEYS",
                "TIP: WATCH OUT FOR WITNESSES",
            };
            static constexpr const char* kHustlerSubs[] = {
                "Word to the wise: street dealers carry heavy cash.",
                "Quiet alleys are best if you don't want heat on you.",
                "Watch out for witnesses before you pull anything stupid.",
            };
            int idx = RandRange(0, 2);
            ShowSubtitle("CJ", "Know any easy scores around here?", 0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechGreet, kHustlerSubs[idx], now, 1200);
            ShowFeedback(kHustlerLines[idx], 0xE8C266, now, 2600);
            return;
        }
        case PED_TYPE_PROSTITUTE: {
            static constexpr const char* kFlirtLines[] = {
                "FLIRTED - SHE SMILED BACK",
                "SMOOTH TALKING...",
            };
            static constexpr const char* kFlirtSubs[] = {
                "Well hello to you too, smooth talker.",
                "Heh, you sure know how to talk to a lady.",
            };
            int idx = RandRange(0, 1);
            ShowSubtitle("CJ", "Hey there, you're looking good today.", 0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechGreet, kFlirtSubs[idx], now, 1150);
            ShowFeedback(kFlirtLines[idx], 0xE8B4D4, now, 2200);
            return;
        }
        default: {
            if (!tp.specialTalkDone) {
                tp.specialTalkDone = true;
                if (targetInCar) {
                    static constexpr const char* kCjRide[] = {
                        "How's that ride treating you?",
                        "Clean ride! Does it run smooth?",
                        "Dig the wheels. Good on gas?",
                    };
                    static constexpr const char* kDriverRide[] = {
                        "Handles like a dream when traffic actually moves!",
                        "Just got it tuned up, purrs like a kitten!",
                        "Gets me from A to B, and that's all I need.",
                    };
                    int idx = RandRange(0, 2);
                    ShowSubtitle("CJ", kCjRide[idx], 0x8ED498, now, 2200);
                    QueueNpcReply(tp, pt, g_cfg.speechGreet, kDriverRide[idx], now, 1200, true);
                    ShowFeedback("ASKED ABOUT RIDE", 0xE8C266, now, 2400);
                } else {
                    static constexpr const char* kRumors[] = {
                        "RUMOR: DEALERS HOLD BIG CASH",
                        "RUMOR: LOWRIDER MEET AT UNITY",
                        "RUMOR: HEAVY PATROLS TONIGHT",
                        "RUMOR: CLUCKIN' BELL IS FRESH",
                        "RUMOR: GANGS ACTIVE NEARBY",
                    };
                    static constexpr const char* kRumorSubs[] = {
                        "Heard those corner dealers walk around with stacks of cash.",
                        "Folks have been showing off lowriders over at Unity Station.",
                        "Cops have been patrolling real heavy around here lately.",
                        "Cluckin' Bell down the street just put out a fresh batch.",
                        "Watch yourself, rival gang sets been roaming nearby.",
                    };
                    int idx = RandRange(0, 4);
                    ShowSubtitle("CJ", "Heard anything interesting around here lately?", 0x8ED498, now, 2200);
                    QueueNpcReply(tp, pt, g_cfg.speechGreet, kRumorSubs[idx], now, 1200);
                    ShowFeedback(kRumors[idx], 0xE8C266, now, 2800);
                }
            } else {
                static constexpr const char* kMoreChat[] = {
                    "CHATTING ABOUT LOS SANTOS",
                    "NICE TALKING WITH YOU",
                    "PASSING THE TIME...",
                };
                static constexpr const char* kMoreSubs[] = {
                    "Yeah, Los Santos sure is something else.",
                    "Nice talking with you. Don't get into trouble!",
                    "Anyway, gotta keep moving soon.",
                };
                int idx = RandRange(0, 2);
                ShowSubtitle("CJ", "Crazy city we live in, huh?", 0x8ED498, now, 2200);
                QueueNpcReply(tp, pt, g_cfg.speechGreet, kMoreSubs[idx], now, 1150, targetInCar);
                ShowFeedback(kMoreChat[idx], 0xD8D4C8, now, 2000);
            }
            (void)prof;
            return;
        }
    }
}

void DoAntagonizeAction(CPed* me, CPed* ped, int handle, TrackedPed& tp, uint32_t now) {
    int meHandle = GetPedRef(me);
    int32_t pt = ped->PedType();
    PedProfile prof = ProfileForPedType(pt);
    bool alliedGang = IsAlliedGangPed(ped);
    bool targetInCar = ped->InVehicle();
    SaySafe(me, g_cfg.speechAntagonize);

    ++tp.antagonizeCount;
    if (alliedGang) {
        // Allied gang members (Grove Street / post-Lowrider Aztecas) respect CJ and won't fight him;
        // antagonizing them annoys them and makes them brush CJ off instead of entering a stuck Hostile state.
        if (tp.antagonizeCount == 1) {
            tp.state = PedDisposition::Agitated;
            if (!targetInCar) {
                ScriptCmd(op::TASK_TURN_CHAR_TO_FACE_CHAR).I(handle).I(meHandle).Run();
            }
            ScriptCmd(op::TASK_LOOK_AT_CHAR).I(handle).I(meHandle).I(4000).Run();
            ShowSubtitle("CJ", targetInCar ? "Hey, watch how you're driving!" : "Man, you're slacking out here!",
                         0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechAntagonize,
                          pt == PED_TYPE_GANG8 ? "Take it easy, ese, we're on the same side!"
                                               : (targetInCar ? "Hey CJ, chill out, I'm driving here!" : "Hey CJ, chill out man!"),
                          now, 1150, targetInCar);
            ShowFeedback("ALLY ANNOYED", 0xE8A848, now, 2000);
        } else {
            tp.state = PedDisposition::Agitated;
            if (!targetInCar) {
                ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
            }
            ShowSubtitle("CJ", "Whatever, get out of my face.", 0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechAntagonize, "Man, whatever. I ain't got time for this.",
                          now, 1100, targetInCar);
            ShowFeedback("ALLY BRUSHED YOU OFF", 0xE8A848, now, 2000);
        }
        return;
    }

    if (tp.state == PedDisposition::HeldUp || tp.state == PedDisposition::Robbed) {
        // Taunting a held-up ped: may make them bolt or fight!
        ShowSubtitle("CJ", "Look at you shaking like a leaf!", 0x8ED498, now, 2200);
        if (RollPct(35)) {
            tp.handsUp = false;
            ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
            if (RollPct(prof.resistPct)) {
                EngageHostileFight(ped, handle, meHandle, tp);
                QueueNpcReply(tp, pt, g_cfg.speechAntagonize, "Screw this! I'm taking you down!", now, 900);
                ShowFeedback("PROVOKED INTO FIGHT!", 0xE0544A, now, 2400);
            } else {
                tp.state = PedDisposition::Fleeing;
                ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(handle).I(meHandle).F(50.0f).I(15000).Run();
                QueueNpcReply(tp, pt, g_cfg.speechPanic, "Get away from me! Help!", now, 900);
                ShowFeedback("SCARED OFF!", 0xE8A848, now, 2200);
            }
        } else {
            QueueNpcReply(tp, pt, g_cfg.speechRobbed, "Please man, I already gave you everything!", now, 1050);
            ShowFeedback("INTIMIDATED TARGET", 0xE8A848, now, 1800);
        }
        return;
    }

    if (tp.antagonizeCount == 1) {
        bool switchedUp = (tp.state == PedDisposition::Friendly && !IsGangPedType(pt));
        tp.state = PedDisposition::Agitated;
        if (!targetInCar) {
            ScriptCmd(op::TASK_TURN_CHAR_TO_FACE_CHAR).I(handle).I(meHandle).Run();
        }
        ScriptCmd(op::TASK_LOOK_AT_CHAR).I(handle).I(meHandle).I(4500).Run();
        if (targetInCar) {
            static constexpr const char* kCjRoadRage[] = {
                "Learn how to drive, fool!",
                "Where'd you get your license, a cereal box?!",
                "Hey! Watch where you're going!",
            };
            static constexpr const char* kDriverMad[] = {
                "Hey, get off the road, jerk!",
                "Who the hell you think you're yelling at?!",
                "Mind your own business and keep moving!",
            };
            ShowSubtitle("CJ", switchedUp ? "Actually, never mind... you drive terrible!" : kCjRoadRage[RandRange(0, 2)],
                         0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechAntagonize,
                          switchedUp ? "Whoa! What's your problem all of a sudden?!" : kDriverMad[RandRange(0, 2)],
                          now, 1150, true);
            ShowFeedback(switchedUp ? "SWITCHED UP ON DRIVER!" : "DRIVER AGITATED", 0xE8A848, now, 2000);
        } else {
            static constexpr const char* kCjInsult[] = {
                "What the hell are you looking at?",
                "You got a problem or something?",
                "Get that ugly mug out of my way.",
            };
            static constexpr const char* kNpcMad[] = {
                "Hey, watch your mouth!",
                "Who the hell you think you're talking to?!",
                "Back off before you regret it!",
            };
            ShowSubtitle("CJ", switchedUp ? "Actually, never mind... you're annoying." : kCjInsult[RandRange(0, 2)],
                         0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechAntagonize,
                          switchedUp ? "Whoa! What's your problem all of a sudden?!" : kNpcMad[RandRange(0, 2)],
                          now, 1150);
            ShowFeedback(switchedUp ? "SWITCHED UP ON THEM!" : "TARGET AGITATED", 0xE8A848, now, 2000);
        }
    } else {
        if (!targetInCar) {
            ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
        }
        ShowSubtitle("CJ", "Yeah, that's what I thought. Keep running your mouth!", 0x8ED498, now, 2200);
        if (RollPct(std::max(30, prof.resistPct)) && GetCoopOwnership(ped) != 4) {
            SaySafe(ped, g_cfg.speechAntagonize);
            EngageHostileFight(ped, handle, meHandle, tp);
            QueueNpcReply(tp, pt, g_cfg.speechAntagonize,
                          targetInCar ? "Alright, I'm getting out! You're dead!" : "Alright, that's it! You're dead!",
                          now, 900, targetInCar);
            ShowFeedback(targetInCar ? "DRIVER STEPPING OUT!" : "STARTED A FIGHT!", 0xE0544A, now, 2400);
        } else {
            tp.state = PedDisposition::Fleeing;
            SaySafe(ped, g_cfg.speechPanic);
            if (!targetInCar) {
                ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(handle).I(meHandle).F(50.0f).I(14000).Run();
            }
            QueueNpcReply(tp, pt, g_cfg.speechPanic, "Man, you're crazy! I'm outta here!", now, 900, targetInCar);
            ShowFeedback(targetInCar ? "DRIVER IGNORED YOU" : "TARGET WALKED OFF", 0xE8A848, now, 2000);
        }
    }
}

void DoDefuseAction(CPed* me, CPed* ped, int handle, TrackedPed& tp, uint32_t now) {
    int meHandle = GetPedRef(me);
    int32_t pt = ped ? ped->PedType() : PED_TYPE_CIVMALE;
    bool targetInCar = ped && ped->InVehicle();
    SaySafe(me, g_cfg.speechDefuse, g_cfg.speechGreet);

    if (tp.handsUp) {
        tp.handsUp = false;
        tp.state = PedDisposition::Fleeing;
        ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
        ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(handle).I(meHandle).F(45.0f).I(12000).Run();
        ShowSubtitle("CJ", "Alright, get out of here! Go!", 0x8ED498, now, 2200);
        QueueNpcReply(tp, pt, g_cfg.speechDefuse, "Thank you! I'm leaving right now!", now, 950);
        ShowFeedback("LET TARGET GO", 0x8ED498, now, 2200);
        return;
    }

    if (tp.state == PedDisposition::Agitated) {
        tp.state = PedDisposition::Friendly;
        tp.antagonizeCount = 0;
        ShowSubtitle("CJ", targetInCar ? "Easy now, relax. Safe driving." : "Easy now, relax. We're cool.",
                     0x8ED498, now, 2200);
        QueueNpcReply(tp, pt, g_cfg.speechDefuse,
                      targetInCar ? "Alright, cool. Just watch out." : "Alright, cool. Just watch it next time.",
                      now, 1150, targetInCar);
        ShowFeedback("DEFUSED SITUATION", 0x8ED498, now, 2200);
        return;
    }

    if (tp.state == PedDisposition::Hostile) {
        ShowSubtitle("CJ", "Hold up! Calm down, I don't want a fight!", 0x8ED498, now, 2200);
        if (RollPct(40)) {
            tp.state = PedDisposition::Idle;
            tp.antagonizeCount = 0;
            if (!targetInCar) {
                ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
            }
            if (tp.decisionOverridden) {
                if (CPed* targetPed = GetPed(handle)) SetPedDefaultDecisionMaker(targetPed);
                tp.decisionOverridden = false;
            }
            QueueNpcReply(tp, pt, g_cfg.speechDefuse, "Yeah, you better back off...", now, 1100, targetInCar);
            ShowFeedback("CALMED DOWN!", 0x8ED498, now, 2200);
        } else {
            QueueNpcReply(tp, pt, g_cfg.speechAntagonize, "Too late for talking now!", now, 950, targetInCar);
            ShowFeedback("DEFUSE FAILED!", 0xE0544A, now, 2000);
        }
        return;
    }

    if (tp.state == PedDisposition::Friendly) {
        tp.state = PedDisposition::Idle;
        if (!targetInCar) {
            ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
        }
        ShowSubtitle("CJ", targetInCar ? "Alright, drive safe. Catch you later." : "Alright, take it easy. Catch you later.",
                     0x8ED498, now, 2200);
        QueueNpcReply(tp, pt, g_cfg.speechDefuse,
                      targetInCar ? "See you around! Watch the traffic." : "See you around! Take care.",
                      now, 1150, targetInCar);
        ShowFeedback("SAID FAREWELL", 0xD8D4C8, now, 1800);
        return;
    }

    if (tp.state == PedDisposition::Idle) {
        if (targetInCar) {
            ShowSubtitle("CJ", "Go ahead, you're good to pull through.", 0x8ED498, now, 2200);
            QueueNpcReply(tp, pt, g_cfg.speechDefuse, "Thanks, appreciate it!", now, 1000, true);
            ShowFeedback("WAVED DRIVER ON", 0xD8D4C8, now, 1800);
            return;
        }
        ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
        ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(handle).I(meHandle).F(18.0f).I(6000).Run();
        ShowSubtitle("CJ", "Excuse me, keep it moving.", 0x8ED498, now, 2200);
        QueueNpcReply(tp, pt, g_cfg.speechDefuse, "Alright, I'm going, I'm going.", now, 1000);
        ShowFeedback("TOLD TO MOVE ALONG", 0xD8D4C8, now, 1800);
    }
}

void IssueRideDriveCmd(CVehicle* veh, int carHandle, float destX, float destY, float fallbackZ, bool hurry) {
    if (!veh || carHandle < 0) return;
    CVector carPos = veh->GetPosition();
    float dist2D = RideDistance2D(carPos.x, carPos.y, destX, destY);
    float targetZ = fallbackZ;
    if (dist2D < 200.0f) {
        bool found = false;
        float gz = FindGroundZFor3DCoord(destX, destY, 450.0f, found);
        if (found) targetZ = gz;
    }
    ScriptCmd(op::CAR_GOTO_COORDINATES).I(carHandle).F(destX).F(destY).F(targetZ).Run();
    ScriptCmd(op::SET_CAR_DRIVING_STYLE).I(carHandle).I(hurry ? 2 : 0).Run();
    ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(carHandle).F(hurry ? 30.0f : 18.0f).Run();
}

void ReleaseRideDriver(int vehHandle) {
    if (vehHandle >= 0) {
        CVehicle* veh = GetVehicle(vehHandle);
        CPed* me = FindPlayerPed(0);
        if (veh && IsVehicleValid(veh) && veh->Driver() && veh->Driver() != me) {
            ScriptCmd(op::CAR_WANDER_RANDOMLY).I(vehHandle).Run();
            ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(vehHandle).F(14.0f).Run();
            ScriptCmd(op::SET_CAR_DRIVING_STYLE).I(vehHandle).I(0).Run();
        }
    }
    g_ride = ActiveRide{};
}

void DoAskRideAction(CPed* me, CPed* ped, int handle, TrackedPed& tp, uint32_t now) {
    if (!me || me->InVehicle() || !ped || !ped->InVehicle()) return;
    CVehicle* veh = ped->Vehicle();
    if (!veh || !IsVehicleValid(veh) || veh->Driver() != ped || !veh->IsRoadRideable() || veh->DoorLock() == 2) {
        ShowFeedback("CANNOT RIDE IN THIS VEHICLE", 0xE8A848, now, 2000);
        return;
    }

    int seat = veh->FindFreePassengerSeat();
    if (seat < 0) {
        ShowFeedback("NO FREE PASSENGER SEAT", 0xE8A848, now, 2000);
        return;
    }

    int32_t pt = ped->PedType();
    SaySafe(me, g_cfg.speechGreet, g_cfg.speechDefuse);

    if (pt == PED_TYPE_COP) {
        ShowSubtitle("CJ", "Hey officer, any chance of a lift?", 0x8ED498, now, 2200);
        QueueNpcReply(tp, pt, g_cfg.speechDefuse, "Sorry citizen, this ain't a taxi!", now, 1100, true);
        ShowFeedback("OFFICER REFUSED RIDE", 0xE8A848, now, 2200);
        return;
    }

    if (IsGangPedType(pt) && !IsAlliedGangPed(ped)) {
        ShowSubtitle("CJ", "Yo, mind giving me a lift?", 0x8ED498, now, 2200);
        QueueNpcReply(tp, pt, g_cfg.speechAntagonize, "Do I look like your chauffeur, fool?!", now, 1100, true);
        ShowFeedback("RIVAL GANG REFUSED RIDE", 0xE8A848, now, 2200);
        return;
    }

    int carHandle = GetVehicleRef(veh);
    int meHandle = GetPedRef(me);
    if (carHandle < 0 || meHandle < 0) return;

    tp.state = PedDisposition::Friendly;
    ScriptCmd(op::TASK_LOOK_AT_CHAR).I(handle).I(meHandle).I(4500).Run();
    ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(carHandle).F(0.0f).Run();
    ScriptCmd(op::SET_CAR_DRIVING_STYLE).I(carHandle).I(0).Run();
    ScriptCmd(op::TASK_ENTER_CAR_AS_PASSENGER).I(meHandle).I(carHandle).I(10000).I(seat).Run();

    g_ride = ActiveRide{};
    g_ride.phase = RidePhase::Boarding;
    g_ride.driverHandle = handle;
    g_ride.vehHandle = carHandle;
    g_ride.seatIdx = seat;
    g_ride.driverPedType = pt;
    g_ride.startedMs = now;
    g_ride.lastHoldCmdMs = now;

    float wpX = 0.0f, wpY = 0.0f;
    bool hasWp = GetMapWaypoint(wpX, wpY);
    ShowSubtitle("CJ", "Hey, mind giving me a lift?", 0x8ED498, now, 2200);
    QueueNpcReply(tp, pt, g_cfg.speechGreet,
                  hasWp ? "Sure, hop in! I'll take you right to your marker."
                        : "Sure, hop in! Mark where you wanna go on the map.",
                  now, 1100, true);
    ShowFeedback(hasWp ? "HOP IN! HEADING TO WAYPOINT" : "HOP IN! (SET WAYPOINT ON MAP)", 0x8ED498, now, 2800);
}

bool UpdateActiveRide(CPed* me, bool controlsOk, bool greetPressed, bool defusePressed, uint32_t now) {
    if (g_ride.phase == RidePhase::None) return false;

    CPed* driver = GetPed(g_ride.driverHandle);
    CVehicle* veh = GetVehicle(g_ride.vehHandle);
    if (!driver || !IsPedValid(driver) || !driver->IsAlive() || !veh || !IsVehicleValid(veh) ||
        veh->Health() <= 250.0f || veh->Driver() != driver) {
        bool wasSeated = (g_ride.phase != RidePhase::Boarding);
        ReleaseRideDriver(g_ride.vehHandle);
        if (wasSeated) {
            ShowFeedback("RIDE ENDED", 0xE8A848, now, 2200);
        }
        return false;
    }

    auto pushRideAction = [&](ActionKind kind, int vk, const char* label, bool enabled) {
        HudAction a;
        a.kind = kind;
        a.vk = vk;
        a.keyLabel = KeyLabel(vk);
        a.label = label;
        a.enabled = enabled;
        a.danger = false;
        a.justPressed = (now < g_flashUntilMs && g_flashKind == kind);
        g_hud.actions.push_back(std::move(a));
    };

    CVector mePos = me->GetPosition();
    CVector carPos = veh->GetPosition();

    if (g_ride.phase == RidePhase::Boarding) {
        if (me->InVehicle() && me->Vehicle() == veh) {
            float wpX = 0.0f, wpY = 0.0f;
            if (GetMapWaypoint(wpX, wpY)) {
                float dist2D = RideDistance2D(carPos.x, carPos.y, wpX, wpY);
                g_ride.destX = wpX;
                g_ride.destY = wpY;
                g_ride.hasDest = true;
                if (!HasArrivedAtWaypoint(dist2D)) {
                    g_ride.phase = RidePhase::Driving;
                    g_ride.lastDriveCmdMs = now;
                    IssueRideDriveCmd(veh, g_ride.vehHandle, wpX, wpY, carPos.z, g_ride.hurry);
                    SaySafe(me, g_cfg.speechGreet, g_cfg.speechDefuse);
                    ShowSubtitle("CJ", "Take me to the spot I marked on the map.", 0x8ED498, now, 2200);
                    QueueNpcReply(g_peds[g_ride.driverHandle], g_ride.driverPedType, g_cfg.speechGreet,
                                  "You got it! Sit back and relax.", now, 1100, true);
                    ShowFeedback("DRIVING TO WAYPOINT", 0x8ED498, now, 2400);
                } else {
                    g_ride.phase = RidePhase::Arrived;
                    g_ride.lastHoldCmdMs = now;
                    ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(g_ride.vehHandle).F(0.0f).Run();
                    ShowFeedback("ALREADY AT WAYPOINT - MARK NEW SPOT", 0xE8C266, now, 2800);
                }
            } else {
                g_ride.phase = RidePhase::WaitingForWaypoint;
                g_ride.hasDest = false;
                g_ride.lastHoldCmdMs = now;
                ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(g_ride.vehHandle).F(0.0f).Run();
                ShowFeedback("OPEN MAP (ESC) TO SET DESTINATION", 0xE8C266, now, 3200);
            }
        } else {
            // Still walking over to enter passenger seat.
            if (me->InVehicle() || (carPos - mePos).Length() > 22.0f || now - g_ride.startedMs > 14000) {
                ReleaseRideDriver(g_ride.vehHandle);
                ShowFeedback("RIDE CANCELLED", 0xD8D4C8, now, 1800);
                return false;
            }
            if (now - g_ride.lastHoldCmdMs >= 400) {
                g_ride.lastHoldCmdMs = now;
                ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(g_ride.vehHandle).F(0.0f).Run();
            }

            g_hud.visible = true;
            g_hud.armedMode = false;
            g_hud.targetTitle = "RIDE";
            g_hud.statusBadge = "BOARDING";
            g_hud.statusColor = 0x8ED498;
            g_hud.actions.clear();
            pushRideAction(ActionKind::Defuse, g_cfg.defuseKey, "Cancel Ride", true);

            if (controlsOk && defusePressed && now - g_lastActionMs >= 450) {
                g_lastActionMs = now;
                ScriptCmd(op::CLEAR_CHAR_TASKS).I(GetPedRef(me)).Run();
                ReleaseRideDriver(g_ride.vehHandle);
                ShowFeedback("RIDE CANCELLED", 0xD8D4C8, now, 1800);
                return false;
            }
            return true;
        }
    }

    // CJ must still be seated in the driver's vehicle for WaitingForWaypoint / Driving / Arrived.
    if (!me->InVehicle() || me->Vehicle() != veh) {
        ReleaseRideDriver(g_ride.vehHandle);
        return false;
    }

    // Poll the pause-menu map waypoint so CJ can pick or change destination anytime via ESC -> Map.
    float wpX = 0.0f, wpY = 0.0f;
    bool hasWp = GetMapWaypoint(wpX, wpY);
    if (hasWp) {
        bool changed = !g_ride.hasDest || RideDistance2D(wpX, wpY, g_ride.destX, g_ride.destY) > 15.0f;
        if (changed) {
            float dist2D = RideDistance2D(carPos.x, carPos.y, wpX, wpY);
            g_ride.destX = wpX;
            g_ride.destY = wpY;
            g_ride.hasDest = true;
            if (!HasArrivedAtWaypoint(dist2D)) {
                bool wasDriving = (g_ride.phase == RidePhase::Driving);
                g_ride.phase = RidePhase::Driving;
                g_ride.lastDriveCmdMs = now;
                IssueRideDriveCmd(veh, g_ride.vehHandle, wpX, wpY, carPos.z, g_ride.hurry);
                SaySafe(me, g_cfg.speechGreet, g_cfg.speechDefuse);
                ShowSubtitle("CJ",
                             wasDriving ? "Change of plans - head to the new spot on the map."
                                        : "Take me to the spot I marked on the map.",
                             0x8ED498, now, 2200);
                QueueNpcReply(g_peds[g_ride.driverHandle], g_ride.driverPedType, g_cfg.speechGreet,
                              "You got it! Heading there now.", now, 1100, true);
                ShowFeedback(wasDriving ? "DESTINATION UPDATED" : "DRIVING TO WAYPOINT", 0x8ED498, now, 2400);
            }
        }
    } else if (g_ride.phase == RidePhase::Driving) {
        g_ride.phase = RidePhase::WaitingForWaypoint;
        g_ride.hasDest = false;
        g_ride.lastHoldCmdMs = now;
        ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(g_ride.vehHandle).F(0.0f).Run();
        ShowFeedback("WAYPOINT CLEARED - MARK NEW SPOT", 0xE8C266, now, 2400);
    }

    float distToDest = g_ride.hasDest ? RideDistance2D(carPos.x, carPos.y, g_ride.destX, g_ride.destY) : 0.0f;

    if (g_ride.phase == RidePhase::Driving) {
        if (HasArrivedAtWaypoint(distToDest)) {
            g_ride.phase = RidePhase::Arrived;
            g_ride.lastHoldCmdMs = now;
            ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(g_ride.vehHandle).F(0.0f).Run();
            SaySafe(driver, g_cfg.speechDefuse, g_cfg.speechGreet);
            const char* speaker =
                (g_ride.driverPedType == PED_TYPE_CIVMALE || g_ride.driverPedType == PED_TYPE_CIVFEMALE)
                    ? "Driver"
                    : SpeakerNameForPedType(g_ride.driverPedType);
            ShowSubtitle(speaker, "Here we are! Watch yourself out there.", 0xE8C266, now, 3000);
            ShowFeedback("ARRIVED AT DESTINATION!", 0x7ED97E, now, 3200);
        } else if (now - g_ride.lastDriveCmdMs >= 3000) {
            g_ride.lastDriveCmdMs = now;
            IssueRideDriveCmd(veh, g_ride.vehHandle, g_ride.destX, g_ride.destY, carPos.z, g_ride.hurry);
        }
    } else {
        // Hold parked while waiting for map destination or after arrival.
        if (now - g_ride.lastHoldCmdMs >= 500) {
            g_ride.lastHoldCmdMs = now;
            ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(g_ride.vehHandle).F(0.0f).Run();
        }
    }

    // Build Ride HUD panel (keeps robKey 'R' unbound so car radio still works).
    g_hud.visible = true;
    g_hud.armedMode = false;
    g_hud.targetTitle = "RIDE";
    g_hud.actions.clear();

    auto pushRideHint = [&](const char* keyText, const char* label) {
        HudAction a;
        a.kind = ActionKind::Talk;
        a.vk = 0;
        a.keyLabel = keyText;
        a.label = label;
        a.enabled = true;
        a.danger = false;
        a.justPressed = false;
        g_hud.actions.push_back(std::move(a));
    };

    if (g_ride.phase == RidePhase::Driving) {
        char badge[32];
        std::snprintf(badge, sizeof(badge), "%s %dm", g_ride.hurry ? "HURRY" : "EN ROUTE",
                      static_cast<int>(distToDest + 0.5f));
        g_hud.statusBadge = badge;
        g_hud.statusColor = g_ride.hurry ? 0xE8C266 : 0x8ED498;
        pushRideAction(ActionKind::Greet, g_cfg.greetKey, g_ride.hurry ? "Slow Down" : "Hurry Up!", true);
        pushRideHint("ESC", "Change Map Marker");
        pushRideAction(ActionKind::Defuse, g_cfg.defuseKey, "Stop & Get Out", true);
    } else if (g_ride.phase == RidePhase::Arrived) {
        g_hud.statusBadge = "ARRIVED";
        g_hud.statusColor = 0x7ED97E;
        pushRideHint("ESC", "Mark New Destination");
        pushRideAction(ActionKind::Defuse, g_cfg.defuseKey, "Get Out", true);
    } else {
        g_hud.statusBadge = "SET DESTINATION";
        g_hud.statusColor = 0xE8C266;
        pushRideHint("ESC", "Mark Spot on Map");
        pushRideAction(ActionKind::Defuse, g_cfg.defuseKey, "Get Out", true);
    }

    if (controlsOk && now - g_lastActionMs >= 550) {
        if (greetPressed && g_ride.phase == RidePhase::Driving) {
            g_lastActionMs = now;
            g_flashKind = ActionKind::Greet;
            g_flashUntilMs = now + 200;
            g_ride.hurry = !g_ride.hurry;
            g_ride.lastDriveCmdMs = now;
            IssueRideDriveCmd(veh, g_ride.vehHandle, g_ride.destX, g_ride.destY, carPos.z, g_ride.hurry);
            SaySafe(me, g_ride.hurry ? g_cfg.speechAntagonize : g_cfg.speechDefuse, g_cfg.speechGreet);
            ShowSubtitle("CJ", g_ride.hurry ? "Step on it! I'm in a hurry!" : "Easy now, slow it down a bit.",
                         0x8ED498, now, 2200);
            QueueNpcReply(g_peds[g_ride.driverHandle], g_ride.driverPedType, g_cfg.speechGreet,
                          g_ride.hurry ? "Hold on tight, I'm punching it!" : "Alright, taking it nice and easy.",
                          now, 1000, true);
            ShowFeedback(g_ride.hurry ? "DRIVER HURRYING!" : "NORMAL CRUISE SPEED", 0xE8C266, now, 2000);
        } else if (defusePressed) {
            g_lastActionMs = now;
            g_flashKind = ActionKind::Defuse;
            g_flashUntilMs = now + 200;
            ScriptCmd(op::SET_CAR_CRUISE_SPEED).I(g_ride.vehHandle).F(0.0f).Run();
            ScriptCmd(op::TASK_LEAVE_CAR).I(GetPedRef(me)).I(g_ride.vehHandle).Run();
            SaySafe(me, g_cfg.speechDefuse, g_cfg.speechGreet);
            ShowSubtitle("CJ", "Appreciate the lift! Catch you later.", 0x8ED498, now, 2200);
            QueueNpcReply(g_peds[g_ride.driverHandle], g_ride.driverPedType, g_cfg.speechDefuse,
                          "Anytime! Take it easy.", now, 1000, true);
            ShowFeedback("THANKS FOR THE RIDE", 0x8ED498, now, 2200);
        }
    }

    return true;
}

void UpdateTrackedPeds(CPed* me, int currentTargetHandle, int weapClass, uint32_t now) {
    int meHandle = GetPedRef(me);
    CVector mePos = me->GetPosition();

    for (auto it = g_peds.begin(); it != g_peds.end();) {
        int handle = it->first;
        TrackedPed& tp = it->second;
        CPed* ped = GetPed(handle);

        if (!ped || !IsPedValid(ped) || !ped->IsAlive()) {
            it = g_peds.erase(it);
            continue;
        }

        float dist = (ped->GetPosition() - mePos).Length();
        if (dist > 65.0f && !tp.handsUp) {
            it = g_peds.erase(it);
            continue;
        }

        // Delayed ped voice & subtitle reply so CJ and the NPC don't talk over each other.
        if (tp.pendingReplyMs != 0 && now >= tp.pendingReplyMs) {
            tp.pendingReplyMs = 0;
            SaySafe(ped, tp.pendingReplyCtx);
            if (!tp.pendingReplySubtitle.empty()) {
                ShowSubtitle(tp.pendingReplySpeaker, tp.pendingReplySubtitle, 0xE8C266, now, 2800);
                tp.pendingReplySubtitle.clear();
            }
        }

        // Complete robbery cash drop after compliance beat.
        if (tp.state == PedDisposition::HeldUp && !tp.cashDropped && tp.dropCashAtMs != 0 && now >= tp.dropCashAtMs) {
            tp.cashDropped = true;
            tp.state = PedDisposition::Robbed;
            PedProfile prof = ProfileForPedType(ped->PedType());
            int cash = RandRange(prof.minCash, prof.maxCash);
            if (ped->Money() > 0) {
                cash += std::min<int>(ped->Money(), 60);
                ped->Money() = 0;
            }
            DropRobberyCash(me, ped, cash);
            char buf[48];
            std::snprintf(buf, sizeof(buf), "+$%d DROPPED", cash);
            ShowFeedback(buf, 0x7ED97E, now, 2800);
            HandleWitnesses(me, ped, now);
        }

        // Keep hostile fighters from freezing in GTA SA's built-in raised-hands reaction when aimed at.
        if (tp.state == PedDisposition::Hostile && !tp.handsUp && !ped->InVehicle()) {
            bool interruptedByAim = FindActiveTask(ped, task::SIMPLE_HANDS_UP) != nullptr ||
                                    FindActiveTask(ped, task::COMPLEX_REACT_TO_GUN_AIMED_AT) != nullptr;
            if (interruptedByAim) {
                EngageHostileFight(ped, handle, meHandle, tp);
            }
        }

        // Maintain hands-up pose while player keeps aiming an armed weapon at the ped.
        if (tp.handsUp) {
            if (ped->InVehicle()) {
                tp.handsUp = false;
                ++it;
                continue;
            }
            bool keptAtGunpoint = (handle == currentTargetHandle && weapClass >= 1);
            if (keptAtGunpoint) {
                tp.lastAimedMs = now;
                if (now - tp.lastHandsUpRefreshMs >= 3500) {
                    tp.lastHandsUpRefreshMs = now;
                    ScriptCmd(op::TASK_HANDS_UP).I(handle).I(9000).Run();
                }
            } else if (now - tp.lastAimedMs > 3500 || dist > 15.0f) {
                tp.handsUp = false;
                tp.state = PedDisposition::Fleeing;
                ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
                ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(handle).I(meHandle).F(50.0f).I(14000).Run();
            }
        }

        ++it;
    }

    // Pending witness police report.
    if (g_pendingWantedMs != 0 && now >= g_pendingWantedMs) {
        int witness = g_witnessHandle;
        g_pendingWantedMs = 0;
        g_witnessHandle = -1;
        CPed* wPed = GetPed(witness);
        if (g_cfg.enableWanted && wPed && IsPedValid(wPed) && wPed->IsAlive() && WantedLevel() < 1) {
            ScriptCmd(op::ALTER_WANTED_LEVEL_NO_DROP).I(0).I(1).Run();
            ShowFeedback("WITNESS CALLED COPS!", 0xE0544A, now, 3200);
        }
    }
}

// Detect nearby pedestrians who already started fighting CJ (e.g. from bumping/punching/rival gang aggression)
// BEFORE CJ aims a gun at them, so GTA SA's EVENT_GUN_AIMED_AT never freezes them in a raised-hands pose.
void ScanActiveFighters(CPed* me, uint32_t now) {
    if (now - g_lastFighterScanMs < 120) return;
    g_lastFighterScanMs = now;

    CPoolHeader* pool = PedPool();
    if (!pool) return;
    CVector mePos = me->GetPosition();

    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        CPed* ped = reinterpret_cast<CPed*>(pool->objects + static_cast<uintptr_t>(i) * addr::PedPoolElemSize);
        if (!IsEligiblePed(me, ped) || ped->InVehicle()) continue;
        int own = GetCoopOwnership(ped);
        if (own == 2 || own == 3) continue;  // only modify decision maker on locally owned peds
        if ((ped->GetPosition() - mePos).Length() > 20.0f) continue;

        void* kill = FindActiveTask(ped, task::COMPLEX_KILL_PED_ON_FOOT);
        if (!kill || Field<CPed*>(kill, 0x10) != me) continue;

        int handle = GetPedRef(ped);
        if (handle < 0) continue;
        TrackedPed& tp = g_peds[handle];
        if (tp.handsUp || tp.state == PedDisposition::HeldUp || tp.state == PedDisposition::Robbed ||
            tp.state == PedDisposition::Empty) {
            continue;
        }
        tp.state = PedDisposition::Hostile;
        if (!tp.decisionOverridden) {
            tp.decisionOverridden = true;
            ScriptCmd(op::SET_CHAR_DECISION_MAKER).I(handle).I(kEmptyDecisionMaker).Run();
        }
    }
}

void BuildHudForTarget(CPed* ped, const TrackedPed& tp, int weapClass, float dist, bool inVehicle, uint32_t now) {
    int32_t pt = ped->PedType();
    PedProfile prof = ProfileForPedType(pt);
    bool nonGang = !IsGangPedType(pt);
    bool alliedGang = IsAlliedGangPed(ped);
    bool targetInVehicle = ped->InVehicle();
    bool canRobWeapon = !inVehicle && !targetInVehicle && !alliedGang &&
                        ((weapClass >= 2) || (weapClass == 1 && dist <= g_cfg.meleeRange));

    g_hud.visible = true;
    g_hud.armedMode = canRobWeapon || tp.handsUp;
    g_hud.targetTitle = (targetInVehicle && (pt == PED_TYPE_CIVMALE || pt == PED_TYPE_CIVFEMALE)) ? "DRIVER" : prof.title;
    g_hud.statusBadge.clear();
    g_hud.statusColor = 0xD8D4C8;
    g_hud.actions.clear();

    switch (tp.state) {
        case PedDisposition::Friendly:
            g_hud.statusBadge = "FRIENDLY";
            g_hud.statusColor = 0x8ED498;
            break;
        case PedDisposition::Agitated:
            g_hud.statusBadge = "AGITATED";
            g_hud.statusColor = 0xE8A848;
            break;
        case PedDisposition::HeldUp:
            g_hud.statusBadge = "HANDS UP";
            g_hud.statusColor = 0xE8C266;
            break;
        case PedDisposition::Robbed:
            g_hud.statusBadge = "ROBBED";
            g_hud.statusColor = 0xE8C266;
            break;
        case PedDisposition::Empty:
            g_hud.statusBadge = "EMPTY";
            g_hud.statusColor = 0x9C988E;
            break;
        case PedDisposition::Hostile:
            g_hud.statusBadge = "HOSTILE";
            g_hud.statusColor = 0xE0544A;
            break;
        case PedDisposition::Fleeing:
            g_hud.statusBadge = "FLEEING";
            g_hud.statusColor = 0xE8A848;
            break;
        case PedDisposition::Idle:
        default:
            if (alliedGang) {
                g_hud.statusBadge = "ALLY";
                g_hud.statusColor = 0x8ED498;
            } else if (targetInVehicle) {
                g_hud.statusBadge = "IN VEHICLE";
                g_hud.statusColor = 0xB8C8D8;
            }
            break;
    }

    auto pushAction = [&](ActionKind kind, int vk, const char* label, bool enabled, bool danger) {
        HudAction a;
        a.kind = kind;
        a.vk = vk;
        a.keyLabel = KeyLabel(vk);
        a.label = label;
        a.enabled = enabled;
        a.danger = danger;
        a.justPressed = (now < g_flashUntilMs && g_flashKind == kind);
        g_hud.actions.push_back(std::move(a));
    };

    if (canRobWeapon) {
        if (tp.state == PedDisposition::HeldUp) {
            pushAction(ActionKind::Rob, g_cfg.robKey, "Threaten", true, true);
        } else if (tp.state == PedDisposition::Robbed && !tp.shakenDown) {
            pushAction(ActionKind::Rob, g_cfg.robKey, "Shake Down", true, true);
        } else if (tp.state == PedDisposition::Empty) {
            pushAction(ActionKind::Rob, g_cfg.robKey, "Empty Pockets", false, false);
        } else if (tp.state == PedDisposition::Fleeing) {
            pushAction(ActionKind::Rob, g_cfg.robKey, "Stop!", true, true);
        } else if (tp.state != PedDisposition::Hostile) {
            pushAction(ActionKind::Rob, g_cfg.robKey, "Rob", true, true);
        }
    } else if (!inVehicle && nonGang && (tp.state == PedDisposition::Idle || tp.state == PedDisposition::Friendly ||
                                         tp.state == PedDisposition::Agitated)) {
        pushAction(ActionKind::Talk, g_cfg.robKey,
                   TalkOptionLabel(pt, tp.state, tp.specialTalkDone, targetInVehicle), true, false);
    }

    if (tp.handsUp) {
        pushAction(ActionKind::Defuse, g_cfg.defuseKey, "Let Go", true, false);
        pushAction(ActionKind::Antagonize, g_cfg.antagonizeKey, "Intimidate", true, false);
    } else if (tp.state == PedDisposition::Agitated) {
        if (nonGang) {
            pushAction(ActionKind::Greet, g_cfg.greetKey, "Apologize", true, false);
        }
        pushAction(ActionKind::Defuse, g_cfg.defuseKey, "Defuse", true, false);
        pushAction(ActionKind::Antagonize, g_cfg.antagonizeKey, "Antagonize", true, false);
    } else if (tp.state == PedDisposition::Hostile) {
        pushAction(ActionKind::Defuse, g_cfg.defuseKey, "Defuse", true, false);
    } else if (tp.state != PedDisposition::Fleeing) {
        const char* greetLabel = "Greet";
        if (nonGang && tp.state == PedDisposition::Friendly) {
            greetLabel = (tp.greetCount <= 1) ? "Compliment" : "Joke Around";
        }
        pushAction(ActionKind::Greet, g_cfg.greetKey, greetLabel, true, false);
        if (inVehicle && nonGang) {
            // In a vehicle, bind non-gang Talk to defuseKey (X) so robKey (R) never changes the car radio station.
            pushAction(ActionKind::Talk, g_cfg.defuseKey,
                       TalkOptionLabel(pt, tp.state, tp.specialTalkDone, targetInVehicle), true, false);
        }
        pushAction(ActionKind::Antagonize, g_cfg.antagonizeKey, "Antagonize", true, false);
        CVehicle* targetVeh = targetInVehicle ? ped->Vehicle() : nullptr;
        int pedOwn = GetCoopOwnership(ped);
        bool localDriver = (pedOwn == 0 || pedOwn == 1);
        bool hasFreeSeat = localDriver && targetVeh && IsVehicleValid(targetVeh) && targetVeh->IsRoadRideable() &&
                           targetVeh->DoorLock() != 2 && targetVeh->FindFreePassengerSeat() >= 0;
        if (CanOfferRide(inVehicle, targetInVehicle, hasFreeSeat, tp.state)) {
            pushAction(ActionKind::AskRide, g_cfg.defuseKey, "Ask for Ride", true, false);
        } else if (!inVehicle && nonGang) {
            const char* idleDefuse = targetInVehicle ? "Wave On" : "Move Along";
            pushAction(ActionKind::Defuse, g_cfg.defuseKey,
                       tp.state == PedDisposition::Friendly ? "Farewell" : idleDefuse, true, false);
        }
    }
}

}  // namespace

void InitInteraction(const Config& cfg) {
    g_cfg = cfg;
    ResetAll();
}

void ReloadInteractionConfig(const Config& cfg) {
    g_cfg = cfg;
    if (!g_cfg.enabled) {
        g_hud.visible = false;
        g_hud.alpha = 0.0f;
    }
}

void ShutdownInteraction() {
    if (g_ride.phase != RidePhase::None) {
        ReleaseRideDriver(g_ride.vehHandle);
    }
    ResetAll();
}

void TickInteraction() {
    if (!g_cfg.enabled) {
        g_hud.visible = false;
        g_hud.alpha = 0.0f;
        return;
    }

    if (GameState() != GAME_STATE_IDLE || MenuActive() || IsPaused() || cam::WideScreenOn()) {
        g_hud.visible = false;
        g_hud.alpha = 0.0f;
        return;
    }

    uint32_t now = TimeMs();
    CPed* me = FindPlayerPed(0);
    CPlayerInfo* pinfo = PlayerInfo(0);

    // Detect save load, new game, or death/bust reset.
    if (!me || !IsPedValid(me) || !me->IsAlive() || (pinfo && pinfo->playerState != 0) ||
        me != g_lastPlayerPed || now < g_lastTimeMs) {
        g_lastPlayerPed = me;
        g_lastTimeMs = now;
        ResetAll();
        return;
    }

    float dtSec = std::clamp(static_cast<float>(now - g_lastTimeMs) / 1000.0f, 0.0f, 0.1f);
    g_lastTimeMs = now;

    // Sample key states every tick so pre-aim holds never false-fire.
    bool focused = IsWindowFocused();
    bool robDown = focused && ((GetAsyncKeyState(g_cfg.robKey) & 0x8000) != 0);
    bool greetDown = focused && ((GetAsyncKeyState(g_cfg.greetKey) & 0x8000) != 0);
    bool antagDown = focused && ((GetAsyncKeyState(g_cfg.antagonizeKey) & 0x8000) != 0);
    bool defuseDown = focused && ((GetAsyncKeyState(g_cfg.defuseKey) & 0x8000) != 0);

    bool robPressed = robDown && !g_prevRobDown;
    bool greetPressed = greetDown && !g_prevGreetDown;
    bool antagPressed = antagDown && !g_prevAntagDown;
    bool defusePressed = defuseDown && !g_prevDefuseDown;

    g_prevRobDown = robDown;
    g_prevGreetDown = greetDown;
    g_prevAntagDown = antagDown;
    g_prevDefuseDown = defuseDown;

    CPad* pad = GetPad(0);
    bool controlsOk = focused && pad && pad->DisablePlayerControls == 0;
    int weapClass = ClassifyWeapon(me->ActiveWeapon().type);

    CPed* target = nullptr;
    int targetHandle = -1;
    bool inVehicle = me->InVehicle();

    if (controlsOk && g_ride.phase == RidePhase::None) {
        if (!inVehicle && IsPlayerAiming(me, pad)) {
            float maxRange = (weapClass >= 2) ? g_cfg.armedRange : std::max(g_cfg.talkRange, g_cfg.meleeRange);
            target = FindAimedPed(me, maxRange, now);
        } else if (inVehicle && g_cfg.inCarTalkRange > 0.0f) {
            CVehicle* veh = me->Vehicle();
            float speedMps = veh ? (veh->MoveSpeed().Length() * 50.0f) : 0.0f;
            if (CanTalkFromVehicle(speedMps, g_cfg.inCarMaxSpeed)) {
                target = FindNearbyPedFromVehicle(me, g_cfg.inCarTalkRange, now);
            }
        }
        if (target) {
            targetHandle = GetPedRef(target);
            if (targetHandle >= 0) {
                g_stickyHandle = targetHandle;
                g_stickyMs = now;
            }
        }
    }

    ScanActiveFighters(me, now);
    UpdateTrackedPeds(me, targetHandle, weapClass, now);

    // Active passenger ride owns the HUD and Y/X controls while boarding or riding with an NPC driver.
    bool rideActive = UpdateActiveRide(me, controlsOk, greetPressed, defusePressed, now);

    // Execute a deferred action once a co-op mirror finishes transferring ownership to this client.
    if (g_pendingAction.active) {
        CPed* pendingPed = GetPed(g_pendingAction.handle);
        if (now >= g_pendingAction.expireMs || !pendingPed || !IsPedValid(pendingPed) || !pendingPed->IsAlive()) {
            g_pendingAction.active = false;
        } else {
            int own = GetCoopOwnership(pendingPed);
            if (own == 2) {
                RequestCoopOwnership(pendingPed);
            } else if (own == 0 || own == 1) {
                TrackedPed& tp = g_peds[g_pendingAction.handle];
                switch (g_pendingAction.kind) {
                    case ActionKind::Rob:
                        DoRobAction(me, pendingPed, g_pendingAction.handle, tp, now, g_pendingAction.weapClass);
                        break;
                    case ActionKind::Talk:
                        DoTalkAction(me, pendingPed, g_pendingAction.handle, tp, now);
                        break;
                    case ActionKind::Defuse:
                        DoDefuseAction(me, pendingPed, g_pendingAction.handle, tp, now);
                        break;
                    case ActionKind::Greet:
                        DoGreetAction(me, pendingPed, g_pendingAction.handle, tp, now);
                        break;
                    case ActionKind::Antagonize:
                        DoAntagonizeAction(me, pendingPed, g_pendingAction.handle, tp, now);
                        break;
                    case ActionKind::AskRide:
                        DoAskRideAction(me, pendingPed, g_pendingAction.handle, tp, now);
                        break;
                }
                g_pendingAction.active = false;
            } else {
                g_pendingAction.active = false;
            }
        }
    }

    if (rideActive) {
        g_hud.alpha = std::min(1.0f, g_hud.alpha + dtSec * 8.5f);
    } else if (target && targetHandle >= 0) {
        // Looking at the same passer-by (including automatic in-car targeting) must not
        // bounce it between clients. Only triggerOrDefer requests it on an action.
        TrackedPed& tp = g_peds[targetHandle];
        float dist = (target->GetPosition() - me->GetPosition()).Length();
        BuildHudForTarget(target, tp, weapClass, dist, inVehicle, now);

        // Process key press for any enabled action currently listed on the HUD.
        if (controlsOk && now - g_lastActionMs >= 550) {
            auto findActionForVk = [&](int vk, ActionKind& outKind) -> bool {
                for (const HudAction& a : g_hud.actions) {
                    if (a.enabled && a.vk == vk) {
                        outKind = a.kind;
                        return true;
                    }
                }
                return false;
            };

            auto triggerOrDefer = [&](ActionKind k) {
                g_lastActionMs = now;
                g_flashKind = k;
                g_flashUntilMs = now + 200;
                if (GetCoopOwnership(target) == 2) {
                    RequestCoopOwnership(target);
                    g_pendingAction = {true, targetHandle, k, weapClass, now + 1500};
                    return;
                }
                switch (k) {
                    case ActionKind::Rob:
                        DoRobAction(me, target, targetHandle, tp, now, weapClass);
                        break;
                    case ActionKind::Talk:
                        DoTalkAction(me, target, targetHandle, tp, now);
                        break;
                    case ActionKind::Defuse:
                        DoDefuseAction(me, target, targetHandle, tp, now);
                        break;
                    case ActionKind::Greet:
                        DoGreetAction(me, target, targetHandle, tp, now);
                        break;
                    case ActionKind::Antagonize:
                        DoAntagonizeAction(me, target, targetHandle, tp, now);
                        break;
                    case ActionKind::AskRide:
                        DoAskRideAction(me, target, targetHandle, tp, now);
                        break;
                }
                if (g_ride.phase == RidePhase::None) {
                    BuildHudForTarget(target, tp, weapClass, dist, inVehicle, now);
                }
            };

            ActionKind chosen = ActionKind::Greet;
            if (robPressed && findActionForVk(g_cfg.robKey, chosen)) {
                triggerOrDefer(chosen);
            } else if (defusePressed && findActionForVk(g_cfg.defuseKey, chosen)) {
                triggerOrDefer(chosen);
            } else if (greetPressed && findActionForVk(g_cfg.greetKey, chosen)) {
                triggerOrDefer(chosen);
            } else if (antagPressed && findActionForVk(g_cfg.antagonizeKey, chosen)) {
                triggerOrDefer(chosen);
            }
        }

        g_hud.alpha = std::min(1.0f, g_hud.alpha + dtSec * 8.5f);
    } else {
        g_hud.visible = false;
        g_hud.alpha = std::max(0.0f, g_hud.alpha - dtSec * 7.0f);
    }

    // Refresh only while we control the ped. The client expires these after 500 ms, including on mod unload.
    if (g_ambient) {
        for (auto& [handle, tp] : g_peds)
            if (tp.decisionOverridden || tp.handsUp) g_ambient->exclude(handle);
        if (g_ride.phase != RidePhase::None) g_ambient->exclude(g_ride.driverHandle);
    }

    // Update feedback toast fade.
    if (!g_feedbackText.empty() && now < g_feedbackUntilMs) {
        g_hud.feedbackText = g_feedbackText;
        g_hud.feedbackColor = g_feedbackColor;
        uint32_t left = g_feedbackUntilMs - now;
        g_hud.feedbackAlpha = left < 450 ? static_cast<float>(left) / 450.0f : 1.0f;
    } else {
        g_hud.feedbackAlpha = 0.0f;
        g_hud.feedbackText.clear();
    }

    // Update bottom-center conversation subtitle fade.
    if (g_cfg.enableSubtitles && !g_subtitleText.empty() && now < g_subtitleUntilMs) {
        g_hud.subtitleSpeaker = g_subtitleSpeaker;
        g_hud.subtitleText = g_subtitleText;
        g_hud.subtitleSpeakerColor = g_subtitleSpeakerColor;
        uint32_t left = g_subtitleUntilMs - now;
        g_hud.subtitleAlpha = left < 400 ? static_cast<float>(left) / 400.0f : 1.0f;
    } else {
        g_hud.subtitleAlpha = 0.0f;
        g_hud.subtitleSpeaker.clear();
        g_hud.subtitleText.clear();
    }
}

const HudModel& GetHudModel() { return g_hud; }

}  // namespace pedrob
