#pragma once
// Plays one sip after another on civilians of the owner, in front of a second client. Both sides only record: a missed
// sip or recovery goes into the timeline and the next act runs, so one session answers every question. The verdict is
// tools/gameplay_tests/lively_peds.py's.
#include <windows.h>

#include <cmath>
#include <iomanip>
#include <sstream>

#include "../../../modpack/mods/lively-peds/lively_probe.h"
#include "Scenario.h"
#include "entities/ped/Peds.h"
#include "features/anims/Emotes.h"
#include "shared/game/Anim.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop::test {
// Named, and its variables inline: one copy for all cases. In an anonymous namespace each case had a trigger of its own,
// but the linker kept one Shoot for all, and paired-sip never fired (2026-12-26).
namespace lively_pair {
using namespace game;
using namespace game::script;
namespace probe = lively::probe;

enum class Trouble { None, OwnerShot, PeerShot, ShotWhileStanding, NewOrder, Cut, LateView,
                     SwitchedOff, Dies, Removed, HandedOver, GoesAway, KeepsDrink };
struct Act {
    const char* name;
    probe::Clip clip;
    bool released;  // a script's ped let go (wander in slot 3), else the population's own kind (slot 4)
    uint32_t standMs;
    Trouble trouble;
    int model = 7;
    float at = 0.6f;       // seconds into the clip, for its trouble: 0.6 is at the mouth
    bool pictures = false;  // as <act>-raise.shot, -sip and -lower
};
inline constexpr auto D2 = probe::Clip::VendDrink2, D1 = probe::Clip::VendDrink;
inline constexpr int kGun = 22, kGunModel = 346, kBottleEmote = 225;
inline constexpr const char* kDrinkModel = "CJ_JUICE_CAN";
inline constexpr float kReturnAt = 1.2f;   // the absent player needs about 0.3 s more to see the walker
inline const CVector kOwnerAt{2490, -1666, 13.5f}, kPeerAt{2484, -1666, 13.5f}, kFarAt{1944.852f, -1769.554f, 13.5f};

// The real trigger, pressed after the pads are read: the shot and its way to the other game are the player's own.
// Installed once and left in place, since later hooks may chain to it.
inline int pressFire = 0, pressAim = 0;
inline void(__cdecl* updatePads)() = nullptr;
inline void __cdecl PressedPads() {
    updatePads();
    if (pressFire > 0) --pressFire, GetPad(0)->NewState.ButtonCircle = 255;
    if (pressAim > 0) --pressAim, GetPad(0)->NewState.RightShoulder1 = 255;
}

// Every native place the mod uses and the core detours on its way: the running game's bytes, before any sip. Compared with
// the file they show who else patched them.
inline constexpr uintptr_t kNative[] = {0x53E981, 0x4087E0, 0x408A76, 0x464790, 0x4CDE57, 0x4CF190, 0x4D15E0, 0x4D39A5, 0x4D6AB0,
                                 0x53CF30, 0x54FF90, 0x5A1910, 0x611FC0, 0x615DC0, 0x61A5A0, 0x61A790, 0x61A990, 0x61BF20,
                                 0x62F310, 0x62F370, 0x681AF0, 0x446F90, 0x47EFFF, 0x4C5940, 0x532B00, 0x550020, 0x563220,
                                 0x563280, 0x5A1F60, 0x61A5B0, 0x681B60, 0x6913A0};
inline std::string NativeBytes() {
    std::ostringstream out;
    out << "native" << std::hex << std::setfill('0');
    for (uintptr_t at : kNative) {
        out << ' ' << at << ':';
        for (int i = 0; i < 8; ++i) out << std::setw(2) << int(Ref<uint8_t>(at + i));
    }
    return out.str();
}

inline float BoneGap(CPed* ped, int a, int b) {
    CVector from, to;
    CallMethod<0x5E4280>(ped, &from, a, true);  // CPed::GetBonePosition; without the update it gives a fixed pose
    CallMethod<0x5E4280>(ped, &to, b, true);
    return (from - to).Length();
}
}  // namespace lively_pair
using namespace lively_pair;

