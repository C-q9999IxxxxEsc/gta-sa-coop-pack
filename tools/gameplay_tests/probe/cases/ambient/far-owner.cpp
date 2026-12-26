// Does a far player's street life depend on the other player? Observation only: the owner keeps a civilian with a stock
// action 1000 m away, the observer approaches it, then the civilian changes hands. far_owner.py decides the verdict.
#include <windows.h>
#include <cmath>
#include <vector>

#include "../../Scenario.h"
#include "common/lib/log/Log.h"
#include "entities/mission/Mission.h"
#include "entities/ped/PedTasks.h"
#include "entities/ped/Peds.h"
#include "shared/game/Anim.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"

namespace coop::test {
using namespace game;

struct FarOwner final : Scenario {
    // Pavement path nodes of one straight street in Los Santos, all at the same height. kFar is 1000 m from kHome.
    static constexpr CVector kHome{1027.375f, -1564.75f, 12.5f}, kActor{1031.375f, -1564.75f, 12.5f};
    static constexpr CVector k100{927.375f, -1564.75f, 12.5f}, k75{952.5f, -1565.f, 12.5f}, k50{977.f, -1565.125f, 12.5f};
    static constexpr CVector k30{996.75f, -1564.875f, 12.5f}, kExit{1139.875f, -1564.5f, 12.875f};
    static constexpr CVector kFar{1909.375f, -2004.f, 12.5f};
    static constexpr const char* kClip = "ATM";  // PED block, always loaded; a 12 s lap makes a restart easy to see

    // target: which copy `handle` names. "own": the owner's civilian. "mirror": the observer's copy, later adopted.
    // "handed": the old owner's copy of the adopted civilian.
    const char* target = "none";
    int handle = -1;
    uint16_t askedNet = 0;  // the ID of the last network lookup
    bool live = false;
    ambient::Ped ped{};
    int model = -1, slot3 = -1;

    void* clip = nullptr;
    int clipInstance = 0;
    bool fading = false;
    float clipTime = -1, clipTotal = 0, clipBlend = 0, syncTime = -1;
    double animClock = 0;  // seconds of animation this game has simulated

    int own = 0, ownAnnounced = 0, theirs = 0;  // eligible street peds here, without the test civilian
    uint32_t sampled = 0, held = 0;
    bool moved = false, started = false, seenSent = false;

    // Barriers carry the run, the handle in the sender's game and the network ID (0: not announced).
    void Signal(const char* name) {
        std::ofstream("barrier.tmp") << RunId() << ' ' << handle << ' ' << ped.id.netId;
        Expect(MoveFileA("barrier.tmp", (std::string(name) + ".out").c_str()), "cannot publish barrier");
    }
    bool Signalled(const char* name, uint16_t* net = nullptr) {
        std::ifstream input(std::string(name) + ".in");
        if (!input) return false;
        std::string run;
        int theirHandle = -1, id = 0;
        input >> run >> theirHandle >> id;
        if (!Expect(input && run == RunId() && (!net || id), "wrong fixture barrier")) return false;
        if (net) *net = (uint16_t)id;
        return true;
    }
    // ID 0 means "the player" to this lookup, not "a civilian without an ID": never ask with it.
    bool Lookup(uint16_t net, const char* as) {
        if (!Expect(net != 0, "network lookup without an ID")) return false;
        askedNet = net;
        ambient::Ped found{};
        if (!ambientBridge.network((uint8_t)peer, net, &found)) return false;
        handle = found.id.handle;
        target = as;
        clip = nullptr;
        ReadActor();
        return true;
    }

    float PeerDistance() const {
        if (peer < 0) return -1;
        auto &a = frame.players[frame.local].pos, &b = frame.players[peer].pos;
        return std::hypot(a.x - b.x, a.y - b.y);
    }

    void ReadActor() {
        ped = {};
        live = handle >= 0 && ambientBridge.resolve(handle, &ped) && ped.id.handle == handle;
        clipTime = syncTime = -1;
        clipTotal = clipBlend = 0;
        fading = false;
        model = slot3 = -1;
        auto* p = live ? GetPed(handle) : nullptr;
        if (!p) {
            clip = nullptr;
            return;
        }
        model = p->ModelIndex();
        PedState state;
        if (state.Read(handle)) slot3 = state.slots[3];
        const uint32_t key = Call<0x53CF30, uint32_t>(kClip);  // CKeyGen::GetUppercaseKey
        void* found = nullptr;
        for (void* a = anim::First(p->RwObject()); a; a = anim::Next(a)) {
            int block, index;
            if (!anim::Locate(anim::Hierarchy(a), block, index) || anim::NameKey(anim::Hierarchy(a)) != key) continue;
            if (!found || anim::BlendDelta(a) >= 0) found = a;
        }
        if (found) {
            clipTime = anim::CurrentTime(found);
            clipTotal = anim::TotalTime(anim::Hierarchy(found));
            clipBlend = anim::BlendAmount(found);
            fading = anim::BlendDelta(found) < 0;
            if (found != clip) ++clipInstance;
        }
        clip = found;
        if (auto* np = Peds::Instance().Find(p); np && np->hasState && np->state.animKey == key) syncTime = np->state.animTime;
    }

