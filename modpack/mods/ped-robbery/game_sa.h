#pragma once
// Verified GTA San Andreas 1.0 US (14,383,616 bytes) engine views and helpers
// for the standalone PedRobbery.asi plugin.
#include <cmath>
#include <cstdint>
#include <cstring>

namespace pedrob::sa {

struct CVector {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    CVector operator+(const CVector& o) const { return {x + o.x, y + o.y, z + o.z}; }
    CVector operator-(const CVector& o) const { return {x - o.x, y - o.y, z - o.z}; }
    CVector operator*(float s) const { return {x * s, y * s, z * s}; }
    float Length() const { return std::sqrt(x * x + y * y + z * z); }
    float Length2D() const { return std::sqrt(x * x + y * y); }
    float Dot(const CVector& o) const { return x * o.x + y * o.y + z * o.z; }
    CVector Normalized() const {
        float l = Length();
        return l > 1e-6f ? CVector{x / l, y / l, z / l} : CVector{0.0f, 1.0f, 0.0f};
    }
};
static_assert(sizeof(CVector) == 12);

// GTA SA CRect stores (left, bottom, right, top) in screen pixel coordinates.
struct CRect {
    float left = 0.0f;
    float bottom = 0.0f;
    float right = 0.0f;
    float top = 0.0f;
};
static_assert(sizeof(CRect) == 16);

struct CRGBA {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t a = 255;
};
static_assert(sizeof(CRGBA) == 4);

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

struct CSimpleTransform {
    CVector pos;
    float heading;
};

template <typename T>
inline T& Ref(uintptr_t addr) {
    return *reinterpret_cast<T*>(addr);
}

template <typename T>
inline T& Field(const void* base, int off) {
    return *reinterpret_cast<T*>(reinterpret_cast<uint8_t*>(const_cast<void*>(base)) + off);
}

template <uintptr_t A, typename R = void, typename... Args>
inline R Call(Args... args) {
    return reinterpret_cast<R(__cdecl*)(Args...)>(A)(args...);
}

template <uintptr_t A, typename R = void, typename C, typename... Args>
inline R CallMethod(C* self, Args... args) {
    return reinterpret_cast<R(__thiscall*)(C*, Args...)>(A)(self, args...);
}

enum eEntityType : uint8_t {
    ENTITY_TYPE_NOTHING = 0,
    ENTITY_TYPE_BUILDING = 1,
    ENTITY_TYPE_VEHICLE = 2,
    ENTITY_TYPE_PED = 3,
    ENTITY_TYPE_OBJECT = 4,
    ENTITY_TYPE_DUMMY = 5,
};

enum ePedType : int32_t {
    PED_TYPE_PLAYER1 = 0,
    PED_TYPE_PLAYER2 = 1,
    PED_TYPE_PLAYER_NETWORK = 2,
    PED_TYPE_PLAYER_UNUSED = 3,
    PED_TYPE_CIVMALE = 4,
    PED_TYPE_CIVFEMALE = 5,
    PED_TYPE_COP = 6,
    PED_TYPE_GANG1 = 7,   // Ballas
    PED_TYPE_GANG2 = 8,   // Grove Street
    PED_TYPE_GANG3 = 9,   // Vagos
    PED_TYPE_GANG4 = 10,
    PED_TYPE_GANG5 = 11,
    PED_TYPE_GANG6 = 12,
    PED_TYPE_GANG7 = 13,
    PED_TYPE_GANG8 = 14,
    PED_TYPE_GANG9 = 15,
    PED_TYPE_GANG10 = 16,
    PED_TYPE_DEALER = 17,
    PED_TYPE_MEDIC = 18,
    PED_TYPE_FIREMAN = 19,
    PED_TYPE_CRIMINAL = 20,
    PED_TYPE_BUM = 21,
    PED_TYPE_PROSTITUTE = 22,
    PED_TYPE_SPECIAL = 23,
    PED_TYPE_MISSION1 = 24,
};

enum ePedCreatedBy : uint8_t {
    PED_UNKNOWN = 0,
    PED_GAME = 1,
    PED_MISSION = 2,
    PED_GAME_MISSION = 3,
};

enum eGameState : int32_t {
    GAME_STATE_IDLE = 9,
};

struct CControllerState {
    int16_t LeftStickX;
    int16_t LeftStickY;
    int16_t RightStickX;
    int16_t RightStickY;
    int16_t LeftShoulder1;
    int16_t LeftShoulder2;
    int16_t RightShoulder1;  // Aim
    int16_t RightShoulder2;
    int16_t DPadUp;
    int16_t DPadDown;
    int16_t DPadLeft;
    int16_t DPadRight;
    int16_t Start;
    int16_t Select;
    int16_t ButtonSquare;
    int16_t ButtonTriangle;
    int16_t ButtonCross;
    int16_t ButtonCircle;
    int16_t ShockButtonL;
    int16_t ShockButtonR;
    int16_t m_bChatIndicated;
    int16_t m_bPedWalk;
    int16_t m_bVehicleMouseLook;
    int16_t m_bRadioTrackSkip;
};
static_assert(sizeof(CControllerState) == 0x30);

struct CPad {
    CControllerState NewState;
    CControllerState OldState;
    uint8_t _pad60[0x10E - 0x60];
    uint16_t DisablePlayerControls;
    uint8_t _pad110[0x134 - 0x110];
};
static_assert(sizeof(CPad) == 0x134);

struct CWeapon {
    int32_t type;
    int32_t state;
    int32_t ammoInClip;
    int32_t ammoTotal;
    uint32_t timeForNextShot;
    uint8_t f14, f15, f16, f17;
    void* fxSystem;
};
static_assert(sizeof(CWeapon) == 0x1C);

struct CEntity {
    void* vtable;
    CSimpleTransform& Placement() { return Field<CSimpleTransform>(this, 0x04); }
    CMatrix*& Matrix() { return Field<CMatrix*>(this, 0x14); }
    int8_t& AreaCode() { return Field<int8_t>(this, 0x2F); }
    uint8_t Type() const { return Field<uint8_t>(this, 0x36) & 7; }
    bool IsPed() const { return Type() == ENTITY_TYPE_PED; }

