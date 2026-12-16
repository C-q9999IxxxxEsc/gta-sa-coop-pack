// RandomEvents.asi's decisions that need no game: configuration, scheduling, rewards, co-op ownership and packets.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>

#include "catalog.h"
#include "config.h"
#include "coop_sync.h"
#include "texts.h"

using namespace revents;

static void TestConfig() {
    Config def = ParseConfigText("");
    assert(def.enabled && !def.debug && def.language == Language::English);
    assert(def.acceptKey == 'Y' && def.declineKey == 'N');
    assert(def.enabledMask == kAllEvents);
    assert((def.enabledMask & EventBit(EventType::None)) == 0);
    for (int t = 1; t < static_cast<int>(EventType::Count); ++t)
        assert(def.enabledMask & EventBit(static_cast<EventType>(t)));

    Config cfg = ParseConfigText(
        "; comment\n"
        "[General]\n"
        "Enabled=1\n"
        "Debug=yes ; inline\n"
        "Language=PL\n"
        "FirstDelay=5\n"
        "MinInterval=300\n"
        "MaxInterval=100\n"  // below the minimum: raised to it
        "TypeCooldown=99999\n"
        "RewardMultiplier=2.5\n"
        "QuestionBlip=0\n"
        "ShareRewards=off\n"
        "[Keys]\n"
        "AcceptKey=e\n"
        "DeclineKey=F5\n"
        "[Events]\n"
        "StreetRace=0\n"
        "keys=0\n"
        "Unknown=0\n");
    assert(cfg.debug && cfg.language == Language::Polish);
    assert(cfg.firstDelaySec == 5 && cfg.minIntervalSec == 300 && cfg.maxIntervalSec == 300);
    assert(cfg.typeCooldownSec == 7200);
    assert(std::fabs(cfg.rewardMultiplier - 2.5f) < 1e-4f);
    assert(!cfg.questionBlip && !cfg.shareRewards);
    assert(cfg.acceptKey == 'E' && cfg.declineKey == 0x74);
    assert(!(cfg.enabledMask & EventBit(EventType::StreetRace)));
    assert(!(cfg.enabledMask & EventBit(EventType::Keys)));
    assert(cfg.enabledMask & EventBit(EventType::Hitchhiker));

    // the same key for both choices would make one of them unreachable
    Config same = ParseConfigText("[Keys]\nAcceptKey=N\nDeclineKey=N\n");
    assert(same.acceptKey == 'N' && same.declineKey == 'Y');
    assert(ParseKeyCode("F13", 'Q') == 'Q' && ParseKeyCode("0x59", 'Q') == 0x59 && ParseKeyCode("", 'Q') == 'Q');
    assert(KeyLabel('Y') == "Y" && KeyLabel(0x74) == "F5");
}

static void TestScheduler() {
    Rng rng(1234);
    Scheduler s;
    s.Reset(1000, 60000);
    assert(!s.Due(60999) && s.Due(61000));
    // wraps around the 32-bit game clock
    Scheduler w;
    w.Reset(0xFFFFF000u, 0x2000);
    assert(!w.Due(0xFFFFFFFFu) && w.Due(0x1000u));

    // on foot: never an event that needs a car, and the reverse
    for (int i = 0; i < 200; ++i) {
        EventType foot = s.Pick(100000, kAllEvents, 0, false, rng);
        EventType car = s.Pick(100000, kAllEvents, 0, true, rng);
        assert(foot != EventType::None && car != EventType::None);
        assert(!Info(foot).needsCar && !Info(car).needsFoot);
    }
    // every kind comes up for its state
    std::set<EventType> foot, car;
    for (int i = 0; i < 2000; ++i) {
        foot.insert(s.Pick(100000, kAllEvents, 0, false, rng));
        car.insert(s.Pick(100000, kAllEvents, 0, true, rng));
    }
    assert(foot.size() == 5 && car.size() == 4);  // 8 kinds: 3 car-only, 4 foot-only, the thief either way

    // a disabled kind never comes; nothing enabled gives None
    for (int i = 0; i < 200; ++i)
        assert(s.Pick(100000, kAllEvents & ~EventBit(EventType::Thief), 0, false, rng) != EventType::Thief);
    assert(s.Pick(100000, 0, 0, false, rng) == EventType::None);

    // the cooldown keeps a kind away, then lets it back
    uint32_t only = EventBit(EventType::Hitchhiker);
    s.Finished(EventType::Hitchhiker, 200000, 90000, 240000, rng);
    assert(s.Pick(200000 + 599999, only, 600000, true, rng) == EventType::None);
    assert(s.Pick(200000 + 600000, only, 600000, true, rng) == EventType::Hitchhiker);
    // the next event: within [min, max] after the end
    for (int i = 0; i < 100; ++i) {
        s.Finished(EventType::Drunk, 500000, 90000, 240000, rng);
        assert(s.NextMs() >= 590000 && s.NextMs() <= 740000);
    }
    s.Postpone(1000, 15000);
    assert(s.NextMs() == 16000);
}

