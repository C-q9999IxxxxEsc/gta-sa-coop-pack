#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "config.h"
#include "coop_sync.h"
#include "flock.h"
#include "game_sa.h"
#include "hot_reload_api.h"
#include "hud.h"
#include "render3d.h"
#include "sound.h"

namespace {

using VoidFn = void(__cdecl*)();

VoidFn g_origGameProcess = nullptr;
VoidFn g_origDebugDisplayText = nullptr;

pigeons::FlockSimulation g_sim;
pigeons::CoopFlockMirror g_mirror;
bool g_renderMirror = false;
uint32_t g_lastTickMs = 0;
uint32_t g_lastSnapshotSentMs = 0;
uint32_t g_lastMirrorShotMs = 0;
bool g_prevMirrorFiring = false;
bool g_prevFeedDown = false;
bool g_prevCommandDown = false;
bool g_prevProvokeDown = false;

// Optional SA:COOP interop resolved dynamically from coop.asi / coop.dll (null in single-player).
using CoopGetSessionModeFn = int(__cdecl*)();
using CoopSendModPacketFn = int(__cdecl*)(uint8_t channel, uint32_t modTag, const void* data, uint32_t len);
using CoopModPacketCb = void(__cdecl*)(uint8_t fromPeerId, uint32_t modTag, const void* data, uint32_t len);
using CoopSetModPacketCallbackFn = void(__cdecl*)(uint32_t modTag, CoopModPacketCb cb);

CoopGetSessionModeFn g_coopSessionMode = nullptr;
CoopSendModPacketFn g_coopSendModPacket = nullptr;
CoopSetModPacketCallbackFn g_coopSetModCallback = nullptr;
bool g_coopResolved = false;
bool g_coopCbRegistered = false;

void __cdecl OnCoopModPacket(uint8_t fromPeerId, uint32_t modTag, const void* data, uint32_t len);

void EnsureCoopInterop() {
    if (!g_coopResolved) {
        HMODULE coopMod = GetModuleHandleA("coop.asi");
        if (!coopMod) coopMod = GetModuleHandleA("coop.dll");
        if (coopMod) {
            g_coopSessionMode =
                reinterpret_cast<CoopGetSessionModeFn>(GetProcAddress(coopMod, "CoopGetSessionMode"));
            g_coopSendModPacket =
                reinterpret_cast<CoopSendModPacketFn>(GetProcAddress(coopMod, "CoopSendModPacket"));
            g_coopSetModCallback =
                reinterpret_cast<CoopSetModPacketCallbackFn>(GetProcAddress(coopMod, "CoopSetModPacketCallback"));
        }
        g_coopResolved = true;
    }
    if (!g_coopCbRegistered && g_coopSetModCallback) {
        g_coopSetModCallback(pigeons::kModTagPigeons, &OnCoopModPacket);
        g_coopCbRegistered = true;
    }
}

void UnregisterCoopInterop() {
    if (g_coopCbRegistered && g_coopSetModCallback) {
        g_coopSetModCallback(pigeons::kModTagPigeons, nullptr);
    }
    g_coopCbRegistered = false;
}

int GetCoopSessionMode() {
    EnsureCoopInterop();
    return g_coopSessionMode ? g_coopSessionMode() : 0;  // 0=offline, 1=client, 2=host
}

void SendCoopPacket(uint8_t channel, const std::vector<uint8_t>& bytes) {
    if (!g_coopSendModPacket || bytes.empty()) return;
    g_coopSendModPacket(channel, pigeons::kModTagPigeons, bytes.data(), static_cast<uint32_t>(bytes.size()));
}

bool IsSupportedExecutable() {
    auto* base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    if (!base || reinterpret_cast<uintptr_t>(base) != 0x400000) return false;
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->OptionalHeader.AddressOfEntryPoint != 0x424570 ||
        nt->OptionalHeader.SizeOfImage != 0x1177000) {
        return false;
    }
    return *reinterpret_cast<const uint32_t*>(0x82457C) == 0x94BF;
}