    CVector GetPosition() {
        CMatrix* m = Matrix();
        return m ? m->pos : Placement().pos;
    }

    float GetHeading() {
        CMatrix* m = Matrix();
        if (m) return std::atan2(-m->forward.x, m->forward.y);
        return Placement().heading;
    }
};

struct CPhysical : CEntity {
    CVector& MoveSpeed() { return Field<CVector>(this, 0x44); }
};

struct CPed;

enum eVehicleType : int32_t {
    VEHICLE_TYPE_AUTOMOBILE = 0,
    VEHICLE_TYPE_MTRUCK = 1,
    VEHICLE_TYPE_QUAD = 2,
    VEHICLE_TYPE_HELI = 3,
    VEHICLE_TYPE_PLANE = 4,
    VEHICLE_TYPE_BOAT = 5,
    VEHICLE_TYPE_TRAIN = 6,
    VEHICLE_TYPE_FHELI = 7,
    VEHICLE_TYPE_FPLANE = 8,
    VEHICLE_TYPE_BIKE = 9,
    VEHICLE_TYPE_BMX = 10,
    VEHICLE_TYPE_TRAILER = 11,
};

struct CVehicle : CPhysical {
    CPed*& Driver() { return Field<CPed*>(this, 0x460); }
    CPed** Passengers() { return &Field<CPed*>(this, 0x464); }
    uint8_t& NumPassengers() { return Field<uint8_t>(this, 0x484); }
    uint8_t& MaxPassengers() { return Field<uint8_t>(this, 0x488); }
    float& Health() { return Field<float>(this, 0x4C0); }
    int32_t& DoorLock() { return Field<int32_t>(this, 0x4F8); }
    int32_t& VehicleSubClass() { return Field<int32_t>(this, 0x594); }

    // bHasBeenOwnedByPlayer (+0x42A bit 1, verified at 0x64B677 / 0x64BB9B).
    // Prevent a passenger boarding a ride from reporting CRIME_STEAL_CAR.
    void MarkOwnedByPlayer() { Field<uint8_t>(this, 0x42A) |= 0x02u; }

    bool IsRoadRideable() {
        int32_t sc = VehicleSubClass();
        return sc == VEHICLE_TYPE_AUTOMOBILE || sc == VEHICLE_TYPE_MTRUCK ||
               sc == VEHICLE_TYPE_QUAD || sc == VEHICLE_TYPE_BIKE;
    }

