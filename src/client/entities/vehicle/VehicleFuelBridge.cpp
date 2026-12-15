#include "shared/api/VehicleFuelApi.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>

#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"

namespace coop {
namespace {

using namespace game;
using namespace fuel;
using script::Cmd;

// Pump model IDs from the original Gasoline Mod:
// Static building: 3465; Dynamic objects: 1686, 1676, 3465, 1244.
bool IsPumpObjectModel(uint16_t model) {
    return model == 1686 || model == 1676 || model == 3465 || model == 1244;
}

bool IsBigVehicleModel(uint16_t model, int subclass) {
    if (subclass == VEHICLE_TYPE_MTRUCK) return true;
    // Buses, coaches, fire trucks, big rigs, combine harvester, dumper, etc.
    switch (model) {
        case 403: case 406: case 407: case 408: case 431: case 432: case 433: case 437:
        case 443: case 444: case 455: case 486: case 514: case 515: case 524: case 532:
        case 544: case 556: case 557: case 573: case 578:
            return true;
        default:
            return false;
    }
}

struct VehicleFuelBridge final : Module {
    uint32_t world = 1;
    void(__cdecl* radarCb)() = nullptr;

    VehicleFuelBridge() { core::RegisterModule(this); }
    const char* Name() const override { return "VehicleFuelBridge"; }
    void Bump() { ++world; }
    void OnGameStarted() override { Bump(); }
    void OnGameShutdown() override { Bump(); }
    void OnSessionStart() override { Bump(); }
    void OnSessionEnd() override { Bump(); }
    void OnPeerLeave(uint8_t) override { Bump(); }
    void OnPeerResync(uint8_t) override { Bump(); }
} g_fuel;

uint8_t LocalId() { return Net().Online() ? Net().MyId() : 0; }

bool Ready() {
    if (core::IsRestarting() || !core::IsPlayerReady() || Net().GetState() == Session::State::Connecting) return false;
    auto* vpool = VehiclePool();
    auto* ppool = PedPool();
    return vpool && vpool->objects && vpool->byteMap && vpool->size > 0 &&
           ppool && ppool->objects && ppool->byteMap && ppool->size > 0 &&
           IsPedValid(FindPlayerPed(0));
}

bool PedAlive(CPed* p) {
    return p && p->Health() > 0.0f && p->PedState() != 54 && p->PedState() != 55;
}

CVehicle* CheckedVehicle(int32_t handle) {
    if (handle < 0 || !Ready()) return nullptr;
    auto* pool = VehiclePool();
    if ((handle >> 8) >= pool->size || (handle & 0x80)) return nullptr;
    CVehicle* v = GetVehicle(handle);
    return IsVehicleValid(v) && v->IsVehicle() ? v : nullptr;
}

bool IsElectricEngine(CVehicle* v) {
    void* handling = Field<void*>(v, 0x384);  // CVehicle::m_pHandlingData
    if (!handling) return false;
    // tHandlingData + 0x2C (cTransmission) + 0x49 (m_nEngineType) == 'E' (69)
    return Field<uint8_t>(handling, 0x75) == 'E';
}

bool FillVehicleInfo(CVehicle* v, Vehicle* out) {
    if (!v || !out || !IsVehicleValid(v) || !v->IsVehicle()) return false;
    *out = {};
    int32_t handle = GetVehicleRef(v);
    if (handle < 0) return false;

    out->handle = handle;
    out->model = v->ModelIndex();
    out->subclass = v->VehicleSubClass();
    out->valid = 1;
    out->wrecked = (v->Status() == 5 || v->Health() <= 250.0f) ? 1 : 0;
    out->isBig = IsBigVehicleModel(out->model, out->subclass) ? 1 : 0;
    out->isElectric = IsElectricEngine(v) ? 1 : 0;

    uint8_t flagsByte = static_cast<uint8_t>(v->VehicleFlagsLo() & 0xFFu);
    out->isGarageSpawn = (flagsByte == 0 || flagsByte == 32) ? 1 : 0;
    out->engineOn = v->EngineOn() ? 1 : 0;

    CVector vel = v->MoveSpeed();
    // GTA MoveSpeed is in units per 1/50 s -> * 50 gives m/s (matches opcode 02E3 GET_CAR_SPEED).
    float speed = vel.Length() * 50.0f;
    out->speed = speed;
    out->stopped = (speed < 0.08f) ? 1 : 0;
    out->gasPedal = v->GasPedal();
    out->brakePedal = v->BrakePedal();
    out->health = v->Health();
    out->rotorSpeed = (out->subclass == VEHICLE_TYPE_HELI) ? Field<float>(v, 0x84C) : 0.0f;

    CVector p = v->GetPosition();
    out->pos = {p.x, p.y, p.z};

    CPlayerPed* me = FindPlayerPed(0);
    if (me && me->InVehicle() && me->Vehicle() == v) {
        if (v->Driver() == me) {
            out->isDriver = 1;
        } else {
            out->isPassenger = 1;
        }
    }

    if (Net().Online()) {
        if (NetVehicle* nv = Vehicles::Instance().Find(v)) {
            out->netId = nv->netId;
            out->owner = nv->owner;
            out->isMirror = Vehicles::Instance().IsMirror(*nv) ? 1 : 0;
        } else {
            out->owner = LocalId();
            out->isMirror = 0;
        }
    } else {
        out->owner = 0;
        out->isMirror = 0;
    }
    return true;
}

void __cdecl ReadFrame(Frame* f) {
    if (!f) return;
    *f = {};
    f->world = g_fuel.world;
    f->now = static_cast<uint32_t>(NowMs());
    f->local = LocalId();
    f->online = Net().Online() ? 1 : 0;
    f->isHost = Net().IsHost() ? 1 : 0;
    f->restarting = core::IsRestarting() ? 1 : 0;
    f->screenW = ScreenWidth();
    f->screenH = ScreenHeight();
    f->menuActive = MenuActive() ? 1 : 0;
    f->paused = (Ref<uint8_t>(addr::UserPause) || Ref<uint8_t>(addr::CodePause)) ? 1 : 0;
    f->foreground = IsForeground() ? 1 : 0;
    f->hudVisible = (Ref<uint8_t>(0xBA6769) != 0 && !cam::WideScreenOn() && !f->menuActive) ? 1 : 0;
    f->partnerCheats = (!f->online || f->isHost || Net().PartnerCheats()) ? 1 : 0;

    if (!Ready()) return;
    f->ready = 1;
    f->gameTime = TimeMs();
    f->saving = (core::SavingSnapshot() || MenuActive()) ? 1 : 0;
    f->prologue = core::InPrologue() ? 1 : 0;
    f->mission = (core::IsOnMission() || RunningMission() || HostMissionRecent(0) || HostReplicating() ||
                  SideLeading() || SideLeader() != 0xFF)
                     ? 1
                     : 0;
    f->scene = (cam::WideScreenOn() || Ref<uint8_t>(0xB5F851) || HostCutsceneHere() || SceneWatched() ||
                f->paused)
                   ? 1
                   : 0;

    CPlayerPed* me = FindPlayerPed(0);
    CPlayerInfo* info = PlayerInfo(0);
    if (info) f->playerMoney = info->money;
    if (me) {
        f->playerAlive = PedAlive(me) ? 1 : 0;
        f->playerArea = TrueArea(me);
        f->playerOnFoot = (!me->InVehicle() && (!info || !info->remoteVehicle)) ? 1 : 0;
        f->playerStopped = (me->MoveSpeed().Length() * 50.0f < 0.15f) ? 1 : 0;
        CPad* pad = GetPad(0);
        f->playerControllable = (pad && pad->DisablePlayerControls == 0) ? 1 : 0;
        CVector p = me->GetPosition();
        f->playerPos = {p.x, p.y, p.z};
    }
}

int __cdecl ReadPlayerVehicle(Vehicle* out) {
    if (!Ready() || !out) return 0;
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || !me->InVehicle()) return 0;
    CVehicle* v = me->Vehicle();
    return FillVehicleInfo(v, out) ? 1 : 0;
}

int __cdecl ResolveByHandle(int32_t handle, Vehicle* out) {
    if (!out) return 0;
    CVehicle* v = CheckedVehicle(handle);
    return FillVehicleInfo(v, out) ? 1 : 0;
}

int __cdecl ResolveByNetId(uint16_t netId, Vehicle* out) {
    if (!Ready() || !out || netId == 0 || !Net().Online()) return 0;
    NetVehicle* nv = Vehicles::Instance().Find(netId);
    if (!nv || !Vehicles::Alive(*nv)) return 0;
    return FillVehicleInfo(nv->veh, out) ? 1 : 0;
}

int __cdecl FindNearestVehicle(Position pos, float radius, Vehicle* out) {
    if (!Ready() || !out || radius <= 0.0f) return 0;
    CPoolHeader* pool = VehiclePool();
    CVector origin{pos.x, pos.y, pos.z};
    float bestDistSq = radius * radius;
    CVehicle* best = nullptr;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = reinterpret_cast<CVehicle*>(pool->objects + static_cast<size_t>(i) * kVehiclePoolElemSize);
        if (!v->IsVehicle() || v->Status() == 5 || v->Health() <= 250.0f) continue;
        CVector d = v->GetPosition() - origin;
        float dSq = d.x * d.x + d.y * d.y + d.z * d.z;
        if (dSq < bestDistSq) {
            bestDistSq = dSq;
            best = v;
        }
    }
    return best && FillVehicleInfo(best, out) ? 1 : 0;
}