    void CountStreet() {
        std::vector<ambient::Ped> all(frame.slots);
        all.resize(ambientBridge.enumerate(all.data(), frame.slots));
        own = ownAnnounced = theirs = 0;
        for (auto& p : all) {
            if (p.id.player || !p.eligible || !p.alive || !p.onFoot || p.id.handle == handle) continue;
            if (p.id.owner != frame.local) ++theirs;
            else ++own, ownAnnounced += p.id.netId != 0;
        }
    }

    void Observe() override {
        const bool wasLive = live;
        const auto before = ped.id;
        const int instance = clipInstance;
        animClock += TimeStep() / 50.0;
        ReadActor();
        const bool changed = live != wasLive || ped.id.netId != before.netId || ped.id.owner != before.owner ||
                             clipInstance != instance;
        if (!changed && frame.now - sampled < 250) return;
        sampled = frame.now;
        CountStreet();
        Record(changed ? "actor changed" : "sample");
    }

    void Move(const char* name, CVector to) {
        Setup(name, "standing on the pavement at the test spot", 20000, [this, to] {
            if (!moved) {
                fixture.Teleport({to.x, to.y, to.z + 1.f});
                moved = true;
                held = 0;
                return false;
            }
            CVector ground = to;
            auto& at = frame.players[frame.local].pos;
            if (!fixture.Ground(ground) || std::hypot(at.x - to.x, at.y - to.y) > 3 || std::abs(at.z - ground.z) > 2.5f) {
                held = 0;
                return false;
            }
            if (!held) held = frame.now;
            if (frame.now - held < 1000) return false;
            moved = false;
            held = 0;
            return true;
        });
    }

    void Dwell(const char* name, uint32_t ms) {
        Wait(name, "sampling without interference", ms + 5000, [this, ms] {
            if (!held) held = frame.now;
            if (frame.now - held < ms) return false;
            held = 0;
            return true;
        });
    }

    void Apart() {
        Setup("apart", "players 1000 m apart", 30000, [this] { return std::abs(PeerDistance() - 1000) < 20; });
    }

    void Plan() override {
        if (!Expect(Paired(), "needs two clients: use --coop")) return;
        // Ties the wall clock of coop.log to the shared performance counter used in both timelines.
        LOGI("far-owner clock %u", frame.now);
        if (Observer()) PlanObserver();
        else PlanOwner();
    }

    void PlanOwner() {
        Move("place-owner", kHome);
        Apart();
        Wait("band", "observer finishes the population pass", 150000, [this] { return Signalled("band-done"); });
        Setup("spawn", "released civilian, not announced", 10000, [this] {
            CVector ground = kActor;
            if (handle < 0) {
                if (!fixture.Stream({7}) || !fixture.Ground(ground)) return false;
                handle = fixture.Civilian(7, ground);
                target = "own";
                if (!Expect(handle >= 0, "civilian spawn failed")) return false;
            }
            return live && ped.eligible && ped.onFoot;
        });
        Wait("start-action", "stock action runs on the unannounced civilian", 5000, [this] {
            if (!started) {
                // ped, clip, block, blend, loop, lock x, lock y, hold, time (-1: until stopped)
                script::Cmd(script::OP_TASK_PLAY_ANIM).I(handle).S(kClip).S("PED").F(4.f).I(1).I(0).I(0).I(0).I(-1).Run();
                started = true;
                return false;
            }
            return clip && !fading && clipBlend > .9f;
        });
        Dwell("act-alone", 5000);
        Wait("announced", "observer comes near and the civilian gets an ID", 40000, [this] {
            if (!started) return ped.id.netId != 0;
            started = false;
            Record("action running");
            Signal("acting");
            return false;
        });
        Wait("shared", "observer watches the same civilian", 60000, [this] {
            if (!started) {
                started = true;
                Record("announcement");
                Signal("announced");
            }
            if (!Signalled("transfer")) return false;
            Record("transfer requested");
            return true;
        });
        Move("leave", kExit);
        Wait("give-away", "the civilian goes to the nearer player", 15000, [this] { return !live; });
        Wait("handed-copy", "a copy of the civilian under the new owner", 10000, [this] {
            uint16_t net = 0;
            if (!Signalled("adopted", &net) || !Lookup(net, "handed")) return false;
            Record("handed copy");
            return true;
        });
        Dwell("aftermath", 3000);
        Wait("finish", "observer finishes aftermath", 15000, [this] {
            if (!seenSent) {
                seenSent = true;
                Signal("seen");
            }
            return Signalled("observer-done");
        });
    }

