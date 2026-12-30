#pragma once
// Paired live co-op scenario for T6 experimental routines: moving bag-carrying shopper and scheduled street cleaner.
// Never uses an anonymous namespace (keeps one state across all probe cases).
#include <windows.h>

#include <cmath>
#include <deque>
#include <iomanip>
#include <sstream>

#include "LivelyPair.h"

namespace coop::test {
namespace lively_routines {
using namespace game;
using namespace game::script;
using namespace lively_pair;

// Validated flat Idlewood commercial strip (Pizza Stack / Barber / Tattoo) and outside-zone Grove Street.
inline const CVector kRodeoOwner{1939.0f, -1769.5f, 13.5f};
inline const CVector kRodeoPeer{1935.0f, -1769.5f, 13.5f};
inline const CVector kRodeoSpot{1946.0f, -1769.5f, 13.5f};
inline const CVector kRodeoFarPed{1962.0f, -1769.5f, 13.5f};
inline const CVector kIdlewoodOwner{2490.0f, -1666.0f, 13.5f};
inline const CVector kIdlewoodPeer{2484.0f, -1666.0f, 13.5f};
inline const CVector kIdlewoodPed{2496.0f, -1660.0f, 13.3f};

constexpr int kBagModel = 2663;  // CJ_BS_BAG
constexpr int kMopModel = 2712;  // CJ_MOP
constexpr int kPedModel = 7;     // civilian male
constexpr int kGunModel = 346;   // COLT45

inline const char* RoutineEndName(lively::probe::RoutineEnd e) {
    static constexpr const char* kNames[] = {
        "none",          "completed",     "outside-hours", "outside-zone", "spot-occupied", "spot-claimed",
        "spot-yielded",  "not-ready",     "not-assigned",  "stand-ended",  "no-clip",       "frozen",
        "cut",           "danger",        "running",       "replaced",     "unavailable",   "lost",
        "world-changed", "no-prop",       "prop-lost",
    };
    size_t i = static_cast<size_t>(e);
    return i < std::size(kNames) ? kNames[i] : "unknown";
}
}  // namespace lively_routines

struct LivelyRoutines : Scenario {
    lively::probe::SetAutoFn setAuto = nullptr;
    lively::probe::ResetFn resetMod = nullptr;
    lively::probe::ShopperStartFn shopStart = nullptr;
    lively::probe::ShopperStateFn shopState = nullptr;
    lively::probe::ShopperCancelFn shopCancel = nullptr;
    lively::probe::CleanerStartFn cleanStart = nullptr;
    lively::probe::CleanerStateFn cleanState = nullptr;
    lively::probe::CleanerCancelFn cleanCancel = nullptr;

    std::deque<std::string> labels;
    std::string act;
    int walker = -1;
    uint16_t net = 0;
    uint32_t sampledAt = 0, stepAt = 0;
    bool shot = false, noIfpObserver = false, tookShot = false, camera = false;
    int watchModel = lively_routines::kBagModel;
    lively::probe::ShopperState sh{};
    lively::probe::CleanerState cl{};

    const char* Label(std::string s) {
        labels.push_back(std::move(s));
        return labels.back().c_str();
    }

    void Signal(const std::string& name, uint16_t id = 0) {
        std::ofstream("barrier.tmp") << RunId() << ' ' << id;
        Expect(MoveFileA("barrier.tmp", (name + ".out").c_str()), "cannot publish barrier");
    }
    bool Signalled(const std::string& name, uint16_t* idOut = nullptr) {
        std::ifstream input(name + ".in");
        std::string run;
        uint16_t id = 0;
        if (!input || !(input >> run >> id)) return false;
        if (!Expect(run == RunId(), "barrier of another run")) return false;
        if (idOut && id) *idOut = id;
        return true;
    }

    CPed* Ped() const { return walker >= 0 ? GetPed(walker) : nullptr; }

    bool ReadShop() {
        sh.size = sizeof(sh);
        return shopState && shopState(&sh);
    }
    bool ReadClean() {
        cl.size = sizeof(cl);
        return cleanState && cleanState(&cl);
    }

    void ClearWalker() {
        if (walker >= 0) {
            if (GetPed(walker)) Cmd(OP_DELETE_CHAR).I(walker).Run();
            walker = -1;
        }
        net = 0;
    }