struct LivelyPair : Scenario {
    probe::StartFn start = nullptr;
    probe::StateFn read = nullptr;
    probe::CancelFn cancel = nullptr;
    probe::SetAutoFn setAuto = nullptr;
    std::vector<Act> acts;
    bool observerHasMod = true, emote = false;
    probe::State sip{};
    int act = 0, walker = -1;
    uint16_t net = 0;
    uint32_t sampledAt = 0, stepAt = 0, shotAt = 0, calmAt = 0;
    int ammoBefore = 0;
    bool troubled = false, away = false, camera = false, renamed = false;
    CVector lookedAt;
    float lookedFrom = 0;
    int pictures = 0;
    Walk walk;
    CVector origin;

    std::string Name(int i, const char* stage) const { return std::string(acts[i].name) + "-" + stage; }

    void Signal(const std::string& name) {
        std::ofstream("barrier.tmp") << RunId() << ' ' << net;
        Expect(MoveFileA("barrier.tmp", (name + ".out").c_str()), "cannot publish barrier");
    }
    bool Signalled(const std::string& name) {
        std::ifstream input(name + ".in");
        std::string run;
        uint16_t id = 0;
        if (!input || !(input >> run >> id)) return false;
        if (!Expect(run == RunId(), "barrier of another run")) return false;
        if (id) net = id;
        return true;
    }

    CPed* Ped() const { return walker >= 0 ? GetPed(walker) : nullptr; }
    struct Seen {
        int clip = -1;
        float time = 0, total = 0, blend = 0, delta = 0;
    };
    // the strongest of the two clips on the ped, fading ones too: the row shows which way the blend goes
    Seen Clip() const {
        Seen s;
        auto* ped = Ped();
        if (!ped) return s;
        for (void* a = anim::First(ped->RwObject()); a; a = anim::Next(a)) {
            for (int c = 0; c < 2; ++c) {
                static const uint32_t keys[] = {Call<0x53CF30, uint32_t>(probe::ClipName(D2)),
                                                Call<0x53CF30, uint32_t>(probe::ClipName(D1))};
                auto* h = anim::Hierarchy(a);
                if (!h || anim::NameKey(h) != keys[c] || (s.clip >= 0 && anim::BlendAmount(a) <= s.blend)) continue;
                s = {c, anim::CurrentTime(a), anim::TotalTime(h), anim::BlendAmount(a), anim::BlendDelta(a)};
            }
        }
        return s;
    }
    static bool BlockReady() {
        static int block = -1;
        for (int i = 0, n = Ref<int32_t>(0xB4EA30); block < 0 && i < n; ++i)
            if (!_stricmp((const char*)anim::Block(i), probe::BlockName(D2))) block = i;
        return block >= 0 && anim::BlockLoaded(block);
    }
    // What the ped reacts to: [event type, model and distance of its source]. The handler is at +0x34 of the intelligence
    // (0x607179), its lasting and passing event at +8 and +0xC of that (0x4C3F10).
    static std::string EventOf(CPed* ped, int offset) {
        void* event = Field<void*>(ped->Intelligence(), offset);
        if (!event) return "null";
        std::ostringstream out;
        out << '[' << CallVirtual<1, int>(event);
        if (auto* source = CallVirtual<10, CEntity*>(event))
            out << ',' << Field<int16_t>(source, 0x22) << ',' << (source->GetPosition() - ped->GetPosition()).Length2D();
        out << ']';
        return out.str();
    }
    bool ReadSip() {
        sip.size = sizeof(sip);
        return read && read(&sip);
    }

    void Shoot() {
        if (!shotAt) {
            LookBack();  // the player's own view, to aim by
            shotAt = frame.now;
            ammoBefore = FindPlayerPed(0)->ActiveWeapon().ammoInClip;
            Cmd(OP_SET_CHAR_HEADING).I(fixture.player).F(180.0f).Run();  // away from the walker and the other player
            pressFire = 40;
            Record("trigger pulled");
        } else if (FindPlayerPed(0)->ActiveWeapon().ammoInClip == ammoBefore && frame.now - shotAt > 900 && !pressAim) {
            pressAim = pressFire = 60;  // some control setups only fire while aiming
            Record("trigger pulled again");
        }
    }

