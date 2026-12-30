#pragma once
// GTA San Andreas 1.0 US (14,383,616 bytes) engine views used by the driver and GPS.
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace selfdrive::sa {

struct CVector {
    float x{}, y{}, z{};
    CVector operator+(const CVector& o) const { return {x + o.x, y + o.y, z + o.z}; }
    CVector operator-(const CVector& o) const { return {x - o.x, y - o.y, z - o.z}; }
    CVector operator*(float s) const { return {x * s, y * s, z * s}; }
    float Length() const { return std::sqrt(x * x + y * y + z * z); }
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

template <typename T>
inline T& Ref(uintptr_t addr) {
    return *reinterpret_cast<T*>(addr);
}

template <typename T>
inline T& Field(const void* base, int off) {
    return Ref<T>(reinterpret_cast<uintptr_t>(base) + off);
}

template <uintptr_t A, typename R = void, typename... Args>
inline R Call(Args... args) {
    return reinterpret_cast<R(__cdecl*)(Args...)>(A)(args...);
}

template <uintptr_t A, typename R = void, typename C, typename... Args>
inline R CallMethod(C* self, Args... args) {
    return reinterpret_cast<R(__thiscall*)(C*, Args...)>(A)(self, args...);
}

enum eVehicleType : int32_t {
    VEHICLE_TYPE_AUTOMOBILE = 0,
    VEHICLE_TYPE_MTRUCK = 1,
    VEHICLE_TYPE_QUAD = 2,
    VEHICLE_TYPE_BIKE = 9,
    VEHICLE_TYPE_BMX = 10,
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
        if (auto* m = Matrix()) return m->forward;
        float h = Placement().heading;
        return {-std::sin(h), std::cos(h), 0.0f};
    }

    float GetHeading() {
        auto f = GetForward();
        return std::atan2(-f.x, f.y);
    }

    CVector GetRight() {
        if (auto* m = Matrix()) return m->right;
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
    CPed*& Driver() { return Field<CPed*>(this, 0x460); }
    float& SteerAngle() { return Field<float>(this, 0x494); }
    float& GasPedal() { return Field<float>(this, 0x49C); }
    float& BrakePedal() { return Field<float>(this, 0x4A0); }
    float& Health() { return Field<float>(this, 0x4C0); }
    int32_t& VehicleSubClass() { return Field<int32_t>(this, 0x594); }

    bool IsBike() {
        int32_t sc = VehicleSubClass();
        return sc == VEHICLE_TYPE_BIKE || sc == VEHICLE_TYPE_BMX;
    }

    float SteeringLockRad() {
        void* h = HandlingData();
        if (!h) return 0.61f;
        float deg = Field<float>(h, 0xA0);  // tHandlingData::m_fSteeringLock (degrees)
        if (!(deg >= 15.0f && deg <= 70.0f)) return 0.61f;
        return deg * 0.0174532925f;
    }
};

struct CPed : CPhysical {
    uint32_t& PedFlags() { return Field<uint32_t>(this, 0x46C); }
    int32_t& PedState() { return Field<int32_t>(this, 0x530); }
    float& Health() { return Field<float>(this, 0x540); }
    CVehicle*& Vehicle() { return Field<CVehicle*>(this, 0x58C); }
    int32_t& PedType() { return Field<int32_t>(this, 0x598); }

    bool InVehicle() { return ((PedFlags() >> 8) & 1u) != 0; }
    CVehicle* VehicleIfIn() { return InVehicle() ? Vehicle() : nullptr; }
    bool IsPlayer() { return PedType() == 0 || PedType() == 1; }  // PLAYER1 or PLAYER2
    bool IsAlive() { return Health() > 0.0f && PedState() != 54 && PedState() != 55; }
};

// Only the first three fields of CPool are needed. A negative flag marks a free slot.
struct CPoolHeader {
    uint8_t* objects;
    int8_t* byteMap;
    int32_t size;

    bool Contains(const void* object, uintptr_t stride) const {
        if (!object || !objects || !byteMap || size <= 0) return false;
        const auto base = reinterpret_cast<uintptr_t>(objects);
        const auto address = reinterpret_cast<uintptr_t>(object);
        if (address < base) return false;
        const auto offset = address - base;
        const auto index = offset / stride;
        return offset % stride == 0 && index < static_cast<uintptr_t>(size) && byteMap[index] >= 0;
    }
};

namespace addr {
constexpr uintptr_t TimeInMs = 0xB7CB84;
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
constexpr uintptr_t ScriptSpace = 0xA49960;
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
inline int GetVehicleRef(CVehicle* v) { return v ? Call<0x54FFC0, int>(v) : -1; }
inline CVehicle* GetVehicle(int handle) { return handle < 0 ? nullptr : Call<0x54FFF0, CVehicle*>(handle); }

inline bool IsPedValid(CPed* ped) {
    auto* pool = PedPool();
    return pool && pool->Contains(ped, addr::PedPoolElemSize);
}

inline bool IsVehicleValid(CVehicle* v) {
    auto* pool = VehiclePool();
    return pool && pool->Contains(v, addr::VehiclePoolElemSize);
}

// Read-only lookup of the player's pause-menu map target blip.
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

}  // namespace selfdrive::sa