    int SpawnCivilianAt(CVector pt) {
        if (!fixture.Stream({lively_routines::kPedModel, lively_routines::kGunModel}) || !fixture.Ground(pt))
            return -1;
        return fixture.Civilian(lively_routines::kPedModel, pt);
    }

    void FireShot() {
        Cmd(OP_SET_CHAR_HEADING).I(fixture.player).F(180.0f).Run();
        pressAim = pressFire = 45;
    }

    void LookAt() {
        auto* ped = Ped();
        if (!ped) return;
        float h = ped->CurrentRotation() + 0.5f;
        CVector p = ped->GetPosition();
        camera = true;
        Cmd(0x015F).F(p.x - std::sin(h) * 2.2f).F(p.y + std::cos(h) * 2.2f).F(p.z + 0.7f).F(0).F(0).F(0).Run();
        Cmd(0x0160).F(p.x).F(p.y).F(p.z + 0.35f).I(2).Run();
    }
    void LookBack() {
        if (camera) Cmd(0x02EB).Run();
        camera = false;
    }

    LivelyPair::Seen RoutineClip() const {
        LivelyPair::Seen s;
        auto* ped = Ped();
        if (!ped) return s;
        static const uint32_t keys[] = {Call<0x53CF30, uint32_t>("lp_sweep_loop"),
                                        Call<0x53CF30, uint32_t>("lp_carry_bag")};
        for (void* a = anim::First(ped->RwObject()); a; a = anim::Next(a)) {
            auto* h = anim::Hierarchy(a);
            for (int c = 0; c < 2; ++c) {
                if (!h || anim::NameKey(h) != keys[c] || (s.clip >= 0 && anim::BlendAmount(a) <= s.blend)) continue;
                s = {c, anim::CurrentTime(a), anim::TotalTime(h), anim::BlendAmount(a), anim::BlendDelta(a)};
            }
        }
        return s;
    }

    void AppendProps(std::ostream& out, int modelId) const {
        out << ",\"props\":[";
        auto* pool = ObjectPool();
        bool first = true;
        for (int i = 0; pool && i < pool->size; ++i) {
            if (pool->byteMap[i] < 0) continue;
            auto* o = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
            if (!o->IsObject() || o->ModelIndex() != modelId) continue;
            CVector p = o->GetPosition();
            if (!first) out << ',';
            first = false;
            out << "{\"handle\":" << Call<0x550020, int>(o) << ",\"model\":" << modelId << ",\"pos\":[" << p.x << ','
                << p.y << ',' << p.z << "]}";
        }
        out << ']';
    }

    void Details(std::ostream& out) const override {
        out << std::fixed << std::setprecision(3);
        out << ",\"act\":\"" << act << "\",\"net\":" << net << ",\"handle\":" << walker
            << ",\"tick\":" << frame.now;
        if (auto* ped = Ped()) {
            CVector pos = ped->GetPosition();
            int wg = Field<int32_t>(ped, 0x4D4);
            void* intel = ped->Intelligence();
            int p3 = -1, p4 = -1;
            if (intel) {
                void* mgr = (uint8_t*)intel + 4;
                auto typeAt = [&](int slot) {
                    void* t = Field<void*>(mgr, 4 * slot);
                    return t ? CallVirtual<4, int>(t) : -1;
                };
                p3 = typeAt(3);
                p4 = typeAt(4);
            }
            auto clip = RoutineClip();
            CVector rhand{};
            bool hasBone = false;
            if (ped->RwObject()) {
                CallMethod<0x5E4280>(ped, &rhand, 24 /* BONE_RIGHTHAND */, true);
                hasBone = true;
            }
            out << ",\"ped\":{\"pos\":[" << pos.x << ',' << pos.y << ',' << pos.z << "],\"move\":" << ped->MoveState()
                << ",\"wg\":" << wg << ",\"wander\":" << (p3 == 912 || p4 == 912 ? 912 : -1) << ",\"clip\":" << clip.clip
                << ",\"clip_s\":" << clip.time << ",\"clip_total\":" << clip.total << ",\"blend\":" << clip.blend
                << ",\"blend_delta\":" << clip.delta;
            if (hasBone) out << ",\"rhand\":[" << rhand.x << ',' << rhand.y << ',' << rhand.z << ']';
            out << '}';
        } else {
            out << ",\"ped\":null";
        }
        out << ",\"shop\":{\"seq\":" << sh.sequence << ",\"phase\":" << int(sh.phase) << ",\"end\":\""
            << lively_routines::RoutineEndName(sh.end) << "\",\"gait\":" << int(sh.gaitPreserved)
            << ",\"swg\":" << sh.startWalkGroup << ",\"lwg\":" << sh.lastWalkGroup << ",\"walk_m\":" << sh.walkDistM
            << ",\"prop_out\":" << int(sh.propOut) << ",\"made\":" << sh.propsMade << ",\"rem\":" << sh.propsRemoved
            << ",\"gone\":" << sh.propsGone << ",\"blocker\":\"" << sh.blocker << "\"}";
        out << ",\"clean\":{\"seq\":" << cl.sequence << ",\"phase\":" << int(cl.phase) << ",\"end\":\""
            << lively_routines::RoutineEndName(cl.end) << "\",\"claim\":" << int(cl.claimHeld)
            << ",\"prop_out\":" << int(cl.propOut) << ",\"made\":" << cl.propsMade << ",\"rem\":" << cl.propsRemoved
            << ",\"gone\":" << cl.propsGone << ",\"csent\":" << cl.claimsSent << ",\"rsent\":" << cl.releasesSent
            << ",\"rseen\":" << cl.remoteClaimsSeen << ",\"blocker\":\"" << cl.blocker << "\"}";
        AppendProps(out, watchModel);
    }