    // In every act: the game does not move the bones of a ped it does not draw, and the hand reads as the head then.
    void LookAt() {
        auto* ped = Ped();
        if (!ped) return;
        float h = ped->CurrentRotation() + 0.7f;
        CVector p = ped->GetPosition();
        if (camera && (p - lookedAt).Length2D() < 0.25f && std::fabs(std::remainder(h - lookedFrom, 6.2831853f)) < 0.3f) return;
        camera = true, lookedAt = p, lookedFrom = h;
        Cmd(0x015F).F(p.x - std::sin(h) * 2.2f).F(p.y + std::cos(h) * 2.2f).F(p.z + 0.8f).F(0).F(0).F(0).Run();
        Cmd(0x0160).F(p.x).F(p.y).F(p.z + 0.45f).I(2).Run();
    }
    void LookBack() {
        if (camera) Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT
        camera = false;
    }
    // Raise, sip and lower. The short clip has its sip earlier.
    void Picture(float time) {
        static const char* const names[] = {"-raise.shot", "-sip.shot", "-lower.shot"};
        static const float longClip[] = {0.1f, 0.7f, 2.2f}, shortClip[] = {0.1f, 0.6f, 1.15f};
        const Act& a = acts[act];
        const float* at = a.clip == D2 ? longClip : shortClip;
        if (!a.pictures || pictures > 2 || time < at[pictures]) return;
        core::RequestScreenshot(std::string(a.name) + names[pictures++], false, 1);
    }

    // Every can in this game, whoever made it: where it is, and how far from the walker's left hand and head.
    static int DrinkModel() {
        static int model = -1;
        if (model < 0) Call<0x4C5940, void*>(kDrinkModel, &model);  // CModelInfo::GetModelInfo
        return model;
    }
    template <typename F>
    static void EachCan(F&& f) {
        auto* pool = ObjectPool();
        for (int i = 0; pool && i < pool->size; ++i) {
            auto* o = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
            if (pool->byteMap[i] >= 0 && o->ModelIndex() == DrinkModel()) f(o);
        }
    }

    bool Spawn(bool released) {
        CVector at{2496, -1660, 12.5f};
        if (!fixture.Stream({acts[act].model, kGunModel}) || !fixture.Ground(at)) return false;
        if (released) {
            walker = fixture.Civilian(acts[act].model, at);
        } else {
            at.z += 1.0f;
            auto* ped = HasRoom(PedPool(), 1, "ped") ? Call<0x612710, CPed*>((int)PED_TYPE_CIVMALE, acts[act].model, &at, 0) : nullptr;
            walker = GetPedRef(ped);  // CPopulation::AddPed
            if (ped) {
                auto* tasks = (uint8_t*)ped->Intelligence() + 4;
                void* fallback = Field<void*>(tasks, 16);
                if (!Field<void*>(tasks, 12) && (!fallback || CallVirtual<4, int>(fallback) != 912))  // as at 0x614333
                    CallMethod<0x681AF0>(tasks, Call<0x673D00, void*>(ped), 4, false);
            }
        }
        return Expect(walker >= 0, "civilian spawn failed");
    }
    void Remove() {
        if (Ped()) Cmd(OP_DELETE_CHAR).I(walker).Run();
        walker = -1;
    }

    void Begin(int i) {
        act = i;
        net = 0;
        walker = -1;
        shotAt = calmAt = 0;
        troubled = away = renamed = false;
        pictures = 0;
        walk = {};
        sip = {};
    }

