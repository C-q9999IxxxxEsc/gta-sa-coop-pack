#pragma once
// Paired free-roam and distant-owner scenarios for LivelyPeds.asi automatic scheduling.
// Never uses an anonymous namespace (keeps one state across all probe cases).
#include <windows.h>

#include <cmath>
#include <iomanip>
#include <sstream>

#include "LivelyPair.h"

namespace coop::test {
namespace lively_roam {
using namespace game;
using namespace game::script;
using namespace lively_pair;

// Real street locations with normal population, traffic and gangs (no QuietStreet()).
inline const CVector kBusyOwner{1950.0f, -1769.5f, 13.5f};
inline const CVector kBusyPeer{1940.0f, -1769.5f, 13.5f};
inline const CVector kFarOwner{1944.852f, -1769.554f, 13.5f};
inline const CVector kFarApproach{1960.852f, -1769.554f, 13.5f};
inline const CVector kHomeObserver{2490.0f, -1666.0f, 13.5f};
}  // namespace lively_roam

struct LivelyRoam : Scenario {
    lively::probe::StateFn read = nullptr;
    lively::probe::StatsFn readStats = nullptr;
    lively::probe::SetAutoFn setAuto = nullptr;
    lively::probe::CancelFn cancel = nullptr;
    lively::probe::ResetFn resetMod = nullptr;

    bool farMode = false;
    lively::probe::State sip{};
    lively::probe::Stats stats{};
    int walker = -1;
    int walkerModel = -1;
    uint16_t net = 0;
    uint32_t activeSeq = 0;
    uint32_t sampledAt = 0, stepAt = 0, recoverAt = 0, disableAt = 0;
    bool approachSent = false, announcedSent = false, startedSent = false, camera = false;
    bool sawUnannouncedStart = false, completedOne = false, disabledChecked = false;
    CVector lookedAt{}, origin{};
    float lookedFrom = 0;
    Walk walk;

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

    bool ReadMod() {
        sip.size = sizeof(sip);
        stats.size = sizeof(stats);
        return read && read(&sip) && readStats && readStats(&stats);
    }

    LivelyPair::Seen Clip() const {
        LivelyPair::Seen s;
        auto* ped = Ped();
        if (!ped) return s;
        static const uint32_t keys[] = {Call<0x53CF30, uint32_t>(lively::probe::ClipName(lively_pair::D2)),
                                        Call<0x53CF30, uint32_t>(lively::probe::ClipName(lively_pair::D1))};
        for (void* a = anim::First(ped->RwObject()); a; a = anim::Next(a)) {
            auto* h = anim::Hierarchy(a);
            for (int c = 0; c < 2; ++c) {
                if (!h || anim::NameKey(h) != keys[c] || (s.clip >= 0 && anim::BlendAmount(a) <= s.blend)) continue;
                s = {c, anim::CurrentTime(a), anim::TotalTime(h), anim::BlendAmount(a), anim::BlendDelta(a)};
            }
        }
        return s;
    }

    void LookAt() {
        auto* ped = Ped();
        if (!ped) return;
        float h = ped->CurrentRotation() + 0.7f;
        CVector p = ped->GetPosition();
        if (camera && (p - lookedAt).Length2D() < 0.25f &&
            std::fabs(std::remainder(h - lookedFrom, 6.2831853f)) < 0.3f) return;
        camera = true;
        lookedAt = p;
        lookedFrom = h;
        Cmd(0x015F).F(p.x - std::sin(h) * 2.2f).F(p.y + std::cos(h) * 2.2f).F(p.z + 0.8f).F(0).F(0).F(0).Run();
        Cmd(0x0160).F(p.x).F(p.y).F(p.z + 0.45f).I(2).Run();
    }
    void LookBack() {
        if (camera) Cmd(0x02EB).Run();
        camera = false;
    }

