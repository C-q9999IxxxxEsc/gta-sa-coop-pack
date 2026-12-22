#pragma once
// Verified GTA San Andreas 1.0 US (14,383,616 bytes) engine views and helpers
// shared by SelfDriving.asi and AskForRide.asi.
#include <cmath>
#include <cstdint>
#include <cstring>

namespace selfdrive::sa {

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
};
static_assert(sizeof(CVector) == 12);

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

struct CColPoint {
    CVector point;
    uint32_t pad0C;
    CVector normal;
    uint8_t rest[0x2C - 0x1C];
};
static_assert(sizeof(CColPoint) == 0x2C);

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

enum ePedType : int32_t {
    PED_TYPE_PLAYER1 = 0,
    PED_TYPE_PLAYER2 = 1,
    PED_TYPE_CIVMALE = 4,
    PED_TYPE_CIVFEMALE = 5,
    PED_TYPE_COP = 6,
};

enum eVehicleType : int32_t {
    VEHICLE_TYPE_AUTOMOBILE = 0,
    VEHICLE_TYPE_MTRUCK = 1,
    VEHICLE_TYPE_QUAD = 2,
    VEHICLE_TYPE_BIKE = 9,
};

struct CEntity {
    void* vtable;
    CSimpleTransform& Placement() { return Field<CSimpleTransform>(this, 0x04); }
    CMatrix*& Matrix() { return Field<CMatrix*>(this, 0x14); }
    uint32_t& Flags() { return Field<uint32_t>(this, 0x1C); }
    uint16_t& ModelIndex() { return Field<uint16_t>(this, 0x22); }
    int8_t& AreaCode() { return Field<int8_t>(this, 0x2F); }
    uint8_t Type() const { return Field<uint8_t>(this, 0x36) & 7u; }
    uint8_t Status() const { return Field<uint8_t>(this, 0x36) >> 3; }

    CVector GetPosition() {
        CMatrix* m = Matrix();
        return m ? m->pos : Placement().pos;
    }

    CVector GetForward() {
        CMatrix* m = Matrix();
        if (m) return m->forward;
        float h = Placement().heading;
        return {-std::sin(h), std::cos(h), 0.0f};
    }

    CVector GetRight() {
        CMatrix* m = Matrix();
        if (m) return m->right;
        float h = Placement().heading;
        return {std::cos(h), std::sin(h), 0.0f};
    }

    CVector GetUp() {
        CMatrix* m = Matrix();
        return m ? m->up : CVector{0.0f, 0.0f, 1.0f};
    }
};

struct CPhysical : CEntity {
    CVector& MoveSpeed() { return Field<CVector>(this, 0x44); }
    CVector& TurnSpeed() { return Field<CVector>(this, 0x50); }
};

struct CPed;

struct CVehicle : CPhysical {
    void*& HandlingData() { return Field<void*>(this, 0x384); }
    uint32_t& VehicleFlagsLo() { return Field<uint32_t>(this, 0x428); }
    uint32_t& VehicleFlagsHi() { return Field<uint32_t>(this, 0x42C); }
    CPed*& Driver() { return Field<CPed*>(this, 0x460); }
    CPed** Passengers() { return &Field<CPed*>(this, 0x464); }
    uint8_t& NumPassengers() { return Field<uint8_t>(this, 0x484); }
    uint8_t& MaxPassengers() { return Field<uint8_t>(this, 0x488); }
    float& SteerAngle() { return Field<float>(this, 0x494); }
    float& GasPedal() { return Field<float>(this, 0x49C); }
    float& BrakePedal() { return Field<float>(this, 0x4A0); }
    float& Health() { return Field<float>(this, 0x4C0); }
    int32_t& DoorLock() { return Field<int32_t>(this, 0x4F8); }
    int32_t& VehicleSubClass() { return Field<int32_t>(this, 0x594); }

    bool SirenOn() { return ((VehicleFlagsHi() >> 15) & 1u) != 0; }
    // Sets CVehicle::m_nVehicleFlags.bHasBeenOwnedByPlayer (+0x42A bit 1, verified at 0x64B677 / 0x64BB9B)
    // so GTA SA's CTaskSimpleCarSetPedInAsPassenger does not report CRIME_STEAL_CAR (6) when boarding a ride.
    void MarkOwnedByPlayer() { Field<uint8_t>(this, 0x42A) |= 0x02u; }
    bool IsBike() {
        int32_t sc = VehicleSubClass();
        return sc == VEHICLE_TYPE_BIKE || sc == VEHICLE_TYPE_QUAD;
    }

    bool IsRoadRideable() {
        int32_t sc = VehicleSubClass();
        return sc == VEHICLE_TYPE_AUTOMOBILE || sc == VEHICLE_TYPE_MTRUCK ||
               sc == VEHICLE_TYPE_QUAD || sc == VEHICLE_TYPE_BIKE;
    }

    bool IsPoliceVehicle() {
        if (SirenOn()) return true;
        uint16_t m = ModelIndex();
        return m == 427 || m == 490 || m == 523 || m == 528 ||
               (m >= 596 && m <= 599) || m == 601;
    }

