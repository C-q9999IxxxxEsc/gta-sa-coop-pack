// The decisions of the sip against a fake game. The negative controls matter most: a frozen animation, an early cut and a
// walker that is still standing must never count as a finished sip.
#include <cassert>
#include <cstring>
#include <vector>

#include "NativeCases.h"
#include "sip.h"

using namespace lively;

namespace {

struct Fake final : Game {
    enum Kind { Nothing, Standing, Drinking, Foreign };
    ambient::Frame frame{};
    ambient::Ped ped{};
    Look look;
    Kind kind = Nothing;
    bool resolves = true, loaded = true, room = true, appears = true, advances = true, takes = true;
    // the can: in the world, in the hold task, and that task in its slot are three things
    bool drinkLoaded = true, drinkRoom = true, inWorld = false, inHand = false;
    Drink can;
    int made = 0, deleted = 0, slotsEmptied = 0;
    float time = 0, total = 3.33f;
    uint32_t standUntil = 0;
    int stands = 0, drinks = 0, aborts = 0, reads = 0, nextStamp = 0;

    Fake() {
        frame.world = 1;
        frame.gameTime = 10000;
        frame.ready = frame.online = 1;
        ped.id = {77, 5, 0, 0};
        ped.type = 4;
        ped.alive = ped.eligible = ped.onFoot = 1;
        look.primary[4] = kWander;
        look.move = 4;
        look.freeTasks = 400;
    }
    void Put(Kind what, int type) {
        kind = what;
        look.primary[1] = type;
        look.response = {0x1000, ++nextStamp};  // always the same address: only the generation tells them apart
    }
    void Empty() {
        kind = Nothing;
        look.primary[1] = kNoTask;
        look.response = {};
    }
    void Frame(ambient::Frame* out) override { *out = frame; }
    bool Resolve(int32_t handle, ambient::Ped* out) override {
        *out = ped;
        return resolves && handle == 77;
    }
    bool Read(int32_t, Look* out) override {
        ++reads;
        *out = look;
        return true;
    }
    bool Loaded(Clip) override { return loaded; }
    Playing Find(int32_t, Clip) override { return {kind == Drinking && appears, time, total, 1}; }
    bool Stand(int32_t, uint32_t ms) override {
        if (!room) return false;
        ++stands;
        if (takes) Put(Standing, 203);
        standUntil = frame.gameTime + ms;
        return true;
    }
    bool Play(int32_t, Clip) override {
        assert(inWorld && inHand);  // never an empty-handed sip
        if (!room) return false;
        ++drinks;
        Put(Drinking, 401);
        time = 0;
        return true;
    }
    void Abort(int32_t) override {
        assert(kind != Foreign);
        ++aborts;
        Empty();
    }
    void Log(const probe::State&) override {}
    bool DrinkLoaded() override { return drinkLoaded; }
    bool Give(int32_t, Drink* out) override {
        if (!drinkRoom) return false;
        assert(!inWorld && look.secondary[4] == kNoTask);
        ++made;
        inWorld = inHand = true;
        look.secondary[4] = 307;
        *out = can = {0x2000, made << 8 | made, {0x3000, ++nextStamp}};  // one address again and again, as in the pools
        return true;
    }
    bool Holds(int32_t, const Drink& d) override { return inWorld && inHand && d.handle == can.handle; }
    bool TakeBack(int32_t, const Drink& d) override {
        assert(!frame.restarting);
        if (d.hold == can.hold && look.secondary[4] == 307) look.secondary[4] = kNoTask, ++slotsEmptied;
        inHand = false;
        if (!inWorld || d.object != can.object || d.handle != can.handle) return false;
        inWorld = false;
        ++deleted;
        return true;
    }
    // Another script's thing now lies at our can's address, and its hold task in our slot.
    void Recycle() {
        inWorld = inHand = true;
        look.secondary[4] = 307;
        can.handle += 0x100;
        can.hold.stamp = ++nextStamp;
    }