bool RedirectCall(uintptr_t callSite, const void* detour, VoidFn* previous) {
    auto* code = reinterpret_cast<uint8_t*>(callSite);
    if (code[0] != 0xE8) return false;

    int32_t oldRel = 0;
    std::memcpy(&oldRel, code + 1, sizeof(oldRel));
    uintptr_t oldTarget = callSite + 5 + static_cast<uintptr_t>(static_cast<intptr_t>(oldRel));
    *previous = reinterpret_cast<VoidFn>(oldTarget);

    int32_t newRel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(detour) - (callSite + 5));
    DWORD oldProt = 0;
    if (!VirtualProtect(code + 1, sizeof(newRel), PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    std::memcpy(code + 1, &newRel, sizeof(newRel));
    DWORD ignored = 0;
    VirtualProtect(code + 1, sizeof(newRel), oldProt, &ignored);
    FlushInstructionCache(GetCurrentProcess(), code, 5);
    return true;
}

pigeons::WorldBridge MakeGameWorldBridge() {
    using namespace pigeons::sa;
    pigeons::WorldBridge wb;

    wb.findGroundZ = [](float x, float y, float z, bool* found) -> float {
        return FindGroundZ(x, y, z, found);
    };
    wb.lineOfSightClear = [](const CVector& a, const CVector& b) -> bool {
        return LineOfSightClear(a, b);
    };
    wb.damagePed = [](int pedHandle, int damage, int bodyPart) -> bool {
        CPed* ped = GetPed(pedHandle);
        if (!ped || !IsPedValid(ped) || !ped->IsAlive() || ped->IsPlayerOrNetwork()) return false;
        return InflictDamage(ped, damage, bodyPart, 0);
    };
    wb.damagePlayer = [](int damage, int bodyPart) -> bool {
        CPed* me = FindPlayerPed(0);
        if (!me || !IsPedValid(me) || !me->IsAlive() || me->InVehicle()) return false;
        return InflictDamage(me, damage, bodyPart, 0);
    };
    wb.healPlayer = [](float amount) {
        CPed* me = FindPlayerPed(0);
        if (!me || !IsPedValid(me) || !me->IsAlive() || amount <= 0.0f) return;
        float maxHp = std::max(100.0f, me->MaxHealth());
        me->Health() = std::min(maxHp, me->Health() + amount);
    };
    wb.spawnCashGift = [](const CVector& pos, int amount) {
        SpawnMoneyPickup(pos, amount);
    };
    wb.pedReactSpeech = [](int pedHandle, uint16_t speechCtx) {
        CPed* ped = GetPed(pedHandle);
        if (ped && IsPedValid(ped) && ped->IsAlive() && !ped->IsPlayerOrNetwork()) {
            PedSay(ped, speechCtx, 0);
        }
    };
    wb.playerSpeech = [](uint16_t speechCtx) {
        CPed* me = FindPlayerPed(0);
        if (me && IsPedValid(me) && me->IsAlive()) {
            PedSay(me, speechCtx, 0);
        }
    };
    wb.playSound = [](pigeons::PigeonSound sound, const CVector& pos, float gain, bool is2D) {
        pigeons::PlayPigeonSound(sound, pos, gain, is2D);
        if (GetCoopSessionMode() == 2) {
            pigeons::NetSoundEvent ev{sound, gain, false, pos};
            SendCoopPacket(1 /* CH_STATE */, pigeons::EncodeSoundEvent(ev));
        }
    };
    wb.onFeathers = [](const CVector& pos, pigeons::Plumage plumage, int count, float speedScale) {
        if (GetCoopSessionMode() == 2) {
            pigeons::NetFeathersEvent ev{plumage, count, speedScale, pos};
            SendCoopPacket(1 /* CH_STATE */, pigeons::EncodeFeathersEvent(ev));
        }
    };
    return wb;
}

pigeons::WorldBridge& GetGameWorldBridge() {
    static pigeons::WorldBridge bridge = MakeGameWorldBridge();
    return bridge;
}

void __cdecl OnCoopModPacket(uint8_t /*fromPeerId*/, uint32_t modTag, const void* data, uint32_t len) {
    if (modTag != pigeons::kModTagPigeons || !data || len == 0) return;
    const auto* bytes = static_cast<const uint8_t*>(data);
    auto msgType = static_cast<pigeons::PigeonNetMsg>(bytes[0]);
    uint32_t nowMs = pigeons::sa::TimeMs();

    int mode = GetCoopSessionMode();
    if (mode == 1) {
        // Connected client receiving authoritative host flock updates/events.
        if (msgType == pigeons::PigeonNetMsg::Snapshot) {
            pigeons::FlockSnapshot snap;
            if (pigeons::DecodeSnapshot(bytes, len, snap)) {
                g_mirror.ApplySnapshot(snap, nowMs);
            }
        } else if (msgType == pigeons::PigeonNetMsg::SoundEvent) {
            pigeons::NetSoundEvent ev;
            if (pigeons::DecodeSoundEvent(bytes, len, ev)) {
                if (g_sim.GetConfig().enableSound) {
                    pigeons::PlayPigeonSound(ev.sound, ev.pos, ev.gain, ev.is2D);
                }
            }
        } else if (msgType == pigeons::PigeonNetMsg::FeathersEvent) {
            pigeons::NetFeathersEvent ev;
            if (pigeons::DecodeFeathersEvent(bytes, len, ev)) {
                g_mirror.AddFeathers(ev);
            }
        }
    } else if (mode == 2 && msgType == pigeons::PigeonNetMsg::ClientAction) {
        // Host applying remote partner's feed/command/provoke/hit action to the shared flock.
        pigeons::NetClientAction act;
        if (pigeons::DecodeClientAction(bytes, len, act)) {
            g_sim.ApplyRemoteAction(static_cast<uint8_t>(act.kind), act.targetPigeonId,
                                    act.pos, act.dir, nowMs, GetGameWorldBridge());
        }
    }
}

int FindAimedNpcHandle(pigeons::sa::CPed* me, bool aiming, const pigeons::sa::CVector& camSrc,
                       const pigeons::sa::CVector& camFwd, float maxRange) {
    using namespace pigeons::sa;
    if (!me || !aiming) return -1;

    auto validate = [&](CPed* cand) -> int {
        if (!cand || cand == me || !IsPedValid(cand) || !cand->IsAlive() || cand->IsPlayerOrNetwork()) return -1;
        if (cand->AreaCode() != me->AreaCode()) return -1;
        if ((cand->GetPosition() - me->GetPosition()).Length() > maxRange) return -1;
        return GetPedRef(cand);
    };

    if (CEntity* locked = me->TargetedObject(); locked && locked->IsPed()) {
        int h = validate(static_cast<CPed*>(locked));
        if (h >= 0) return h;
    }
    if (CPed* mousePed = me->MouseTargetPed()) {
        int h = validate(mousePed);
        if (h >= 0) return h;
    }

    // Fallback: closest living NPC near the player's camera aim ray.
    CPoolHeader* pool = PedPool();
    if (!pool || !pool->objects || !pool->byteMap) return -1;
    int bestHandle = -1;
    float bestDot = 0.975f;
    CVector fwd = camFwd.Normalized();
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* ped = reinterpret_cast<CPed*>(pool->objects + static_cast<size_t>(i) * addr::PedPoolElemSize);
        if (ped == me || !ped->IsAlive() || ped->IsPlayerOrNetwork() || ped->AreaCode() != me->AreaCode()) continue;
        CVector toPed = (ped->GetPosition() + CVector{0.0f, 0.0f, 0.4f}) - camSrc;
        float dist = toPed.Length();
        if (dist < 1.0f || dist > maxRange) continue;
        float d = toPed.Dot(fwd) / dist;
        if (d > bestDot) {
            bestDot = d;
            bestHandle = GetPedRef(ped);
        }
    }
    return bestHandle;
}