    void PlanOwner(int i) {
        const Act& a = acts[i];
        Setup(a.name, "announced walker and a ready observer", 25000, [this, i, &a] {
            if (act != i || !stepAt) Begin(i), stepAt = frame.now;
            if (walker < 0 && !Spawn(a.released)) return false;
            ambient::Ped p{};
            if (!ambientBridge.resolve(walker, &p) || !p.eligible) return false;
            if (!net) {
                // a walker that reacts to something of its own says nothing about sips: take another, and say so
                PedState now;
                bool calm = now.Read(walker) && now.slots[0] < 0 && now.slots[1] < 0 && now.slots[2] < 0;
                if (!calm) {
                    calmAt = 0;
                    if (now.slots[2] < 0) return false;
                    Record("disturbed before the sip");
                    Remove();
                    return false;
                }
                if (!calmAt) calmAt = frame.now;
                if (!p.id.netId || frame.now - calmAt < 700) return false;
                net = p.id.netId;
                Record("announced");
                Signal(Name(i, "walker"));
            }
            // out of everyone's sight the client takes the ID back, and gives another one later
            return Signalled(Name(i, "seen")) && (a.trouble == Trouble::LateView) == !p.id.netId;
        });
        Wait("sip", "the mod reports an end", 25000, [this, i, &a] {
            if (!stepAt) return false;
            if (!sip.sequence || sip.handle != walker) {
                probe::Start request{sizeof(request), walker, a.standMs, a.clip, a.trouble == Trouble::LateView,
                                     a.trouble == Trouble::KeepsDrink ? probe::Fault::KeepDrink : probe::Fault::None};
                bool taken = start(&request);
                ReadSip();
                Record("requested");
                return !Expect(taken, "the mod refused to start");
            }
            auto* ped = Ped();
            bool drinking = sip.phase == probe::Phase::Drink;
            if (!shotAt && sip.phase != probe::Phase::Idle && sip.phase != probe::Phase::Prepare) LookAt();
            if (drinking) Picture(sip.clipTime);
            if (a.trouble == Trouble::ShotWhileStanding && (shotAt || (sip.phase == probe::Phase::Stand && sip.slotMs > 700))) Shoot();
            if (a.trouble == Trouble::OwnerShot && (shotAt || (drinking && sip.clipTime >= a.at))) Shoot();
            if (a.trouble == Trouble::LateView && !troubled && drinking && sip.clipTime >= kReturnAt) {
                troubled = true;
                Signal(Name(i, "started"));
            }
            // the other player is gone and back: a new ID
            if (a.trouble == Trouble::GoesAway && !sip.netId) troubled = true;
            if ((a.trouble == Trouble::LateView || a.trouble == Trouble::GoesAway) && troubled && !renamed && sip.netId) {
                renamed = true;
                net = sip.netId;
                Record("announced again");
                Signal(Name(i, "renamed"));
            }
            if (ped && !troubled && drinking && sip.clipTime >= a.at) {
                if (a.trouble == Trouble::NewOrder) {
                    troubled = true;
                    CVector p = ped->GetPosition();
                    Record("new order");
                    Cmd(OP_TASK_GO_STRAIGHT_TO_COORD).I(walker).F(p.x + 6).F(p.y).F(p.z).I(PEDMOVE_WALK).I(4000).Run();
                } else if (a.trouble == Trouble::Cut) {
                    troubled = true;
                    Record("cut");  // as an event without a response does: the clip's task is asked to go, nothing follows
                    if (void* task = Field<void*>(ped->Intelligence(), 8)) CallVirtual<6, bool>(task, ped, 1, (void*)nullptr);
                } else if (a.trouble == Trouble::SwitchedOff) {
                    troubled = true;
                    Record("switched off");
                    Expect(cancel(), "the mod did not cancel");
                    ReadSip();
                } else if (a.trouble == Trouble::Dies) {
                    troubled = true;
                    Record("dies");
                    Cmd(OP_SET_CHAR_HEALTH).I(walker).I(0).Run();
                } else if (a.trouble == Trouble::Removed) {
                    troubled = true;
                    Record("removed from the world");
                    Cmd(OP_DELETE_CHAR).I(walker).Run();
                }
            }
            if (sip.phase != probe::Phase::Idle) return false;
            if (a.trouble == Trouble::Cut && ped && !Field<void*>(ped->Intelligence(), 8))
                if (void* task = Call<0x61A5A0, void*>(0x20)) {  // it goes on standing, with no sip
                    CallMethod<0x62F310>(task, 1500, false, false, 8.0f);
                    CallMethod<0x681AF0>((uint8_t*)ped->Intelligence() + 4, task, 1, false);
                }
            LookBack();
            Record("sip ended");
            stepAt = frame.now;
            origin = ped ? ped->GetPosition() : CVector{};
            return true;
        });
        bool shot = a.trouble == Trouble::OwnerShot || a.trouble == Trouble::PeerShot || a.trouble == Trouble::ShotWhileStanding;
        bool ends = a.trouble == Trouble::Dies || a.trouble == Trouble::Removed || a.trouble == Trouble::HandedOver;
        Wait("recovery", "the walker moves on, or 12 s", 15000, [this, i, shot, ends] {
            if (ends) {  // no walker of ours is left: only watch for a while what stays behind
                if (frame.now - stepAt < 2500) return false;
                Signal(Name(i, "over"));
                return true;
            }
            PedState now;
            bool calm = now.Read(walker) && now.slots[0] < 0 && now.slots[1] < 0 && now.slots[2] < 0;
            bool walked = walk.Update(walker, calm, frame.gameTime, 1.5f, 800);
            bool fled = shot && Ped() && frame.now - stepAt > 2500 && (Ped()->GetPosition() - origin).Length2D() > 5;
            if (!walked && !fled && frame.now - stepAt < 12000) return false;
            Record(walked ? "recovered" : fled ? "fled" : "no recovery");
            Signal(Name(i, "over"));
            return true;
        });
        Wait("done", "the observer has seen the end", 15000, [this, i] {
            if (!Signalled(Name(i, "done"))) return false;
            if (acts[i].trouble == Trouble::KeepsDrink) EachCan([](CObject* o) { Cmd(OP_DELETE_OBJECT).I(GetObjectRef(o)).Run(); });
            Remove();
            stepAt = 0;
            return true;
        });
    }

