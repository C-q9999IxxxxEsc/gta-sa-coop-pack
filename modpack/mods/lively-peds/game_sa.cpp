// The native side of the sip, GTA SA 1.0 US. Every address used here is in docs/lively-peds.md ("Native access"):
// change both together.
#include "game_sa.h"

#include <windows.h>

#include <cmath>
#include <cstring>
#include <initializer_list>

#include "entities/ped/PedTasks.h"
#include "shared/game/Anim.h"

// What Anim.h needs of the core's Game.cpp. The tables are read from the game's own code: limit adjusters move them.
namespace game {
namespace {
uint32_t ImmAfter(uintptr_t at, std::initializer_list<uint8_t> op, uint32_t own) {
    return std::memcmp((const void*)at, op.begin(), op.size()) ? own : Ref<uint32_t>(at + op.size());
}
}  // namespace
CPed* GetPed(int handle) { return handle < 0 ? nullptr : Call<0x54FF90, CPed*>(handle); }
void RequestModel(int model, int flags) { Call<0x4087E0>(model, flags); }
int IfpBase() {
    uint32_t v = ImmAfter(0x408A76, {0x81, 0xFE}, 25575);
    return v >= 25575 && v <= 0x40000 ? (int)v : 25575;
}
uintptr_t AnimBlocksTable() { return ImmAfter(0x4D39A5, {0x2D}, 0xB5D4A0); }
uintptr_t AnimationsTable() { return ImmAfter(0x4CDE57, {0x8D, 0x04, 0xC5}, 0xB4EA40); }
}  // namespace game