    void RunNoIfp() {
        noIfpObserver = true;
        fixture.QuietStreet();
        fixture.Teleport(Observer() ? lively_routines::kRodeoPeer : lively_routines::kRodeoOwner);
        Cmd(0x01F0).I(0).Run();

        Setup("arm", "arm owner with custom IFP; observer without mod/IFP", 15000, [this] {
            if (!Observer()) {
                HMODULE mod = GetModuleHandleA("LivelyPeds.asi");
                if (!mod) return false;
                setAuto = (lively::probe::SetAutoFn)(void*)GetProcAddress(mod, "LivelyPedsSetAutoV1");
                resetMod = (lively::probe::ResetFn)(void*)GetProcAddress(mod, "LivelyPedsResetV1");
                shopStart = (lively::probe::ShopperStartFn)(void*)GetProcAddress(mod, "LivelyPedsShopperStartV1");
                shopState = (lively::probe::ShopperStateFn)(void*)GetProcAddress(mod, "LivelyPedsShopperStateV1");
                shopCancel = (lively::probe::ShopperCancelFn)(void*)GetProcAddress(mod, "LivelyPedsShopperCancelV1");
                cleanStart = (lively::probe::CleanerStartFn)(void*)GetProcAddress(mod, "LivelyPedsCleanerStartV1");
                cleanState = (lively::probe::CleanerStateFn)(void*)GetProcAddress(mod, "LivelyPedsCleanerStateV1");
                cleanCancel = (lively::probe::CleanerCancelFn)(void*)GetProcAddress(mod, "LivelyPedsCleanerCancelV1");
                if (!Expect(setAuto && resetMod && shopStart && shopState && shopCancel && cleanStart && cleanState &&
                                cleanCancel,
                            "T6/T13 debug exports unavailable"))
                    return false;
                setAuto(0);
                resetMod();
                ReadShop();
                ReadClean();
            }
            if (!stepAt) stepAt = frame.now;
            if (frame.now - stepAt < 2500) return false;
            stepAt = 0;
            Signal("armed");
            return true;
        });
        Wait("peer-armed", "both clients armed", 15000, [this] { return Signalled("armed"); });

        AddShopperLive("shopper-walk", false, lively::probe::RoutineFault::None);
        AddCleanerLive("cleaner-sweep", false, lively::probe::RoutineFault::None);

        Wait("cleanup", "no-ifp acts completed cleanly", 5000, [this] {
            LookBack();
            ClearWalker();
            if (resetMod) resetMod();
            return Expect(true, "reset");
        });
    }