    void PlanObserver(int i) {
        const Act& a = acts[i];
        Setup(a.name, "the owner's walker is here, or out of sight", 30000, [this, i, &a] {
            if (act != i || !stepAt) Begin(i), stepAt = frame.now;
            if (!fixture.Stream({acts[act].model, kGunModel}) || !Signalled(Name(i, "walker"))) return false;
            ambient::Ped p{};
            bool here = ambientBridge.network(peer, net, &p);
            if (here) walker = p.id.handle;
            if (a.trouble == Trouble::LateView) {
                if (!away) away = true, fixture.Teleport(kFarAt);
                if (here || Ped()) return false;
                walker = -1;
            } else if (!here) {
                return false;
            }
            Record(here ? "mirrored" : "out of sight");
            LookAt();
            Signal(Name(i, "seen"));
            return true;
        });
        Wait("watch", "the owner's sip and recovery are over", 45000, [this, i, &a] {
            if (!stepAt) return false;
            if (away && Signalled(Name(i, "started"))) {
                away = false;
                Record("coming back");
                fixture.Teleport(kPeerAt);
            }
            if (a.trouble == Trouble::GoesAway) {
                if (!troubled && Clip().time >= a.at) {
                    troubled = away = true;
                    shotAt = frame.now;
                    Record("going away");
                    LookBack();
                    fixture.Teleport(kFarAt);
                } else if (away && frame.now - shotAt > 900) {
                    away = false;
                    Record("coming back");
                    fixture.Teleport(kPeerAt);
                }
            }
            if (a.trouble == Trouble::HandedOver && !troubled && Ped() && Clip().time >= a.at) {
                troubled = true;
                Record("asking for the walker");
                Peds::Instance().RequestOwnership(Ped());
            }
            if (!Ped()) {
                ambient::Ped p{};
                walker = -1;
                if (a.trouble == Trouble::LateView || a.trouble == Trouble::GoesAway) Signalled(Name(i, "renamed"));
                if (!away && ambientBridge.network(peer, net, &p)) {
                    walker = p.id.handle;
                    Record("mirrored");
                }
            }
            Seen seen = Clip();
            if (!away && (a.trouble == Trouble::GoesAway || !shotAt)) LookAt();
            if (seen.clip >= 0) Picture(seen.time);
            if (a.trouble == Trouble::PeerShot && (shotAt || (seen.time >= a.at && seen.blend > 0.5f))) Shoot();
            if (!Signalled(Name(i, "over"))) return false;
            LookBack();
            stepAt = frame.now;
            if (Ped()) origin = Ped()->GetPosition();
            Record("owner is over");
            return true;
        });
        Wait("mirror-walk", "the copy walks too, or 4 s", 8000, [this, i, &a] {
            auto* ped = Ped();
            float moved = ped ? (ped->GetPosition() - origin).Length2D() : 0;
            bool alone = a.trouble == Trouble::Dies || a.trouble == Trouble::Removed;
            if (moved < 1 && frame.now - stepAt < (alone ? 500 : 4000)) return false;
            Record(moved >= 1 ? "mirror moved" : "mirror stayed");
            Signal(Name(i, "done"));
            stepAt = 0;
            return true;
        });
    }

