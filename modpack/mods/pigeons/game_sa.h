#pragma once
// Verified GTA San Andreas 1.0 US (14,383,616 bytes) engine views and helpers
// for the standalone Pigeons.asi plugin.
// Every address below is verified against src/client/ and modpack/mods/ped-robbery/.
#include <cmath>
#include <cstdint>
#include <cstring>

namespace pigeons::sa {

struct CVector {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    CVector operator+(const CVector& o) const { return {x + o.x, y + o.y, z + o.z}; }
    CVector operator-(const CVector& o) const { return {x - o.x, y - o.y, z - o.z}; }
    CVector operator*(float s) const { return {x * s, y * s, z * s}; }
    CVector& operator+=(const CVector& o) {
        x += o.x;
        y += o.y;
        z += o.z;
        return *this;
    }
    CVector& operator-=(const CVector& o) {
        x -= o.x;
        y -= o.y;
        z -= o.z;
        return *this;
    }
    float LengthSq() const { return x * x + y * y + z * z; }
    float Length() const { return std::sqrt(x * x + y * y + z * z); }
    float Length2D() const { return std::sqrt(x * x + y * y); }
    float Dot(const CVector& o) const { return x * o.x + y * o.y + z * o.z; }
    CVector Cross(const CVector& o) const {
        return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x};
    }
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

// RenderWare RwIm3DVertex (RxObjSpace3DVertex): 36 bytes, color is ARGB (0xAARRGGBB).
struct RwIm3DVertex {
    CVector pos;
    CVector normal;
    uint32_t color = 0xFFFFFFFF;
    float u = 0.0f;
    float v = 0.0f;
};
static_assert(sizeof(RwIm3DVertex) == 36);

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
    PED_TYPE_GANG1 = 7,
    PED_TYPE_GANG2 = 8,
    PED_TYPE_GANG3 = 9,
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
    int16_t ButtonCross;   // Sprint / Accelerate
    int16_t ButtonCircle;  // Fire / Attack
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
    uint32_t& PhysicalFlags() { return Field<uint32_t>(this, 0x40); }
    CVector& MoveSpeed() { return Field<CVector>(this, 0x44); }
};

struct CPed : CPhysical {
    uint32_t& PedFlags() { return Field<uint32_t>(this, 0x46C); }
    void*& PlayerData() { return Field<void*>(this, 0x480); }
    uint8_t& CreatedBy() { return Field<uint8_t>(this, 0x484); }
    int32_t& PedState() { return Field<int32_t>(this, 0x530); }
    float& Health() { return Field<float>(this, 0x540); }
    float& MaxHealth() { return Field<float>(this, 0x544); }
    int32_t& PedType() { return Field<int32_t>(this, 0x598); }
    CWeapon* Weapons() { return &Field<CWeapon>(this, 0x5A0); }
    uint8_t& ActiveWeaponSlot() { return Field<uint8_t>(this, 0x718); }
    CEntity*& TargetedObject() { return Field<CEntity*>(this, 0x71C); }
    CPed* MouseTargetPed() { return Field<CPed*>(this, 0x79C); }

    bool InVehicle() { return ((PedFlags() >> 8) & 1u) != 0; }
    bool IsAlive() { return Health() > 0.0f && PedState() != 54 && PedState() != 55; }
    bool IsPlayerOrNetwork() {
        int32_t t = PedType();
        return t == PED_TYPE_PLAYER1 || t == PED_TYPE_PLAYER2 || t == PED_TYPE_PLAYER_NETWORK;
    }
    CWeapon& ActiveWeapon() { return Weapons()[ActiveWeaponSlot() < 13 ? ActiveWeaponSlot() : 0]; }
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
constexpr uintptr_t ForegroundApp = 0x8D621C;
constexpr uintptr_t AudioEngine = 0xB6BC90;
constexpr uintptr_t SceneCamera = 0xC1703C;
constexpr uintptr_t RwEngineInstance = 0xC97B24;
constexpr uintptr_t FontStatics = 0xC71A60;
constexpr size_t FontStaticsSize = 0x70;
constexpr int PedPoolElemSize = 0x7C4;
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

namespace cam {
inline uint8_t ActiveIndex() { return Ref<uint8_t>(addr::TheCamera + 0x59); }
inline uintptr_t Active() { return addr::TheCamera + 0x174 + static_cast<uintptr_t>(ActiveIndex()) * 0x238; }
inline uint16_t Mode() { return Ref<uint16_t>(Active() + 0x0C); }
inline CVector Front() { return Ref<CVector>(Active() + 0x190); }
inline CVector Source() { return Ref<CVector>(Active() + 0x19C); }
inline CVector Up() { return Ref<CVector>(Active() + 0x1B4); }
inline bool WideScreenOn() { return Ref<uint8_t>(addr::TheCamera + 0x3D) != 0; }
}  // namespace cam

inline CPed* FindPlayerPed(int id = 0) { return Call<0x56E210, CPed*>(id); }
inline int GetPedRef(CPed* ped) { return ped ? Call<0x54FF60, int>(ped) : -1; }
inline CPed* GetPed(int handle) { return handle < 0 ? nullptr : Call<0x54FF90, CPed*>(handle); }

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

inline float FindGroundZ(float x, float y, float z, bool* foundOut = nullptr) {
    bool found = false;
    float gz = Call<0x5696C0, float>(x, y, z, &found, static_cast<CEntity**>(nullptr));
    if (foundOut) *foundOut = found;
    return gz;
}

inline bool LineOfSightClear(const CVector& from, const CVector& to) {
    return Call<0x56A490, bool>(&from, &to, true, true, false, true, false, true, false);
}

inline bool WorldToScreen(const CVector& world, float& sx, float& sy, float& depth) {
    CVector out{};
    float w = 0.0f;
    float h = 0.0f;
    Call<0x70CE30, bool>(&world, &out, &w, &h, false, false);
    sx = out.x;
    sy = out.y;
    depth = out.z;
    return out.z > 0.5f && out.z < 500.0f;
}

inline bool InflictDamage(CPed* victim, int damageFactor, int bodyPart = 3, int dir = 0) {
    if (!victim || !IsPedValid(victim) || !victim->IsAlive() || damageFactor <= 0) return false;
    // WEAPON_UNARMED (0) with null creator causes authentic flinch/damage without unwanted police attribution.
    return Call<0x73A530, bool>(victim, static_cast<CEntity*>(nullptr), 0, damageFactor, bodyPart, dir);
}

inline int16_t PedSay(CPed* ped, uint16_t globalCtx, uint32_t delayMs = 0) {
    if (!ped || !IsPedValid(ped) || !ped->IsAlive()) return -1;
    return CallMethod<0x5EFFE0, int16_t>(ped, globalCtx, delayMs, 1.0f,
                                         static_cast<uint8_t>(1), static_cast<uint8_t>(1), static_cast<uint8_t>(0));
}

inline void PlayFrontendAudio(int eventId, float volChange = 0.0f, float speed = 1.0f) {
    CallMethod<0x506EA0>(reinterpret_cast<void*>(addr::AudioEngine), eventId, volChange, speed);
}

inline int SpawnMoneyPickup(const CVector& pos, int amount) {
    if (amount <= 0) return -1;
    constexpr uint32_t kModelMoney = 1212;
    constexpr uint8_t kPickupMoney = 8;
    return Call<0x456F20, int>(pos.x, pos.y, pos.z, kModelMoney, kPickupMoney,
                               static_cast<uint32_t>(amount), static_cast<uint32_t>(0),
                               static_cast<uint8_t>(0), static_cast<char*>(nullptr));
}

}  // namespace pigeons::sa