    void RunAll() {
        fixture.QuietStreet();
        fixture.Teleport(Observer() ? lively_routines::kRodeoPeer : lively_routines::kRodeoOwner);
        Cmd(0x01F0).I(0).Run();  // SET_MAX_WANTED_LEVEL 0

        Setup("arm", "load LivelyPeds T6 debug exports", 15000, [this] {
            HMODULE mod = GetModuleHandleA("LivelyPeds.asi");
            if (!mod) return false;
            setAuto = (lively::probe::SetAutoFn)(void*)GetProcAddress(mod, "LivelyPedsSetAutoV1");
            resetMod = (lively::probe::ResetFn)(void*)GetProcAddress(mod, "LivelyPedsResetV1");
            shopStart = (lively::probe::ShopperStartFn)(void*)GetProcAddress(mod, "LivelyPedsShopperStartV1");
            shopState = (lively::probe::ShopperStateFn)(void*)GetProcAddress(mod, "LivelyPedsShopperStateV1");
            shopCancel = (lively::probe::ShopperCancelFn)(void*)GetProcAddress(mod, "LivelyPedsShopperCancelV1");
            cleanStart = (lively::probe::CleanerStartFn)(void*)GetProcAddress(mod, "LivelyPedsCleanerStartV1");
            cleanState = (lively::probe::CleanerStateFn)(void*)GetProcAddress(mod, "LivelyPedsCleanerStateV1");
            cleanCancel = (lively::probe::CleanerCancelFn)(void*)GetProcAddress(mod, "LivelyPedsCleanerCancelV1");
            if (!Expect(setAuto && resetMod && shopStart && shopState && shopCancel && cleanStart && cleanState &&
                            cleanCancel,
                        "T6 debug exports unavailable"))
                return false;
            setAuto(0);
            resetMod();
            ReadShop();
            ReadClean();
            if (!stepAt) stepAt = frame.now;
            if (frame.now - stepAt < 2000) return false;
            stepAt = 0;
            Signal("armed");
            return true;
        });
        Wait("peer-armed", "both clients armed", 15000, [this] { return Signalled("armed"); });

        AddShopperRejection("shopper-night", 2, lively_routines::kRodeoOwner, lively_routines::kRodeoPeer,
                            lively_routines::kRodeoSpot);
        AddShopperRejection("shopper-outside", 12, lively_routines::kIdlewoodOwner, lively_routines::kIdlewoodPeer,
                            lively_routines::kIdlewoodPed);
        AddShopperLive("shopper-walk", false, lively::probe::RoutineFault::None);
        AddShopperLive("shopper-shot", true, lively::probe::RoutineFault::None);
        AddShopperLive("shopper-fault-keep-bag", false, lively::probe::RoutineFault::KeepProp);

        AddCleanerRejection("cleaner-afternoon", 14, lively_routines::kRodeoSpot, false);
        AddCleanerRejection("cleaner-outside", 6, lively_routines::kRodeoFarPed, false);
        AddCleanerRejection("cleaner-occupied", 6, lively_routines::kRodeoSpot, true);
        AddCleanerLive("cleaner-sweep", false, lively::probe::RoutineFault::None);
        AddCleanerLive("cleaner-shot", true, lively::probe::RoutineFault::None);
        AddCleanerContend();
        AddCleanerLive("cleaner-fault-keep-prop", false, lively::probe::RoutineFault::KeepProp);

        Wait("cleanup", "all routine acts completed and reset cleanly", 5000, [this] {
            ClearWalker();
            if (resetMod) resetMod();
            return Expect(true, "reset");
        });
    }

    void AddShopperRejection(const char* name, int hour, CVector ownerPos, CVector peerPos, CVector pedPos) {
        std::string n(name);
        Setup(Label(n + "-prep"), Label("setup " + n), 15000, [this, n, hour, ownerPos, peerPos, pedPos] {
            act = n;
            watchModel = lively_routines::kBagModel;
            if (!stepAt) {
                ClearWalker();
                fixture.Teleport(Observer() ? peerPos : ownerPos);
                Cmd(OP_SET_TIME_OF_DAY).I(hour).I(0).Run();
                stepAt = frame.now;
            }
            if (frame.now - stepAt < 1200) return false;
            if (!Observer()) {
                walker = SpawnCivilianAt(pedPos);
                if (walker < 0) return false;
                lively::probe::ShopperStart st{sizeof(st), walker, 3000, 1, lively::probe::RoutineFault::None};
                shopStart(&st);
                ReadShop();
                Record("rejected");
            }
            stepAt = 0;
            Signal(n + "-done");
            return true;
        });
        Wait(Label(n + "-sync"), Label("sync " + n), 15000, [this, n] { return Signalled(n + "-done"); });
    }