    int FindFreePassengerSeat() {
        int cap = MaxPassengers();
        if (cap > 8) cap = 8;
        CPed** seats = Passengers();
        for (int i = 0; i < cap; ++i) {
            if (seats[i] == nullptr) return i;
        }
        return -1;
    }
};

struct CPed : CPhysical {
    uint32_t& PedFlags() { return Field<uint32_t>(this, 0x46C); }
    void*& Intelligence() { return Field<void*>(this, 0x47C); }
    void*& PlayerData() { return Field<void*>(this, 0x480); }
    uint8_t& CreatedBy() { return Field<uint8_t>(this, 0x484); }
    uint32_t& AcquaintanceRespect() { return Field<uint32_t>(this, 0x4E0); }
    uint32_t& AcquaintanceLike() { return Field<uint32_t>(this, 0x4E4); }
    int32_t& PedState() { return Field<int32_t>(this, 0x530); }
    float& Health() { return Field<float>(this, 0x540); }
    float& MaxHealth() { return Field<float>(this, 0x544); }
    CVehicle*& Vehicle() { return Field<CVehicle*>(this, 0x58C); }
    int32_t& PedType() { return Field<int32_t>(this, 0x598); }
    CWeapon* Weapons() { return &Field<CWeapon>(this, 0x5A0); }
    uint8_t& ActiveWeaponSlot() { return Field<uint8_t>(this, 0x718); }
    CEntity*& TargetedObject() { return Field<CEntity*>(this, 0x71C); }
    int16_t& Money() { return Field<int16_t>(this, 0x756); }

