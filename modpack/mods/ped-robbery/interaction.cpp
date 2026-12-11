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
        case PED_TYPE_GANG5:
        case PED_TYPE_GANG6:
        case PED_TYPE_GANG7:
        case PED_TYPE_GANG8:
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

float ScoreTargetCandidate(float camToPedDist, float playerToPedDist, float maxRange, float forwardDot) {
    if (playerToPedDist > maxRange || camToPedDist <= 0.25f) return -1.0f;
    // Require target to be within ~21 degrees of the camera aim ray.
    if (forwardDot < 0.93f) return -1.0f;
    float angularPenalty = (1.0f - forwardDot) * 45.0f;
    return angularPenalty + playerToPedDist * 0.22f;
}

namespace {

struct TrackedPed {
    PedDisposition state = PedDisposition::Idle;
    int greetCount = 0;
    int antagonizeCount = 0;
    bool cashDropped = false;
    bool shakenDown = false;
    bool handsUp = false;
    uint32_t dropCashAtMs = 0;
    uint32_t lastHandsUpRefreshMs = 0;
    uint32_t lastAimedMs = 0;
    uint32_t pendingReplyMs = 0;
    uint16_t pendingReplyCtx = 0;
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

int g_witnessHandle = -1;
uint32_t g_pendingWantedMs = 0;

bool g_prevRobDown = false;
bool g_prevGreetDown = false;
bool g_prevAntagDown = false;
bool g_prevDefuseDown = false;

// Optional SA:COOP interop resolved dynamically from coop.asi / coop.dll (null in single-player).
using CoopGetPedOwnershipFn = int(__cdecl*)(void*);
using CoopRequestPedOwnershipFn = int(__cdecl*)(void*);

CoopGetPedOwnershipFn g_coopGetOwnership = nullptr;
CoopRequestPedOwnershipFn g_coopRequestOwnership = nullptr;
bool g_coopResolved = false;

struct PendingCoopAction {
    bool active = false;
    int handle = -1;
    ActionKind kind = ActionKind::Greet;
    int weapClass = 0;
    uint32_t expireMs = 0;
};
PendingCoopAction g_pendingAction;

void EnsureCoopInterop() {
    if (g_coopResolved) return;
    HMODULE coop = GetModuleHandleW(L"coop.asi");
    if (!coop) coop = GetModuleHandleW(L"coop.dll");
    if (!coop) return;
    g_coopGetOwnership = reinterpret_cast<CoopGetPedOwnershipFn>(GetProcAddress(coop, "CoopGetPedOwnership"));
    g_coopRequestOwnership = reinterpret_cast<CoopRequestPedOwnershipFn>(GetProcAddress(coop, "CoopRequestPedOwnership"));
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
    g_witnessHandle = -1;
    g_pendingWantedMs = 0;
    g_pendingAction = PendingCoopAction{};
    g_hud = HudModel{};
}

// Eligibility check independent of distance/LOS.
// Allows transferable SA:COOP remote street mirrors (which are spawned via CREATE_CHAR with CreatedBy()==PED_MISSION),
// while still protecting real story/mission NPCs and remote player peds.
bool IsEligiblePed(CPed* me, CPed* ped) {
    if (!ped || ped == me || !IsPedValid(ped) || !ped->IsAlive()) return false;
    if (ped->InVehicle()) return false;
    if (ped->AreaCode() != me->AreaCode()) return false;

    int32_t pt = ped->PedType();
    if (pt <= PED_TYPE_PLAYER_UNUSED) return false;
    if (pt == PED_TYPE_SPECIAL || pt == PED_TYPE_MISSION1) return false;

    int own = GetCoopOwnership(ped);
    if (own == 3) return false;  // remote player, mission mirror, or non-transferable mirror
    if (own == 2) return true;   // transferable co-op street mirror (will be adopted via G_PED_OWNER)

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
    PedProfile prof = ProfileForPedType(ped->PedType());

    SaySafe(me, g_cfg.speechRob, g_cfg.speechRobAlt);

    int complyPct = (weapClass >= 2) ? prof.complyGunPct : prof.complyMeleePct;
    if (tp.state == PedDisposition::Fleeing) complyPct = std::min(complyPct, 42);

    if (RollPct(complyPct)) {
        tp.state = PedDisposition::HeldUp;
        tp.handsUp = true;
        tp.lastAimedMs = now;
        tp.lastHandsUpRefreshMs = now;
        tp.dropCashAtMs = now + 1050;
        tp.pendingReplyMs = now + 380;
        tp.pendingReplyCtx = g_cfg.speechRobbed;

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
        tp.state = PedDisposition::Hostile;
        SaySafe(ped, g_cfg.speechAntagonize, g_cfg.speechRobbed);
        ScriptCmd(op::TASK_KILL_CHAR_ON_FOOT).I(handle).I(meHandle).Run();
        ShowFeedback(prof.isCop ? "OFFICER FIGHTING BACK!" : "TARGET RESISTED!", 0xE0544A, now, 2600);
    } else {
        tp.state = PedDisposition::Fleeing;
        SaySafe(ped, g_cfg.speechPanic, g_cfg.speechRobbed);
        ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(handle).I(meHandle).F(55.0f).I(16000).Run();
        ShowFeedback("TARGET FLED!", 0xE8A848, now, 2400);
    }
}

void DoRobAction(CPed* me, CPed* ped, int handle, TrackedPed& tp, uint32_t now, int weapClass) {
    int meHandle = GetPedRef(me);
    PedProfile prof = ProfileForPedType(ped->PedType());

    if (tp.state == PedDisposition::HeldUp) {
        // Hurry the cash drop.
        SaySafe(me, g_cfg.speechRob, g_cfg.speechRobAlt);
        if (tp.dropCashAtMs > now + 200) tp.dropCashAtMs = now + 200;
        ShowFeedback("EMPTY YOUR POCKETS!", 0xE8C266, now, 1500);
        return;
    }

    if (tp.state == PedDisposition::Robbed && !tp.shakenDown) {
        // Shake down for a hidden stash (risky!).
        tp.shakenDown = true;
        SaySafe(me, g_cfg.speechRob, g_cfg.speechRobAlt);
        if (RollPct(45)) {
            int bonus = RandRange(std::max(8, prof.minCash / 2), std::max(25, prof.maxCash / 3));
            DropRobberyCash(me, ped, bonus);
            tp.state = PedDisposition::Empty;
            tp.pendingReplyMs = now + 350;
            tp.pendingReplyCtx = g_cfg.speechRobbed;
            char buf[48];
            std::snprintf(buf, sizeof(buf), "HIDDEN STASH +$%d!", bonus);
            ShowFeedback(buf, 0x7ED97E, now, 2800);
        } else {
            tp.handsUp = false;
            ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
            if (RollPct(prof.resistPct)) {
                tp.state = PedDisposition::Hostile;
                SaySafe(ped, g_cfg.speechAntagonize);
                ScriptCmd(op::TASK_KILL_CHAR_ON_FOOT).I(handle).I(meHandle).Run();
                ShowFeedback("THEY SNAPPED!", 0xE0544A, now, 2400);
            } else {
                tp.state = PedDisposition::Fleeing;
                SaySafe(ped, g_cfg.speechPanic);
                ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(handle).I(meHandle).F(55.0f).I(15000).Run();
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

void DoGreetAction(CPed* me, int handle, TrackedPed& tp, uint32_t now) {
    int meHandle = GetPedRef(me);
    SaySafe(me, g_cfg.speechGreet, g_cfg.speechDefuse);

    if (tp.state == PedDisposition::Idle || tp.state == PedDisposition::Friendly) {
        ++tp.greetCount;
        tp.state = PedDisposition::Friendly;
        ScriptCmd(op::TASK_TURN_CHAR_TO_FACE_CHAR).I(handle).I(meHandle).Run();
        ScriptCmd(op::TASK_LOOK_AT_CHAR).I(handle).I(meHandle).I(3500).Run();
        tp.pendingReplyMs = now + 520;
        tp.pendingReplyCtx = g_cfg.speechGreet;
        ShowFeedback(tp.greetCount == 1 ? "GREETED STRANGER" : "CHATTING...", 0xD8D4C8, now, 1800);
    } else if (tp.state == PedDisposition::Agitated) {
        tp.state = PedDisposition::Friendly;
        tp.antagonizeCount = 0;
        tp.pendingReplyMs = now + 500;
        tp.pendingReplyCtx = g_cfg.speechDefuse;
        ShowFeedback("TENSION EASED", 0x8ED498, now, 2000);
    }
}

void DoAntagonizeAction(CPed* me, CPed* ped, int handle, TrackedPed& tp, uint32_t now) {
    int meHandle = GetPedRef(me);
    PedProfile prof = ProfileForPedType(ped->PedType());
    SaySafe(me, g_cfg.speechAntagonize);

    ++tp.antagonizeCount;
    if (tp.state == PedDisposition::HeldUp || tp.state == PedDisposition::Robbed) {
        // Taunting a held-up ped: may make them bolt or fight!
        if (RollPct(35)) {
            tp.handsUp = false;
            ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
            if (RollPct(prof.resistPct)) {
                tp.state = PedDisposition::Hostile;
                ScriptCmd(op::TASK_KILL_CHAR_ON_FOOT).I(handle).I(meHandle).Run();
                ShowFeedback("PROVOKED INTO FIGHT!", 0xE0544A, now, 2400);
            } else {
                tp.state = PedDisposition::Fleeing;
                ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(handle).I(meHandle).F(50.0f).I(15000).Run();
                ShowFeedback("SCARED OFF!", 0xE8A848, now, 2200);
            }
        } else {
            tp.pendingReplyMs = now + 420;
            tp.pendingReplyCtx = g_cfg.speechRobbed;
            ShowFeedback("INTIMIDATED TARGET", 0xE8A848, now, 1800);
        }
        return;
    }

    if (tp.antagonizeCount == 1) {
        tp.state = PedDisposition::Agitated;
        ScriptCmd(op::TASK_TURN_CHAR_TO_FACE_CHAR).I(handle).I(meHandle).Run();
        ScriptCmd(op::TASK_LOOK_AT_CHAR).I(handle).I(meHandle).I(4500).Run();
        tp.pendingReplyMs = now + 520;
        tp.pendingReplyCtx = g_cfg.speechAntagonize;
        ShowFeedback("TARGET AGITATED", 0xE8A848, now, 2000);
    } else {
        ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
        if (RollPct(std::max(30, prof.resistPct))) {
            tp.state = PedDisposition::Hostile;
            SaySafe(ped, g_cfg.speechAntagonize);
            ScriptCmd(op::TASK_KILL_CHAR_ON_FOOT).I(handle).I(meHandle).Run();
            ShowFeedback("STARTED A FIGHT!", 0xE0544A, now, 2400);
        } else {
            tp.state = PedDisposition::Fleeing;
            SaySafe(ped, g_cfg.speechPanic);
            ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(handle).I(meHandle).F(50.0f).I(14000).Run();
            ShowFeedback("TARGET WALKED OFF", 0xE8A848, now, 2000);
        }
    }
}

void DoDefuseAction(CPed* me, int handle, TrackedPed& tp, uint32_t now) {
    int meHandle = GetPedRef(me);
    SaySafe(me, g_cfg.speechDefuse, g_cfg.speechGreet);

    if (tp.handsUp) {
        tp.handsUp = false;
        tp.state = PedDisposition::Fleeing;
        ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
        ScriptCmd(op::TASK_SMART_FLEE_CHAR).I(handle).I(meHandle).F(45.0f).I(12000).Run();
        ShowFeedback("LET TARGET GO", 0x8ED498, now, 2200);
        return;
    }

    if (tp.state == PedDisposition::Agitated) {
        tp.state = PedDisposition::Friendly;
        tp.antagonizeCount = 0;
        tp.pendingReplyMs = now + 480;
        tp.pendingReplyCtx = g_cfg.speechDefuse;
        ShowFeedback("DEFUSED SITUATION", 0x8ED498, now, 2200);
        return;
    }

    if (tp.state == PedDisposition::Hostile) {
        if (RollPct(40)) {
            tp.state = PedDisposition::Idle;
            tp.antagonizeCount = 0;
            ScriptCmd(op::CLEAR_CHAR_TASKS).I(handle).Run();
            tp.pendingReplyMs = now + 480;
            tp.pendingReplyCtx = g_cfg.speechDefuse;
            ShowFeedback("CALMED DOWN!", 0x8ED498, now, 2200);
        } else {
            ShowFeedback("DEFUSE FAILED!", 0xE0544A, now, 2000);
        }
    }
}

void UpdateTrackedPeds(CPed* me, int currentTargetHandle, int weapClass, uint32_t now) {
    int meHandle = GetPedRef(me);
    CVector mePos = me->GetPosition();

    for (auto it = g_peds.begin(); it != g_peds.end();) {
        int handle = it->first;
        TrackedPed& tp = it->second;
        CPed* ped = GetPed(handle);

        if (!ped || !IsPedValid(ped) || !ped->IsAlive() || ped->InVehicle()) {
            it = g_peds.erase(it);
            continue;
        }

        float dist = (ped->GetPosition() - mePos).Length();
        if (dist > 65.0f && !tp.handsUp) {
            it = g_peds.erase(it);
            continue;
        }

        // Delayed ped voice reply so CJ & ped don't overlap.
        if (tp.pendingReplyMs != 0 && now >= tp.pendingReplyMs) {
            tp.pendingReplyMs = 0;
            SaySafe(ped, tp.pendingReplyCtx);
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

        // Maintain hands-up pose while player keeps aiming an armed weapon at the ped.
        if (tp.handsUp) {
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

void BuildHudForTarget(CPed* ped, const TrackedPed& tp, int weapClass, float dist, uint32_t now) {
    PedProfile prof = ProfileForPedType(ped->PedType());
    bool canRobWeapon = (weapClass >= 2) || (weapClass == 1 && dist <= g_cfg.meleeRange);

    g_hud.visible = true;
    g_hud.armedMode = canRobWeapon || tp.handsUp;
    g_hud.targetTitle = prof.title;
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
    }

    if (tp.handsUp) {
        pushAction(ActionKind::Defuse, g_cfg.defuseKey, "Let Go", true, false);
        pushAction(ActionKind::Antagonize, g_cfg.antagonizeKey, "Intimidate", true, false);
    } else if (tp.state == PedDisposition::Agitated) {
        pushAction(ActionKind::Defuse, g_cfg.defuseKey, "Defuse", true, false);
        pushAction(ActionKind::Antagonize, g_cfg.antagonizeKey, "Antagonize", true, false);
    } else if (tp.state == PedDisposition::Hostile) {
        pushAction(ActionKind::Defuse, g_cfg.defuseKey, "Defuse", true, false);
    } else if (tp.state != PedDisposition::Fleeing) {
        pushAction(ActionKind::Greet, g_cfg.greetKey, "Greet", true, false);
        pushAction(ActionKind::Antagonize, g_cfg.antagonizeKey, "Antagonize", true, false);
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

    if (controlsOk && !me->InVehicle() && IsPlayerAiming(me, pad)) {
        float maxRange = (weapClass >= 2) ? g_cfg.armedRange : std::max(g_cfg.talkRange, g_cfg.meleeRange);
        target = FindAimedPed(me, maxRange, now);
        if (target) {
            targetHandle = GetPedRef(target);
            if (targetHandle >= 0) {
                g_stickyHandle = targetHandle;
                g_stickyMs = now;
            }
        }
    }

    UpdateTrackedPeds(me, targetHandle, weapClass, now);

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
                    case ActionKind::Defuse:
                        DoDefuseAction(me, g_pendingAction.handle, tp, now);
                        break;
                    case ActionKind::Greet:
                        DoGreetAction(me, g_pendingAction.handle, tp, now);
                        break;
                    case ActionKind::Antagonize:
                        DoAntagonizeAction(me, pendingPed, g_pendingAction.handle, tp, now);
                        break;
                }
                g_pendingAction.active = false;
            } else {
                g_pendingAction.active = false;
            }
        }
    }

    if (target && targetHandle >= 0) {
        // Proactively request co-op ownership while aiming at a remote street mirror so it is already ours on keypress.
        int targetOwn = GetCoopOwnership(target);
        if (targetOwn == 2) {
            RequestCoopOwnership(target);
        }

        TrackedPed& tp = g_peds[targetHandle];
        float dist = (target->GetPosition() - me->GetPosition()).Length();
        BuildHudForTarget(target, tp, weapClass, dist, now);

        // Process key press for any enabled action currently listed on the HUD.
        if (controlsOk && now - g_lastActionMs >= 550) {
            auto hasEnabled = [&](ActionKind k) {
                for (const HudAction& a : g_hud.actions) {
                    if (a.kind == k && a.enabled) return true;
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
                    case ActionKind::Defuse:
                        DoDefuseAction(me, targetHandle, tp, now);
                        break;
                    case ActionKind::Greet:
                        DoGreetAction(me, targetHandle, tp, now);
                        break;
                    case ActionKind::Antagonize:
                        DoAntagonizeAction(me, target, targetHandle, tp, now);
                        break;
                }
                BuildHudForTarget(target, tp, weapClass, dist, now);
            };

            if (robPressed && hasEnabled(ActionKind::Rob)) {
                triggerOrDefer(ActionKind::Rob);
            } else if (defusePressed && hasEnabled(ActionKind::Defuse)) {
                triggerOrDefer(ActionKind::Defuse);
            } else if (greetPressed && hasEnabled(ActionKind::Greet)) {
                triggerOrDefer(ActionKind::Greet);
            } else if (antagPressed && hasEnabled(ActionKind::Antagonize)) {
                triggerOrDefer(ActionKind::Antagonize);
            }
        }

        g_hud.alpha = std::min(1.0f, g_hud.alpha + dtSec * 8.5f);
    } else {
        g_hud.visible = false;
        g_hud.alpha = std::max(0.0f, g_hud.alpha - dtSec * 7.0f);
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
}

const HudModel& GetHudModel() { return g_hud; }

}  // namespace pedrob