namespace lively {
namespace {
using namespace game;
namespace pedtasks = coop::pedtasks;

constexpr int kResponseSlot = 1;
constexpr int kCrossRoad = 227;  // the wander's child
constexpr int kSkateWalkGroup = 138;  // animgrp.dat skate walk set
constexpr float kBlend = 8.0f;
constexpr float kVehicleNearM = 3.2f;
constexpr float kVehicleFastCurbM = 4.5f;
constexpr float kVehicleApproachM = 7.5f;
constexpr float kVehicleLateralM = 3.5f;
constexpr float kVehicleMovingSpeed = 0.03f;  // m/frame (~1.5 m/s at 50 Hz)

// The can as the game's own scripts hand it out with these clips (home_brains.scm): left hand, in the bone's axes.
constexpr const char* kDrinkModel = "CJ_JUICE_CAN";
constexpr uint8_t kLeftHand = 5;       // ePedNode
constexpr uint8_t kOnBone = 0x10;      // eHoldEntityBoneFlags: turns with the bone
constexpr int kPartialSlot = 4;        // TASK_SECONDARY_PARTIAL_ANIM
constexpr int kNoAnim = 191;           // ANIM_ID_NO_ANIMATION_SET: the hold task only holds
constexpr uint8_t kScriptObject = 6;   // OBJECT_MISSION2: not saved, not culled by the population
constexpr uintptr_t kObjectVtable = 0x866F60;
constexpr int kFreeObjects = 20;       // left for the game, as the client does

CPoolHeader* TaskPool() { return Ref<CPoolHeader*>(0xB744A8); }
constexpr size_t kTaskSize = 0x80;

void* Manager(CPed* ped) { return (uint8_t*)ped->Intelligence() + 4; }
void* TaskIn(CPed* ped, int slot) { return Field<void*>(Manager(ped), 4 * slot); }
void* Partial(CPed* ped) { return TaskIn(ped, 5 + kPartialSlot); }
int TypeOf(void* task) { return task ? CallVirtual<4, int>(task) : kNoTask; }

TaskRef RefOf(void* task) {
    auto* pool = TaskPool();
    if (!task || !pool) return {};
    size_t index = ((uint8_t*)task - pool->objects) / kTaskSize;
    return {(uint32_t)(uintptr_t)task, index < (size_t)pool->size ? pool->byteMap[index] : -1};
}

CPed* Usable(int32_t handle) {
    auto* ped = GetPed(handle);
    return ped && ped->Intelligence() ? ped : nullptr;
}

bool VehicleObstructs(CPed* ped) {
    auto* pool = Ref<CPoolHeader*>(addr::VehiclePool);
    if (!pool || !pool->objects || !pool->byteMap) return false;
    CVector p = ped->GetPosition();
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = reinterpret_cast<CVehicle*>(pool->objects + static_cast<size_t>(i) * kVehiclePoolElemSize);
        if (!v->IsVehicle()) continue;
        CVector vp = v->GetPosition();
        if (std::fabs(vp.z - p.z) > 2.5f) continue;
        float dx = p.x - vp.x, dy = p.y - vp.y;
        float d2 = dx * dx + dy * dy;
        if (d2 < kVehicleNearM * kVehicleNearM) return true;
        if (d2 >= kVehicleApproachM * kVehicleApproachM) continue;
        CVector vel = v->MoveSpeed();
        float s2 = vel.x * vel.x + vel.y * vel.y;
        if (s2 <= kVehicleMovingSpeed * kVehicleMovingSpeed) continue;
        if (d2 < kVehicleFastCurbM * kVehicleFastCurbM) return true;
        float speed = std::sqrt(s2);
        float along = (dx * vel.x + dy * vel.y) / speed;
        float across = std::fabs(dx * vel.y - dy * vel.x) / speed;
        if (along > 0.0f && across < kVehicleLateralM) return true;
    }
    return false;
}

// The can itself: a destroyed one, or another object in its place, is not.
CObject* ObjectOf(const Drink& drink) {
    auto* pool = Ref<CPoolHeader*>(addr::ObjectPool);
    int index = drink.handle >> 8;
    if (!drink.object || drink.handle < 0 || !pool || index >= pool->size || pool->byteMap[index] != (drink.handle & 0xFF))
        return nullptr;
    auto* o = (CObject*)(pool->objects + (size_t)index * kObjectPoolElemSize);
    return (uint32_t)(uintptr_t)o == drink.object && Field<uintptr_t>(o, 0) == kObjectVtable ? o : nullptr;
}

// By name, since a mod may have moved the numbers. -1: this game has no such object.
int ModelByName(const char* name) {
    int index = -1;
    void* info = Call<0x4C5940, void*>(name, &index);    // CModelInfo::GetModelInfo
    int type = info ? CallVirtual<4, uint8_t>(info) : 6;  // 6 a vehicle, 7 a ped
    return index >= 0 && type != 6 && type != 7 ? index : -1;
}

// Where the game itself reads a model's load state (cmp byte [edx*4 + table], 1): limit adjusters move the table.
bool ModelLoaded(int model) {
    return Ref<uint8_t>(ImmAfter(0x47EFFF, {0x80, 0x3C, 0x95}, 0x8E4CD0) + (uintptr_t)model * 0x14) == 1;
}

int BlockByName(const char* blockName) {
    for (int i = 0, n = Ref<int32_t>(0xB4EA30); i < n; ++i)
        if (!_stricmp((const char*)anim::Block(i), blockName)) return i;
    return -1;
}
uint32_t KeyByName(const char* clipName) { return Call<0x53CF30, uint32_t>(clipName); }  // CKeyGen::GetUppercaseKey

// Puts the task into slot 1, which the caller found empty or holding our own task.
bool Respond(CPed* ped, void* task) {
    if (!task) return false;
    CallMethod<0x681AF0>(Manager(ped), task, kResponseSlot, false);  // CTaskManager::SetTask
    return true;
}

}  // namespace

bool NativeGame::Bind() {
    if (api) return true;
    HMODULE client = GetModuleHandleA("coop.asi");
    if (!client) client = GetModuleHandleA("coop.dll");
    if (client) {
        api = ambient::Bind(reinterpret_cast<ambient::GetApi>(
            reinterpret_cast<void*>(GetProcAddress(client, "CoopGetAmbientPedApiV1"))));
        sendModPacket = reinterpret_cast<int(__cdecl*)(uint8_t, uint32_t, const void*, uint32_t)>(
            reinterpret_cast<void*>(GetProcAddress(client, "CoopSendModPacket")));
        setModPacketCb =
            reinterpret_cast<void(__cdecl*)(uint32_t, void(__cdecl*)(uint8_t, uint32_t, const void*, uint32_t))>(
                reinterpret_cast<void*>(GetProcAddress(client, "CoopSetModPacketCallback")));
    }
    if (!api && !missingApiLogged) {
        missingApiLogged = true;
        if (log) {
            std::fprintf(log, "LivelyPeds: ambient ped API v1 unavailable; staying inactive\n");
            std::fflush(log);
        }
    }
    return api != nullptr;
}