static void TestRewards() {
    Rng rng(42);
    for (int i = 0; i < 500; ++i) {
        int helped = RollReward(EventType::Hitchhiker, Outcome::Helped, 1.0f, rng);
        assert(helped >= 150 && helped <= 225);
        int exploited = RollReward(EventType::Thief, Outcome::Exploited, 1.0f, rng);
        assert(exploited >= 300 && exploited <= 500);
        assert(RollReward(EventType::StreetRace, Outcome::Failed, 1.0f, rng) == 0);
        assert(RollReward(EventType::GangTax, Outcome::Ignored, 3.0f, rng) == 0);
        assert(RollReward(EventType::Keys, Outcome::Helped, 1.0f, rng) == 0);  // the car is the reward
        int doubled = RollReward(EventType::StreetRace, Outcome::Helped, 2.0f, rng);
        assert(doubled >= 1000 && doubled <= 1500);
        assert(RollReward(EventType::Drunk, Outcome::Helped, 0.0f, rng) == 0);
    }
    assert(PartnerShare(301, 10.0f) == 150);
    assert(PartnerShare(301, 60.0f) == 150);
    assert(PartnerShare(301, 60.5f) == 0);
    assert(PartnerShare(0, 1.0f) == 0);
}

static void TestOwnership() {
    // the nearest player's game runs the event; a tie goes to the lower peer id
    assert(OwnsSpot(50.0f, 1, {}));
    assert(OwnsSpot(50.0f, 1, {{80.0f, 0}, {120.0f, 2}}));
    assert(!OwnsSpot(50.0f, 1, {{40.0f, 2}}));
    assert(!OwnsSpot(50.0f, 1, {{50.0f, 0}}));
    assert(OwnsSpot(50.0f, 0, {{50.0f, 1}}));

    RemoteEvents r;
    r.Started(1, 7, EventType::Thief, {100, 100, 10}, 1000);
    r.Started(1, 7, EventType::Thief, {100, 100, 10}, 2000);  // a repeat replaces, never doubles
    r.Started(2, 7, EventType::Drunk, {-2000, 500, 30}, 2000);
    assert(r.Count() == 2);
    assert(r.AnyWithin({300, 100, 10}, 250.0f) && !r.AnyWithin({400, 100, 10}, 250.0f));
    r.Ended(1, 7);
    assert(r.Count() == 1 && !r.AnyWithin({100, 100, 10}, 250.0f));
    r.Started(1, 8, EventType::GangTax, {0, 0, 0}, 3000);
    r.PeerLeft(2);
    assert(r.Count() == 1);
    r.Expire(3000 + 900000, 900000);
    assert(r.Count() == 1);
    r.Expire(3000 + 900001, 900000);
    assert(r.Count() == 0);
}

