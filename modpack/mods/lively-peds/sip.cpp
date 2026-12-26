#include "sip.h"

#include <algorithm>
#include <cstdio>

namespace lively {
namespace {

constexpr int kStill = 1;                    // PEDMOVE_STILL
constexpr int kRun = 5;                      // PEDMOVE_JOG and faster
constexpr int kCivMale = 4, kCivFemale = 5;  // ePedType
constexpr int kTaskReserve = 50;             // of the 500 tasks in the game's pool
constexpr uint32_t kPrepareMs = 8000;
constexpr uint32_t kSettleMs = 3000;   // from walking to standing, on top of the time asked for
constexpr uint32_t kAppearMs = 1000;   // for the animation of a running task to show
constexpr uint32_t kFrozenMs = 500;
constexpr uint32_t kCalmMs = 5000;     // since the last damage
constexpr float kLastTick = 0.1f;      // the end falls between two ticks: at most this much is added to the last time seen
constexpr float kMinHealthRatio = 0.9f;

bool Usable(const ambient::Frame& f) { return !f.saving && !f.mission && !f.scene && !f.prologue; }
bool Hurt(const Look& look) { return look.primary[0] != kNoTask || look.primary[2] != kNoTask; }

const char* Fail(Reason r, Reason* out) {
    if (out) *out = r;
    return probe::ReasonName(r);
}

const char* CommonBlocker(const ambient::Frame& f, const ambient::Ped& p, const Look& look, bool allowUnannounced,
                          bool prePerform, Reason* reason) {
    if (!Usable(f)) return Fail(Reason::World, reason);
    if (p.id.player || p.id.owner != f.local) return Fail(Reason::NotOurs, reason);
    if (f.online && !p.id.netId && !allowUnannounced) return Fail(Reason::NotAnnounced, reason);
    if (!p.alive) return Fail(Reason::Dead, reason);
    if (p.type != kCivMale && p.type != kCivFemale) return Fail(Reason::NotCivilian, reason);
    if (!p.eligible) return Fail(Reason::Ineligible, reason);
    if (!p.onFoot) return Fail(Reason::Vehicle, reason);
    if (p.area != 0) return Fail(Reason::Interior, reason);
    if ((p.damageTime && f.gameTime - p.damageTime < kCalmMs) ||
        (look.maxHealth > 0 && look.health < look.maxHealth * kMinHealthRatio))
        return Fail(Reason::Hurt, reason);
    if (Hurt(look) || (!prePerform && look.primary[1] != kNoTask)) return Fail(Reason::Reacting, reason);
    if ((look.primary[3] != kNoTask ? look.primary[3] : look.primary[4]) != kWander)
        return Fail(Reason::NotWandering, reason);
    if (!prePerform && look.move >= kRun) return Fail(Reason::Running, reason);
    if (look.crossing) return Fail(Reason::Crossing, reason);
    // attack, duck and partial animation; speech, face and IK do not mind a sip
    if (look.secondary[0] != kNoTask || look.secondary[1] != kNoTask || look.secondary[4] != kNoTask ||
        look.armed) return Fail(Reason::HandsBusy, reason);
    if (look.scripted) return Fail(Reason::Scripted, reason);
    if (look.hazard) return Fail(Reason::Hazard, reason);
    if (look.obstructed) return Fail(Reason::Obstructed, reason);
    if (look.freeTasks < kTaskReserve) return Fail(Reason::TaskPool, reason);
    if (reason) *reason = Reason::Count;
    return nullptr;
}

}  // namespace

const char* Blocker(const ambient::Frame& f, const ambient::Ped& p, const Look& look, bool allowUnannounced,
                    Reason* reason) {
    return CommonBlocker(f, p, look, allowUnannounced, false, reason);
}

const char* PrePerformBlocker(const ambient::Frame& f, const ambient::Ped& p, const Look& look, bool allowUnannounced,
                              Reason* reason) {
    return CommonBlocker(f, p, look, allowUnannounced, true, reason);
}

bool Sip::Start(int32_t handle, Clip clip, uint32_t standMs, bool allowUnannounced, probe::Fault asked) {
    ambient::Frame f{};
    ambient::Ped p{};
    if (state.phase != Phase::Idle || drink.object) return false;
    game.Frame(&f);
    if (!f.ready || f.restarting || !game.Resolve(handle, &p)) return false;
    Look initial{};
    int initialModel = game.Read(handle, &initial) ? initial.model : -1;
    probe::State last = state;
    state = {};
    state.size = sizeof(state);
    state.sequence = last.sequence + 1;
    state.drinksMade = last.drinksMade;
    state.drinksRemoved = last.drinksRemoved;
    state.drinksGone = last.drinksGone;
    state.drink = -1;
    fault = asked;
    state.phase = Phase::Prepare;
    state.clip = clip;
    state.handle = handle;
    state.netId = p.id.netId;
    state.owner = p.id.owner;
    state.loadedAtStart = game.Loaded(clip);
    game.DrinkLoaded();
    state.standMs = standMs;  // the time asked for until it is measured
    world = f.world;
    requestedAt = f.gameTime;
    model = initialModel;
    ready = false;
    unannounced = allowUnannounced;
    reachedAct = false;
    lastReason = Reason::Count;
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

bool Sip::Ours(const ambient::Frame& f) {
    ambient::Ped p{};
    Look look;
    return f.ready && !f.restarting && task.address && game.Resolve(state.handle, &p) && p.id.owner == f.local &&
           !p.id.player && p.alive && game.Read(state.handle, &look) && look.response == task &&
           (model < 0 || look.model < 0 || look.model == model);
}

// After every end, also without a ped: it may have died, left, or belong to another player by now. While a world is torn
// down nothing is touched. Afterwards the can's handle is out of date and TakeBack finds nothing.
bool Sip::Clear(const ambient::Frame& f) {
    if (!drink.object) return true;
    if (f.restarting) return false;
    if (fault != probe::Fault::KeepDrink) ++(game.TakeBack(state.handle, drink) ? state.drinksRemoved : state.drinksGone);
    drink = {};
    state.drinkOut = false;
    game.Log(state);
    return true;
}

void Sip::Tick() {
    if (state.phase == Phase::Idle && !drink.object) return;
    ambient::Frame f{};
    game.Frame(&f);
    if (state.phase != Phase::Idle) Step(f);
    if (state.phase == Phase::Idle) Clear(f);
}

void Sip::Step(const ambient::Frame& f) {
    // The number changes with a new game, and also when a player leaves or starts over: then the ped and our tasks are
    // still there, and end now.
    if (!f.ready || f.restarting || f.world != world) return Finish(End::WorldChanged, Ours(f));
    ambient::Ped p{};
    // The ID comes and goes with the other players' distance, also during a sip: from or to 0 it is the same ped (its
    // handle has a generation, and we also verify model stability), and its next ID is a new one.
    if (!game.Resolve(state.handle, &p) || p.id.owner != state.owner || p.id.owner != f.local || p.id.player || !p.alive ||
        (state.netId && p.id.netId && p.id.netId != state.netId)) return Finish(End::Lost);
    state.netId = p.id.netId;
    Look look;
    if (!game.Read(state.handle, &look)) return Finish(End::Lost);
    if (model >= 0 && look.model >= 0 && look.model != model) return Finish(End::Lost);
    if (model < 0 && look.model >= 0) model = look.model;
    // Distinguish m_giveAway / fade-out / script takeover (ped is still alive and ours, but Peds::Ambient is false)
    // from destruction: abort our own task cleanly if still in slot 1, and release our can before handover.
    if (state.phase != Phase::Prepare && !p.eligible) return Finish(End::Lost, look.response == task && task.address != 0);
    if (state.phase == Phase::Prepare) Prepare(f, p, look);
    else Act(f, p, look);
}

void Sip::Prepare(const ambient::Frame& f, const ambient::Ped& p, const Look& look) {
    state.prepareMs = f.gameTime - requestedAt;
    Reason r = Reason::Count;
    const char* why = Blocker(f, p, look, unannounced, &r);
    if (!why && !game.Loaded(state.clip)) {
        why = probe::ReasonName(Reason::ClipLoading);
        r = Reason::ClipLoading;
    }
    if (!why && !game.DrinkLoaded()) {
        why = probe::ReasonName(Reason::DrinkLoading);
        r = Reason::DrinkLoading;
    }
    lastReason = r;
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
    reachedAct = true;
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
        if (look.move > kStill || state.slotMs < state.standMs || !game.Loaded(state.clip) ||
            !game.DrinkLoaded()) return;
        // Recheck identity, authority, task and space immediately before performance (creating the can and clip).
        Reason r = Reason::Count;
        if (const char* why = PrePerformBlocker(f, p, look, unannounced, &r)) {
            lastReason = r;
            std::snprintf(state.blocker, sizeof(state.blocker), "%s", why);
            return Finish(End::NotReady, true);
        }
        // The can first: no clip without it.
        if (!game.Give(state.handle, &drink)) return Finish(End::NoDrink, true);
        state.drink = drink.handle;
        state.drinkOut = true;
        ++state.drinksMade;
        if (!game.Holds(state.handle, drink)) return Finish(End::NoDrink, true);
        if (!game.Play(state.handle, state.clip) || !Adopt()) return Finish(End::NotAssigned, Ours(f));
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
    if (!game.Holds(state.handle, drink)) return Finish(End::DrinkLost, true);
    if (!state.clipTotal && f.gameTime - clipAt >= kAppearMs) return Finish(End::NoClip, true);
    if (state.clipTotal > 0 && f.gameTime - movedAt >= kFrozenMs) return Finish(End::Frozen, true);
}

bool Sip::Cancel() {
    if (state.phase == Phase::Idle && !drink.object) return true;
    ambient::Frame f{};
    game.Frame(&f);
    if (state.phase != Phase::Idle) Finish(End::Unavailable, Ours(f));
    return Clear(f);
}

}  // namespace lively