void NativeGame::Frame(ambient::Frame* out) {
    *out = {};
    if (Bind()) api->frame(out);
}

void NativeGame::Clock(uint8_t* hour, uint8_t* minute) {
    if (hour) *hour = Ref<uint8_t>(0xB70153);    // CClock::ms_nGameClockHours (LP-54)
    if (minute) *minute = Ref<uint8_t>(0xB70152);  // CClock::ms_nGameClockMinutes (LP-54)
}

uint32_t NativeGame::Enumerate(ambient::Ped* out, uint32_t capacity) {
    return Bind() && out && capacity ? api->enumerate(out, capacity) : 0;
}

bool NativeGame::Resolve(int32_t handle, ambient::Ped* out) { return Bind() && api->resolve(handle, out); }

bool NativeGame::Read(int32_t handle, Look* out) {
    auto* ped = Usable(handle);
    auto* pool = TaskPool();
    if (!ped || !pool) return false;
    *out = {};
    for (int i = 0; i < 5; ++i) out->primary[i] = TypeOf(TaskIn(ped, i));
    for (int i = 0; i < 6; ++i) out->secondary[i] = TypeOf(TaskIn(ped, 5 + i));
    out->response = RefOf(TaskIn(ped, kResponseSlot));
    out->move = ped->MoveState();
    out->model = ped->ModelIndex();
    out->health = ped->Health();
    out->maxHealth = ped->MaxHealth();
    out->armed = ped->ActiveWeapon().type != 0;
    void* walk = TaskIn(ped, 3) ? TaskIn(ped, 3) : TaskIn(ped, 4);
    for (void* t = walk; t; t = CallVirtual<2, void*>(t))  // CTask::GetSubTask
        if (TypeOf(t) == kCrossRoad) out->crossing = true;
    for (auto& r : pedtasks::records)
        if (r.ped == ped && (r.event || (r.task && r.task != walk))) out->scripted = true;
    for (int i = 0; i < pool->size; ++i) out->freeTasks += pool->byteMap[i] < 0;
    out->walkGroup = Field<int32_t>(ped, 0x4D4);
    bool skater = out->walkGroup == kSkateWalkGroup;
    out->hazard = !ped->RwObject() || ped->IsInTheAir() || ped->IsDucking() || ped->InVehicle() ||
                  ped->AttachedTo() != nullptr || ped->TargetedObject() != nullptr || skater ||
                  (ped->PhysicalFlags() & (CPhysical::PF_SUBMERGED_IN_WATER | CPhysical::PF_TOUCHING_WATER));
    out->obstructed = VehicleObstructs(ped);
    return true;
}

bool NativeGame::ClipLoaded(const char* block, const char* clip) {
    return anim::Find(BlockByName(block), KeyByName(clip)) != nullptr;
}

bool NativeGame::Loaded(Clip clip) { return ClipLoaded(probe::BlockName(clip), probe::ClipName(clip)); }

Playing NativeGame::FindClip(int32_t handle, const char* blockName, const char* clipName) {
    auto* ped = Usable(handle);
    if (!ped) return {};
    int block = BlockByName(blockName), b, i;
    uint32_t key = KeyByName(clipName);
    for (void* a = anim::First(ped->RwObject()); a; a = anim::Next(a)) {
        void* h = anim::Hierarchy(a);
        if (anim::Locate(h, b, i) && b == block && anim::NameKey(h) == key && anim::BlendDelta(a) >= 0)
            return {true, anim::CurrentTime(a), anim::TotalTime(h), anim::BlendAmount(a)};
    }
    return {};
}

Playing NativeGame::Find(int32_t handle, Clip clip) {
    return FindClip(handle, probe::BlockName(clip), probe::ClipName(clip));
}

bool NativeGame::Stand(int32_t handle, uint32_t ms) {
    auto* ped = Usable(handle);
    void* task = ped ? Call<0x61A5A0, void*>(0x20) : nullptr;  // CTask::operator new, null when the pool is full
    if (task) CallMethod<0x62F310>(task, (int)ms, false, false, kBlend);  // CTaskSimpleStandStill
    return Respond(ped, task);
}

