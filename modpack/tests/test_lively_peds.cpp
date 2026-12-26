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
    bool Drink(int32_t, Clip) override {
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
    explicit Run(uint32_t standMs = 0) { assert(sip.Start(77, Clip::VendDrink2, standMs)); }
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
        assert(run.game.aborts == 0 && run.game.reads == reads);  // nothing is touched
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
    return run.Result();
}