    void PlanObserver() {
        Move("place-observer", kFar);
        Apart();
        Dwell("far", 15000);
        Move("to-100", k100);
        Dwell("in-100", 10000);
        Move("to-75", k75);
        Dwell("in-75", 10000);
        Move("to-50", k50);
        Dwell("in-50", 10000);
        Move("back-to-75", k75);
        Dwell("out-75", 10000);
        Move("back-to-100", k100);
        Dwell("out-100", 10000);
        Move("back-to-far", kFar);
        Wait("wait-action", "owner starts the action", 40000, [this] {
            if (!started) {
                started = true;
                Signal("band-done");
            }
            return Signalled("acting");
        });
        Move("approach", k100);
        Wait("mirror", "copy of the announced civilian playing the action", 20000, [this] {
            if (target[0] == 'n') {
                uint16_t net = 0;
                if (!Signalled("announced", &net) || !Lookup(net, "mirror")) return false;
                Record("mirror found");
            }
            return clip && !fading;
        });
        Dwell("shared", 10000);
        Move("stand-near", k30);
        Dwell("near", 3000);
        Wait("adopt", "the copy becomes ours", 40000, [this] {
            if (started) {
                started = false;
                Record("transfer offered");
                Signal("transfer");
            }
            return live && ped.id.owner == frame.local;
        });
        Wait("new-id", "the adopted civilian gets an ID of ours", 5000, [this] {
            if (!live || !ped.id.netId || ped.id.owner != frame.local) return false;
            Record("adopted");
            Signal("adopted");
            return true;
        });
        Dwell("aftermath", 6000);
        Wait("finish", "old owner saw the adopted civilian", 15000, [this] {
            if (!Signalled("seen")) return false;
            Signal("observer-done");
            return true;
        });
    }

    void Reset() override {
        // The old owner's fixture handle is gone after the transfer, so the new owner removes the civilian.
        if (Observer() && frame.world == fixture.world && ambientBridge.resolve(handle, &ped) && !ped.id.player &&
            ped.id.owner == frame.local)
            script::Cmd(script::OP_DELETE_CHAR).I(handle).Run();
    }

    void Details(std::ostream& out) const override {
        const auto& me = frame.players[frame.local].pos;
        out << ",\"now_ms\":" << frame.now << ",\"players_m\":" << PeerDistance()
            << ",\"my_pos\":[" << me.x << ',' << me.y << ',' << me.z << ']'
            // Kept apart on purpose: local mission, the host's mission seen from here, density.
            << ",\"on_mission\":" << int(core::IsOnMission() || RunningMission() != nullptr)
            << ",\"host_mission\":" << int(HostMissionRecent(0) || HostReplicating())
            << ",\"ped_density\":" << Ref<float>(0x8D2530) << ",\"car_density\":" << Ref<float>(0x8A5B20)
            << ",\"hour\":" << int(Ref<uint8_t>(0xB70153))
            << ",\"own\":" << own << ",\"own_announced\":" << ownAnnounced << ",\"theirs\":" << theirs
            << ",\"target\":\"" << target << "\",\"asked_net\":" << askedNet
            << ",\"handle\":" << handle << ",\"live\":" << int(live) << ",\"owner\":" << (live ? int(ped.id.owner) : -1)
            << ",\"net_id\":" << ped.id.netId << ",\"model\":" << model << ",\"alive\":" << int(ped.alive)
            << ",\"eligible\":" << int(ped.eligible) << ",\"task3\":" << slot3
            << ",\"pos\":[" << ped.pos.x << ',' << ped.pos.y << ',' << ped.pos.z << ']' << ",\"age_ms\":" << ped.age
            << ",\"clip\":" << int(clip != nullptr) << ",\"clip_fading\":" << int(fading)
            << ",\"clip_instance\":" << clipInstance << ",\"clip_time\":" << clipTime << ",\"clip_total\":" << clipTotal
            << ",\"clip_blend\":" << clipBlend << ",\"anim_clock\":" << animClock << ",\"sync_time\":" << syncTime;
    }
};
static Registration<FarOwner> farOwner(__FILE__);
}  // namespace coop::test