    bool InVehicle() { return ((PedFlags() >> 8) & 1u) != 0; }
    bool IsAlive() { return Health() > 0.0f && PedState() != 54 && PedState() != 55; }
    CWeapon& ActiveWeapon() { return Weapons()[ActiveWeaponSlot() < 13 ? ActiveWeaponSlot() : 0]; }
    CPed* MouseTargetPed() { return Field<CPed*>(this, 0x79C); }  // CPlayerPed::m_p3rdPersonMouseTarget
};

struct CPlayerInfo {
    CPed* ped;
    uint8_t _pad04[0xB8 - 0x04];
    int32_t money;
    int32_t displayMoney;
    uint8_t _padC0[0xDC - 0xC0];
    uint8_t playerState;  // 0 = playing, 1 = wasted, 2 = busted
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
constexpr uintptr_t Players = 0xB7CD98;
constexpr uintptr_t TimeInMs = 0xB7CB84;
constexpr uintptr_t UserPause = 0xB7CB49;
constexpr uintptr_t CodePause = 0xB7CB48;
constexpr uintptr_t TheCamera = 0xB6F028;
constexpr uintptr_t GameState = 0xC8D4C0;
constexpr uintptr_t MenuManager = 0xBA6748;
constexpr uintptr_t Pads = 0xB73458;
constexpr uintptr_t PedPool = 0xB74490;
constexpr uintptr_t VehiclePool = 0xB74494;
constexpr uintptr_t RadarTraces = 0xBA86F0;
constexpr uintptr_t ForegroundApp = 0x8D621C;
constexpr uintptr_t ScriptSpace = 0xA49960;
constexpr uintptr_t OnAMissionFlag = 0xA476AC;
constexpr uintptr_t FontStatics = 0xC71A60;
constexpr size_t FontStaticsSize = 0x70;
constexpr int PedPoolElemSize = 0x7C4;
constexpr int VehiclePoolElemSize = 0xA18;
}  // namespace addr

inline CPlayerInfo* PlayerInfo(int slot = 0) { return reinterpret_cast<CPlayerInfo*>(addr::Players) + slot; }
inline uint32_t TimeMs() { return Ref<uint32_t>(addr::TimeInMs); }
inline int32_t GameState() { return Ref<int32_t>(addr::GameState); }
inline bool IsPaused() { return Ref<uint8_t>(addr::UserPause) != 0 || Ref<uint8_t>(addr::CodePause) != 0; }
inline bool MenuActive() { return Ref<uint8_t>(addr::MenuManager + 0x5C) != 0; }
inline bool HudEnabled() { return Ref<uint8_t>(0xBA6769) != 0; }
inline bool IsForeground() { return Ref<uint8_t>(addr::ForegroundApp) != 0; }
inline void* GameWindow() {
    void* ps = Ref<void*>(0xC17040 + 0x14);  // RsGlobal.ps
    return ps ? Ref<void*>(reinterpret_cast<uintptr_t>(ps)) : nullptr;
}
inline int ScreenWidth() { return Ref<int32_t>(0xC17044); }
inline int ScreenHeight() { return Ref<int32_t>(0xC17048); }
inline CPad* GetPad(int i = 0) { return reinterpret_cast<CPad*>(addr::Pads) + i; }
inline CPoolHeader* PedPool() { return Ref<CPoolHeader*>(addr::PedPool); }
inline CPoolHeader* VehiclePool() { return Ref<CPoolHeader*>(addr::VehiclePool); }

inline bool IsOnMission() {
    int32_t off = Ref<int32_t>(addr::OnAMissionFlag);
    if (off <= 0 || off > 0x40000) return false;
    return Ref<int32_t>(addr::ScriptSpace + static_cast<uintptr_t>(off)) != 0;
}

namespace cam {
inline uint8_t ActiveIndex() { return Ref<uint8_t>(addr::TheCamera + 0x59); }
inline uintptr_t Active() { return addr::TheCamera + 0x174 + static_cast<uintptr_t>(ActiveIndex()) * 0x238; }
inline uint16_t Mode() { return Ref<uint16_t>(Active() + 0x0C); }
inline CVector Front() { return Ref<CVector>(Active() + 0x190); }
inline CVector Source() { return Ref<CVector>(Active() + 0x19C); }
inline bool WideScreenOn() { return Ref<uint8_t>(addr::TheCamera + 0x3D) != 0; }
}  // namespace cam

inline CPed* FindPlayerPed(int id = 0) { return Call<0x56E210, CPed*>(id); }
inline int GetPedRef(CPed* ped) { return ped ? Call<0x54FF60, int>(ped) : -1; }
inline CPed* GetPed(int handle) { return handle < 0 ? nullptr : Call<0x54FF90, CPed*>(handle); }
inline int GetVehicleRef(CVehicle* v) { return v ? Call<0x54FFC0, int>(v) : -1; }
inline CVehicle* GetVehicle(int handle) { return handle < 0 ? nullptr : Call<0x54FFF0, CVehicle*>(handle); }

inline bool IsPedValid(CPed* ped) {
    CPoolHeader* pool = PedPool();
    if (!pool || !ped) return false;
    uintptr_t base = reinterpret_cast<uintptr_t>(pool->objects);
    uintptr_t addrVal = reinterpret_cast<uintptr_t>(ped);
    if (addrVal < base) return false;
    uintptr_t off = addrVal - base;
    if (off % static_cast<uintptr_t>(addr::PedPoolElemSize) != 0) return false;
    uintptr_t idx = off / static_cast<uintptr_t>(addr::PedPoolElemSize);
    if (idx >= static_cast<uintptr_t>(pool->size)) return false;
    return pool->byteMap[idx] >= 0;
}

inline bool IsVehicleValid(CVehicle* v) {
    CPoolHeader* pool = VehiclePool();
    if (!pool || !v) return false;
    uintptr_t base = reinterpret_cast<uintptr_t>(pool->objects);
    uintptr_t addrVal = reinterpret_cast<uintptr_t>(v);
    if (addrVal < base) return false;
    uintptr_t off = addrVal - base;
    if (off % static_cast<uintptr_t>(addr::VehiclePoolElemSize) != 0) return false;
    uintptr_t idx = off / static_cast<uintptr_t>(addr::VehiclePoolElemSize);
    if (idx >= static_cast<uintptr_t>(pool->size)) return false;
    return pool->byteMap[idx] >= 0;
}

inline float FindGroundZFor3DCoord(float x, float y, float z, bool& found) {
    found = false;
    return Call<0x5696C0, float>(x, y, z, &found, static_cast<CEntity**>(nullptr));
}

// Reads the player's pause-menu map target blip (FrontEndMenuManager.m_nTargetBlipIndex + CRadar::ms_RadarTrace).
inline bool GetMapWaypoint(float& outX, float& outY) {
    int32_t h = Ref<int32_t>(addr::MenuManager + 0x2C);
    if (!h || (h & 0xFFFF) >= 175) return false;
    uintptr_t t = addr::RadarTraces + static_cast<uintptr_t>(h & 0xFFFF) * 0x28;
    if (!(Ref<uint8_t>(t + 0x25) & 2) || Ref<uint16_t>(t + 0x14) != static_cast<uint16_t>(h >> 16)) return false;
    const CVector& p = Ref<CVector>(t + 0x08);
    outX = p.x;
    outY = p.y;
    return true;
}

inline int WantedLevel() {
    void* wanted = Call<0x56E230, void*>(-1);  // FindPlayerWanted
    return wanted ? Field<int32_t>(wanted, 0x2C) : 0;
}

inline bool LineOfSightClear(const CVector& from, const CVector& to) {
    return Call<0x56A490, bool>(&from, &to, true, false, false, true, false, true, false);
}

inline int16_t PedSay(CPed* ped, uint16_t globalCtx, uint32_t delayMs = 0) {
    if (!ped || !IsPedValid(ped) || !ped->IsAlive()) return -1;
    return CallMethod<0x5EFFE0, int16_t>(ped, globalCtx, delayMs, 1.0f,
                                         static_cast<uint8_t>(1), static_cast<uint8_t>(1), static_cast<uint8_t>(0));
}

inline int SpawnMoneyPickup(const CVector& pos, int amount) {
    if (amount <= 0) return -1;
    constexpr uint32_t kModelMoney = 1212;
    constexpr int kPickupMoney = 8;
    return Call<0x456F20, int>(pos.x, pos.y, pos.z, kModelMoney, kPickupMoney,
                               static_cast<uint32_t>(amount), static_cast<uint32_t>(0), 0, static_cast<char*>(nullptr));
}

// CTaskManager::FindActiveTaskByType: searches active primary chain and secondary tasks.
inline void* FindActiveTask(CPed* ped, int taskType) {
    if (!ped) return nullptr;
    void* intel = ped->Intelligence();
    return intel ? CallMethod<0x681740, void*>(reinterpret_cast<uint8_t*>(intel) + 4, taskType) : nullptr;
}

inline void SetPedDefaultDecisionMaker(CPed* ped) {
    if (ped) CallMethod<0x5E06E0>(ped);  // CPed::SetPedDefaultDecisionMaker
}

namespace task {
constexpr int SIMPLE_HANDS_UP = 413;
constexpr int COMPLEX_REACT_TO_GUN_AIMED_AT = 601;
constexpr int COMPLEX_KILL_PED_ON_FOOT = 1000;
constexpr int SIMPLE_FIGHT = 1016;
constexpr int SIMPLE_USE_GUN = 1017;
}  // namespace task

constexpr int kEmptyDecisionMaker = 65542;  // SET_CHAR_DECISION_MAKER template "Empty"

// Minimal, self-contained SCM opcode executor (CRunningScript::ProcessOneCommand).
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