bool NativeGame::PlayClip(int32_t handle, const char* blockName, const char* clipName) {
    auto* ped = Usable(handle);
    void* task = ped ? Call<0x61A5A0, void*>(0x64) : nullptr;
    // CTaskSimpleRunNamedAnim: partial and fading out at its end. Time -1 plays it through; 0 would end it at once.
    // Never looped, held on its last frame or uninterruptible: it has to end without us.
    if (task)
        CallMethod<0x61A990>(task, clipName, blockName, (int)(anim::F_PARTIAL | 0x8), kBlend, -1, false, false, false,
                             false);
    return Respond(ped, task);
}

bool NativeGame::Play(int32_t handle, Clip clip) {
    return PlayClip(handle, probe::BlockName(clip), probe::ClipName(clip));
}

bool NativeGame::BlendPartial(int32_t handle, const char* blockName, const char* clipName, bool looped) {
    auto* ped = Usable(handle);
    if (!ped || !ped->RwObject()) return false;
    void* h = anim::Find(BlockByName(blockName), KeyByName(clipName));
    if (!h) return false;
    // F_SECONDARY prevents CPed::SetMoveAnim on walking mirrors from fading out our partial overlay.
    uint16_t flags = static_cast<uint16_t>(anim::F_PARTIAL | anim::F_SECONDARY |
                                           (looped ? anim::F_LOOPED : anim::F_AUTO_REMOVE));
    void* a = anim::Blend(ped->RwObject(), h, flags, kBlend);  // LP-56
    if (!a) return false;
    Field<int16_t>(a, 0x0E) = -1;  // clear m_nAnimGroup so Peds.cpp::CaptureAnim replicates partial while walking
    return true;
}

void NativeGame::StopPartial(int32_t handle, const char* blockName, const char* clipName) {
    auto* ped = Usable(handle);
    if (!ped || !ped->RwObject()) return;
    int block = BlockByName(blockName), b = -1, i = -1;
    uint32_t key = KeyByName(clipName);
    for (void* a = anim::First(ped->RwObject()); a; a = anim::Next(a)) {
        void* h = anim::Hierarchy(a);
        if (anim::Locate(h, b, i) && b == block && anim::NameKey(h) == key) anim::FadeOut(a);
    }
}

bool NativeGame::IsRaining() {
    float rain = Ref<float>(0xC81324);  // CWeather::Rain (LP-57)
    int16_t oldW = Ref<int16_t>(0xC81320);
    int16_t newW = Ref<int16_t>(0xC8131C);
    return rain > 0.15f || oldW == 8 || oldW == 16 || newW == 8 || newW == 16;
}

bool NativeGame::ClearOverhead(int32_t handle) {
    auto* ped = Usable(handle);
    if (!ped) return false;
    CVector p = ped->GetPosition();
    CVector from{p.x, p.y, p.z + 1.0f};
    CVector to{p.x, p.y, p.z + 15.0f};
    // CWorld::GetIsLineOfSightClear (LP-58): buildings + objects overhead = sheltered
    return Call<0x56A490, bool>(&from, &to, true, false, false, true, false, false, false);
}

bool NativeGame::PlayerForward(float* fx, float* fy) {
    auto* me = FindPlayerPed(0);  // LP-59
    if (!me) return false;
    float h = me->CurrentRotation();
    if (fx) *fx = -std::sin(h);
    if (fy) *fy = std::cos(h);
    return true;
}

void NativeGame::LogLine(const char* text) {
    if (!log || !text) return;
    std::fprintf(log, "%s\n", text);
    std::fflush(log);
}

void NativeGame::Abort(int32_t handle) {
    auto* ped = Usable(handle);
    void* task = ped ? TaskIn(ped, kResponseSlot) : nullptr;
    if (!task) return;
    CallVirtual<6, bool>(task, ped, 1 /* ABORT_PRIORITY_URGENT */, (void*)nullptr);  // CTask::MakeAbortable
    CallMethod<0x681AF0>(Manager(ped), (void*)nullptr, kResponseSlot, false);
}

bool NativeGame::PropLoaded(const char* modelName) {
    int model = ModelByName(modelName);
    if (model < 0) return false;
    if (ModelLoaded(model)) return true;
    RequestModel(model, 0x8);  // KEEP_IN_MEMORY, as the game asks for its own peds: no shared flag to clear afterwards
    return false;
}

bool NativeGame::DrinkLoaded() { return PropLoaded(kDrinkModel); }