int __cdecl FindNearPump(Position pos, float radius, Position* outPump) {
    if (!Ready() || radius <= 0.0f) return 0;
    CVector origin{pos.x, pos.y, pos.z};
    float bestDistSq = radius * radius;
    bool found = false;
    Position bestPos{};

    // 1. Scan buildings (3465), dynamic objects (1686/1676/3465/1244), and untouched map dummies
    // via CWorld::FindObjectsInRange (0x564A20). Untouched IPL pumps start as CDummy until disturbed.
    CEntity* ents[256] = {};
    int16_t count = 0;
    float queryRadius = std::min(radius + 3.0f, 25.0f);
    Call<0x564A20>(&origin, queryRadius, false, &count, static_cast<int16_t>(256), ents,
                   true /* buildings */, false, false, true /* objects */, true /* dummies */);
    for (int i = 0; i < count; ++i) {
        CEntity* e = ents[i];
        if (!e) continue;
        uint8_t type = e->Type();
        uint16_t model = e->ModelIndex();
        if (type == ENTITY_TYPE_BUILDING) {
            if (model != 3465) continue;
        } else if (type == ENTITY_TYPE_OBJECT) {
            if (!IsPumpObjectModel(model)) continue;
            if (!e->IsVisible() || !(e->Flags() & 1u)) continue;
            auto* o = static_cast<CObject*>(e);
            if (IsObjectValid(o)) {
                int oh = GetObjectRef(o);
                if (oh >= 0 && Cmd(0x0366).I(oh).Run()) continue;  // HAS_OBJECT_BEEN_DAMAGED
            }
        } else if (type == ENTITY_TYPE_DUMMY) {
            if (!IsPumpObjectModel(model) || !e->IsVisible()) continue;
        } else {
            continue;
        }
        CVector p = e->GetPosition();
        CVector d = p - origin;
        float dSq = d.x * d.x + d.y * d.y + d.z * d.z;
        if (dSq <= bestDistSq) {
            bestDistSq = dSq;
            bestPos = {p.x, p.y, p.z};
            found = true;
        }
    }

    // 2. Fallback scan of ObjectPool in case sector query saturated 256 entities.
    CPoolHeader* opool = ObjectPool();
    if (opool && opool->objects && opool->byteMap) {
        for (int i = 0; i < opool->size; ++i) {
            if (opool->byteMap[i] < 0) continue;
            auto* o = reinterpret_cast<CObject*>(opool->objects + static_cast<size_t>(i) * kObjectPoolElemSize);
            if (!o->IsObject() || !IsPumpObjectModel(o->ModelIndex())) continue;
            if (!o->IsVisible() || !(o->Flags() & 1u)) continue;
            CVector p = o->GetPosition();
            CVector d = p - origin;
            float dSq = d.x * d.x + d.y * d.y + d.z * d.z;
            if (dSq > bestDistSq) continue;
            int oh = GetObjectRef(o);
            if (oh >= 0 && Cmd(0x0366).I(oh).Run()) continue;  // HAS_OBJECT_BEEN_DAMAGED
            bestDistSq = dSq;
            bestPos = {p.x, p.y, p.z};
            found = true;
        }
    }

    if (found && outPump) *outPump = bestPos;
    return found ? 1 : 0;
}

