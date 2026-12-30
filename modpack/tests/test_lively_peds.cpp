// The decisions of the sip and automatic scheduler against a fake game. Negative controls matter most: a frozen
// animation, an early cut, a walker still standing, an unsafe candidate, a mirror, or a stale identity must never slip through.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <vector>

#include "NativeCases.h"
#include "features/anims/Ifp.h"
#include "routines.h"
#include "scheduler.h"
#include "sip.h"

using namespace lively;

namespace {

struct Fake final : Game {
    enum Kind { Nothing, Standing, Drinking, Foreign };
    ambient::Frame frame{};
    ambient::Ped ped{};
    Look look;
    std::vector<ambient::Ped> extraPeds;
    std::map<int32_t, Look> extraLooks;
    Kind kind = Nothing;
    bool resolves = true, loaded = true, room = true, appears = true, advances = true, takes = true;
    // the can: in the world, in the hold task, and that task in its slot are three things
    bool drinkLoaded = true, drinkRoom = true, inWorld = false, inHand = false;
    Drink can;
    int made = 0, deleted = 0, slotsEmptied = 0;
    float time = 0, total = 3.33f;
    uint32_t standUntil = 0;
    int stands = 0, drinks = 0, aborts = 0, reads = 0, nextStamp = 0;
    int32_t activeHandle = 77;
    float walkSpeedMps = 0.0f;

    uint8_t clockHour = 12, clockMinute = 0;
    bool spotVehBlocked = false, raining = false, clearOverhead = true;
    int partialBlends = 0, partialStops = 0;
    std::vector<std::vector<uint8_t>> sentModPackets;

    void Clock(uint8_t* h, uint8_t* m) override {
        if (h) *h = clockHour;
        if (m) *m = clockMinute;
    }
    bool IsRaining() override { return raining; }
    bool ClearOverhead(int32_t) override { return clearOverhead; }
    bool BlendPartial(int32_t, const char*, const char*, bool) override {
        ++partialBlends;
        return true;
    }
    void StopPartial(int32_t, const char*, const char*) override { ++partialStops; }
    bool SpotVehicleBlocked(const ambient::Position&, float) override { return spotVehBlocked; }
    bool SendModData(uint32_t, const void* data, uint32_t len) override {
        const auto* b = static_cast<const uint8_t*>(data);
        sentModPackets.emplace_back(b, b + len);
        return true;
    }
    void Advance(uint32_t dt) {
        frame.gameTime += dt;
        frame.now += dt;
        if (look.move == 4 && walkSpeedMps > 0.0f) ped.pos.x += walkSpeedMps * (dt / 1000.0f);
        if (kind == Drinking && advances) time += dt / 1000.0f;
    }