    void AddShopperLive(const char* name, bool shoot, lively::probe::RoutineFault fault) {
        std::string n(name);
        Setup(Label(n + "-prep"), Label("setup " + n), 20000, [this, n, shoot] {
            act = n;
            watchModel = lively_routines::kBagModel;
            shot = false;
            tookShot = false;
            LookBack();
            if (!stepAt) {
                ClearWalker();
                fixture.Teleport(Observer() ? lively_routines::kRodeoPeer : lively_routines::kRodeoOwner);
                Cmd(OP_SET_TIME_OF_DAY).I(12).I(0).Run();
                if (Observer() && shoot) {
                    Cmd(0x01B2).I(fixture.player).I(22 /* WEAPON_PISTOL */).I(20).Run();
                    Cmd(0x01B9).I(fixture.player).I(22).Run();
                }
                stepAt = frame.now;
            }
            if (frame.now - stepAt < 1200) return false;
            if (!Observer()) {
                walker = SpawnCivilianAt(lively_routines::kRodeoSpot);
                if (walker < 0) return false;
            }
            stepAt = 0;
            Signal(n + "-ready");
            return true;
        });
        Wait(Label(n + "-peer-ready"), Label("peer ready " + n), 15000, [this, n] { return Signalled(n + "-ready"); });

        if (!Observer()) {
            Wait(Label(n + "-run"), Label("run " + n), 25000, [this, n, shoot, fault] {
                if (!stepAt) {
                    ambient::Ped p{};
                    if (!ambientBridge.resolve(walker, &p) || !p.id.netId) return false;
                    net = p.id.netId;
                    uint32_t ms = (fault == lively::probe::RoutineFault::KeepProp) ? 1200 : 3500;
                    lively::probe::ShopperStart st{sizeof(st), walker, ms, 0, fault};
                    if (!shopStart(&st)) return false;
                    stepAt = frame.now;
                    Signal(n + "-go", net);
                }
                ReadShop();
                if (frame.now - sampledAt >= 20) {
                    sampledAt = frame.now;
                    Record("sample");
                }
                if (shoot && !shot && sh.phase == lively::probe::RoutinePhase::Active && sh.activeMs >= 900) {
                    shot = true;
                    Signal(n + "-shoot");
                }
                if (!shoot && fault == lively::probe::RoutineFault::None && !noIfpObserver &&
                    sh.phase == lively::probe::RoutinePhase::Active) {
                    LookAt();
                    if (!tookShot && sh.activeMs >= 1000) {
                        tookShot = true;
                        core::RequestScreenshot("shopper-carry.shot", false, 1);
                    }
                }
                if (sh.phase == lively::probe::RoutinePhase::Idle) {
                    LookBack();
                    stepAt = 0;
                    Record("ended");
                    Signal(n + "-ended");
                    return true;
                }
                return false;
            });
            Wait(Label(n + "-recover"), Label("recovery " + n), 10000, [this, n, shoot, fault] {
                if (fault != lively::probe::RoutineFault::None) {
                    if (!stepAt) stepAt = frame.now;
                    if (frame.now - sampledAt >= 20) {
                        sampledAt = frame.now;
                        Record("post");
                    }
                    if (frame.now - stepAt >= 600) {
                        if (sh.prop >= 0) Cmd(OP_DELETE_OBJECT).I(sh.prop).Run();
                        stepAt = 0;
                        Signal(n + "-fin");
                        return true;
                    }
                    return false;
                }
                if (!stepAt) stepAt = frame.now;
                if (frame.now - sampledAt >= 20) {
                    sampledAt = frame.now;
                    Record("post");
                }
                if (shoot ? (frame.now - stepAt >= 1200) : (frame.now - stepAt >= 2800)) {
                    stepAt = 0;
                    Signal(n + "-fin");
                    return true;
                }
                return false;
            });
            Wait(Label(n + "-peer-fin"), Label("peer fin " + n), 15000, [this, n] { return Signalled(n + "-fin"); });
        } else {
            Wait(Label(n + "-obs"), Label("observe " + n), 30000, [this, n, shoot] {
                if (!net) Signalled(n + "-go", &net);
                if (net && walker < 0) {
                    ambient::Ped p{};
                    if (ambientBridge.network(peer, net, &p)) walker = p.id.handle;
                }
                if (shoot && !shot && Signalled(n + "-shoot")) {
                    shot = true;
                    FireShot();
                    Record("fired");
                }
                ReadShop();
                if (frame.now - sampledAt >= 20) {
                    sampledAt = frame.now;
                    Record("sample");
                }
                if (Signalled(n + "-fin")) {
                    Signal(n + "-fin");
                    return true;
                }
                return false;
            });
        }
    }