int __cdecl SetVehicleEngine(uint32_t worldGen, int32_t handle, uint8_t on, float rotorCap) {
    if (!Ready() || worldGen != g_fuel.world) return 0;
    CVehicle* v = CheckedVehicle(handle);
    if (!v) return 0;
    // Enforce strict owner authority in multiplayer: never fight ApplyMirror on a remote vehicle.
    if (Net().Online()) {
        if (NetVehicle* nv = Vehicles::Instance().Find(v); nv && Vehicles::Instance().IsMirror(*nv)) {
            return 0;
        }
    }
    if (on) {
        v->SetEngineOn(true);
    } else {
        v->SetEngineOn(false);
        if (v->VehicleSubClass() == VEHICLE_TYPE_HELI && rotorCap > 0.0f) {
            float& rotor = Field<float>(v, 0x84C);
            if (rotor > rotorCap) rotor = rotorCap;
        }
    }
    return 1;
}

int __cdecl ChargePlayerMoney(uint32_t worldGen, int32_t delta) {
    if (!Ready() || worldGen != g_fuel.world) return 0;
    CPlayerInfo* info = PlayerInfo(0);
    if (!info) return 0;
    int64_t next = static_cast<int64_t>(info->money) + static_cast<int64_t>(delta);
    if (next < 0) return 0;
    if (next > 999999999LL) next = 999999999LL;
    info->money = static_cast<int32_t>(next);
    return 1;
}