    Fake() {
        frame.world = 1;
        frame.gameTime = 10000;
        frame.ready = frame.online = 1;
        frame.slots = 140;
        ped.id = {77, 5, 0, 0};
        ped.pos = {15.0f, 0.0f, 13.5f};
        ped.type = 4;
        ped.alive = ped.eligible = ped.onFoot = 1;
        ped.fireType = -1;
        look.primary[4] = kWander;
        look.move = 4;
        look.model = 7;
        look.freeTasks = 400;
    }
    void WithLocalPlayer(ambient::Position pos = {0.0f, 0.0f, 13.5f}) {
        auto& me = frame.players[frame.local];
        me.present = me.known = me.alive = 1;
        me.area = 0;
        me.wanted = 0;
        me.pos = pos;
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
    uint32_t Enumerate(ambient::Ped* out, uint32_t capacity) override {
        uint32_t n = 0;
        if (resolves && n < capacity) out[n++] = ped;
        for (const auto& ep : extraPeds)
            if (n < capacity) out[n++] = ep;
        return n;
    }
    bool Resolve(int32_t handle, ambient::Ped* out) override {
        if (resolves && handle == ped.id.handle) {
            *out = ped;
            return true;
        }
        for (const auto& ep : extraPeds) {
            if (ep.id.handle == handle) {
                *out = ep;
                return true;
            }
        }
        return false;
    }
    bool Read(int32_t handle, Look* out) override {
        ++reads;
        if (handle == ped.id.handle) {
            *out = look;
            return true;
        }
        if (auto it = extraLooks.find(handle); it != extraLooks.end()) {
            *out = it->second;
            return true;
        }
        return false;
    }
    bool Loaded(Clip) override { return loaded; }
    Playing Find(int32_t, Clip) override { return {kind == Drinking && appears, time, total, 1}; }
    bool Stand(int32_t handle, uint32_t ms) override {
        if (!room) return false;
        ++stands;
        activeHandle = handle;
        if (takes) Put(Standing, 203);
        standUntil = frame.gameTime + ms;
        return true;
    }
    bool PlayClip(int32_t, const char*, const char*) override {
        if (!room) return false;
        ++drinks;
        Put(Drinking, 401);
        time = 0;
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
            if (walkSpeedMps > 0.0f) ped.pos.x += walkSpeedMps * (ms / 1000.0f);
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
    blocked([](Fake& g) { g.ped.type = 18; }, "not a civilian");  // medic (service role)
    blocked([](Fake& g) { g.ped.eligible = 0; }, "ineligible");
    blocked([](Fake& g) { g.ped.onFoot = 0; }, "vehicle");
    blocked([](Fake& g) { g.ped.area = 3; }, "interior");
    blocked([](Fake& g) { g.ped.damageTime = 9000; }, "hurt");
    blocked([](Fake& g) { g.look.health = 50.0f; }, "hurt");
    blocked([](Fake& g) { g.look.primary[3] = 1204; }, "not wandering");
    blocked([](Fake& g) { g.look.move = 6; }, "running");
    blocked([](Fake& g) { g.look.secondary[4] = 307; }, "hands busy");
    blocked([](Fake& g) { g.look.armed = true; }, "hands busy");
    blocked([](Fake& g) { g.look.crossing = true; }, "crossing");
    blocked([](Fake& g) { g.look.scripted = true; }, "script");
    blocked([](Fake& g) { g.look.hazard = true; }, "hazard");
    blocked([](Fake& g) { g.look.obstructed = true; }, "obstructed");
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

// ---- T5 Scheduler, T11 boundary, cooldowns, pre-perform, interop & install tests ----

void SchedulerSelectsCalm() {
    Fake game;
    game.WithLocalPlayer();
    // Add a remote mirror civilian right beside the player: mirrors must never be scheduled.
    ambient::Ped mirror = game.ped;
    mirror.id = {88, 9, 1, 0};
    mirror.pos = {14.0f, 5.0f, 13.5f};
    game.extraPeds.push_back(mirror);
    game.extraLooks[88] = game.look;

    Config cfg{};
    cfg.scanIntervalMs = 500;
    cfg.calmMs = 800;
    cfg.standMs = 200;
    Scheduler sched(game, cfg);

    // First scan sees the owned walker calm once -> Unsettled (must not start yet).
    sched.Tick();
    auto st = sched.Stats();
    assert(st.scans == 1 && st.autoStarted == 0);
    assert(st.skipped[static_cast<size_t>(Reason::NotOurs)] == 1);
    assert(st.skipped[static_cast<size_t>(Reason::Unsettled)] == 1);

    // Second scan at +500 ms: still < 800 ms calm -> still Unsettled.
    game.Process(500);
    sched.Tick();
    assert(sched.Stats().autoStarted == 0 && sched.State().phase == Phase::Idle);

    // Third scan at +500 ms (total 1000 ms >= 800 ms, 3 scans): starts on owned ped 77!
    game.Process(500);
    sched.Tick();
    st = sched.Stats();
    assert(st.autoStarted == 1 && st.eligible == 1 && sched.State().handle == 77);
    assert(sched.State().phase == Phase::Prepare);

    // Drive to completion.
    for (int i = 0; i < 300 && sched.State().phase != Phase::Idle; ++i) {
        game.Process(33);
        sched.Tick();
    }
    assert(sched.State().end == End::Completed && !game.inWorld && game.made == 1 && game.deleted == 1);
    assert(sched.Stats().completed == 1 && sched.Stats().activePedCooldowns == 1 && sched.Stats().activeAreaCooldowns == 1);
}

void SchedulerUnannouncedAndConverge() {
    // Distant guest (local = 1, online = 1) owns a local civilian with netId == 0.
    Fake game;
    game.frame.local = 1;
    game.frame.online = 1;
    game.WithLocalPlayer({1944.0f, -1769.0f, 13.5f});
    game.ped.id = {5635, 0, 1, 0};  // unannounced (netId == 0)
    game.ped.pos = {1956.0f, -1769.0f, 13.5f};
    game.look.model = 7;

    Config cfg{};
    cfg.scanIntervalMs = 500;
    cfg.calmMs = 800;
    cfg.standMs = 200;
    Scheduler sched(game, cfg);

    for (int i = 0; i < 3; ++i) {
        if (i) game.Process(500);
        sched.Tick();
    }
    assert(sched.Stats().autoStarted == 1 && sched.State().handle == 5635 && sched.State().netId == 0);

    // Advance into Drink phase while still ID 0.
    for (int i = 0; i < 60 && sched.State().phase != Phase::Drink; ++i) {
        game.Process(33);
        sched.Tick();
    }
    assert(sched.State().phase == Phase::Drink && sched.State().netId == 0);

    // Host approaches: ID 0 -> 0x2032 on the same handle & model. Must NOT restart or drop!
    game.ped.id.netId = 0x2032;
    game.Process(33);
    sched.Tick();
    assert(sched.State().phase == Phase::Drink && sched.State().netId == 0x2032 && game.drinks == 1);

    // Host leaves again (ID -> 0) and returns with a new ID (0x2099): still the same ped!
    game.ped.id.netId = 0;
    game.Process(33);
    sched.Tick();
    assert(sched.State().phase == Phase::Drink && sched.State().netId == 0);
    game.ped.id.netId = 0x2099;
    for (int i = 0; i < 200 && sched.State().phase != Phase::Idle; ++i) {
        game.Process(33);
        sched.Tick();
    }
    assert(sched.State().end == End::Completed && sched.State().netId == 0x2099);
    assert(game.made == 1 && game.deleted == 1 && !game.inWorld);
}

void SchedulerExclusions() {
    auto expectSkip = [](auto setup, Reason expected) {
        Fake g;
        g.WithLocalPlayer();
        setup(g);
        Config cfg{};
        cfg.scanIntervalMs = 500;
        cfg.calmMs = 500;
        Scheduler s(g, cfg);
        s.Tick();
        g.Process(500);
        s.Tick();
        auto st = s.Stats();
        assert(st.autoStarted == 0);
        if (!st.skipped[static_cast<size_t>(expected)]) {
            std::fprintf(stderr, "expected skip '%s' to be > 0\n", probe::ReasonName(expected));
        }
        assert(st.skipped[static_cast<size_t>(expected)] > 0);
    };

    expectSkip([](Fake& g) { g.frame.mission = 1; }, Reason::World);
    expectSkip([](Fake& g) { g.frame.players[0].area = 1; }, Reason::World);
    expectSkip([](Fake& g) { g.frame.players[0].wanted = 1; }, Reason::DangerNearby);
    expectSkip([](Fake& g) { g.ped.id.owner = 1; }, Reason::NotOurs);
    expectSkip([](Fake& g) { g.ped.alive = 0; }, Reason::Dead);
    expectSkip([](Fake& g) { g.ped.type = 7; }, Reason::NotCivilian);    // gang
    expectSkip([](Fake& g) { g.ped.type = 6; }, Reason::NotCivilian);    // cop
    expectSkip([](Fake& g) { g.ped.eligible = 0; }, Reason::Ineligible); // m_giveAway / script brain / fade-out
    expectSkip([](Fake& g) { g.ped.onFoot = 0; }, Reason::Vehicle);
    expectSkip([](Fake& g) { g.ped.area = 2; }, Reason::Interior);
    expectSkip([](Fake& g) { g.ped.damageTime = 9000; }, Reason::Hurt);
    expectSkip([](Fake& g) { g.look.health = 60.0f; }, Reason::Hurt);
    expectSkip([](Fake& g) { g.ped.pos = {2.0f, 0.0f, 13.5f}; }, Reason::TooClose);
    expectSkip([](Fake& g) { g.ped.pos = {60.0f, 0.0f, 13.5f}; }, Reason::OutOfRange);
    expectSkip([](Fake& g) {
        g.frame.players[1] = {{15.5f, 0.0f, 13.5f}, 0, 1, 1, 1, 0, 0};
    }, Reason::TooClose);
    expectSkip([](Fake& g) {
        ambient::Ped threat = g.ped;
        threat.id = {99, 12, 0, 0};
        threat.pos = {20.0f, 0.0f, 13.5f};
        threat.fireType = 1;  // firearm nearby
        g.extraPeds.push_back(threat);
    }, Reason::DangerNearby);
    expectSkip([](Fake& g) {
        ambient::Ped neighbor = g.ped;
        neighbor.id = {99, 12, 0, 0};
        neighbor.pos = {16.0f, 0.0f, 13.5f};  // 1.0 m away -> crowded
        g.extraPeds.push_back(neighbor);
    }, Reason::Crowded);
    expectSkip([](Fake& g) { g.look.primary[2] = 911; }, Reason::Reacting);
    expectSkip([](Fake& g) { g.look.move = 6; }, Reason::Running);
    expectSkip([](Fake& g) { g.look.crossing = true; }, Reason::Crossing);
    expectSkip([](Fake& g) { g.look.armed = true; }, Reason::HandsBusy);
    expectSkip([](Fake& g) { g.look.scripted = true; }, Reason::Scripted);
    expectSkip([](Fake& g) { g.look.hazard = true; }, Reason::Hazard);
    expectSkip([](Fake& g) { g.look.obstructed = true; }, Reason::Obstructed);
    expectSkip([](Fake& g) { g.look.freeTasks = 10; }, Reason::TaskPool);
}

void SchedulerCooldowns() {
    Fake game;
    game.WithLocalPlayer();
    Config cfg{};
    cfg.scanIntervalMs = 500;
    cfg.minIntervalMs = 2000;
    cfg.calmMs = 500;
    cfg.standMs = 0;
    cfg.pedCooldownMs = 60000;
    cfg.areaCooldownMs = 15000;
    cfg.areaCellM = 20.0f;
    Scheduler sched(game, cfg);

    // Run 1 break to completion.
    sched.Tick();
    game.Process(500);
    sched.Tick();
    assert(sched.Stats().autoStarted == 1);
    for (int i = 0; i < 200 && sched.State().phase != Phase::Idle; ++i) {
        game.Process(33);
        sched.Tick();
    }
    assert(sched.State().end == End::Completed);

    // After global interval (2.5 s), same cell is on AreaCooldown.
    game.Process(2500);
    sched.Tick();
    assert(sched.Stats().skipped[static_cast<size_t>(Reason::AreaCooldown)] > 0);
    assert(sched.Stats().autoStarted == 1);

    // Move walker to a different cell (30 m away) while keeping local player close: PedCooldown still blocks it!
    game.frame.players[0].pos = {50.0f, 0.0f, 13.5f};
    game.ped.pos = {65.0f, 0.0f, 13.5f};
    game.Process(1000);
    sched.Tick();
    assert(sched.Stats().skipped[static_cast<size_t>(Reason::PedCooldown)] > 0);
    assert(sched.Stats().autoStarted == 1);

    // Recycled handle with a DIFFERENT model immediately expires stale PedCooldown!
    game.look.model = 93;
    game.Process(500);
    sched.Tick();
    game.Process(500);
    sched.Tick();
    assert(sched.Stats().autoStarted == 2);

    // World change expires all cooldowns cleanly without carrying stale entries across worlds.
    ++game.frame.world;
    game.Process(33);
    sched.Tick();
    assert(sched.Stats().activePedCooldowns == 0 && sched.Stats().activeAreaCooldowns == 0);
    assert(sched.Stats().worldResets == 1 && !game.inWorld);
}

void PrePerformRecheck() {
    // Walker passes Prepare and enters Stand, then becomes obstructed / hurt / hands busy / scripted right before Drink.
    auto checkRefused = [](auto mutate, const char* why) {
        Fake game;
        game.WithLocalPlayer();
        Config cfg{};
        cfg.standMs = 300;
        Scheduler sched(game, cfg);
        assert(sched.Start(77, Clip::VendDrink2, 300, true));
        for (int i = 0; i < 30 && sched.State().phase != Phase::Stand; ++i) {
            game.Process(33);
            sched.Tick();
        }
        assert(sched.State().phase == Phase::Stand && game.made == 0);
        mutate(game);
        for (int i = 0; i < 30 && sched.State().phase != Phase::Idle; ++i) {
            game.Process(33);
            sched.Tick();
        }
        assert(sched.State().end == End::NotReady);
        assert(!std::strcmp(sched.State().blocker, why));
        assert(game.made == 0 && game.drinks == 0 && game.aborts == 1 && !game.inWorld);
        assert(sched.Stats().prePerformRefused == 1);
    };

    checkRefused([](Fake& g) { g.look.obstructed = true; }, "obstructed");
    checkRefused([](Fake& g) { g.look.armed = true; }, "hands busy");
    checkRefused([](Fake& g) { g.look.scripted = true; }, "script");
    checkRefused([](Fake& g) { g.look.crossing = true; }, "crossing");
    checkRefused([](Fake& g) { g.look.hazard = true; }, "hazard");
}

void GiveAwayVsDestruction() {
    // 1) m_giveAway sets eligible = 0 while ped is still alive and ours: abort our slot-1 task cleanly and delete can.
    {
        Run run;
        run.Until(Phase::Drink);
        run.game.ped.eligible = 0;  // queued in m_giveAway
        run.Ends(End::Lost);
        assert(run.game.aborts == 1 && run.game.deleted == 1 && !run.game.inWorld);
    }
    // 2) Actor destruction / model mutation: NEVER call Abort on a recycled/destroyed ped; delete only our can.
    {
        Run run;
        run.Until(Phase::Drink);
        run.game.look.model = 99;  // different model in slot
        run.Ends(End::Lost);
        assert(run.game.aborts == 0 && run.game.deleted == 1 && !run.game.inWorld);
    }
}

void AsyncPrepareTimeout() {
    Fake game;
    game.WithLocalPlayer();
    game.loaded = false;  // clip block never finishes streaming
    Config cfg{};
    cfg.scanIntervalMs = 500;
    cfg.calmMs = 500;
    Scheduler sched(game, cfg);

    sched.Tick();
    game.Process(500);
    sched.Tick();
    assert(sched.Stats().autoStarted == 1 && sched.State().phase == Phase::Prepare);

    for (int i = 0; i < 300 && sched.State().phase != Phase::Idle; ++i) {
        game.Process(33);
        sched.Tick();
    }
    assert(sched.State().end == End::NotReady && !std::strcmp(sched.State().blocker, "clip loading"));
    assert(game.stands == 0 && game.drinks == 0 && game.made == 0);  // walker untouched
    // Timeout in Prepare applies short ped retry cooldown, NOT area cooldown.
    assert(sched.Stats().activePedCooldowns == 1 && sched.Stats().activeAreaCooldowns == 0);
    assert(sched.Stats().prePerformRefused == 1);
}

void PedRobberyInterop() {
    // Owner-side robbery: PedRobbery runs CLEAR_CHAR_TASKS + TASK_HANDS_UP (replaces wander + puts scripted task).
    for (Phase phase : {Phase::Prepare, Phase::Stand, Phase::Drink}) {
        Run run(400);
        if (phase != Phase::Prepare) run.Until(phase);
        run.game.look.primary[4] = 1204;  // hands up / non-wander
        run.game.look.scripted = true;
        if (phase != Phase::Prepare) run.game.Put(Fake::Foreign, 1204);
        run.Tick();
        if (phase == Phase::Prepare) {
            // In Prepare, Blocker refuses immediately and times out without ever touching the walker.
            for (int i = 0; i < 300 && run.State().phase != Phase::Idle; ++i) run.Tick();
            assert(run.State().end == End::NotReady && run.game.stands == 0);
        } else {
            assert(run.State().phase == Phase::Idle && run.State().end == End::Replaced);
            assert(run.game.aborts == 0 && run.game.kind == Fake::Foreign);  // never overwrites PedRobbery's task
            assert(!run.game.inWorld);
        }
    }
    // Peer-side robbery: Peer calls CoopRequestPedOwnership -> owner queues m_giveAway (eligible=0) -> deletes ped.
    for (Phase phase : {Phase::Stand, Phase::Drink}) {
        Run run(400);
        run.Until(phase);
        run.game.ped.eligible = 0;  // m_giveAway queued before GiveAway deletes ped
        run.Ends(End::Lost);
        assert(!run.game.inWorld && run.game.deleted == (phase == Phase::Drink));
    }
}

void DisableResetCycles() {
    Fake game;
    game.WithLocalPlayer();
    Config cfg{};
    cfg.scanIntervalMs = 500;
    cfg.minIntervalMs = 2000;
    cfg.calmMs = 500;
    cfg.standMs = 200;
    Scheduler sched(game, cfg);

    for (int cycle = 0; cycle < 25; ++cycle) {
        sched.SetAuto(true);
        game.Process(500);
        sched.Tick();
        game.Process(500);
        sched.Tick();
        assert(sched.State().phase == Phase::Prepare);
        Phase stopAt = (cycle % 3 == 0) ? Phase::Prepare : (cycle % 3 == 1) ? Phase::Stand : Phase::Drink;
        for (int i = 0; i < 60 && sched.State().phase != stopAt; ++i) {
            game.Process(33);
            sched.Tick();
        }
        assert(sched.State().phase == stopAt);
        assert(sched.Disable());
        assert(sched.State().phase == Phase::Idle && !sched.State().drinkOut && !game.inWorld);
        auto st = sched.Stats();
        assert(st.activePedCooldowns == 0 && st.activeAreaCooldowns == 0 && st.autoEnabled == 0);
        assert(sched.State().drinksMade == sched.State().drinksRemoved + sched.State().drinksGone);
    }
    assert(sched.Reset());
    auto st = sched.Stats();
    assert(st.scans == 0 && st.autoStarted == 0 && st.completed == 0 && st.activePedCooldowns == 0);
}

void RecoveryDiagnostics() {
    // Walker that stays stationary does NOT increment recovered; walker walking >= 1.5 m over >= 0.8 s DOES.
    {
        Fake game;
        game.WithLocalPlayer();
        game.walkSpeedMps = 0.0f;  // stationary after sip
        Scheduler sched(game);
        sched.SetAuto(false);
        assert(sched.Start(77, Clip::VendDrink2, 0, true));
        for (int i = 0; i < 200 && sched.State().phase != Phase::Idle; ++i) {
            game.Process(33);
            sched.Tick();
        }
        assert(sched.State().end == End::Completed);
        for (int i = 0; i < 60; ++i) {
            game.Process(50);
            sched.Tick();
        }
        assert(sched.Stats().recovered == 0);
    }
    {
        Fake game;
        game.WithLocalPlayer();
        game.walkSpeedMps = 2.0f;  // 2 m/s walking under intact wander
        Scheduler sched(game);
        sched.SetAuto(false);
        assert(sched.Start(77, Clip::VendDrink2, 0, true));
        for (int i = 0; i < 200 && sched.State().phase != Phase::Idle; ++i) {
            game.Process(33);
            sched.Tick();
        }
        assert(sched.State().end == End::Completed);
        for (int i = 0; i < 40; ++i) {
            game.Process(50);
            sched.Tick();
        }
        assert(sched.Stats().recovered == 1);
    }
}

void InstallAndLoadOrder() {
    // Version gate (T9 check #10).
    assert(SupportedImage(0x400000, 0x424570, 0x1177000, 0x94BF));
    assert(!SupportedImage(0x500000, 0x424570, 0x1177000, 0x94BF));
    assert(!SupportedImage(0x400000, 0x424571, 0x1177000, 0x94BF));
    assert(!SupportedImage(0x400000, 0x424570, 0x1177001, 0x94BF));
    assert(!SupportedImage(0x400000, 0x424570, 0x1177000, 0x94BE));

    // Non-E8 byte must be refused without touching a single byte (T9 check #10).
    for (uint8_t op : {uint8_t(0xE9), uint8_t(0x90), uint8_t(0xCC)}) {
        uint8_t site[5] = {op, 0x11, 0x22, 0x33, 0x44};
        uint8_t copy[5];
        std::memcpy(copy, site, 5);
        uintptr_t prev = 0xDEAD;
        assert(!PatchRelativeCall(site, 0x53E981, 0x12345678, &prev));
        assert(std::memcmp(site, copy, 5) == 0 && prev == 0xDEAD);
    }

    // Two-mod load-order chaining at 0x53E981 (A-then-B and B-then-A, T9 checks #7-8).
    constexpr uintptr_t kSite = 0x53E981;
    constexpr uintptr_t kGameProcess = 0x53BEE0;
    constexpr uintptr_t kModA = 0x10001000;
    constexpr uintptr_t kModB = 0x20002000;
    for (bool aFirst : {true, false}) {
        uint8_t site[5] = {0xE8, 0, 0, 0, 0};
        int32_t origRel = static_cast<int32_t>(static_cast<intptr_t>(kGameProcess) - static_cast<intptr_t>(kSite + 5));
        std::memcpy(site + 1, &origRel, 4);
        uintptr_t first = aFirst ? kModA : kModB;
        uintptr_t second = aFirst ? kModB : kModA;
        uintptr_t prev1 = 0, prev2 = 0;
        assert(PatchRelativeCall(site, kSite, first, &prev1));
        assert(prev1 == kGameProcess);
        assert(PatchRelativeCall(site, kSite, second, &prev2));
        assert(prev2 == first);
        int32_t finalRel = 0;
        std::memcpy(&finalRel, site + 1, 4);
        uintptr_t target = static_cast<uintptr_t>(kSite + 5 + static_cast<intptr_t>(finalRel));
        assert(target == second);
    }
}

void ShopperCarryAndGait() {
    assert(ShopperConfig{}.enabled);  // T14: enabled by default on curated commercial zones
    Fake g;
    g.WithLocalPlayer({1939.0f, -1769.5f, 13.5f});
    g.ped.pos = {1946.0f, -1769.5f, 13.5f};  // Idlewood commercial strip
    g.look.walkGroup = 12;                  // e.g. woman/man walkcycle
    g.clockHour = 12;
    g.walkSpeedMps = 1.4f;

    Shopper s(g);
    assert(s.Start(77, 2000));
    assert(s.State().phase == probe::RoutinePhase::Prepare);

    for (int i = 0; i < 60 && s.Active(); ++i) {
        g.Advance(50);
        s.Tick();
    }
    auto st = s.State();
    assert(st.phase == probe::RoutinePhase::Idle);
    assert(st.end == probe::RoutineEnd::Completed);
    assert(st.gaitPreserved == 1);
    assert(st.startWalkGroup == 12 && st.lastWalkGroup == 12);
    assert(st.walkDistM >= 2.0f);
    assert(g.stands == 0 && g.drinks == 0);  // primary slots never touched
    assert(st.propsMade == 1 && st.propsRemoved == 1 && st.propOut == 0 && !g.inWorld);
}

void ShopperExclusionsAndInterrupt() {
    // Time exclusion (02:00)
    {
        Fake g;
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g.clockHour = 2;
        Shopper s(g);
        assert(s.Start(77, 2000));
        assert(s.State().end == probe::RoutineEnd::OutsideHours && g.made == 0);
    }
    // Location exclusion (Grove Street, outside commercial strip)
    {
        Fake g;
        g.ped.pos = {2496.0f, -1660.0f, 13.3f};
        g.clockHour = 12;
        Shopper s(g);
        assert(s.Start(77, 2000));
        assert(s.State().end == probe::RoutineEnd::OutsideZone && g.made == 0);
    }
    // Running, skating, occupied hands exclusions
    {
        Fake g;
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g.clockHour = 12;
        g.look.move = 6;  // running
        Shopper s(g);
        assert(s.Start(77, 2000));
        assert(s.State().end == probe::RoutineEnd::Running && g.made == 0);

        g.look.move = 4;
        g.look.hazard = true;  // skater
        assert(s.Start(77, 2000));
        assert(s.State().end == probe::RoutineEnd::NotReady && g.made == 0);

        g.look.hazard = false;
        g.look.armed = true;  // occupied hand
        assert(s.Start(77, 2000));
        assert(s.State().end == probe::RoutineEnd::NotReady && g.made == 0);
    }
    // Mid-carry interruption (danger) releases bag cleanly
    {
        Fake g;
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g.clockHour = 12;
        Shopper s(g);
        assert(s.Start(77, 5000));
        g.Advance(50);
        s.Tick();
        assert(s.State().phase == probe::RoutinePhase::Active && g.inWorld);
        g.look.primary[0] = 500;  // combat/flee reaction
        g.Advance(50);
        s.Tick();
        assert(s.State().end == probe::RoutineEnd::Danger && s.State().propOut == 0 && !g.inWorld);
    }
    // Negative control: KeepProp leaves bag leaked
    {
        Fake g;
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g.clockHour = 12;
        Shopper s(g);
        assert(s.Start(77, 200, false, probe::RoutineFault::KeepProp));
        for (int i = 0; i < 10 && s.Active(); ++i) {
            g.Advance(50);
            s.Tick();
        }
        assert(s.State().end == probe::RoutineEnd::Completed && s.State().propOut == 1 && g.inWorld);
    }
}

void CleanerSweepAndRelease() {
    assert(CleanerConfig{}.enabled);  // T14: enabled by default at curated morning storefront spots
    Fake g;
    g.WithLocalPlayer({1939.0f, -1769.5f, 13.5f});
    g.ped.pos = {1946.0f, -1769.5f, 13.5f};  // validated Idlewood storefront spot
    g.clockHour = 6;                         // 05:00..09:00 shift
    SpotCoordinator spots;
    Cleaner c(g, spots);
    assert(c.Start(77, 1, 200));
    assert(c.State().phase == probe::RoutinePhase::Prepare && c.State().claimHeld == 1);
    assert(c.State().claimsSent == 1);

    for (int i = 0; i < 120 && c.Active(); ++i) {
        g.Advance(50);
        g.frame.now += 50;
        if (g.kind == Fake::Standing) g.look.move = 1;
        c.Tick();
    }
    auto st = c.State();
    assert(st.phase == probe::RoutinePhase::Idle);
    assert(st.end == probe::RoutineEnd::Completed);
    assert(st.claimHeld == 0 && st.releasesSent == 1);
    assert(st.propsMade == 1 && st.propsRemoved == 1 && st.propOut == 0 && !g.inWorld);
    assert(g.look.primary[4] == kWander);  // wander preserved
}

void CleanerExclusionsAndOccupied() {
    // Time exclusion (14:00)
    {
        Fake g;
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g.clockHour = 14;
        SpotCoordinator spots;
        Cleaner c(g, spots);
        assert(c.Start(77, 1, 200));
        assert(c.State().end == probe::RoutineEnd::OutsideHours && g.made == 0);
    }
    // Location exclusion (far from spot)
    {
        Fake g;
        g.ped.pos = {1966.0f, -1769.5f, 13.5f};
        g.clockHour = 6;
        SpotCoordinator spots;
        Cleaner c(g, spots);
        assert(c.Start(77, 1, 200));
        assert(c.State().end == probe::RoutineEnd::OutsideZone && g.made == 0);
    }
    // Occupied by another ped
    {
        Fake g;
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g.clockHour = 6;
        ambient::Ped other{};
        other.id = {88, 9, 0, 0};
        other.pos = {1946.5f, -1769.5f, 13.5f};
        other.alive = 1;
        g.extraPeds.push_back(other);
        SpotCoordinator spots;
        Cleaner c(g, spots);
        assert(c.Start(77, 1, 200));
        assert(c.State().end == probe::RoutineEnd::SpotOccupied && g.made == 0);
    }
    // Occupied by a player
    {
        Fake g;
        g.WithLocalPlayer({1946.0f, -1769.5f, 13.5f});
        g.ped.pos = {1948.0f, -1769.5f, 13.5f};
        g.clockHour = 6;
        SpotCoordinator spots;
        Cleaner c(g, spots);
        assert(c.Start(77, 1, 200));
        assert(c.State().end == probe::RoutineEnd::SpotOccupied && g.made == 0);
    }
    // Occupied by a vehicle
    {
        Fake g;
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g.clockHour = 6;
        g.spotVehBlocked = true;
        SpotCoordinator spots;
        Cleaner c(g, spots);
        assert(c.Start(77, 1, 200));
        assert(c.State().end == probe::RoutineEnd::SpotOccupied && g.made == 0);
    }
    // Interruption (danger) releases prop and spot lease immediately
    {
        Fake g;
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g.clockHour = 6;
        SpotCoordinator spots;
        Cleaner c(g, spots);
        assert(c.Start(77, 1, 100));
        for (int i = 0; i < 20 && c.State().phase != probe::RoutinePhase::Active; ++i) {
            g.Advance(50);
            g.frame.now += 50;
            if (g.kind == Fake::Standing) g.look.move = 1;
            c.Tick();
        }
        assert(c.State().phase == probe::RoutinePhase::Active && g.inWorld);
        g.look.primary[0] = 500;
        g.Advance(50);
        g.frame.now += 50;
        c.Tick();
        assert(c.State().end == probe::RoutineEnd::Danger && c.State().propOut == 0 && !g.inWorld &&
               c.State().claimHeld == 0 && c.State().releasesSent == 1);
    }
}

void CleanerCrossOwnerContention() {
    // 1. Existing remote lease rejects immediately (SpotClaimed)
    {
        Fake g;
        g.frame.local = 1;
        g.ped.id.owner = 1;
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g.clockHour = 6;
        SpotCoordinator spots;
        SpotPacket remote{kSpotProtoVersion, kSpotMsgClaim, 1, 0 /* peer 0 */, 0, 10, 1, 8000};
        // Spoofed sender rejected
        assert(!spots.OnPacket(2, 1, &remote, sizeof(remote), g.frame.now));
        // Valid packet accepted
        assert(spots.OnPacket(0, 1, &remote, sizeof(remote), g.frame.now));
        Cleaner c(g, spots);
        assert(c.Start(77, 1, 200));
        assert(c.State().end == probe::RoutineEnd::SpotClaimed && g.made == 0);
    }
    // 2. Simultaneous race: Peer 0 (host) vs Peer 1 (guest) both start at the same tick -> Peer 1 yields, Peer 0 wins
    {
        Fake g0, g1;
        g0.frame.local = 0;
        g0.ped.id.owner = 0;
        g0.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g0.clockHour = 6;
        g1.frame.local = 1;
        g1.ped.id.owner = 1;
        g1.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g1.clockHour = 6;
        SpotCoordinator s0, s1;
        Cleaner c0(g0, s0), c1(g1, s1);

        assert(c0.Start(77, 1, 100));
        assert(c1.Start(77, 1, 100));
        // Deliver each other's initial Claim packets
        for (const auto& pkt : g0.sentModPackets) assert(s1.OnPacket(0, 1, pkt.data(), (uint32_t)pkt.size(), g1.frame.now));
        for (const auto& pkt : g1.sentModPackets) assert(s0.OnPacket(1, 0, pkt.data(), (uint32_t)pkt.size(), g0.frame.now));
        g0.sentModPackets.clear();
        g1.sentModPackets.clear();

        g0.Advance(50);
        g0.frame.now += 50;
        g1.Advance(50);
        g1.frame.now += 50;
        c0.Tick();
        c1.Tick();
        assert(!c1.Active() && c1.State().end == probe::RoutineEnd::SpotYielded && c1.State().claimHeld == 0);
        assert(c0.Active());

        // Deliver c1's release and let c0 finish cleanly
        for (const auto& pkt : g1.sentModPackets) assert(s0.OnPacket(1, 0, pkt.data(), (uint32_t)pkt.size(), g0.frame.now));
        for (int i = 0; i < 120 && c0.Active(); ++i) {
            g0.Advance(50);
            g0.frame.now += 50;
            if (g0.kind == Fake::Standing) g0.look.move = 1;
            c0.Tick();
        }
        assert(c0.State().end == probe::RoutineEnd::Completed && g0.made == 1 && g1.made == 0);
    }
}

void CleanerFaultControls() {
    // KeepProp leaves propOut == 1
    {
        Fake g;
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g.clockHour = 6;
        SpotCoordinator spots;
        Cleaner c(g, spots);
        assert(c.Start(77, 1, 100, false, probe::RoutineFault::KeepProp));
        for (int i = 0; i < 120 && c.Active(); ++i) {
            g.Advance(50);
            g.frame.now += 50;
            if (g.kind == Fake::Standing) g.look.move = 1;
            c.Tick();
        }
        assert(c.State().end == probe::RoutineEnd::Completed && c.State().propOut == 1 && g.inWorld);
    }
    // KeepClaim suppresses Release broadcast
    {
        Fake g;
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g.clockHour = 6;
        SpotCoordinator spots;
        Cleaner c(g, spots);
        assert(c.Start(77, 1, 100, false, probe::RoutineFault::KeepClaim));
        for (int i = 0; i < 120 && c.Active(); ++i) {
            g.Advance(50);
            g.frame.now += 50;
            if (g.kind == Fake::Standing) g.look.move = 1;
            c.Tick();
        }
        assert(c.State().end == probe::RoutineEnd::Completed && c.State().claimHeld == 1 && c.State().releasesSent == 0);
    }
}

void CustomIfpValidAndPartialCarry() {
    // 1. Validate generated lively_peds.ifp with core CheckIfp (exact same validator as Emotes.cpp)
    std::ifstream f("modpack/mods/lively-peds/lively_peds.ifp", std::ios::binary);
    assert(f.good());
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    coop::anims::IfpInfo info;
    assert(coop::anims::CheckIfp(bytes.data(), bytes.size(), info));
    assert(info.block == "C_LIVELY_PEDS");
    assert(info.anims.size() == 5);
    assert(info.anims[0] == "lp_carry_bag");
    assert(info.anims[1] == "lp_sweep_loop");
    assert(info.anims[2] == "lp_rain_shield");
    assert(info.anims[3] == "lp_phone_check");
    assert(info.anims[4] == "lp_work_dig");

    // 2. Shopper blends partial overlay on start and stops it cleanly on completion and danger
    Fake g;
    g.WithLocalPlayer({1939.0f, -1769.5f, 13.5f});
    g.ped.pos = {1946.0f, -1769.5f, 13.5f};
    g.clockHour = 12;
    g.walkSpeedMps = 1.4f;
    Shopper s(g);
    assert(s.Start(77, 1000));
    for (int i = 0; i < 40 && s.Active(); ++i) {
        g.Advance(50);
        s.Tick();
    }
    assert(s.State().end == probe::RoutineEnd::Completed);
    assert(g.partialBlends == 1 && g.partialStops == 1);

    // Interruption stops partial overlay immediately
    assert(s.Start(77, 5000));
    g.Advance(50);
    s.Tick();
    assert(g.partialBlends == 2 && g.partialStops == 1);
    g.look.primary[0] = 500;
    g.Advance(50);
    s.Tick();
    assert(s.State().end == probe::RoutineEnd::Danger && g.partialStops == 2);
}

void RainWalkerAndShelter() {
    Fake g;
    g.WithLocalPlayer({1939.0f, -1769.5f, 13.5f});
    g.ped.pos = {1946.0f, -1769.5f, 13.5f};
    RainWalker rw(g);
    // Clear weather refused
    g.raining = false;
    assert(!rw.Start(77, 5000));
    // Rain under roof refused
    g.raining = true;
    g.clearOverhead = false;
    assert(!rw.Start(77, 5000));
    // Rain with clear sky starts (with umbrella prop) and stops immediately on entering shelter
    g.clearOverhead = true;
    assert(rw.Start(77, 5000) && rw.Active() && g.partialBlends == 1 && g.inWorld);
    g.Advance(100);
    rw.Tick();
    assert(rw.Active());
    g.clearOverhead = false;
    g.Advance(100);
    rw.Tick();
    assert(!rw.Active() && rw.LastEnd() == probe::RoutineEnd::Unavailable && g.partialStops == 1 && !g.inWorld);

    // Validate generated RenderWare 3.6 umbrella DFF (Clump 0x10) and TXD (TexDictionary 0x16) headers
    auto checkRw = [](const char* path, uint32_t expectedType) {
        std::ifstream f(path, std::ios::binary);
        assert(f.good());
        uint32_t hdr[3] = {};
        f.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
        assert(f.gcount() == sizeof(hdr) && hdr[0] == expectedType && hdr[2] == 0x1803FFFFu);
    };
    checkRw("modpack/mods/lively-peds/props/lp_umbrella.dff", 0x10u);
    checkRw("modpack/mods/lively-peds/props/lp_umbrella.txd", 0x16u);
}

void GalleryStationaryActs() {
    const GalleryActKind kinds[] = {
        GalleryActKind::SnackBurger, GalleryActKind::EveningBottle, GalleryActKind::PhonePause,
        GalleryActKind::WatchPause,  GalleryActKind::VendingUse,    GalleryActKind::Roadwork,
        GalleryActKind::Busker,
    };
    for (auto kind : kinds) {
        Fake g;
        g.WithLocalPlayer({1939.0f, -1769.5f, 13.5f});
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        SpotCoordinator spots;
        StationaryAct act(g, spots);
        uint16_t sid = (kind == GalleryActKind::VendingUse || kind == GalleryActKind::Roadwork ||
                        kind == GalleryActKind::Busker) ? 21 : 0;
        assert(act.Start(77, kind, sid, 150, true));
        for (int i = 0; i < 120 && act.Active(); ++i) {
            g.Advance(50);
            if (g.kind == Fake::Standing) g.look.move = 1;
            act.Tick();
        }
        assert(!act.Active() && act.LastEnd() == probe::RoutineEnd::Completed && act.CompletedCount() == 1);
        assert(!g.inWorld);  // prop cleaned up
    }
}

void GalleryManagerAutoSchedule() {
    // 1. Daytime commercial street auto-starts Shopper without touching DrinkBreak ped
    {
        Fake g;
        g.WithLocalPlayer({1939.0f, -1769.5f, 13.5f});
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g.clockHour = 12;
        SpotCoordinator spots;
        GalleryManager gm(g, spots);
        // Ped 77 busy with DrinkBreak -> skipped
        g.Advance(2500);
        gm.Tick(77);
        assert(!gm.GetShopper().Active() && gm.AutoStarted() == 0);
        // Free -> auto-starts Shopper
        g.Advance(2500);
        gm.Tick(-1);
        assert(gm.GetShopper().Active() && gm.AutoStarted() == 1);
        gm.Disable();
        assert(!gm.GetShopper().Active() && !g.inWorld);
    }
    // 2. Morning cleaner spot auto-starts Cleaner at 06:00
    {
        Fake g;
        g.WithLocalPlayer({1939.0f, -1769.5f, 13.5f});
        g.ped.pos = {1946.0f, -1769.5f, 13.5f};
        g.clockHour = 6;
        SpotCoordinator spots;
        GalleryManager gm(g, spots);
        g.Advance(2500);
        gm.Tick(-1);
        assert(gm.GetCleaner().Active() && gm.AutoStarted() == 1);
        gm.Reset();
        assert(!gm.GetCleaner().Active() && !g.inWorld);
    }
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
    if (run("scheduler-selects-calm")) SchedulerSelectsCalm();
    if (run("scheduler-unannounced-and-converge")) SchedulerUnannouncedAndConverge();
    if (run("scheduler-exclusions")) SchedulerExclusions();
    if (run("scheduler-cooldowns")) SchedulerCooldowns();
    if (run("pre-perform-recheck")) PrePerformRecheck();
    if (run("giveaway-vs-destruction")) GiveAwayVsDestruction();
    if (run("async-prepare-timeout")) AsyncPrepareTimeout();
    if (run("ped-robbery-interop")) PedRobberyInterop();
    if (run("disable-reset-cycles")) DisableResetCycles();
    if (run("recovery-diagnostics")) RecoveryDiagnostics();
    if (run("install-and-load-order")) InstallAndLoadOrder();
    if (run("shopper-carry-and-gait")) ShopperCarryAndGait();
    if (run("shopper-exclusions-and-interrupt")) ShopperExclusionsAndInterrupt();
    if (run("cleaner-sweep-and-release")) CleanerSweepAndRelease();
    if (run("cleaner-exclusions-and-occupied")) CleanerExclusionsAndOccupied();
    if (run("cleaner-cross-owner-contention")) CleanerCrossOwnerContention();
    if (run("cleaner-fault-controls")) CleanerFaultControls();
    if (run("custom-ifp-valid-and-partial-carry")) CustomIfpValidAndPartialCarry();
    if (run("rain-walker-and-shelter")) RainWalkerAndShelter();
    if (run("gallery-stationary-acts")) GalleryStationaryActs();
    if (run("gallery-manager-auto-schedule")) GalleryManagerAutoSchedule();
    return run.Result();
}