    // the game's own part of a tick
    void Process(uint32_t ms) {
        frame.gameTime += ms;
        if (kind == Standing) {
            look.move = 1;
            if (frame.gameTime >= standUntil) Empty();
        } else if (kind == Drinking && advances) {
            time += ms / 1000.0f;
            if (time >= total) Empty();
        } else if (kind == Nothing) {
            look.move = 4;
        }
    }
};

struct Run {
    Fake game;
    Sip sip{game};
    explicit Run(uint32_t standMs = 0, probe::Fault fault = probe::Fault::None) {
        assert(sip.Start(77, Clip::VendDrink2, standMs, false, fault));
    }
    ~Run() { if (checkDrink) assert(!game.inWorld && !State().drinkOut && Counted()); }  // whatever a case did
    bool Counted() { return State().drinksMade == State().drinksRemoved + State().drinksGone; }
    bool checkDrink = true;
    const probe::State& State() { return sip.State(); }
    void Tick(uint32_t ms = 33) {
        game.Process(ms);
        sip.Tick();
    }
    void Until(Phase phase, int ticks = 400) {
        while (State().phase != phase && ticks--) Tick();
        assert(State().phase == phase);
    }
    void Ends(End why) {
        Until(Phase::Idle);
        if (State().end != why) std::fprintf(stderr, "expected end %d, got %d\n", int(why), int(State().end));
        assert(State().end == why);
    }
};

void Completes() {
    Run run;
    run.Ends(End::Completed);
    assert(run.State().clipTime > 3.2f && run.State().slotMs > 3300 && run.game.aborts == 0);
    assert(run.game.stands == 1 && run.game.drinks == 1 && run.game.look.primary[4] == kWander);
    // a slow frame at the end is still the end
    Run slow;
    slow.Until(Phase::Drink);
    while (slow.game.time < 3.24f) slow.Tick();
    slow.Tick(100);
    slow.Ends(End::Completed);
}

void TwoTicks() {
    Run run;
    run.sip.Tick();
    run.sip.Tick();  // the clock stands still: the same tick for the game
    assert(run.game.stands == 0);
    run.Tick();
    assert(run.game.stands == 1);
    Run gap;
    gap.Tick();
    gap.game.Put(Fake::Foreign, 1300);
    gap.Tick();
    gap.game.Empty();
    gap.Tick();
    assert(gap.game.stands == 0);  // the gap starts over
    gap.Tick();
    assert(gap.game.stands == 1);
}

void Frozen() {
    Run run;
    run.game.advances = false;
    run.Ends(End::Frozen);
    assert(run.game.aborts == 1);
    Run missing;
    missing.game.appears = false;
    missing.Ends(End::NoClip);
}

void Danger() {
    for (int slot : {0, 2}) {
        for (Phase phase : {Phase::Stand, Phase::Drink}) {
            // our task stays under a physical response, and goes with any other one
            Run run(500);
            run.Until(phase);
            run.Tick();
            run.game.look.primary[slot] = 500;
            if (slot == 2) run.game.Empty();
            run.Ends(End::Danger);
            assert(run.game.aborts == (slot == 0) && run.game.look.primary[slot] == 500);
        }
    }
    Run hurt;
    hurt.Until(Phase::Drink);
    hurt.game.ped.damageTime = hurt.game.frame.gameTime;
    hurt.Ends(End::Danger);
}

void Replaced() {
    Run run;
    run.Until(Phase::Drink);
    run.game.Put(Fake::Foreign, 401);  // the same address and type as ours
    run.Ends(End::Replaced);
    assert(run.game.aborts == 0 && run.game.kind == Fake::Foreign);
}

void EarlyCut() {
    Run run;
    run.Until(Phase::Drink);
    while (run.game.time < 0.5f) run.Tick();
    run.game.Empty();
    run.Ends(End::Cut);
    assert(run.State().clipTime < 0.6f);
    // cut, and the ped goes on standing for as long as the clip would have lasted
    Run standing;
    standing.Until(Phase::Drink);
    while (standing.game.time < 0.5f) standing.Tick();
    standing.game.Put(Fake::Foreign, 203);
    standing.Ends(End::Replaced);
    Run stand(1000);
    stand.Until(Phase::Stand);
    stand.game.Empty();
    stand.Ends(End::StandEnded);
    assert(stand.game.drinks == 0);
}

void Identity() {
    for (int change = 0; change < 5; ++change) {
        Run run;
        run.Until(Phase::Drink);
        if (change == 0) run.game.resolves = false;
        if (change == 1) run.game.ped.id.owner = 1;
        if (change == 2) run.game.ped.id.netId = 9;
        if (change == 3) run.game.ped.alive = 0;
        if (change == 4) ++run.game.frame.world;
        int reads = run.game.reads;
        run.Ends(change == 4 ? End::WorldChanged : End::Lost);
        // a ped no longer ours is not touched; when only a player left, ours still is, and stops
        assert(run.game.aborts == (change == 4) && (change == 4 || run.game.reads == reads));
        assert(run.game.deleted == 1);  // the can goes in the same tick, whoever has the ped
    }
    // a new world in which something else has the ped's handle, or nothing has
    for (bool resolves : {false, true}) {
        Run run;
        run.Until(Phase::Drink);
        ++run.game.frame.world;
        run.game.resolves = resolves;
        run.game.Put(Fake::Foreign, 401);
        run.Ends(End::WorldChanged);
        assert(run.game.aborts == 0);
    }
    // the other player goes away and comes back: no ID, then a new one, on the same ped
    Run distance;
    distance.Until(Phase::Drink);
    distance.game.ped.id.netId = 0;
    distance.Tick();
    distance.game.ped.id.netId = 9;
    distance.Ends(End::Completed);
    assert(distance.State().netId == 9);
}

void Refusals() {
    Run cold;
    cold.game.loaded = false;
    cold.Ends(End::NotReady);
    assert(cold.game.stands == 0 && !std::strcmp(cold.State().blocker, "clip loading"));
    Run late;
    late.game.loaded = false;
    for (int i = 0; i < 30; ++i) late.Tick();
    late.game.loaded = true;
    late.Ends(End::Completed);
    Run full;
    full.game.room = false;
    full.Ends(End::NotAssigned);
    Run ignored;
    ignored.game.takes = false;
    ignored.Ends(End::NotAssigned);

    Fake f;
    assert(!Blocker(f.frame, f.ped, f.look));
    auto blocked = [](auto change, const char* why) {
        Fake g;
        change(g);
        const char* got = Blocker(g.frame, g.ped, g.look);
        if (!got || std::strcmp(got, why)) std::fprintf(stderr, "expected '%s', got '%s'\n", why, got ? got : "-");
        assert(got && !std::strcmp(got, why));
    };
    blocked([](Fake& g) { g.frame.mission = 1; }, "world");
    blocked([](Fake& g) { g.ped.id.owner = 1; }, "not ours");
    blocked([](Fake& g) { g.ped.id.netId = 0; }, "not announced");
    Fake alone;
    alone.ped.id.netId = 0;
    assert(!Blocker(alone.frame, alone.ped, alone.look, true));
    blocked([](Fake& g) { g.ped.type = 6; }, "not a civilian");
    blocked([](Fake& g) { g.ped.eligible = 0; }, "not a civilian");
    blocked([](Fake& g) { g.ped.onFoot = 0; }, "vehicle");
    blocked([](Fake& g) { g.ped.damageTime = 9000; }, "hurt");
    blocked([](Fake& g) { g.look.primary[3] = 1204; }, "not wandering");
    blocked([](Fake& g) { g.look.secondary[4] = 307; }, "hands busy");
    blocked([](Fake& g) { g.look.armed = true; }, "hands busy");
    blocked([](Fake& g) { g.look.crossing = true; }, "crossing");
    blocked([](Fake& g) { g.look.freeTasks = 10; }, "task pool");
    Fake released;
    released.look.primary[3] = kWander;
    released.look.primary[4] = 203;
    assert(!Blocker(released.frame, released.ped, released.look));
}

void Stops() {
    Run run;
    run.Until(Phase::Drink);
    run.game.frame.mission = 1;
    run.Ends(End::Unavailable);
    assert(run.game.aborts == 1);
    Run off;
    off.Until(Phase::Drink);
    off.sip.Cancel();
    assert(off.State().end == End::Unavailable && off.game.aborts == 1);
    Run foreign;
    foreign.Until(Phase::Drink);
    foreign.game.Put(Fake::Foreign, 401);
    foreign.sip.Cancel();
    assert(foreign.game.aborts == 0);
}

// The can appears with the clip, and goes in the tick that ends the sip.
void OneDrink() {
    Run run(500);
    run.Until(Phase::Stand);
    run.Tick();
    assert(run.game.made == 0);
    run.Until(Phase::Drink);
    assert(run.game.made == 1 && run.State().drinkOut && run.State().drink == run.game.can.handle);
    run.Ends(End::Completed);
    assert(run.game.deleted == 1 && run.game.look.secondary[4] == kNoTask);
    for (int i = 2; i < 100; ++i) {  // again and again on the same addresses
        run.game.Process(6000);
        assert(run.sip.Start(77, Clip::VendDrink2, 0));
        run.Ends(End::Completed);
        assert(run.game.made == i && run.game.deleted == i);
    }
    // cut in the raise, at the mouth, on the way down and in the quiet end
    for (float at : {0.05f, 0.5f, 1.3f, 3.0f}) {
        Run cut;
        cut.Until(Phase::Drink);
        while (cut.game.time < at) cut.Tick();
        cut.game.look.primary[2] = 911;
        cut.game.Empty();
        cut.Tick();
        assert(cut.State().end == End::Danger && cut.game.deleted == 1 && cut.game.look.primary[2] == 911);
    }
}

void DrinkMissing() {
    Run none;  // this game has no such model: the walker is left alone
    none.game.drinkLoaded = false;
    none.Ends(End::NotReady);
    assert(none.game.stands == 0 && !std::strcmp(none.State().blocker, "drink loading"));
    Run evicted(500);  // it went out of memory again while the walker came to a stop
    evicted.Until(Phase::Stand);
    evicted.game.drinkLoaded = false;
    evicted.Ends(End::StandEnded);
    assert(evicted.game.drinks == 0 && evicted.game.made == 0);
    Run full;
    full.game.drinkRoom = false;
    full.Ends(End::NoDrink);
    assert(full.game.drinks == 0 && full.game.aborts == 1);
    Run noTask;  // the can is made, then no task for the clip
    noTask.Until(Phase::Stand);
    noTask.game.room = false;
    noTask.Ends(End::NotAssigned);
    assert(noTask.game.made == 1 && noTask.game.deleted == 1);
}

// The hold task is the game's: it can drop the can, end and take it along, or make room for another's.
void DrinkLost() {
    Run dropped;
    dropped.Until(Phase::Drink);
    dropped.game.inHand = false;
    dropped.Ends(End::DrinkLost);
    assert(dropped.game.deleted == 1 && dropped.game.aborts == 1);
    Run gone;
    gone.Until(Phase::Drink);
    gone.game.inWorld = gone.game.inHand = false;
    gone.Ends(End::DrinkLost);
    assert(gone.game.deleted == 0 && gone.State().drinksGone == 1);
    Run recycled;
    recycled.Until(Phase::Drink);
    recycled.game.Recycle();
    recycled.Ends(End::DrinkLost);
    assert(recycled.game.inWorld && recycled.game.deleted == 0 && recycled.game.slotsEmptied == 0);  // not ours
    recycled.checkDrink = false;
}

void Switched() {
    for (Phase phase : {Phase::Prepare, Phase::Stand, Phase::Drink}) {
        Run off(500);
        if (phase != Phase::Prepare) off.Until(phase);
        assert(off.sip.Cancel() && off.State().phase == Phase::Idle);
        assert(off.game.kind == Fake::Nothing && off.game.deleted == (phase == Phase::Drink));
        assert(off.sip.Cancel() && off.game.deleted == (phase == Phase::Drink));  // twice is once
    }
    // while a world is torn down nothing is touched; afterwards the old can is not there, or it is and goes
    for (bool survives : {false, true}) {
        Run load;
        load.Until(Phase::Drink);
        load.game.frame.restarting = 1;
        load.game.frame.ready = 0;
        assert(!load.sip.Cancel() && load.game.aborts == 0 && load.State().drinkOut);
        load.Tick();
        assert(!load.sip.Start(77, Clip::VendDrink2, 0));  // not before the last one is settled
        load.game.inWorld = survives;
        load.game.frame.restarting = 0;
        load.Tick();
        assert(!load.State().drinkOut && load.State().drinksRemoved == survives && load.State().drinksGone == !survives);
    }
    Run connecting;  // no player to ask about, but the world stands: the can goes at once
    connecting.Until(Phase::Drink);
    connecting.game.frame.ready = 0;
    connecting.Tick();
    assert(connecting.State().end == End::WorldChanged && connecting.game.deleted == 1);
}

// The fault the paired test asks for: everything here must see it.
void KeptDrink() {
    Run kept(0, probe::Fault::KeepDrink);
    kept.checkDrink = false;
    kept.Ends(End::Completed);
    assert(kept.game.inWorld && kept.game.deleted == 0 && !kept.Counted());
}

}  // namespace

int main(int argc, char** argv) {
    NativeCases run(argc, argv);
    if (run("completes")) Completes();
    if (run("two-empty-ticks")) TwoTicks();
    if (run("frozen-clip")) Frozen();
    if (run("danger")) Danger();
    if (run("replaced")) Replaced();
    if (run("early-cut")) EarlyCut();
    if (run("identity")) Identity();
    if (run("refusals")) Refusals();
    if (run("stops")) Stops();
    if (run("one-drink")) OneDrink();
    if (run("drink-missing")) DrinkMissing();
    if (run("drink-lost")) DrinkLost();
    if (run("switched-off")) Switched();
    if (run("kept-drink")) KeptDrink();
    return run.Result();
}