    float PeerDistance() const {
        if (peer < 0 || peer >= ambient::MaxPlayers || frame.local >= ambient::MaxPlayers) return -1.0f;
        const auto& a = frame.players[frame.local];
        const auto& b = frame.players[peer];
        if (!a.present || !b.present || !b.known) return -1.0f;
        float dx = a.pos.x - b.pos.x, dy = a.pos.y - b.pos.y;
        return std::sqrt(dx * dx + dy * dy);
    }

    void RunRoam(bool isFar) {
        farMode = isFar;
        CVector ownerStart = farMode ? lively_roam::kFarOwner : lively_roam::kBusyOwner;
        CVector peerStart = farMode ? lively_roam::kHomeObserver : lively_roam::kBusyPeer;
        fixture.Teleport(Observer() ? peerStart : ownerStart);
        Cmd(0x01F0).I(0).Run();  // SET_MAX_WANTED_LEVEL 0
        Cmd(OP_SET_TIME_OF_DAY).I(12).I(0).Run();

        Setup("arm", "mod exports and free-roam population", 15000, [this] {
            HMODULE mod = GetModuleHandleA("LivelyPeds.asi");
            if (!mod) return false;
            read = (lively::probe::StateFn)(void*)GetProcAddress(mod, "LivelyPedsGetStateV1");
            readStats = (lively::probe::StatsFn)(void*)GetProcAddress(mod, "LivelyPedsGetStatsV1");
            setAuto = (lively::probe::SetAutoFn)(void*)GetProcAddress(mod, "LivelyPedsSetAutoV1");
            cancel = (lively::probe::CancelFn)(void*)GetProcAddress(mod, "LivelyPedsCancelV1");
            resetMod = (lively::probe::ResetFn)(void*)GetProcAddress(mod, "LivelyPedsResetV1");
            if (!Expect(read && readStats && setAuto && cancel && resetMod && ReadMod(),
                        "the mod's debug exports are unavailable")) return false;
            if (!Expect(stats.autoEnabled == 1, "automatic scheduling is not enabled")) return false;
            if (!stepAt) stepAt = frame.now;
            if (frame.now - stepAt < 3000) return false;
            stepAt = 0;
            Record(lively_pair::NativeBytes().c_str());
            Signal("armed");
            return true;
        });

        Wait("peer-armed", "both clients armed", 15000, [this] { return Signalled("armed"); });

        if (!Observer()) {
            Wait("auto-break", "unforced drink break starts and finishes", 100000, [this] {
                if (!ReadMod()) return false;
                if (!activeSeq && sip.sequence > 0 && sip.phase >= lively::probe::Phase::Stand) {
                    ambient::Ped p{};
                    if (ambientBridge.resolve(sip.handle, &p)) {
                        if (farMode && p.id.netId != 0) return false;  // wait for genuine ID 0 start when far
                        activeSeq = sip.sequence;
                        walker = sip.handle;
                        walkerModel = Ped() ? Ped()->ModelIndex() : -1;
                        net = p.id.netId;
                        sawUnannouncedStart = (p.id.netId == 0);
                        Record(sawUnannouncedStart ? "far started" : "auto started");
                        if (farMode) {
                            approachSent = true;
                            Signal("approach");
                        } else if (net) {
                            startedSent = true;
                            Signal("started", net);
                        }
                    }
                }
                if (activeSeq) {
                    LookAt();
                    ambient::Ped p{};
                    if (ambientBridge.resolve(walker, &p) && p.id.netId && !net) {
                        net = p.id.netId;
                        Record("announced");
                        if (farMode && !announcedSent) {
                            announcedSent = true;
                            Signal("announced", net);
                        } else if (!farMode && !startedSent) {
                            startedSent = true;
                            Signal("started", net);
                        }
                    }
                    if (sip.sequence == activeSeq && sip.phase == lively::probe::Phase::Idle) {
                        bool done = sip.end == lively::probe::End::Completed;
                        Record(done ? "sip completed" : "sip interrupted");
                        if (done) {
                            completedOne = true;
                            recoverAt = frame.now;
                            walk = {};
                            return true;
                        }
                        // Interrupted by a real street event before approach; retry on next calm walker if not far-approached.
                        if (!approachSent) {
                            activeSeq = 0;
                            walker = -1;
                            walkerModel = -1;
                            net = 0;
                            LookBack();
                            return false;
                        }
                        recoverAt = frame.now;
                        walk = {};
                        return true;
                    }
                }
                return false;
            });

            Wait("recover", "walker recovers walking under intact wander", 14000, [this] {
                ReadMod();
                if (auto* ped = Ped()) {
                    LookAt();
                    PedState s;
                    if (s.Read(walker) && s.move == 4 && s.slots[0] < 0 && s.slots[1] < 0 && s.slots[2] < 0 &&
                        (s.slots[3] == 912 || s.slots[4] == 912)) {
                        if (walk.Update(walker, true, frame.gameTime, 2.0f, 800)) {
                            Record("recovered");
                            LookBack();
                            Signal("over", net);
                            return true;
                        }
                    } else {
                        walk = {};
                    }
                }
                if (frame.now - recoverAt < 12000) return false;
                Record("recovery timeout");
                LookBack();
                Signal("over", net);
                return true;
            });

            Wait("disable-reset", "disable and reset leave zero retained resources", 10000, [this] {
                if (!disableAt) {
                    disableAt = frame.now;
                    setAuto(0);
                    cancel();
                    resetMod();
                    ReadMod();
                    Record("disabled and reset");
                    return false;
                }
                ReadMod();
                if (frame.now - disableAt < 3000) return false;
                disabledChecked = true;
                Record("disable verified");
                Signal("done");
                return true;
            });

            Wait("peer-done", "observer finishes", 15000, [this] { return Signalled("done"); });
        } else {
            if (farMode) {
                Wait("wait-approach", "owner starts distant ID 0 break", 100000, [this] {
                    ReadMod();
                    if (!Signalled("approach")) return false;
                    Record("approaching");
                    fixture.Teleport(lively_roam::kFarApproach);
                    return true;
                });
            }

            Wait("watch", "mirror tracks owner's unforced break", 110000, [this] {
                ReadMod();
                if (farMode) Signalled("announced", &net);
                else Signalled("started", &net);
                if (net && !Ped()) {
                    ambient::Ped p{};
                    if (ambientBridge.network(peer, net, &p)) {
                        walker = p.id.handle;
                        Record("mirrored");
                    }
                }
                if (Ped()) LookAt();
                if (!Signalled("over", &net)) return false;
                LookBack();
                stepAt = frame.now;
                if (Ped()) origin = Ped()->GetPosition();
                Record("owner is over");
                return true;
            });

            Wait("mirror-walk", "mirror moves on and stays clean", 10000, [this] {
                ReadMod();
                auto* ped = Ped();
                float moved = ped ? (ped->GetPosition() - origin).Length2D() : 0.0f;
                if (moved < 1.0f && frame.now - stepAt < 4000) return false;
                Record(moved >= 1.0f ? "mirror moved" : "mirror stayed");
                Signal("done");
                return true;
            });

            Wait("owner-done", "owner completes disable/reset", 15000, [this] {
                ReadMod();
                return Signalled("done");
            });
        }
    }