    float SteeringLockRad() {
        void* h = HandlingData();
        if (!h) return 0.61f;
        float deg = Field<float>(h, 0xA0);  // tHandlingData::m_fSteeringLock (degrees)
        if (!(deg >= 15.0f && deg <= 70.0f)) return 0.61f;
        return deg * 0.0174532925f;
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
    int32_t& PedState() { return Field<int32_t>(this, 0x530); }
    float& Health() { return Field<float>(this, 0x540); }
    CVehicle*& Vehicle() { return Field<CVehicle*>(this, 0x58C); }
    int32_t& PedType() { return Field<int32_t>(this, 0x598); }

    bool InVehicle() { return ((PedFlags() >> 8) & 1u) != 0; }
    bool IsPlayer() { return PedType() == PED_TYPE_PLAYER1 || PedType() == PED_TYPE_PLAYER2; }
    bool IsAlive() { return Health() > 0.0f && PedState() != 54 && PedState() != 55; }
};

struct CPoolHeader {
    uint8_t* objects;
    int8_t* byteMap;
    int32_t size;
    int32_t firstFree;
    bool ownsAllocations;
    bool locked;
};

namespace addr {
constexpr uintptr_t TimeInMs = 0xB7CB84;
constexpr uintptr_t IgnoreEntity = 0xB7CD68;  // CWorld::pIgnoreEntity (verified 0x566FFA)
constexpr uintptr_t MenuManager = 0xBA6748;
constexpr uintptr_t GameState = 0xC8D4C0;
constexpr uintptr_t UserPause = 0xB7CB49;
constexpr uintptr_t CodePause = 0xB7CB48;
constexpr uintptr_t TheCamera = 0xB6F028;
constexpr uintptr_t Pads = 0xB73458;
constexpr uintptr_t RsGlobal = 0xC17040;
constexpr uintptr_t FontStatics = 0xC71A60;
constexpr size_t FontStaticsSize = 0x70;
constexpr uintptr_t PedPool = 0xB74490;
constexpr uintptr_t VehiclePool = 0xB74494;
constexpr uintptr_t RadarTraces = 0xBA86F0;
constexpr int PedPoolElemSize = 0x7C4;
constexpr int VehiclePoolElemSize = 0xA18;
}  // namespace addr

inline uint32_t TimeMs() { return Ref<uint32_t>(addr::TimeInMs); }
inline bool MenuActive() { return Ref<uint8_t>(addr::MenuManager + 0x5C) != 0; }
// False in menus, cutscenes, loading and pauses.
inline bool InGameplay() {
    constexpr int32_t kIdle = 9;
    return Ref<int32_t>(addr::GameState) == kIdle && !MenuActive() && !Ref<uint8_t>(addr::UserPause) &&
           !Ref<uint8_t>(addr::CodePause) && !Ref<uint8_t>(addr::TheCamera + 0x3D);
}
inline bool PlayerControlsEnabled() { return Ref<uint16_t>(addr::Pads + 0x10E) == 0; }
inline bool HudEnabled() { return Ref<uint8_t>(0xBA6769) != 0; }
inline int ScreenWidth() { return Ref<int32_t>(addr::RsGlobal + 4); }
inline int ScreenHeight() { return Ref<int32_t>(addr::RsGlobal + 8); }
inline void* GameWindow() {
    void* ps = Ref<void*>(addr::RsGlobal + 0x14);
    return ps ? Ref<void*>(reinterpret_cast<uintptr_t>(ps)) : nullptr;
}
inline CPoolHeader* PedPool() { return Ref<CPoolHeader*>(addr::PedPool); }
inline CPoolHeader* VehiclePool() { return Ref<CPoolHeader*>(addr::VehiclePool); }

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

inline bool ProcessLineOfSight(const CVector& from, const CVector& to, CColPoint& outCol, CEntity*& outEntity,
                               bool buildings, bool vehicles, bool peds, bool objects, bool dummies,
                               CEntity* ignoreEntity = nullptr) {
    outEntity = nullptr;
    CEntity*& slot = Ref<CEntity*>(addr::IgnoreEntity);
    CEntity* prev = slot;
    if (ignoreEntity) slot = ignoreEntity;
    bool hit = Call<0x56BA00, bool>(&from, &to, static_cast<void*>(&outCol), &outEntity, buildings, vehicles, peds,
                                    objects, dummies, false, false, false);
    if (ignoreEntity) slot = prev;
    return hit;
}

// Read-only lookup of the player's pause-menu map target blip (never mutates waypoint/GPS state).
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

// Minimal self-contained SCM opcode executor (CRunningScript::ProcessOneCommand).
class ScriptCmd {
public:
    explicit ScriptCmd(uint16_t opcode) { Put(&opcode, 2); }

    ScriptCmd& I(int32_t v) {
        uint8_t t = 1;
        Put(&t, 1);
        Put(&v, 4);
        return *this;
    }

    ScriptCmd& F(float v) {
        uint8_t t = 6;
        Put(&t, 1);
        Put(&v, 4);
        return *this;
    }

    void Run() {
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
        std::memcpy(script + 0x08, "akride", 7);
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
constexpr uint16_t CAR_WANDER_RANDOMLY = 0x00A8;
constexpr uint16_t SET_CAR_COORDINATES = 0x00AB;
constexpr uint16_t SET_CAR_CRUISE_SPEED = 0x00AD;
constexpr uint16_t SET_CAR_DRIVING_STYLE = 0x00AE;
constexpr uint16_t SET_CAR_HEADING = 0x0175;
constexpr uint16_t TASK_LOOK_AT_CHAR = 0x05BF;
constexpr uint16_t TASK_ENTER_CAR_AS_PASSENGER = 0x05CA;
constexpr uint16_t TASK_LEAVE_CAR = 0x05CD;
constexpr uint16_t CLEAR_CHAR_TASKS = 0x0687;
}  // namespace op

}  // namespace selfdrive::sa