    void Run(const char (&scriptName)[7] = "pedrob") {
        if (m_overflow) return;
        uint8_t pad[8] = {};
        Put(pad, sizeof(pad));

        constexpr uintptr_t kRunningScriptInit = 0x4648E0;
        constexpr uintptr_t kProcessOneCommand = 0x469EB0;
        constexpr uintptr_t kScriptParams = 0xA43C78;
        constexpr size_t kRunningScriptSize = 0xE0;

        uint32_t savedParams[32];
        std::memcpy(savedParams, reinterpret_cast<void*>(kScriptParams), sizeof(savedParams));

        alignas(16) uint8_t script[kRunningScriptSize] = {};
        CallMethod<kRunningScriptInit>(reinterpret_cast<void*>(script));
        std::memcpy(script + 0x08, scriptName, sizeof(scriptName));
        script[0xDC] = 0;  // m_bIsMission = false
        script[0xC6] = 0;  // m_bUseMissionCleanup = false
        Field<uint8_t*>(script, 0x10) = m_code;
        Field<uint8_t*>(script, 0x14) = m_code;

        CallMethod<kProcessOneCommand, int8_t>(reinterpret_cast<void*>(script));

        std::memcpy(reinterpret_cast<void*>(kScriptParams), savedParams, sizeof(savedParams));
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

    uint8_t m_code[128] = {};
    size_t m_size = 0;
    bool m_overflow = false;
};

namespace op {
constexpr uint16_t CAR_GOTO_COORDINATES = 0x00A7;
constexpr uint16_t CAR_WANDER_RANDOMLY = 0x00A8;
constexpr uint16_t SET_CAR_CRUISE_SPEED = 0x00AD;
constexpr uint16_t SET_CAR_DRIVING_STYLE = 0x00AE;
constexpr uint16_t ALTER_WANTED_LEVEL_NO_DROP = 0x010E;
constexpr uint16_t TASK_LOOK_AT_CHAR = 0x05BF;
constexpr uint16_t TASK_HANDS_UP = 0x05C4;
constexpr uint16_t TASK_ENTER_CAR_AS_PASSENGER = 0x05CA;
constexpr uint16_t TASK_LEAVE_CAR = 0x05CD;
constexpr uint16_t TASK_SMART_FLEE_CHAR = 0x05DD;
constexpr uint16_t TASK_KILL_CHAR_ON_FOOT = 0x05E2;
constexpr uint16_t SET_CHAR_DECISION_MAKER = 0x060B;
constexpr uint16_t TASK_TURN_CHAR_TO_FACE_CHAR = 0x0639;
constexpr uint16_t CLEAR_CHAR_TASKS = 0x0687;
}  // namespace op

}  // namespace pedrob::sa