    void Observe() override {
        ReadMod();
        if (frame.gameTime == sampledAt) return;
        sampledAt = frame.gameTime;
        Record("sample");
    }

    void Reset() override {
        LookBack();
        if (cancel) cancel();
        walker = -1;
        walkerModel = -1;
        net = 0;
        activeSeq = 0;
        sampledAt = stepAt = recoverAt = disableAt = 0;
        approachSent = announcedSent = startedSent = sawUnannouncedStart = completedOne = disabledChecked = false;
    }

    void Details(std::ostream& out) const override {
        out << ",\"tick\":" << GetTickCount()
            << ",\"frame\":" << Ref<uint32_t>(addr::FrameCounter)
            << ",\"mode\":\"" << (farMode ? "far" : "roam") << "\""
            << ",\"mod\":" << (read ? 1 : 0)
            << ",\"peer_dist\":" << std::fixed << std::setprecision(1) << PeerDistance()
            << ",\"handle\":" << walker
            << ",\"seq\":" << sip.sequence
            << ",\"phase\":" << int(sip.phase)
            << ",\"end\":" << int(sip.end)
            << ",\"sip_net\":" << sip.netId
            << ",\"sip_handle\":" << sip.handle
            << ",\"sip_s\":" << std::setprecision(3) << sip.clipTime
            << ",\"sip_total\":" << sip.clipTotal
            << ",\"prepare_ms\":" << sip.prepareMs
            << ",\"stand_ms\":" << sip.standMs
            << ",\"slot_ms\":" << sip.slotMs
            << ",\"blocker\":\"" << sip.blocker << "\""
            << ",\"drink_out\":" << int(sip.drinkOut)
            << ",\"made\":" << sip.drinksMade
            << ",\"removed\":" << sip.drinksRemoved
            << ",\"gone\":" << sip.drinksGone
            << ",\"auto_on\":" << int(stats.autoEnabled)
            << ",\"scans\":" << stats.scans
            << ",\"candidates\":" << stats.candidates
            << ",\"eligible\":" << stats.eligible
            << ",\"auto_started\":" << stats.autoStarted
            << ",\"completed\":" << stats.completed
            << ",\"interrupted\":" << stats.interrupted
            << ",\"pre_refused\":" << stats.prePerformRefused
            << ",\"recovered\":" << stats.recovered
            << ",\"ped_cd\":" << stats.activePedCooldowns
            << ",\"area_cd\":" << stats.activeAreaCooldowns
            << ",\"skipped\":{";
        bool firstSkip = true;
        for (size_t i = 0; i < lively::probe::kReasonCount; ++i) {
            if (!stats.skipped[i]) continue;
            if (!firstSkip) out << ',';
            firstSkip = false;
            out << '"' << lively::probe::ReasonName(static_cast<lively::probe::Reason>(i)) << "\":" << stats.skipped[i];
        }
        out << "},\"cans\":[";
        bool firstCan = true;
        LivelyPair::EachCan([&](CObject* o) {
            CVector c = o->GetPosition();
            if (!firstCan) out << ',';
            firstCan = false;
            out << "{\"pos\":[" << std::setprecision(3) << c.x << ',' << c.y << ',' << c.z
                << "],\"visible\":" << (o->IsVisible() ? 1 : 0)
                << ",\"type\":" << int(Field<uint8_t>(o, 0x13C)) << '}';
        });
        out << "],\"ped\":";
        ambient::Ped p{};
        PedState s;
        auto* ped = Ped();
        if (!ped || !ambientBridge.resolve(walker, &p) || !s.Read(walker)) {
            out << "null";
            return;
        }
        auto seen = Clip();
        CVector hand, head;
        CallMethod<0x5E4280>(ped, &hand, 34, true);
        CallMethod<0x5E4280>(ped, &head, 5, true);
        out << "{\"owner\":" << int(p.id.owner) << ",\"net_id\":" << p.id.netId
            << ",\"model\":" << int(ped->ModelIndex())
            << ",\"eligible\":" << int(p.eligible)
            << ",\"alive\":" << int(p.alive)
            << ",\"move\":" << s.move
            << ",\"slots\":[" << s.slots[0] << ',' << s.slots[1] << ',' << s.slots[2] << ',' << s.slots[3] << ',' << s.slots[4] << ']'
            << ",\"pos\":[" << std::setprecision(3) << p.pos.x << ',' << p.pos.y << ',' << p.pos.z << ']'
            << ",\"hand\":[" << hand.x << ',' << hand.y << ',' << hand.z << ']'
            << ",\"head\":[" << head.x << ',' << head.y << ',' << head.z << ']'
            << ",\"clip\":" << seen.clip << ",\"clip_s\":" << seen.time << ",\"clip_total\":" << seen.total
            << ",\"blend\":" << seen.blend << ",\"blend_delta\":" << seen.delta
            << ",\"events\":[" << LivelyPair::EventOf(ped, 0x3C) << ','
            << LivelyPair::EventOf(ped, 0x40) << "]}";
    }
};

}  // namespace coop::test