    void Play(std::vector<Act> list) {
        acts = std::move(list);
        if (!updatePads) mem::RedirectCallFn(0x53BEE6, &PressedPads, &updatePads);
        fixture.QuietStreet();
        fixture.Teleport(Observer() ? kPeerAt : kOwnerAt);
        Cmd(0x01F0).I(0).Run();  // SET_MAX_WANTED_LEVEL: a star would end the run
        Cmd(OP_SET_TIME_OF_DAY).I(12).I(0).Run();
        Setup("arm", "mod exports, models and a pistol", 12000, [this] {
            HMODULE mod = GetModuleHandleA("LivelyPeds.asi");
            if (Observer() && !observerHasMod) {
                if (!Expect(!mod, "the observer should not have the mod")) return false;
            } else {
                if (!mod) return false;
                start = (probe::StartFn)(void*)GetProcAddress(mod, "LivelyPedsStartV1");
                read = (probe::StateFn)(void*)GetProcAddress(mod, "LivelyPedsGetStateV1");
                cancel = (probe::CancelFn)(void*)GetProcAddress(mod, "LivelyPedsCancelV1");
                setAuto = (probe::SetAutoFn)(void*)GetProcAddress(mod, "LivelyPedsSetAutoV1");
                if (!Expect(start && cancel && ReadSip(), "the mod's debug exports are off")) return false;
                if (setAuto) setAuto(0);
                cancel();
            }
            if (!fixture.Stream({acts[act].model, kGunModel})) return false;
            if (!stepAt) stepAt = frame.now;
            if (frame.now - stepAt < 3000) return false;  // the loaded game fades in
            stepAt = 0;
            Cmd(OP_GIVE_WEAPON_TO_CHAR).I(fixture.player).I(kGun).I(200).Run();
            Cmd(OP_SET_CURRENT_CHAR_WEAPON).I(fixture.player).I(kGun).Run();
            sip = {};
            Record(NativeBytes().c_str());
            return true;
        });
        for (int i = 0; i < (int)acts.size(); ++i) Observer() ? PlanObserver(i) : PlanOwner(i);
        if (!emote) return;
        // The player's own bottle emote: a reference for the hand and the bottle only, it says nothing about walkers.
        Wait("emote", "the bottle emote played or refused", 8000, [this] {
            if (!stepAt) {
                stepAt = frame.now;
                act = (int)acts.size();
                std::string why = "no such emote";
                auto* emote = anims::Find(kBottleEmote);
                bool played = emote && anims::Play(*emote, why);
                Record(played ? "emote" : ("emote refused: " + why).c_str());
                if (!played) return true;
            }
            walker = fixture.player;
            LookAt();
            if (!pictures && frame.now - stepAt > 1300) {
                ++pictures;
                core::RequestScreenshot("emote.shot", false, 1);
            }
            return frame.now - stepAt > 3500;
        });
    }

    void Observe() override {
        ReadSip();
        if (acts.empty()) return;
        if (frame.gameTime == sampledAt || !stepAt) return;  // also without a walker: a can may be left
        sampledAt = frame.gameTime;
        Record("sample");
    }

    void Reset() override {
        pressFire = pressAim = 0;
        LookBack();
        if (act < (int)acts.size() && !Observer()) {
            Remove();
            if (acts[act].trouble == Trouble::KeepsDrink) EachCan([](CObject* o) { Cmd(OP_DELETE_OBJECT).I(GetObjectRef(o)).Run(); });
        }
        Cmd(OP_REMOVE_ALL_CHAR_WEAPONS).I(fixture.player).Run();
        Cmd(0x01F0).I(6).Run();
    }

