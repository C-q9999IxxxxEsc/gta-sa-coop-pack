#pragma once
// GTA San Andreas 1.0 US (14,383,616 bytes) engine views for RandomEvents.asi.
// Every address and offset here is already used and verified elsewhere in this repository; the source is noted beside
// each one (PR = modpack/mods/ped-robbery/game_sa.h, coop = src/client).
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstring>

namespace revents::sa {

struct CVector {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    CVector operator+(const CVector& o) const { return {x + o.x, y + o.y, z + o.z}; }
    CVector operator-(const CVector& o) const { return {x - o.x, y - o.y, z - o.z}; }
    CVector operator*(float s) const { return {x * s, y * s, z * s}; }
    float Length() const { return std::sqrt(x * x + y * y + z * z); }
    float Length2D() const { return std::sqrt(x * x + y * y); }
};
static_assert(sizeof(CVector) == 12);

struct CRect {
    float left = 0.0f, bottom = 0.0f, right = 0.0f, top = 0.0f;  // CRect: left, bottom, right, top
};
struct CRGBA {
    uint8_t r = 255, g = 255, b = 255, a = 255;
};

struct CMatrix {
    CVector right;
    uint32_t flags;
    CVector forward;
    uint32_t pad1;
    CVector up;
    uint32_t pad2;
    CVector pos;
    uint32_t pad3;
    void* attachMatrix;
    bool ownsAttachedMatrix;
    uint8_t pad4[3];
};
static_assert(sizeof(CMatrix) == 0x48);

template <typename T>
inline T& Ref(uintptr_t addr) { return *reinterpret_cast<T*>(addr); }
template <typename T>
inline T& Field(const void* base, int off) {
    return *reinterpret_cast<T*>(reinterpret_cast<uint8_t*>(const_cast<void*>(base)) + off);
}
template <uintptr_t A, typename R = void, typename... Args>
inline R Call(Args... args) { return reinterpret_cast<R(__cdecl*)(Args...)>(A)(args...); }
template <uintptr_t A, typename R = void, typename C, typename... Args>
inline R CallMethod(C* self, Args... args) { return reinterpret_cast<R(__thiscall*)(C*, Args...)>(A)(self, args...); }

struct CEntity {
    void* vtable;
    CMatrix*& Matrix() { return Field<CMatrix*>(this, 0x14); }        // PR
    CVector& PlacementPos() { return Field<CVector>(this, 0x04); }     // PR: CSimpleTransform
    int8_t& AreaCode() { return Field<int8_t>(this, 0x2F); }           // PR
    int16_t& ModelIndex() { return Field<int16_t>(this, 0x22); }       // coop Script.cpp (CEntity::m_nModelIndex)
    CVector GetPosition() {
        CMatrix* m = Matrix();
        return m ? m->pos : PlacementPos();
    }
};
struct CPhysical : CEntity {
    CVector& MoveSpeed() { return Field<CVector>(this, 0x44); }  // PR
};
struct CPed;
struct CVehicle : CPhysical {
    CPed*& Driver() { return Field<CPed*>(this, 0x460); }                 // PR
    CPed** Passengers() { return &Field<CPed*>(this, 0x464); }            // PR
    uint8_t& MaxPassengers() { return Field<uint8_t>(this, 0x488); }      // PR
    float& Health() { return Field<float>(this, 0x4C0); }                 // PR
    int32_t& VehicleSubClass() { return Field<int32_t>(this, 0x594); }   // PR: 0 automobile .. 9 bike, 10 BMX
    bool IsRoadCar() {
        int32_t sc = VehicleSubClass();
        return sc == 0 || sc == 1 || sc == 2 || sc == 9;  // automobile, monster truck, quad, bike
    }
};
struct CPed : CPhysical {
    uint32_t& PedFlags() { return Field<uint32_t>(this, 0x46C); }  // PR
    void*& Intelligence() { return Field<void*>(this, 0x47C); }     // PR
    uint8_t& CreatedBy() { return Field<uint8_t>(this, 0x484); }    // PR
    int32_t& PedState() { return Field<int32_t>(this, 0x530); }     // PR
    float& Health() { return Field<float>(this, 0x540); }           // PR
    CVehicle*& Vehicle() { return Field<CVehicle*>(this, 0x58C); }  // PR
    int32_t& AnimGroup() { return Field<int32_t>(this, 0x4D4); }    // coop Peds.cpp: CPed::m_nAnimGroup (its walk set)
    int32_t& PedType() { return Field<int32_t>(this, 0x598); }      // PR
    bool InVehicle() { return ((PedFlags() >> 8) & 1u) != 0; }      // PR: bInVehicle
    bool IsAlive() { return Health() > 0.0f && PedState() != 54 && PedState() != 55; }  // PR: PEDSTATE_DIE/DEAD
    CVehicle* VehicleIfIn() { return InVehicle() ? Vehicle() : nullptr; }
};

struct CControllerState {
    int16_t LeftStickX, LeftStickY, RightStickX, RightStickY;
    int16_t LeftShoulder1, LeftShoulder2, RightShoulder1, RightShoulder2;  // RightShoulder1: aim
    int16_t DPadUp, DPadDown, DPadLeft, DPadRight;
    int16_t Start, Select, ButtonSquare, ButtonTriangle, ButtonCross, ButtonCircle;
    int16_t ShockButtonL;  // coop Game.h 0x24: crouch on foot, horn in a car (CPad::GetHorn)
    int16_t ShockButtonR, m_bChatIndicated, m_bPedWalk, m_bVehicleMouseLook, m_bRadioTrackSkip;
};
static_assert(sizeof(CControllerState) == 0x30);
static_assert(offsetof(CControllerState, ShockButtonL) == 0x24);

struct CPad {
    CControllerState NewState;
    CControllerState OldState;
    uint8_t _pad60[0x10E - 0x60];
    uint16_t DisablePlayerControls;  // PR
    uint8_t _pad110[0x134 - 0x110];
};
static_assert(sizeof(CPad) == 0x134);

struct CPlayerInfo {
    CPed* ped;
    uint8_t _pad04[0xB8 - 0x04];
    int32_t money;  // PR: CPlayerInfo::m_nMoney
    int32_t displayMoney;
    uint8_t _padC0[0xDC - 0xC0];
    uint8_t playerState;  // PR: 0 playing, 1 wasted, 2 busted
    uint8_t _padDD[0x190 - 0xDD];
};
static_assert(sizeof(CPlayerInfo) == 0x190);

struct CPoolHeader {
    uint8_t* objects;
    int8_t* byteMap;
    int32_t size;
    int32_t firstFree;
    bool ownsAllocations;
    bool locked;
};

namespace addr {
constexpr uintptr_t Players = 0xB7CD98;          // PR
constexpr uintptr_t TimeInMs = 0xB7CB84;         // PR: CTimer::m_snTimeInMilliseconds
constexpr uintptr_t UserPause = 0xB7CB49;        // PR
constexpr uintptr_t CodePause = 0xB7CB48;        // PR
constexpr uintptr_t TheCamera = 0xB6F028;        // PR
constexpr uintptr_t GameState = 0xC8D4C0;        // PR
constexpr uintptr_t MenuManager = 0xBA6748;      // PR
constexpr uintptr_t Pads = 0xB73458;             // PR
constexpr uintptr_t PedPool = 0xB74490;          // PR
constexpr uintptr_t VehiclePool = 0xB74494;      // PR
constexpr uintptr_t RadarTraces = 0xBA86F0;      // PR: CRadar::ms_RadarTrace, 0x28 each, 175 of them
constexpr uintptr_t ForegroundApp = 0x8D621C;    // PR
constexpr uintptr_t ScriptSpace = 0xA49960;      // PR
constexpr uintptr_t OnAMissionFlag = 0xA476AC;   // PR
constexpr uintptr_t FontStatics = 0xC71A60;      // PR
constexpr size_t FontStaticsSize = 0x70;         // PR
constexpr uintptr_t Paths = 0x96F050;            // coop Gps.cpp: ThePaths
constexpr int PedPoolElemSize = 0x7C4;           // PR
constexpr int VehiclePoolElemSize = 0xA18;       // PR
}  // namespace addr

inline CPlayerInfo* PlayerInfo(int slot = 0) { return reinterpret_cast<CPlayerInfo*>(addr::Players) + slot; }
inline uint32_t TimeMs() { return Ref<uint32_t>(addr::TimeInMs); }
inline int32_t GameState() { return Ref<int32_t>(addr::GameState); }
inline bool IsPaused() { return Ref<uint8_t>(addr::UserPause) != 0 || Ref<uint8_t>(addr::CodePause) != 0; }
inline bool MenuActive() { return Ref<uint8_t>(addr::MenuManager + 0x5C) != 0; }  // PR
inline bool HudEnabled() { return Ref<uint8_t>(0xBA6769) != 0; }                  // PR
inline bool IsForeground() { return Ref<uint8_t>(addr::ForegroundApp) != 0; }
inline int ScreenWidth() { return Ref<int32_t>(0xC17044); }   // PR: RsGlobal.maximumWidth
inline int ScreenHeight() { return Ref<int32_t>(0xC17048); }  // PR
inline CPad* GetPad(int i = 0) { return reinterpret_cast<CPad*>(addr::Pads) + i; }
inline CPoolHeader* PedPool() { return Ref<CPoolHeader*>(addr::PedPool); }
inline CPoolHeader* VehiclePool() { return Ref<CPoolHeader*>(addr::VehiclePool); }

inline bool IsOnMission() {  // PR: $ONMISSION through the script's own flag offset
    int32_t off = Ref<int32_t>(addr::OnAMissionFlag);
    if (off <= 0 || off > 0x40000) return false;
    return Ref<int32_t>(addr::ScriptSpace + static_cast<uintptr_t>(off)) != 0;
}

namespace cam {
inline uint8_t ActiveIndex() { return Ref<uint8_t>(addr::TheCamera + 0x59); }  // PR
inline uintptr_t Active() { return addr::TheCamera + 0x174 + static_cast<uintptr_t>(ActiveIndex()) * 0x238; }
inline CVector Front() { return Ref<CVector>(Active() + 0x190); }   // PR
inline CVector Source() { return Ref<CVector>(Active() + 0x19C); }  // PR
inline bool WideScreenOn() { return Ref<uint8_t>(addr::TheCamera + 0x3D) != 0; }  // PR: cutscene bars
}  // namespace cam

inline CPed* FindPlayerPed(int id = 0) { return Call<0x56E210, CPed*>(id); }                       // PR
inline int GetPedRef(CPed* ped) { return ped ? Call<0x54FF60, int>(ped) : -1; }                     // PR
inline CPed* GetPed(int handle) { return handle < 0 ? nullptr : Call<0x54FF90, CPed*>(handle); }   // PR
inline int GetVehicleRef(CVehicle* v) { return v ? Call<0x54FFC0, int>(v) : -1; }                   // PR
inline CVehicle* GetVehicle(int handle) { return handle < 0 ? nullptr : Call<0x54FFF0, CVehicle*>(handle); }  // PR

inline float FindGroundZFor3DCoord(float x, float y, float z, bool& found) {  // PR / coop Fixtures.cpp
    found = false;
    return Call<0x5696C0, float>(x, y, z, &found, static_cast<CEntity**>(nullptr));
}

inline int WantedLevel() {  // PR: FindPlayerWanted()->m_nWantedLevel
    void* wanted = Call<0x56E230, void*>(-1);
    return wanted ? Field<int32_t>(wanted, 0x2C) : 0;
}

inline int16_t PedSay(CPed* ped, uint16_t globalCtx) {  // PR: CPed::Say
    if (!ped || !ped->IsAlive()) return -1;
    return CallMethod<0x5EFFE0, int16_t>(ped, globalCtx, static_cast<uint32_t>(0), 1.0f, static_cast<uint8_t>(1),
                                         static_cast<uint8_t>(1), static_cast<uint8_t>(0));
}

inline int SpawnMoneyPickup(const CVector& pos, int amount) {  // PR: CPickups::GenerateNewOne, money model 1212
    if (amount <= 0) return -1;
    return Call<0x456F20, int>(pos.x, pos.y, pos.z, static_cast<uint32_t>(1212), 8, static_cast<uint32_t>(amount),
                               static_cast<uint32_t>(0), 0, static_cast<char*>(nullptr));
}

// The ped's walk returned after our scripted tasks: GetWanderTaskByPedType (0x673D00) installed with
// CTaskManager::SetTask (0x681AF0) in the primary slot 3, as coop AmbientPeds.cpp does (docs/troubleshooting.md, "NPCs
// standing still after a scripted task").
inline void ResumeWander(CPed* ped) {
    if (!ped || !ped->Intelligence() || !ped->IsAlive() || ped->InVehicle()) return;
    void* wander = Call<0x673D00, void*>(ped);
    if (wander) CallMethod<0x681AF0>(reinterpret_cast<uint8_t*>(ped->Intelligence()) + 4, wander, 3, false);
}

// Radar traces (coop Missions.cpp MissionContact): +0x08 position, +0x24 sprite, +0x25 bit 2 in use, +0x26 >> 2 & 0xF
// the blip type (4 coordinate, 5 contact point: a story mission's start point to coop, so never use one).
struct TraceInfo {
    bool inUse = false;
    uint8_t sprite = 0, type = 0;
};
inline TraceInfo Trace(int blip) {
    TraceInfo out;
    if (blip == 0 || (blip & 0xFFFF) >= 175) return out;
    uintptr_t t = addr::RadarTraces + static_cast<uintptr_t>(blip & 0xFFFF) * 0x28;
    out.inUse = (Ref<uint8_t>(t + 0x25) & 2) != 0;
    out.sprite = Ref<uint8_t>(t + 0x24);
    out.type = static_cast<uint8_t>((Ref<uint8_t>(t + 0x26) >> 2) & 0xF);
    return out;
}

// ThePaths (coop Gps.cpp): per area (64 on the map) the node array at +0x804, the node count at +0xFA4 and the car
// node count at +0x10C4 (car nodes first, then the pedestrians'). A node (CPathNode) is 0x1C bytes: position as int16
// eighths at +0x08 (x, y, z), flood fill +0x17, flags +0x18 (0x80: water).
namespace paths {
inline bool InPlace() {  // a limit adjuster moving ThePaths changes "mov ecx, offset ThePaths" at 0x491483
    return Ref<uint8_t>(0x491483) == 0xB9 && Ref<uint32_t>(0x491484) == addr::Paths;
}
inline const uint8_t* AreaNodes(uint32_t area) { return Ref<uint8_t*>(addr::Paths + 0x804 + area * 4); }
inline uint32_t NodeCount(uint32_t area) { return Ref<uint32_t>(addr::Paths + 0xFA4 + area * 4); }
inline uint32_t CarNodeCount(uint32_t area) { return Ref<uint32_t>(addr::Paths + 0x10C4 + area * 4); }
inline CVector NodePos(const uint8_t* n) {
    return {Field<int16_t>(n, 0x08) / 8.0f, Field<int16_t>(n, 0x0A) / 8.0f, Field<int16_t>(n, 0x0C) / 8.0f};
}
inline bool IsWater(const uint8_t* n) { return (n[0x18] & 0x80) != 0; }
}  // namespace paths

// One SCM command through the game's own interpreter (CRunningScript::ProcessOneCommand), as coop's
// shared/game/Script.cpp: integer, float and string arguments, outputs into the temporary script's locals.
class ScriptCmd {
public:
    explicit ScriptCmd(uint16_t opcode) { Put(&opcode, 2); }
    ScriptCmd& I(int32_t v) {
        uint8_t t = 1;  // SCRIPTPARAM_STATIC_INT_32BITS
        Put(&t, 1);
        Put(&v, 4);
        return *this;
    }
    ScriptCmd& F(float v) {
        uint8_t t = 6;  // SCRIPTPARAM_STATIC_FLOAT
        Put(&t, 1);
        Put(&v, 4);
        return *this;
    }
    ScriptCmd& S(const char* str) {  // SCRIPTPARAM_STATIC_PASCAL_STRING; the handlers copy at most 23 characters
        uint8_t t = 0x0E;
        size_t n = std::strlen(str);
        if (n > 23) n = 23;
        uint8_t len = static_cast<uint8_t>(n);
        Put(&t, 1);
        Put(&len, 1);
        Put(str, n);
        return *this;
    }
    ScriptCmd& Out(int32_t* result) {
        if (m_outs >= 8) {
            m_overflow = true;
            return *this;
        }
        uint8_t t = 3;  // SCRIPTPARAM_LOCAL_NUMBER_VARIABLE
        uint16_t index = static_cast<uint16_t>(m_outs);
        Put(&t, 1);
        Put(&index, 2);
        m_out[m_outs++] = result;
        return *this;
    }
    ScriptCmd& Out(float* result) { return Out(reinterpret_cast<int32_t*>(result)); }