    void AddCleanerRejection(const char* name, int hour, CVector pedPos, bool observerOccupies) {
        std::string n(name);
        Setup(Label(n + "-prep"), Label("setup " + n), 15000, [this, n, hour, observerOccupies] {
            act = n;
            watchModel = lively_routines::kMopModel;
            if (!stepAt) {
                ClearWalker();
                fixture.Teleport(Observer() ? (observerOccupies ? lively_routines::kRodeoSpot : lively_routines::kRodeoPeer)
                                            : lively_routines::kRodeoOwner);
                Cmd(OP_SET_TIME_OF_DAY).I(hour).I(0).Run();
                stepAt = frame.now;
            }
            if (frame.now - stepAt < 1200) return false;
            stepAt = 0;
            Signal(n + "-pos");
            return true;
        });
        Wait(Label(n + "-peer-pos"), Label("peer positioned " + n), 15000, [this, n] { return Signalled(n + "-pos"); });
        Setup(Label(n + "-try"), Label("try " + n), 10000, [this, n, pedPos] {
            if (!Observer()) {
                walker = SpawnCivilianAt(pedPos);
                if (walker < 0) return false;
                lively::probe::CleanerStart st{sizeof(st), walker, 250, 1, 1, lively::probe::RoutineFault::None};
                cleanStart(&st);
                ReadClean();
                Record("rejected");
            }
            Signal(n + "-done");
            return true;
        });
        Wait(Label(n + "-sync"), Label("sync " + n), 15000, [this, n] { return Signalled(n + "-done"); });
    }