bool IsWindowFocused() {
    HWND gw = static_cast<HWND>(pigeons::sa::GameWindow());
    if (gw) return GetForegroundWindow() == gw;
    return pigeons::sa::IsForeground();
}

void TickPigeons() {
    using namespace pigeons::sa;

    const pigeons::Config& cfg = g_sim.GetConfig();
    if (!cfg.enabled) {
        pigeons::UpdatePigeonAudioListener({}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, true, 0.0f);
        return;
    }

    if (cfg.enableSound) {
        pigeons::InitPigeonAudio();
    }

    if (GameState() != GAME_STATE_IDLE || IsPaused() || MenuActive() || cam::WideScreenOn()) {
        pigeons::UpdatePigeonAudioListener(cam::Source(), cam::Front(), cam::Up(), true, 0.0f);
        g_prevFeedDown = false;
        g_prevCommandDown = false;
        g_prevProvokeDown = false;
        g_lastTickMs = TimeMs();
        return;
    }

    bool focused = IsWindowFocused();
    bool audioMuted = !cfg.enableSound || !focused;
    pigeons::UpdatePigeonAudioListener(cam::Source(), cam::Front(), cam::Up(), audioMuted,
                                       static_cast<float>(cfg.soundVolume) / 100.0f);

    uint32_t nowMs = TimeMs();
    float dt = (g_lastTickMs > 0 && nowMs >= g_lastTickMs)
                   ? std::clamp(static_cast<float>(nowMs - g_lastTickMs) / 1000.0f, 0.001f, 0.08f)
                   : 0.016f;
    g_lastTickMs = nowMs;

    CPed* me = FindPlayerPed(0);
    CPlayerInfo* pinfo = PlayerInfo(0);
    CPad* pad = GetPad(0);
    if (!me || !IsPedValid(me) || !pinfo) return;

    pigeons::FrameInput in;
    in.nowMs = nowMs;
    in.dt = dt;
    in.playerValid = true;
    in.playerAlive = me->IsAlive() && pinfo->playerState == 0;
    in.playerInVehicle = me->InVehicle();
    in.playerArea = me->AreaCode();
    in.playerPos = me->GetPosition();
    in.playerHeading = me->GetHeading();
    in.playerVel = me->MoveSpeed();
    in.playerHealth = me->Health();
    in.playerMaxHealth = std::max(100.0f, me->MaxHealth());
    in.camSource = cam::Source();
    in.camFront = cam::Front().Normalized();
    in.activeWeapon = me->ActiveWeapon().type;

    bool controlsOk = pad && pad->DisablePlayerControls == 0;
    in.aiming = controlsOk && (pad->NewState.RightShoulder1 > 0);
    in.firing = controlsOk && (pad->NewState.ButtonCircle > 0);

    bool fg = focused && controlsOk;
    bool feedDown = fg && ((GetAsyncKeyState(cfg.feedKey) & 0x8000) != 0);
    bool cmdDown = fg && ((GetAsyncKeyState(cfg.commandKey) & 0x8000) != 0);
    bool provDown = fg && ((GetAsyncKeyState(cfg.provokeKey) & 0x8000) != 0);

    in.feedPressed = feedDown && !g_prevFeedDown;
    in.commandPressed = cmdDown && !g_prevCommandDown;
    in.provokePressed = provDown && !g_prevProvokeDown;
    g_prevFeedDown = feedDown;
    g_prevCommandDown = cmdDown;
    g_prevProvokeDown = provDown;

    in.aimedPedHandle = FindAimedNpcHandle(me, in.aiming, in.camSource, in.camFront, cfg.allyRange);

    // Collect nearby living non-player NPCs (never includes CJ or co-op remote players).
    if (CPoolHeader* pool = PedPool(); pool && pool->objects && pool->byteMap && in.playerArea == 0) {
        float scanR = std::max(cfg.allyRange * 1.3f, 44.0f);
        float scanRSq = scanR * scanR;
        in.nearbyPeds.reserve(24);
        for (int i = 0; i < pool->size; ++i) {
            if (pool->byteMap[i] < 0) continue;
            auto* ped = reinterpret_cast<CPed*>(pool->objects + static_cast<size_t>(i) * addr::PedPoolElemSize);
            if (ped == me || !ped->IsAlive() || ped->IsPlayerOrNetwork() || ped->AreaCode() != 0) continue;
            CVector pos = ped->GetPosition();
            if ((pos - in.playerPos).LengthSq() > scanRSq) continue;

            pigeons::NearbyPed np;
            np.handle = GetPedRef(ped);
            if (np.handle < 0) continue;
            np.pos = pos;
            np.health = ped->Health();
            np.pedType = ped->PedType();
            np.isCop = (np.pedType == PED_TYPE_COP);
            np.targetingPlayer = (ped->TargetedObject() == static_cast<CEntity*>(me));
            in.nearbyPeds.push_back(np);
        }
    }

    int sessionMode = GetCoopSessionMode();
    pigeons::WorldBridge& bridge = GetGameWorldBridge();

    if (sessionMode == 1 && in.playerArea == 0 && g_mirror.IsActiveFor(in.playerPos, nowMs)) {
        // Connected client near host: render interpolated shared host flock and forward player actions to host!
        g_renderMirror = true;
        g_mirror.Tick(dt, nowMs, cfg, in.playerPos, bridge.findGroundZ);

        if (in.playerAlive) {
            CVector fwd{-std::sin(in.playerHeading), std::cos(in.playerHeading), 0.0f};
            if (in.feedPressed && !in.playerInVehicle) {
                CVector dropPos = in.playerPos + fwd * 2.1f;
                pigeons::NetClientAction act{pigeons::RemoteActionKind::Feed, 0, dropPos, fwd};
                SendCoopPacket(0 /* CH_RELIABLE */, pigeons::EncodeClientAction(act));
                if (cfg.enableSound) pigeons::PlayPigeonSound(pigeons::PigeonSound::FeedToss, dropPos, 0.85f, true);
                g_mirror.ShowToast("CRUMBS TOSSED - PIGEONS FLOCKING!", 0xEED484, nowMs);
            }
            if (in.commandPressed) {
                pigeons::NetClientAction act{pigeons::RemoteActionKind::Command, 0, in.playerPos, fwd};
                SendCoopPacket(0 /* CH_RELIABLE */, pigeons::EncodeClientAction(act));
                if (cfg.enableSound) pigeons::PlayPigeonSound(pigeons::PigeonSound::Whistle, in.playerPos, 0.85f, true);
                g_mirror.ShowToast("WHISTLED TO SHARED FLOCK!", 0x8BE0A4, nowMs);
            }
            if (in.provokePressed) {
                pigeons::NetClientAction act{pigeons::RemoteActionKind::Provoke, 0, in.playerPos, fwd};
                SendCoopPacket(0 /* CH_RELIABLE */, pigeons::EncodeClientAction(act));
                g_mirror.ShowToast("PIGEON SWARM PROVOKED!", 0xF06860, nowMs);
            }

            // Shooting or melee swatting synced host pigeons.
            bool fireTrig = in.firing && (!g_prevMirrorFiring || (nowMs - g_lastMirrorShotMs >= 110));
            g_prevMirrorFiring = in.firing;
            if (fireTrig && !in.playerInVehicle) {
                g_lastMirrorShotMs = nowMs;
                uint32_t hitId = 0;
                if (in.activeWeapon >= 22 && in.activeWeapon <= 38) {
                    hitId = g_mirror.FindHitPigeon(in.camSource, in.camFront, 65.0f);
                    pigeons::NetClientAction st{pigeons::RemoteActionKind::StartleNear, 0, in.playerPos, in.camFront};
                    SendCoopPacket(1, pigeons::EncodeClientAction(st));
                } else if (in.activeWeapon >= 0 && in.activeWeapon <= 15) {
                    CVector strikePos = in.playerPos + fwd * 1.4f + CVector{0.0f, 0.0f, 0.4f};
                    hitId = g_mirror.FindMeleePigeon(strikePos, 2.3f);
                }
                if (hitId != 0) {
                    pigeons::NetClientAction act{pigeons::RemoteActionKind::HitPigeon, hitId, in.playerPos, in.camFront};
                    SendCoopPacket(0 /* CH_RELIABLE */, pigeons::EncodeClientAction(act));
                }
            }
        } else {
            g_prevMirrorFiring = false;
        }
        return;
    }

    // Single-player, Host, or Connected Client far from host (> 115m): run local simulation.
    g_renderMirror = false;
    if (sessionMode != 1) {
        g_mirror.Reset();
    }
    g_sim.Tick(in, bridge);

    // Host broadcasts compact flock snapshots at ~15 Hz so connected partners see the exact same pigeons!
    if (sessionMode == 2 && in.playerArea == 0 && (nowMs - g_lastSnapshotSentMs >= 66)) {
        g_lastSnapshotSentMs = nowMs;
        SendCoopPacket(1 /* CH_STATE */, pigeons::EncodeSnapshot(g_sim, in.playerPos));
    }
}