    bool Run() {  // the condition result for a conditional command
        if (m_overflow) return false;
        uint8_t pad[8] = {};
        Put(pad, sizeof(pad));
        constexpr uintptr_t kRunningScriptInit = 0x4648E0;  // CRunningScript::Init
        constexpr uintptr_t kProcessOneCommand = 0x469EB0;  // CRunningScript::ProcessOneCommand
        constexpr uintptr_t kScriptParams = 0xA43C78;       // ScriptParams[32]
        constexpr size_t kRunningScriptSize = 0xE0;
        uint32_t savedParams[32];
        std::memcpy(savedParams, reinterpret_cast<void*>(kScriptParams), sizeof(savedParams));
        alignas(16) uint8_t script[kRunningScriptSize] = {};
        CallMethod<kRunningScriptInit>(reinterpret_cast<void*>(script));
        std::memcpy(script + 0x08, "revents", 8);  // m_szName
        script[0xDC] = 0;                          // m_bIsMission
        script[0xC6] = 0;                          // m_bUseMissionCleanup
        Field<uint8_t*>(script, 0x10) = m_code;    // m_pBaseIP
        Field<uint8_t*>(script, 0x14) = m_code;    // m_pCurrentIP
        CallMethod<kProcessOneCommand, int8_t>(reinterpret_cast<void*>(script));
        for (int i = 0; i < m_outs; ++i) *m_out[i] = Field<int32_t>(script, 0x3C + i * 4);  // m_aLocalVars
        bool cond = script[0xC5] != 0;                                                      // m_bCondResult
        std::memcpy(reinterpret_cast<void*>(kScriptParams), savedParams, sizeof(savedParams));
        return cond;
    }

private:
    void Put(const void* data, size_t len) {
        if (m_size + len > sizeof(m_code)) {
            m_overflow = true;
            return;
        }
        std::memcpy(m_code + m_size, data, len);
        m_size += len;
    }
    uint8_t m_code[160] = {};
    size_t m_size = 0;
    int32_t* m_out[8] = {};
    int m_outs = 0;
    bool m_overflow = false;
};

// Opcodes (Sanny Builder SA numbering). Argument orders follow their uses in this repository.
namespace op {
constexpr uint16_t CREATE_CHAR = 0x009A;                    // type, model, x, y, z -> char       (coop Peds.cpp)
constexpr uint16_t DELETE_CHAR = 0x009B;                    // char                                (coop Peds.cpp)
constexpr uint16_t CREATE_CAR = 0x00A5;                     // model, x, y, z -> car               (coop Vehicles.cpp)
constexpr uint16_t DELETE_CAR = 0x00A6;                     // car                                 (coop Vehicles.cpp)
constexpr uint16_t CAR_GOTO_COORDINATES = 0x00A7;           // car, x, y, z                        (PR)
constexpr uint16_t CAR_WANDER_RANDOMLY = 0x00A8;            // car                                 (PR)
constexpr uint16_t SET_CAR_CRUISE_SPEED = 0x00AD;           // car, speed                          (coop Players.cpp)
constexpr uint16_t SET_CAR_DRIVING_STYLE = 0x00AE;          // car, style                          (coop Players.cpp)
constexpr uint16_t ALTER_WANTED_LEVEL_NO_DROP = 0x010E;     // player, level                       (PR)
constexpr uint16_t REMOVE_BLIP = 0x0164;                    // blip                                (coop Peds.cpp)
constexpr uint16_t CHANGE_BLIP_COLOUR = 0x0165;             // blip, colour                        (coop Players.cpp)
constexpr uint16_t SET_CHAR_HEADING = 0x0173;               // char, degrees                       (coop Players.cpp)
constexpr uint16_t SET_CAR_HEADING = 0x0175;                // car, degrees                        (coop Players.cpp)
constexpr uint16_t ADD_BLIP_FOR_CAR = 0x0186;               // car -> blip                         (coop Waypoint)
constexpr uint16_t ADD_BLIP_FOR_CHAR = 0x0187;              // char -> blip                        (coop Peds.cpp)
constexpr uint16_t ADD_BLIP_FOR_COORD = 0x018A;             // x, y, z -> blip                     (coop Waypoint)
constexpr uint16_t GIVE_WEAPON_TO_CHAR = 0x01B2;            // char, weapon, ammo                  (coop Peds.cpp)
constexpr uint16_t SET_CURRENT_CHAR_WEAPON = 0x01B9;        // char, weapon                        (coop Peds.cpp)
constexpr uint16_t MARK_CHAR_AS_NO_LONGER_NEEDED = 0x01C2;  // char                                (coop Peds.cpp)
constexpr uint16_t MARK_CAR_AS_NO_LONGER_NEEDED = 0x01C3;   // car                                 (coop Vehicles.cpp)
constexpr uint16_t LOCK_CAR_DOORS = 0x020A;                 // car, mode (1 unlocked)              (coop Players.cpp)
constexpr uint16_t SET_CAR_HEALTH = 0x0224;                 // car, health                         (coop)
constexpr uint16_t SET_ANIM_GROUP_FOR_CHAR = 0x0245;        // char, group name (main.scm's drunk walk; Debug=1 logs CPed::m_nAnimGroup after)
constexpr uint16_t REQUEST_MODEL = 0x0247;                  // model (main.scm's request/wait/release trio)
constexpr uint16_t HAS_MODEL_LOADED = 0x0248;               // model, conditional
constexpr uint16_t MARK_MODEL_AS_NO_LONGER_NEEDED = 0x0249; // model
constexpr uint16_t WARP_CHAR_INTO_CAR = 0x036A;             // char, car                           (coop Peds.cpp)
constexpr uint16_t ADD_SPRITE_BLIP_FOR_COORD = 0x04CE;      // x, y, z, sprite -> blip (a coordinate blip, not 0570's contact point)
constexpr uint16_t TASK_LOOK_AT_CHAR = 0x05BF;              // char, target, ms                    (PR)
constexpr uint16_t TASK_HANDS_UP = 0x05C4;                  // char, ms                            (PR)
constexpr uint16_t TASK_ENTER_CAR_AS_PASSENGER = 0x05CA;    // char, car, ms, seat (-1 any)        (coop Peds.cpp)
constexpr uint16_t TASK_ENTER_CAR_AS_DRIVER = 0x05CB;       // char, car, ms                       (coop Peds.cpp)
constexpr uint16_t TASK_LEAVE_CAR = 0x05CD;                 // char, car                           (coop Peds.cpp)
constexpr uint16_t TASK_GO_STRAIGHT_TO_COORD = 0x05D3;      // char, x, y, z, move state, ms       (coop Peds.cpp)
constexpr uint16_t TASK_SMART_FLEE_CHAR = 0x05DD;           // char, threat, radius, ms            (PR)
constexpr uint16_t TASK_KILL_CHAR_ON_FOOT = 0x05E2;         // char, target                        (PR, coop)
constexpr uint16_t TASK_PLAY_ANIM = 0x0605;                 // char, anim, block, delta, loop, lockX, lockY, lockF, ms (coop)
constexpr uint16_t SET_CHAR_DECISION_MAKER = 0x060B;        // char, decision maker                (PR)
constexpr uint16_t TASK_TURN_CHAR_TO_FACE_CHAR = 0x0639;    // char, target                        (PR)
constexpr uint16_t CLEAR_CHAR_TASKS = 0x0687;               // char                                (PR)
}  // namespace op

namespace model {
constexpr int MoneyPickup = 1212;
constexpr int Bat = 336;    // weapon 5
constexpr int Colt = 346;   // weapon 22
}  // namespace model

constexpr int kEmptyDecisionMaker = 65542;  // PR: SET_CHAR_DECISION_MAKER template "Empty" (no reactions of its own)

}  // namespace revents::sa
