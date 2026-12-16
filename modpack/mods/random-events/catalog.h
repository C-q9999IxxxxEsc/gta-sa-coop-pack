#pragma once
// The kinds of random event and the decisions about them that need no game: which one comes next and when, what it
// pays, and which co-op client runs it. Covered by modpack/tests/test_random_events.cpp.
#include <cstdint>
#include <vector>

namespace revents {

enum class EventType : uint8_t {
    None = 0,
    Hitchhiker = 1,   // a pedestrian thumbs a ride at the roadside
    BrokenCar = 2,    // a driver stands by a smoking car
    StreetFight = 3,  // two people fight on the pavement
    Thief = 4,        // a thief snatches a bag and runs
    GangTax = 5,      // gang members shake down a passer-by
    StreetRace = 6,   // a driver in a fast car challenges the player
    Drunk = 7,        // a drunk wants a lift home
    Keys = 8,         // someone throws the player the keys of a car
    Count = 9,
};

enum class Outcome : uint8_t {
    None = 0,
    Helped = 1,     // the good ending: delivered, repaired, returned, rescued, won
    Exploited = 2,  // the selfish ending: kept the loot, joined the gang, took the car
    Failed = 3,     // the player lost (the thief got away, lost the race, robbed by the passenger)
    Ignored = 4,    // the player walked away or the event timed out
    Aborted = 5,    // a mission, death, arrest or an unload ended it
};

constexpr uint32_t EventBit(EventType t) { return 1u << static_cast<uint32_t>(t); }
constexpr uint32_t kAllEvents = ((1u << static_cast<uint32_t>(EventType::Count)) - 1u) & ~1u;

const char* IniName(EventType t);  // the key in [Events] and the name in the log

struct EventInfo {
    bool carNode;      // placed on a road (car path node) rather than a pavement (pedestrian node)
    bool needsCar;     // offered only while the player drives
    bool needsFoot;    // offered only while the player is on foot
    int baseReward;    // dollars for Helped before the multiplier
};
const EventInfo& Info(EventType t);

// xorshift32: deterministic for tests, seeded from the clock in game
class Rng {
public:
    explicit Rng(uint32_t seed = 0x9E3779B9u) : m_state(seed ? seed : 0x9E3779B9u) {}
    uint32_t Next();
    int Range(int lo, int hi);  // inclusive
    bool Chance(int percent);
    float Unit();               // [0, 1)
private:
    uint32_t m_state;
};

// When the next event may come and which kind.
class Scheduler {
public:
    void Reset(uint32_t nowMs, uint32_t firstDelayMs);
    // After an event ended (or was refused for this spot): the next one not before nowMs + [min, max].
    void Finished(EventType type, uint32_t nowMs, uint32_t minMs, uint32_t maxMs, Rng& rng);
    void Postpone(uint32_t nowMs, uint32_t delayMs);  // a failed spawn tries again soon
    bool Due(uint32_t nowMs) const { return static_cast<int32_t>(nowMs - m_nextMs) >= 0; }
    uint32_t NextMs() const { return m_nextMs; }
    // A kind that is enabled, off its cooldown and fits the player's state; None when none does.
    EventType Pick(uint32_t nowMs, uint32_t enabledMask, uint32_t cooldownMs, bool playerInCar, Rng& rng) const;

private:
    uint32_t m_nextMs = 0;
    uint32_t m_lastByType[static_cast<int>(EventType::Count)] = {};
    bool m_seen[static_cast<int>(EventType::Count)] = {};
};

int RollReward(EventType t, Outcome o, float multiplier, Rng& rng);
// The share of a co-op partner who stood within 60 m when the event ended (half, rounded down), else 0.
int PartnerShare(int reward, float distance);

struct Point {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};
float Distance2D(const Point& a, const Point& b);

// Co-op: the client whose player is nearest to a spot runs the event there; ties go to the lower peer id, so exactly
// one game makes it. others: the other players present (their distance to the spot, their peer id).
struct PeerDistance {
    float distance;
    uint8_t peer;
};
bool OwnsSpot(float myDistance, uint8_t myPeer, const std::vector<PeerDistance>& others);

// The events other games run (from their START/END packets), so this game makes none on top of them.
class RemoteEvents {
public:
    void Started(uint8_t peer, uint16_t id, EventType type, const Point& at, uint32_t nowMs);
    void Ended(uint8_t peer, uint16_t id);
    void PeerLeft(uint8_t peer);
    void Expire(uint32_t nowMs, uint32_t maxAgeMs);
    bool AnyWithin(const Point& at, float radius) const;
    size_t Count() const { return m_items.size(); }
    struct Item {
        uint8_t peer;
        uint16_t id;
        EventType type;
        Point at;
        uint32_t sinceMs;
    };
    const std::vector<Item>& Items() const { return m_items; }

private:
    std::vector<Item> m_items;
};

}  // namespace revents