void RenderPigeonsFrame() {
    const pigeons::Config& cfg = g_sim.GetConfig();
    if (!cfg.enabled) return;
    if (g_renderMirror) {
        pigeons::RenderFlock3D(g_mirror.Pigeons(), g_mirror.Crumbs(), g_mirror.Feathers(), g_mirror.Droppings());
        pigeons::RenderHud(g_mirror.BuildHudModel(cfg, pigeons::sa::TimeMs(), false));
    } else {
        pigeons::RenderFlock3D(g_sim);
        pigeons::RenderHud(g_sim.BuildHudModel(pigeons::sa::TimeMs()));
    }
}

void __cdecl HookGameProcess() {
    if (g_origGameProcess) g_origGameProcess();
    TickPigeons();
}

void __cdecl HookDebugDisplayText() {
    if (g_origDebugDisplayText) g_origDebugDisplayText();
    RenderPigeonsFrame();
}

void WriteLog(const char* status, const pigeons::Config& cfg, bool hookTick, bool hookRender) {
    char logPath[MAX_PATH] = {};
    if (!GetTempPathA(MAX_PATH, logPath)) return;
    lstrcatA(logPath, "Pigeons.log");
    FILE* f = std::fopen(logPath, "w");
    if (!f) return;
    std::fprintf(f,
                 "Pigeons.asi status: %s\n"
                 "Enabled: %s\n"
                 "Flock: MaxPigeons=%d MaxAllies=%d\n"
                 "Keys: Feed=%s Command=%s Provoke=%s\n"
                 "Hooks: GameProcess=%s Render=%s\n",
                 status,
                 cfg.enabled ? "YES" : "NO",
                 cfg.maxPigeons,
                 cfg.maxAllies,
                 pigeons::KeyLabel(cfg.feedKey).c_str(),
                 pigeons::KeyLabel(cfg.commandKey).c_str(),
                 pigeons::KeyLabel(cfg.provokeKey).c_str(),
                 hookTick ? "OK" : "FAILED",
                 hookRender ? "OK" : "FAILED");
    std::fclose(f);
}