static void TestPackets() {
    uint8_t start[kStartSize];
    EncodeStart({0x1234, EventType::StreetRace, {2495.5f, -1665.25f, 13.3f}}, start);
    DecodedPacket p;
    assert(DecodePacket(start, sizeof(start), p) && p.kind == PKT_START);
    assert(p.start.id == 0x1234 && p.start.type == EventType::StreetRace);
    assert(p.start.at.x == 2495.5f && p.start.at.y == -1665.25f && std::fabs(p.start.at.z - 13.3f) < 1e-5f);
    assert(start[0] == kProtoVersion && start[2] == 0x34 && start[3] == 0x12);  // little-endian on the wire

    uint8_t end[kEndSize];
    EncodeEnd({9, Outcome::Exploited, 450, {-1990.0f, 600.0f, 35.0f}}, end);
    assert(DecodePacket(end, sizeof(end), p) && p.kind == PKT_END);
    assert(p.end.id == 9 && p.end.outcome == Outcome::Exploited && p.end.reward == 450 && p.end.at.x == -1990.0f);

    // malformed or hostile input is dropped
    assert(!DecodePacket(nullptr, 0, p));
    assert(!DecodePacket(start, sizeof(start) - 1, p));
    assert(!DecodePacket(end, sizeof(end) + 1, p));
    uint8_t bad[kStartSize];
    std::memcpy(bad, start, sizeof(bad));
    bad[0] = kProtoVersion + 1;
    assert(!DecodePacket(bad, sizeof(bad), p));
    std::memcpy(bad, start, sizeof(bad));
    bad[4] = static_cast<uint8_t>(EventType::Count);
    assert(!DecodePacket(bad, sizeof(bad), p));
    std::memcpy(bad, start, sizeof(bad));
    bad[2] = bad[3] = 0;  // id 0
    assert(!DecodePacket(bad, sizeof(bad), p));
    float nan = std::nanf("");
    EncodeStart({1, EventType::Thief, {nan, 0, 0}}, bad);
    assert(!DecodePacket(bad, sizeof(bad), p));
    EncodeStart({1, EventType::Thief, {9000.0f, 0, 0}}, bad);
    assert(!DecodePacket(bad, sizeof(bad), p));
    uint8_t badEnd[kEndSize];
    EncodeEnd({1, Outcome::Helped, -5, {0, 0, 0}}, badEnd);
    assert(!DecodePacket(badEnd, sizeof(badEnd), p));
    EncodeEnd({1, Outcome::Helped, 5, {0, 0, 0}}, badEnd);
    badEnd[4] = 9;
    assert(!DecodePacket(badEnd, sizeof(badEnd), p));
    uint8_t unknown[2] = {kProtoVersion, 7};
    assert(!DecodePacket(unknown, sizeof(unknown), p));
}

static void TestTexts() {
    // GTA's fonts have no Polish letters: every text must be plain printable ASCII
    for (int lang = 0; lang < 2; ++lang) {
        for (int i = 0; i < static_cast<int>(Txt::Count); ++i) {
            const char* s = T(static_cast<Txt>(i), static_cast<Language>(lang));
            assert(s && *s);
            for (const char* c = s; *c; ++c) assert(*c >= 0x20 && *c < 0x7F);
        }
        for (int t = 1; t < static_cast<int>(EventType::Count); ++t) {
            const char* s = EventName(static_cast<EventType>(t), static_cast<Language>(lang));
            assert(s && *s);
            for (const char* c = s; *c; ++c) assert(*c >= 0x20 && *c < 0x7F);
        }
    }
    assert(std::string(T(Txt::Reward, Language::English)).find("%d") != std::string::npos);
    assert(std::string(T(Txt::PartnerReward, Language::Polish)).find("%d") != std::string::npos);
    assert(std::string(IniName(EventType::GangTax)) == "GangTax");
}

int main() {
    TestConfig();
    TestScheduler();
    TestRewards();
    TestOwnership();
    TestPackets();
    TestTexts();
    std::puts("random_events: all tests passed");
    return 0;
}