    void Details(std::ostream& out) const override {
        out << std::setprecision(8) << ",\"tick\":" << GetTickCount() << ",\"frame\":" << Ref<uint32_t>(addr::FrameCounter) << ",\"act\":" << std::quoted(act < (int)acts.size() ? acts[act].name : "emote") << ",\"net_id\":" << net
            << ",\"handle\":" << walker << ",\"block\":" << BlockReady()
            << ",\"ammo\":" << FindPlayerPed(0)->ActiveWeapon().ammoInClip << ",\"end\":" << int(sip.end)
            << ",\"phase\":" << int(sip.phase) << ",\"sip_net\":" << sip.netId << ",\"sip_s\":" << sip.clipTime
            << ",\"sip_total\":" << sip.clipTotal << ",\"prepare_ms\":" << sip.prepareMs << ",\"stand_ms\":" << sip.standMs
            << ",\"slot_ms\":" << sip.slotMs << ",\"loaded_at_start\":" << int(sip.loadedAtStart)
            << ",\"blocker\":" << std::quoted(sip.blocker) << ",\"mod\":" << (read != nullptr) << ",\"drink\":" << sip.drink
            << ",\"drink_out\":" << int(sip.drinkOut) << ",\"made\":" << sip.drinksMade << ",\"removed\":" << sip.drinksRemoved
            << ",\"gone\":" << sip.drinksGone;
        auto* ped = Ped();
        out << ",\"cans\":[";
        const char* comma = "";
        EachCan([&](CObject* o) {
            CVector p = o->GetPosition();
            out << comma << "{\"handle\":" << GetObjectRef(o) << ",\"type\":" << int(Field<uint8_t>(o, 0x13C)) << ",\"visible\":"
                << o->IsVisible() << ",\"pos\":[" << p.x << ',' << p.y << ',' << p.z << "]}";
            comma = ",";
        });
        out << ']';
        PedState tasks;
        if (!ped || !ped->RwObject() || !tasks.Read(walker)) {
            out << ",\"ped\":null";
            return;
        }
        ambient::Ped p{};
        bool known = ambientBridge.resolve(walker, &p);
        Seen c = Clip();
        CVector at = ped->GetPosition();
        void* partial = Field<void*>(ped->Intelligence(), 4 + 4 * 9);
        CVector hand, head;
        CallMethod<0x5E4280>(ped, &hand, 34, true), CallMethod<0x5E4280>(ped, &head, 5, true);
        out << ",\"ped\":{\"owner\":" << (known ? int(p.id.owner) : -1) << ",\"net_id\":" << p.id.netId
            << ",\"alive\":" << int(p.alive) << ",\"model\":" << ped->ModelIndex() << ",\"on_screen\":" << CallMethod<0x534540, bool>(ped) << ",\"age_ms\":" << p.age << ",\"pos\":[" << at.x << ',' << at.y << ',' << at.z
            << "],\"hand\":[" << hand.x << ',' << hand.y << ',' << hand.z << "],\"head\":[" << head.x << ',' << head.y << ',' << head.z
            << "],\"move\":" << tasks.move << ",\"slots\":[";
        for (int i = 0; i < 5; ++i) out << (i ? "," : "") << tasks.slots[i];
        out << "],\"events\":[" << EventOf(ped, 0x3C) << ',' << EventOf(ped, 0x40) << "],\"partial\":" << (partial ? CallVirtual<4, int>(partial) : -1) << ",\"damage_ms\":" << p.damageTime
            << ",\"clip\":" << c.clip << ",\"clip_s\":" << c.time << ",\"clip_total\":" << c.total << ",\"blend\":" << c.blend
            << ",\"blend_delta\":" << c.delta << ",\"left_m\":" << BoneGap(ped, 34, 5) << ",\"right_m\":" << BoneGap(ped, 24, 5)
            << "}";
    }
};
}  // namespace coop::test