void InstallStandalonePlugin(HMODULE self) {
    pigeons::Config cfg = pigeons::LoadConfigNearModule(self);
    if (!IsSupportedExecutable()) {
        WriteLog("UNSUPPORTED_EXECUTABLE", cfg, false, false);
        return;
    }

    g_sim.Init(cfg);
    if (!cfg.enabled) {
        WriteLog("DISABLED_IN_INI", cfg, false, false);
        return;
    }

    // Chain cleanly at the same Idle call sites used by SA:COOP and PedRobbery.
    bool okTick = RedirectCall(0x53E981, reinterpret_cast<const void*>(&HookGameProcess), &g_origGameProcess);
    bool okRender = RedirectCall(0x53EBE4, reinterpret_cast<const void*>(&HookDebugDisplayText), &g_origDebugDisplayText);
    WriteLog((okTick && okRender) ? "LOADED" : "PARTIAL_HOOK_FAILURE", cfg, okTick, okRender);
}

}  // namespace

extern "C" {

__declspec(dllexport) uint32_t __cdecl HotReloadGetApiVersion() {
    return hotreload::kApiVersion;
}

__declspec(dllexport) bool __cdecl HotReloadInit(const hotreload::HotReloadContext* ctx) {
    if (!ctx || ctx->apiVersion != hotreload::kApiVersion) return false;
    pigeons::Config cfg = pigeons::LoadConfigFromDir(ctx->configDir);
    g_sim.Init(cfg);
    g_lastTickMs = 0;
    g_prevFeedDown = false;
    g_prevCommandDown = false;
    g_prevProvokeDown = false;
    if (ctx->logFn) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "Init gen=%u enabled=%d max=%d keys=%s/%s/%s",
                      ctx->generation, cfg.enabled ? 1 : 0, cfg.maxPigeons,
                      pigeons::KeyLabel(cfg.feedKey).c_str(),
                      pigeons::KeyLabel(cfg.commandKey).c_str(),
                      pigeons::KeyLabel(cfg.provokeKey).c_str());
        ctx->logFn("Pigeons", msg);
    }
    return true;
}