int __cdecl ProjectWorldToScreen(Position worldPos, float* sx, float* sy, float* depth) {
    if (!Ready() || !sx || !sy || !depth) return 0;
    return WorldToScreen({worldPos.x, worldPos.y, worldPos.z}, *sx, *sy, *depth) ? 1 : 0;
}

void __cdecl SetRadarCallback(void(__cdecl* cb)()) {
    g_fuel.radarCb = cb;
}

constexpr uintptr_t kBlipSprites = 0xBAA250;  // CRadar::RadarBlipSprites[64]
constexpr uintptr_t kLegendCount = 0xBA8478;  // CRadar::MapLegendCounter
constexpr uintptr_t kFontStatics = 0xC71A60;
constexpr size_t kFontStaticsSize = 0x70;
constexpr uint16_t kTempBlipSlot = 41;        // RADAR_SPRITE_WAYPOINT (restored immediately after call)

std::map<uint32_t, void*> g_pumpIcons;

struct HoveredMapBlip {
    bool active = false;
    float px = 0.0f;
    float py = 0.0f;
    uint8_t a = 255;
    uint8_t kind = BLIP_GROUND;
    void* icon = nullptr;
} g_hoveredBlip;

bool ReadMapCursorPixels(float sw, float sh, float& mx, float& my) {
    HWND hwnd = static_cast<HWND>(GameWindow());
    if (!hwnd) return false;
    POINT pt{};
    if (!GetCursorPos(&pt) || !ScreenToClient(hwnd, &pt)) return false;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return false;
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) return false;
    mx = static_cast<float>(pt.x) * (sw / static_cast<float>(cw));
    my = static_cast<float>(pt.y) * (sh / static_cast<float>(ch));
    return true;
}

