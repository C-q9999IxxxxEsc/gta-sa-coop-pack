#pragma once
// One interruptible sip on a civilian this game owns. The decisions only: every native access is behind Game, so the
// native tests run the same code against a fake (modpack/tests/test_lively_peds.cpp).
#include <cstdint>

#include "AmbientPedApi.h"
#include "lively_probe.h"

namespace lively {

using probe::Clip;
using probe::End;
using probe::Phase;
using probe::Reason;

constexpr int kNoTask = -1, kWander = 912;

// A task in the game's pool: its address and its slot's generation, so a new task at the same address is not ours.
struct TaskRef {
    uint32_t address = 0;
    int stamp = -1;
    bool operator==(const TaskRef&) const = default;
};

// The can in the hand. The object is ours until we delete it. The hold task belongs to the game once it is in its slot:
// it may let go of the can, or mark it for removal, without telling us.
struct Drink {
    uint32_t object = 0;
    int32_t handle = -1;  // carries the pool slot's generation
    TaskRef hold;         // in the secondary slot for partial animations
};

struct Look {
    int primary[5] = {kNoTask, kNoTask, kNoTask, kNoTask, kNoTask};    // task types, highest priority first
    int secondary[6] = {kNoTask, kNoTask, kNoTask, kNoTask, kNoTask, kNoTask};
    TaskRef response;       // primary slot 1
    int move = 0;           // eMoveState
    int walkGroup = 0;      // CPed+0x4D4 m_nAnimGroup (gait preservation check)
    int freeTasks = 0;      // left in the task pool
    int model = -1;         // CEntity+0x22, for identity stability across handle/pool lifetime
    float health = 100.0f;  // CPed+0x540
    float maxHealth = 100.0f;  // CPed+0x544
    bool crossing = false;  // the walk's subtask 227
    bool armed = false;     // a weapon in the hand
    bool scripted = false;  // a script's order is pending or running
    bool hazard = false;    // in water, in the air, ducking, attached, targeted, skater or without a model
    bool obstructed = false;  // vehicle too close or approaching the spot
};

struct Playing {
    bool found = false;
    float time = 0, total = 0, blend = 0;
};

struct PropSpec {
    const char* modelName = "CJ_JUICE_CAN";
    uint8_t bone = 5;  // ePedNode (5 = left hand, 6 = right hand)
    float ox = 0.1f, oy = 0.1f, oz = 0.0f;
    uint8_t boneFlags = 0x10;  // 0x10 = bone-local axes, 0x00 = ped-upright + rotation
    float rotation = 0.0f;     // CTaskSimpleHoldEntity::m_fRotation (+0x1C, radians)
};

class Game {
public:
    virtual ~Game() = default;
    virtual void Frame(ambient::Frame* out) = 0;
    virtual void Clock(uint8_t* hour, uint8_t* minute) {
        if (hour) *hour = 12;
        if (minute) *minute = 0;
    }
    virtual uint32_t Enumerate(ambient::Ped* out, uint32_t capacity) = 0;
    virtual bool Resolve(int32_t handle, ambient::Ped* out) = 0;
    virtual bool Read(int32_t handle, Look* out) = 0;
    virtual bool Loaded(Clip clip) = 0;  // asks for the block when it is not
    virtual Playing Find(int32_t handle, Clip clip) = 0;
    // Both put a new task into primary slot 1. False: no room in the pool, and nothing was changed.
    virtual bool Stand(int32_t handle, uint32_t ms) = 0;
    virtual bool Play(int32_t handle, Clip clip) = 0;
    virtual void Abort(int32_t handle) = 0;  // the task in slot 1: only after a check that it is ours
    virtual bool DrinkLoaded() = 0;          // asks for the model when it is not
    virtual bool Give(int32_t handle, Drink* out) = 0;  // false: nothing was made
    virtual bool Holds(int32_t handle, const Drink& drink) = 0;
    // Deletes the can wherever it is, and empties the secondary slot if our hold task is still in it. Needs no ped, and
    // compares object, generation and task itself. False: the can was gone already.
    virtual bool TakeBack(int32_t handle, const Drink& drink) = 0;
    virtual void Log(const probe::State& state) = 0;

    // Extended hooks for T6 prototype routines (default to drink equivalents for backward compatibility in tests).
    virtual bool ClipLoaded(const char*, const char*) { return Loaded(Clip::VendDrink2); }
    virtual Playing FindClip(int32_t handle, const char*, const char*) { return Find(handle, Clip::VendDrink2); }
    virtual bool PlayClip(int32_t handle, const char*, const char*) { return Play(handle, Clip::VendDrink2); }
    virtual bool BlendPartial(int32_t, const char*, const char*, bool) { return true; }
    virtual void StopPartial(int32_t, const char*, const char*) {}
    virtual bool IsRaining() { return false; }
    virtual bool ClearOverhead(int32_t) { return true; }
    virtual bool PlayerForward(float*, float*) { return false; }
    virtual void LogLine(const char*) {}
    virtual bool PropLoaded(const char*) { return DrinkLoaded(); }
    virtual bool GiveProp(int32_t handle, const PropSpec&, Drink* out) { return Give(handle, out); }
    virtual bool SpotVehicleBlocked(const ambient::Position&, float) { return false; }
    virtual bool SendModData(uint32_t, const void*, uint32_t) { return false; }
};

// Why this ped cannot start a sip now, null when it can.
const char* Blocker(const ambient::Frame& frame, const ambient::Ped& ped, const Look& look,
                    bool allowUnannounced = false, Reason* reason = nullptr);

// Recheck immediately before performing (in Phase::Stand, right before Give+Play): slot 1 holds our own stand task and
// the ped is standing still; every other safety invariant must still hold.
const char* PrePerformBlocker(const ambient::Frame& frame, const ambient::Ped& ped, const Look& look,
                              bool allowUnannounced = false, Reason* reason = nullptr);

class Sip {
public:
    explicit Sip(Game& game) : game(game) {}
    bool Start(int32_t handle, Clip clip, uint32_t standMs, bool allowUnannounced = false,
               probe::Fault fault = probe::Fault::None);
    void Tick();
    // Disabled or unloaded, on the game thread: ends our own task if it is still there, and removes the can. False: the
    // world is being torn down, and that removes the can.
    bool Cancel();
    const probe::State& State() const { return state; }
    bool Active() const { return state.phase != Phase::Idle; }
    bool DrinkOut() const { return drink.object != 0; }
    int Model() const { return model; }
    bool ReachedAct() const { return reachedAct; }
    Reason LastBlockerReason() const { return lastReason; }

private:
    Game& game;
    probe::State state{};
    uint32_t world = 0, damageTime = 0;
    uint32_t requestedAt = 0, standAt = 0, clipAt = 0, seenAt = 0, movedAt = 0;  // game time
    uint32_t readyAt = 0;  // the last tick on which nothing blocked it
    int model = -1;
    bool ready = false, unannounced = false, reachedAct = false;
    Reason lastReason = Reason::Count;
    TaskRef task;
    Drink drink;
    probe::Fault fault = probe::Fault::None;

    void Step(const ambient::Frame& frame);
    void Prepare(const ambient::Frame& frame, const ambient::Ped& ped, const Look& look);
    void Act(const ambient::Frame& frame, const ambient::Ped& ped, const Look& look);
    bool Adopt();
    void Finish(End why, bool abort = false);
    bool Ours(const ambient::Frame& frame);   // the same living ped, still this game's, with our task in slot 1
    bool Clear(const ambient::Frame& frame);  // removes the can; false: not now
};

}  // namespace lively