__declspec(dllexport) void __cdecl HotReloadOnConfigChanged(const hotreload::HotReloadContext* ctx) {
    if (!ctx) return;
    pigeons::Config cfg = pigeons::LoadConfigFromDir(ctx->configDir);
    g_sim.ReloadConfig(cfg);
    if (ctx->logFn) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "Config reloaded enabled=%d max=%d keys=%s/%s/%s",
                      cfg.enabled ? 1 : 0, cfg.maxPigeons,
                      pigeons::KeyLabel(cfg.feedKey).c_str(),
                      pigeons::KeyLabel(cfg.commandKey).c_str(),
                      pigeons::KeyLabel(cfg.provokeKey).c_str());
        ctx->logFn("Pigeons", msg);
    }
}

__declspec(dllexport) void __cdecl HotReloadTick() {
    TickPigeons();
}

__declspec(dllexport) void __cdecl HotReloadRenderHud() {
    RenderPigeonsFrame();
}

__declspec(dllexport) void __cdecl HotReloadShutdown() {
    UnregisterCoopInterop();
    pigeons::ShutdownPigeonAudio();
    g_mirror.Reset();
    g_renderMirror = false;
    g_sim.Reset();
}

}  // extern "C"

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        if (hotreload::IsBeingLoadedByHost() || hotreload::IsDeferredToHost(self)) {
            return TRUE;
        }
        InstallStandalonePlugin(self);
    }
    return TRUE;
}