void DrawHoveredMapBlip() {
    if (!g_hoveredBlip.active || !g_hoveredBlip.icon) return;
    float sw = static_cast<float>(ScreenWidth());
    float sh = static_cast<float>(ScreenHeight());
    if (sw < 320.0f || sh < 240.0f) return;

    // 1. Pop-up hovered gas pump icon (~1.38x native map sprite size).
    float half = std::clamp((sh / 448.0f) * 11.2f, 10.0f, 32.0f);
    struct Rect { float left, bottom, right, top; };
    struct Sprite2d { void* texture; };
    Sprite2d sp{g_hoveredBlip.icon};
    Rect iconRect{g_hoveredBlip.px - half, g_hoveredBlip.py + half,
                  g_hoveredBlip.px + half, g_hoveredBlip.py - half};
    CRGBA white{255, 255, 255, g_hoveredBlip.a};
    CallMethod<0x728350>(&sp, &iconRect, &white);  // CSprite2d::Draw

    // 2. Crisp GTA SA-style hover label above the icon (preserving CFont statics).
    const char* label = "GAS STATION";
    if (g_hoveredBlip.kind == BLIP_BOAT) label = "BOAT FUEL";
    else if (g_hoveredBlip.kind == BLIP_AIR) label = "AIRPORT FUEL";

    uint8_t savedFont[kFontStaticsSize];
    std::memcpy(savedFont, reinterpret_cast<void*>(kFontStatics), sizeof(savedFont));

    float uiScale = std::clamp(sh / 1080.0f, 0.58f, 2.2f);
    float fontH = 16.0f * uiScale;
    float sy = fontH / 16.0f;
    std::string buf(label);
    auto setupFont = [&](CRGBA col, short outline) {
        Call<0x719490>(static_cast<short>(2));           // CFont::SetFontStyle (FONT_MENU)
        Call<0x719380>(sy * 0.54f, sy);                  // CFont::SetScale
        Call<0x719430>(col);                             // CFont::SetColor
        Call<0x719510>(CRGBA{0, 0, 0, 220});             // CFont::SetDropColor
        Call<0x719570>(static_cast<short>(0));           // CFont::SetDropShadowPosition
        Call<0x719590>(outline);                         // CFont::SetOutlinePosition
        Call<0x7195B0>(true);                            // CFont::SetProportional
        Call<0x7195C0>(false, false);                    // CFont::SetBackground
        Call<0x719610>(static_cast<uint8_t>(1));         // ALIGN_LEFT
        Call<0x7194D0>(100000.0f);                       // SetWrapx
        Call<0x719420>(0.0f);                            // SetSlant
        Call<0x719500>(255.0f);                          // SetAlphaFade
    };
    setupFont(CRGBA{255, 255, 255, 255}, 0);
    float tw = Call<0x71A0E0, float>(buf.data(), true, false);  // CFont::GetStringWidth

    float padX = 8.0f * uiScale;
    float boxW = tw + padX * 2.0f;
    float boxH = 22.0f * uiScale;
    float bx = std::clamp(g_hoveredBlip.px - boxW * 0.5f, 8.0f, sw - boxW - 8.0f);
    float by = std::max(8.0f, g_hoveredBlip.py - half - boxH - 5.0f * uiScale);

    Rect borderR{bx - 1.5f, by + boxH + 1.5f, bx + boxW + 1.5f, by - 1.5f};
    CRGBA borderC{0, 0, 0, 220};
    Call<0x727B60>(&borderR, &borderC);

    Rect bgR{bx, by + boxH, bx + boxW, by};
    CRGBA bgC{16, 18, 22, 215};
    Call<0x727B60>(&bgR, &bgC);

    setupFont(CRGBA{245, 240, 225, 255}, 1);
    Call<0x71A700>(bx + padX, by + (boxH - fontH) * 0.42f, buf.data());  // CFont::PrintString
    Call<0x71A210>();                                                     // CFont::DrawFonts

    std::memcpy(reinterpret_cast<void*>(kFontStatics), savedFont, sizeof(savedFont));
}