    void AddCleanerLive(const char* name, bool shoot, lively::probe::RoutineFault fault) {
        std::string n(name);
        Setup(Label(n + "-prep"), Label("setup " + n), 20000, [this, n, shoot] {
            act = n;
            watchModel = lively_routines::kMopModel;
            shot = false;
            tookShot = false;
            LookBack();
            if (!stepAt) {
                ClearWalker();
                fixture.Teleport(Observer() ? lively_routines::kRodeoPeer : lively_routines::kRodeoOwner);
                Cmd(OP_SET_TIME_OF_DAY).I(6).I(0).Run();
                if (Observer() && shoot) {
                    Cmd(0x01B2).I(fixture.player).I(22 /* WEAPON_PISTOL */).I(20).Run();
                    Cmd(0x01B9).I(fixture.player).I(22).Run();
                }
                stepAt = frame.now;
            }
            if (frame.now - stepAt < 1200) return false;
            if (!Observer()) {
                walker = SpawnCivilianAt(lively_routines::kRodeoSpot);
                if (walker < 0) return false;
            }
            stepAt = 0;
            Signal(n + "-ready");
            return true;
        });
        Wait(Label(n + "-peer-ready"), Label("peer ready " + n), 15000, [this, n] { return Signalled(n + "-ready"); });

        if (!Observer()) {
            Wait(Label(n + "-run"), Label("run " + n), 25000, [this, n, shoot, fault] {
                if (!stepAt) {
                    ambient::Ped p{};
                    if (!ambientBridge.resolve(walker, &p) || !p.id.netId) return false;
                    net = p.id.netId;
                    lively::probe::CleanerStart st{sizeof(st), walker, 250, 1, 0, fault};
                    if (!cleanStart(&st)) return false;
                    stepAt = frame.now;
                    Signal(n + "-go", net);
                }
                ReadClean();
                if (frame.now - sampledAt >= 20) {
                    sampledAt = frame.now;
                    Record("sample");
                }
                if (shoot && !shot && cl.phase == lively::probe::RoutinePhase::Active && cl.activeMs >= 700) {
                    shot = true;
                    Signal(n + "-shoot");
                }
                if (!shoot && fault == lively::probe::RoutineFault::None && !noIfpObserver &&
                    cl.phase == lively::probe::RoutinePhase::Active) {
                    LookAt();
                    if (!tookShot && cl.activeMs >= 700) {
                        tookShot = true;
                        core::RequestScreenshot("cleaner-sweep.shot", false, 1);
                    }
                }
                if (cl.phase == lively::probe::RoutinePhase::Idle) {
                    LookBack();
                    stepAt = 0;
                    Record("ended");
                    Signal(n + "-ended");
                    return true;
                }
                return false;
            });
            Wait(Label(n + "-recover"), Label("recovery " + n), 10000, [this, n, shoot, fault] {
                if (fault != lively::probe::RoutineFault::None) {
                    if (!stepAt) stepAt = frame.now;
                    if (frame.now - sampledAt >= 20) {
                        sampledAt = frame.now;
                        Record("post");
                    }
                    if (frame.now - stepAt >= 600) {
                        if (cl.prop >= 0) Cmd(OP_DELETE_OBJECT).I(cl.prop).Run();
                        stepAt = 0;
                        Signal(n + "-fin");
                        return true;
                    }
                    return false;
                }
                if (!stepAt) stepAt = frame.now;
                if (frame.now - sampledAt >= 20) {
                    sampledAt = frame.now;
                    Record("post");
                }
                if (shoot ? (frame.now - stepAt >= 1200) : (frame.now - stepAt >= 2800)) {
                    stepAt = 0;
                    Signal(n + "-fin");
                    return true;
                }
                return false;
            });
            Wait(Label(n + "-peer-fin"), Label("peer fin " + n), 15000, [this, n] { return Signalled(n + "-fin"); });
        } else {
            Wait(Label(n + "-obs"), Label("observe " + n), 30000, [this, n, shoot] {
                if (!net) Signalled(n + "-go", &net);
                if (net && walker < 0) {
                    ambient::Ped p{};
                    if (ambientBridge.network(peer, net, &p)) walker = p.id.handle;
                }
                if (shoot && !shot && Signalled(n + "-shoot")) {
                    shot = true;
                    FireShot();
                    Record("fired");
                }
                ReadClean();
                if (frame.now - sampledAt >= 20) {
                    sampledAt = frame.now;
                    Record("sample");
                }
                if (Signalled(n + "-fin")) {
                    Signal(n + "-fin");
                    return true;
                }
                return false;
            });
        }
    }

    void AddCleanerContend() {
        const std::string n = "cleaner-contend";
        Setup(Label(n + "-prep"), "setup cross-owner contention", 20000, [this, n] {
            act = n;
            watchModel = lively_routines::kMopModel;
            if (!stepAt) {
                ClearWalker();
                fixture.Teleport(Observer() ? lively_routines::kRodeoPeer : lively_routines::kRodeoOwner);
                Cmd(OP_SET_TIME_OF_DAY).I(6).I(0).Run();
                stepAt = frame.now;
            }
            if (frame.now - stepAt < 1200) return false;
            CVector pt = Observer() ? CVector{1949.5f, -1769.5f, 13.5f} : CVector{1942.5f, -1769.5f, 13.5f};
            walker = SpawnCivilianAt(pt);
            if (walker < 0) return false;
            stepAt = 0;
            Signal(n + "-ready");
            return true;
        });
        Wait(Label(n + "-peer-ready"), "both spawned for contention", 15000, [this, n] { return Signalled(n + "-ready"); });

        Wait(Label(n + "-race"), "simultaneous spot claim", 25000, [this, n] {
            if (!stepAt) {
                auto* p = Ped();
                if (!p || p->MoveState() != 4) return false;
                lively::probe::CleanerStart st{sizeof(st), walker, 250, 1, 1, lively::probe::RoutineFault::None};
                cleanStart(&st);
                stepAt = frame.now;
            }
            ReadClean();
            if (frame.now - sampledAt >= 50) {
                sampledAt = frame.now;
                Record("sample");
            }
            if (cl.phase == lively::probe::RoutinePhase::Idle) {
                stepAt = 0;
                Record("ended");
                Signal(n + "-done");
                return true;
            }
            return false;
        });
        Wait(Label(n + "-peer-done"), "both done contention", 25000, [this, n] { return Signalled(n + "-done"); });
    }
};

}  // namespace coop::test