bool NativeGame::GiveProp(int32_t handle, const PropSpec& spec, struct Drink* out) {
    auto* ped = Usable(handle);
    auto* pool = Ref<CPoolHeader*>(addr::ObjectPool);
    int model = ModelByName(spec.modelName), room = 0;
    for (int i = 0; pool && i < pool->size; ++i) room += pool->byteMap[i] < 0;
    if (!ped || Partial(ped) || model < 0 || !ModelLoaded(model) || room <= kFreeObjects) return false;
    void* task = Call<0x61A5A0, void*>(0x3C);
    if (!task) return false;
    auto* o = Call<0x5A1F60, CObject*>(model, false);  // CObject::Create
    if (!o) {
        Call<0x61A5B0>(task);  // CTask::operator delete: nothing was built in it yet
        return false;
    }
    Field<uint8_t>(o, 0x13C) = kScriptObject;
    o->Flags() &= ~1u;  // CEntity::m_bUsesCollision: only to be seen
    o->AreaCode() = ped->AreaCode();
    o->SetPositionRaw(ped->GetPosition());  // in the hand from this frame's drawing on
    CallMethod<0x446F90>(o);                // CEntity::UpdateRW
    CallMethod<0x532B00>(o);                // CEntity::UpdateRwFrame
    Call<0x563220>(o);                      // CWorld::Add
    CVector offset{spec.ox, spec.oy, spec.oz};
    CallMethod<0x6913A0>(task, (CEntity*)o, &offset, spec.bone, spec.boneFlags, kNoAnim, 0, true);  // CTaskSimpleHoldEntity
    if (spec.rotation != 0.0f) Field<float>(task, 0x1C) = spec.rotation;                             // m_fRotation
    CallMethod<0x681B60>(Manager(ped), task, kPartialSlot);                                          // SetTaskSecondary
    *out = {(uint32_t)(uintptr_t)o, Call<0x550020, int>(o), RefOf(task)};
    return true;
}

bool NativeGame::Give(int32_t handle, struct Drink* out) {
    return GiveProp(handle, PropSpec{kDrinkModel, kLeftHand, 0.1f, 0.1f, 0.0f, kOnBone, 0.0f}, out);
}

bool NativeGame::SpotVehicleBlocked(const ambient::Position& pos, float radiusM) {
    auto* pool = Ref<CPoolHeader*>(addr::VehiclePool);
    if (!pool || !pool->objects || !pool->byteMap) return false;
    float r2 = radiusM * radiusM;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = reinterpret_cast<CVehicle*>(pool->objects + static_cast<size_t>(i) * kVehiclePoolElemSize);
        if (!v->IsVehicle()) continue;
        CVector vp = v->GetPosition();
        if (std::fabs(vp.z - pos.z) > 2.5f) continue;
        float dx = pos.x - vp.x, dy = pos.y - vp.y;
        if (dx * dx + dy * dy < r2) return true;
    }
    return false;
}

bool NativeGame::SendModData(uint32_t tag, const void* data, uint32_t len) {
    return Bind() && sendModPacket && sendModPacket(0 /* CH_RELIABLE */, tag, data, len) != 0;
}

bool NativeGame::SetModDataCallback(uint32_t tag, void(__cdecl* cb)(uint8_t, uint32_t, const void*, uint32_t)) {
    if (!Bind() || !setModPacketCb) return false;
    setModPacketCb(tag, cb);
    return true;
}

bool NativeGame::Holds(int32_t handle, const struct Drink& drink) {
    auto* ped = Usable(handle);
    auto* o = ObjectOf(drink);
    void* task = ped ? Partial(ped) : nullptr;
    return o && task && RefOf(task) == drink.hold && Field<void*>(task, 0x08) == o;  // m_pEntityToHold
}

// The hold task's destructor only marks the can for removal, and CWorld::Process looks at moving objects alone; dropped or
// never processed, it is not even marked. So it is always deleted here.
bool NativeGame::TakeBack(int32_t handle, const struct Drink& drink) {
    auto* ped = Usable(handle);
    if (ped && drink.hold.address && RefOf(Partial(ped)) == drink.hold)
        CallMethod<0x681B60>(Manager(ped), (void*)nullptr, kPartialSlot);
    auto* o = ObjectOf(drink);
    if (!o) return false;
    Call<0x563280>(o);     // CWorld::Remove
    CallVirtual<0>(o, 1);  // the destructor, and its pool slot back
    return true;
}

}  // namespace lively