// Builds a crisp 32x32 GTA-SA-style gas pump radar icon (BGRA 8888 RwTexture*) in memory — no .txd required.
void* GetPumpRadarTexture(uint8_t r, uint8_t g, uint8_t b, uint8_t kind) {
    uint32_t key = (static_cast<uint32_t>(kind) << 24) | (static_cast<uint32_t>(r) << 16) |
                   (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
    if (auto it = g_pumpIcons.find(key); it != g_pumpIcons.end()) return it->second;
    if (g_pumpIcons.size() >= 16) {
        for (auto& [k, tex] : g_pumpIcons) {
            if (tex) Call<0x7F3820>(tex);  // RwTextureDestroy
        }
        g_pumpIcons.clear();
    }

    // 16x16 pixel art template upscaled 2x -> 32x32 with crisp black outline matching GTA SA map icons:
    // '.' transparent, 'K' black outline, 'F' fill color, 'W' white meter screen, 'H' highlight/ring.
    static constexpr const char* kPumpArt[16] = {
        "................",
        "..KKKKKKKKKK....",
        ".KFFFFFFFFFFK...",
        ".KFWWWWWWWWFK...",
        ".KFWWWWWWWWFK...",
        ".KFWWWWWWWWFKK..",
        ".KFFFFFFFFFFKFK.",
        ".KFFFFFFFFFFK.FK",
        ".KFFFFFFFFFFK.FK",
        ".KFFFFFFFFFFK.FK",
        ".KFFFFFFFFFFK.FK",
        ".KFFFFFFFFFFKFK.",
        ".KFFFFFFFFFFKK..",
        "KFFFFFFFFFFFFK..",
        "KKKKKKKKKKKKKK..",
        "................",
    };

    constexpr int W = 32, H = 32;
    void* raster = Call<0x7FB230, void*>(W, H, 32, 0x0504);  // RwRasterCreate (TEXTURE | FORMAT8888)
    if (!raster) return nullptr;
    auto* pixels = Call<0x7FB2D0, uint8_t*>(raster, static_cast<uint8_t>(0), 1);  // RwRasterLock(WRITE)
    if (!pixels) {
        Call<0x7FB020>(raster);  // RwRasterDestroy
        return nullptr;
    }
    int stride = Field<int32_t>(raster, 0x18);
    for (int y = 0; y < H; ++y) {
        const char* row = kPumpArt[y / 2];
        for (int x = 0; x < W; ++x) {
            char ch = row[x / 2];
            uint8_t* px = pixels + y * stride + x * 4;  // BGRA
            if (ch == 'K') {
                px[0] = 12; px[1] = 12; px[2] = 14; px[3] = 255;
            } else if (ch == 'F') {
                px[0] = b; px[1] = g; px[2] = r; px[3] = 255;
            } else if (ch == 'W') {
                px[0] = 245; px[1] = 245; px[2] = 245; px[3] = 255;
            } else {
                // Subtle bright border glow for low-fuel nearby beacon (BLIP_NEARBY).
                bool nearRing = false;
                if (kind == BLIP_NEARBY) {
                    float dx = (x + 0.5f) - 16.0f, dy = (y + 0.5f) - 16.0f;
                    float dist = std::sqrt(dx * dx + dy * dy);
                    nearRing = (dist >= 13.8f && dist <= 15.8f);
                }
                if (nearRing) {
                    px[0] = 40; px[1] = 225; px[2] = 255; px[3] = 245;
                } else {
                    px[0] = 0; px[1] = 0; px[2] = 0; px[3] = 0;
                }
            }
        }
    }
    Call<0x7FAEC0>(raster);  // RwRasterUnlock
    void* tex = Call<0x7F37C0, void*>(raster);  // RwTextureCreate
    if (!tex) {
        Call<0x7FB020>(raster);
        return nullptr;
    }
    // Linear filter, clamp addressing (no mipmaps).
    Field<uint32_t>(tex, 0x50) = 0x00001102u;
    g_pumpIcons[key] = tex;
    return tex;
}

void __cdecl DrawRadarBlip(float worldX, float worldY, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                           uint8_t shortRange, uint8_t kind) {
    CVector2D world{worldX, worldY};
    CVector2D radar{}, screen{};
    Call<0x583530>(&radar, &world);  // CRadar::TransformRealWorldPointToRadarSpace
    float dist = Call<0x5832F0, float>(&radar);  // CRadar::LimitRadarPoint
    bool drawingMap = Ref<uint8_t>(addr::MenuManager + 0x59) != 0;  // m_bDrawingMap
    if (shortRange && !drawingMap && dist > 1.0f) return;
    Call<0x583480>(&screen, &radar);  // CRadar::TransformRadarPointToScreenSpace

    // CRadar::DrawRadarSprite (0x585FF0) handles m_bDrawingMap 640x448 -> screen scaling,
    // pause-map viewport clipping, and Widescreen Fix radar sprite sizing automatically.
    void* icon = GetPumpRadarTexture(r, g, b, kind);
    if (!icon) return;

    if (drawingMap) {
        float sw = static_cast<float>(ScreenWidth());
        float sh = static_cast<float>(ScreenHeight());
        float px = screen.x * (sw / 640.0f);
        float py = screen.y * (sh / 448.0f);
        Call<0x583350>(&px, &py);  // CRadar::LimitToMap (verified at 0x58602E)
        float mx = 0.0f, my = 0.0f;
        float hoverR = std::clamp((sh / 448.0f) * 10.5f, 12.0f, 30.0f);
        if (ReadMapCursorPixels(sw, sh, mx, my) && std::hypot(mx - px, my - py) <= hoverR) {
            // Defer drawing the popped-up icon + label until after all regular blips so it sits on top.
            g_hoveredBlip = {true, px, py, a, kind, icon};
            return;
        }
    }

    uint16_t savedLegend = Ref<uint16_t>(kLegendCount);
    void*& sprite = Ref<void*>(kBlipSprites + kTempBlipSlot * 4);
    void* prev = sprite;
    sprite = icon;
    Call<0x585FF0>(kTempBlipSlot, screen.x, screen.y, a);
    sprite = prev;
    Ref<uint16_t>(kLegendCount) = savedLegend;
}

void __cdecl NoopReportState(int32_t, uint16_t, int32_t, uint8_t, uint8_t, uint8_t) {}
int __cdecl NoopTestOverride(uint8_t*, uint8_t*, int32_t*, int32_t*) { return 0; }

}  // namespace

void InvokeFuelRadarOverlay() {
    g_hoveredBlip = {};
    if (g_fuel.radarCb) g_fuel.radarCb();
    if (g_hoveredBlip.active) {
        DrawHoveredMapBlip();
        g_hoveredBlip = {};
    }
}

// Linked-in test modules can decorate the bridge before the first tick. Mods get a read-only view.
fuel::Api fuelBridge{
    sizeof(fuel::Api),
    fuel::Version,
    ReadFrame,
    ReadPlayerVehicle,
    ResolveByHandle,
    ResolveByNetId,
    FindNearestVehicle,
    FindNearPump,
    SetVehicleEngine,
    ChargePlayerMoney,
    ProjectWorldToScreen,
    SetRadarCallback,
    DrawRadarBlip,
    NoopReportState,
    NoopTestOverride,
};

}  // namespace coop

extern "C" __declspec(dllexport) const fuel::Api* __cdecl CoopGetVehicleFuelApiV1(uint32_t size, uint32_t version) {
    return size == sizeof(fuel::Api) && version == fuel::Version ? &coop::fuelBridge : nullptr;
}
