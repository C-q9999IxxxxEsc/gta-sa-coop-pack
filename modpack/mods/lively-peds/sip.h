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

constexpr int kNoTask = -1, kWander = 912;

// A task in the game's pool: its address and its slot's generation, so a new task at the same address is not ours.
struct TaskRef {
    uint32_t address = 0;
    int stamp = -1;
    bool operator==(const TaskRef&) const = default;
};

struct Look {
    int primary[5] = {kNoTask, kNoTask, kNoTask, kNoTask, kNoTask};    // task types, highest priority first
    int secondary[6] = {kNoTask, kNoTask, kNoTask, kNoTask, kNoTask, kNoTask};
    TaskRef response;       // primary slot 1
    int move = 0;           // eMoveState
    int freeTasks = 0;      // left in the task pool
    bool crossing = false;  // the walk's subtask 227
    bool scripted = false;  // a script's order is pending or running
    bool hazard = false;    // in water, in the air or without a model
};

struct Playing {
    bool found = false;
    float time = 0, total = 0, blend = 0;
};

class Game {
public:
    virtual ~Game() = default;
    virtual void Frame(ambient::Frame* out) = 0;
    virtual bool Resolve(int32_t handle, ambient::Ped* out) = 0;
    virtual bool Read(int32_t handle, Look* out) = 0;
    virtual bool Loaded(Clip clip) = 0;  // asks for the block when it is not
    virtual Playing Find(int32_t handle, Clip clip) = 0;
    // Both put a new task into primary slot 1. False: no room in the pool, and nothing was changed.
    virtual bool Stand(int32_t handle, uint32_t ms) = 0;
    virtual bool Drink(int32_t handle, Clip clip) = 0;
    virtual void Abort(int32_t handle) = 0;  // the task in slot 1: only after a check that it is ours
    virtual void Log(const probe::State& state) = 0;
};

// Why this ped cannot start a sip now, null when it can.
const char* Blocker(const ambient::Frame& frame, const ambient::Ped& ped, const Look& look, bool allowUnannounced = false);

class Sip {
public:
    explicit Sip(Game& game) : game(game) {}
    bool Start(int32_t handle, Clip clip, uint32_t standMs, bool allowUnannounced = false);
    void Tick();
    void Cancel();  // disabled or unloaded: ends our own task, if it is still there
    const probe::State& State() const { return state; }

private:
    Game& game;
    probe::State state{};
    uint32_t world = 0, damageTime = 0;
    uint32_t requestedAt = 0, standAt = 0, clipAt = 0, seenAt = 0, movedAt = 0;  // game time
    uint32_t readyAt = 0;  // the last tick on which nothing blocked it
    bool ready = false, unannounced = false;
    TaskRef task;

    void Prepare(const ambient::Frame& frame, const ambient::Ped& ped, const Look& look);
    void Act(const ambient::Frame& frame, const ambient::Ped& ped, const Look& look);
    bool Adopt();
    void Finish(End why, bool abort = false);
};

}  // namespace lively
