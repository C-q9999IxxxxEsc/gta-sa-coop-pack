#include "sip.h"

#include <algorithm>
#include <cstdio>

namespace lively {
namespace {

constexpr int kStill = 1;                    // PEDMOVE_STILL
constexpr int kCivMale = 4, kCivFemale = 5;  // ePedType
constexpr int kTaskReserve = 50;             // of the 500 tasks in the game's pool
constexpr uint32_t kPrepareMs = 8000;
constexpr uint32_t kSettleMs = 3000;   // from walking to standing, on top of the time asked for
constexpr uint32_t kAppearMs = 1000;   // for the animation of a running task to show
constexpr uint32_t kFrozenMs = 500;
constexpr uint32_t kCalmMs = 5000;     // since the last damage
constexpr float kLastTick = 0.1f;      // the end falls between two ticks: at most this much is added to the last time seen

bool Usable(const ambient::Frame& f) { return !f.saving && !f.mission && !f.scene && !f.prologue; }
bool Hurt(const Look& look) { return look.primary[0] != kNoTask || look.primary[2] != kNoTask; }

}  // namespace

const char* Blocker(const ambient::Frame& f, const ambient::Ped& p, const Look& look, bool allowUnannounced) {
    if (!Usable(f)) return "world";
    if (p.id.player || p.id.owner != f.local) return "not ours";
    if (f.online && !p.id.netId && !allowUnannounced) return "not announced";
    if (!p.alive) return "dead";
    if (!p.eligible || (p.type != kCivMale && p.type != kCivFemale)) return "not a civilian";
    if (!p.onFoot) return "vehicle";
    if (p.area != 0) return "interior";
    if (p.damageTime && f.gameTime - p.damageTime < kCalmMs) return "hurt";
    if (look.primary[0] != kNoTask || look.primary[1] != kNoTask || look.primary[2] != kNoTask) return "reacting";
    if ((look.primary[3] != kNoTask ? look.primary[3] : look.primary[4]) != kWander) return "not wandering";
    if (look.crossing) return "crossing";
    // attack, duck and partial animation; speech, face and IK do not mind a sip
    if (look.secondary[0] != kNoTask || look.secondary[1] != kNoTask || look.secondary[4] != kNoTask) return "hands busy";
    if (look.scripted) return "script";
    if (look.hazard) return "hazard";
    if (look.freeTasks < kTaskReserve) return "task pool";
    return nullptr;
}

bool Sip::Start(int32_t handle, Clip clip, uint32_t standMs, bool allowUnannounced) {
    ambient::Frame f{};
    ambient::Ped p{};
    if (state.phase != Phase::Idle) return false;
    game.Frame(&f);
    if (!f.ready || f.restarting || !game.Resolve(handle, &p)) return false;
    uint32_t sequence = state.sequence + 1;
    state = {};
    state.size = sizeof(state);
    state.sequence = sequence;
    state.phase = Phase::Prepare;
    state.clip = clip;
    state.handle = handle;
    state.netId = p.id.netId;
    state.owner = p.id.owner;
    state.loadedAtStart = game.Loaded(clip);
    state.standMs = standMs;  // the time asked for until it is measured
    world = f.world;
    requestedAt = f.gameTime;
    ready = false;
    unannounced = allowUnannounced;
    task = {};
    game.Log(state);
    return true;
}

void Sip::Finish(End why, bool abort) {
    if (abort) game.Abort(state.handle);
    state.end = why;
    state.phase = Phase::Idle;
    task = {};
    game.Log(state);
}

// SetTask returns nothing: read back what is in the slot.
bool Sip::Adopt() {
    Look look;
    if (!game.Read(state.handle, &look) || !look.response.address || look.response == task) return false;
    task = look.response;
    return true;
}

void Sip::Tick() {
    if (state.phase == Phase::Idle) return;
    ambient::Frame f{};
    game.Frame(&f);
    // Another world: the handle and the task may name something else. Touch nothing.
    if (!f.ready || f.restarting || f.world != world) return Finish(End::WorldChanged);
    ambient::Ped p{};
    // The ID comes and goes with the other players' distance, also during a sip: from or to 0 it is the same ped (its
    // handle has a generation), and its next ID is a new one.
    if (!game.Resolve(state.handle, &p) || p.id.owner != state.owner || p.id.owner != f.local || p.id.player || !p.alive ||
        (state.netId && p.id.netId && p.id.netId != state.netId)) return Finish(End::Lost);
    state.netId = p.id.netId;
    Look look;
    if (!game.Read(state.handle, &look)) return Finish(End::Lost);
    if (state.phase == Phase::Prepare) Prepare(f, p, look);
    else Act(f, p, look);
}

void Sip::Prepare(const ambient::Frame& f, const ambient::Ped& p, const Look& look) {
    state.prepareMs = f.gameTime - requestedAt;
    const char* why = Blocker(f, p, look, unannounced);
    if (!why && !game.Loaded(state.clip)) why = "clip loading";
    std::snprintf(state.blocker, sizeof(state.blocker), "%s", why ? why : "");
    if (why) {
        ready = false;
        if (state.prepareMs >= kPrepareMs) Finish(End::NotReady);
        return;
    }
    // GTA forgets its last temporary event only on a tick that finds slot 1 empty. Filled in the same gap, our task
    // would let it compare later events with that old one and drop them.
    if (!ready || f.gameTime == readyAt) {
        if (!ready) readyAt = f.gameTime;
        ready = true;
        return;
    }
    uint32_t hold = state.standMs;
    if (!game.Stand(state.handle, hold + kSettleMs) || !Adopt()) return Finish(End::NotAssigned);
    damageTime = p.damageTime;
    standAt = f.gameTime;
    state.phase = Phase::Stand;
    game.Log(state);
}

void Sip::Act(const ambient::Frame& f, const ambient::Ped& p, const Look& look) {
    state.slotMs = f.gameTime - standAt;
    bool ours = look.response == task;
    bool danger = Hurt(look) || p.damageTime != damageTime;

    if (state.phase == Phase::Stand) {
        if (!ours) return Finish(danger ? End::Danger : look.response.address ? End::Replaced : End::StandEnded);
        if (danger) return Finish(End::Danger, true);
        if (!Usable(f)) return Finish(End::Unavailable, true);
        // Standing first: the named animation's task does not stop a walker, and the block must still be in memory now.
        if (look.move > kStill || state.slotMs < state.standMs || !game.Loaded(state.clip)) return;
        if (!game.Drink(state.handle, state.clip) || !Adopt()) return Finish(End::NotAssigned, true);
        state.standMs = state.slotMs;
        clipAt = seenAt = movedAt = f.gameTime;
        state.phase = Phase::Drink;
        game.Log(state);
        return;
    }

    auto clip = game.Find(state.handle, state.clip);
    if (ours && clip.found) {
        if (clip.time > state.clipTime) movedAt = f.gameTime;
        state.clipTime = std::max(state.clipTime, clip.time);
        state.clipTotal = clip.total;
        seenAt = f.gameTime;
    }
    if (!ours) {
        // Its slot is free or taken. Only the animation's own clock says whether the sip was finished.
        float last = std::min((f.gameTime - seenAt) / 1000.0f, kLastTick);
        bool finished = state.clipTotal > 0 && state.clipTime + last >= state.clipTotal - 0.01f;
        state.reactedAfterEnd = finished && (danger || look.response.address);
        return Finish(finished ? End::Completed : danger ? End::Danger : look.response.address ? End::Replaced : End::Cut);
    }
    if (danger) return Finish(End::Danger, true);
    if (!Usable(f)) return Finish(End::Unavailable, true);
    if (!state.clipTotal && f.gameTime - clipAt >= kAppearMs) return Finish(End::NoClip, true);
    if (state.clipTotal > 0 && f.gameTime - movedAt >= kFrozenMs) return Finish(End::Frozen, true);
}

void Sip::Cancel() {
    if (state.phase == Phase::Idle) return;
    ambient::Frame f{};
    game.Frame(&f);
    if (!f.ready || f.restarting || f.world != world) return Finish(End::WorldChanged);
    ambient::Ped p{};
    Look look;
    bool ours = task.address && game.Resolve(state.handle, &p) && p.id.owner == f.local && p.alive &&
                game.Read(state.handle, &look) && look.response == task;
    Finish(End::Unavailable, ours);
}

}  // namespace lively
