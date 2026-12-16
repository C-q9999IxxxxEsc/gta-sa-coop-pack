#include "catalog.h"

#include <algorithm>
#include <cmath>

namespace revents {

const char* IniName(EventType t) {
    switch (t) {
        case EventType::Hitchhiker: return "Hitchhiker";
        case EventType::BrokenCar: return "BrokenCar";
        case EventType::StreetFight: return "StreetFight";
        case EventType::Thief: return "Thief";
        case EventType::GangTax: return "GangTax";
        case EventType::StreetRace: return "StreetRace";
        case EventType::Drunk: return "Drunk";
        case EventType::Keys: return "Keys";
        default: return "None";
    }
}

const EventInfo& Info(EventType t) {
    //                                carNode needsCar needsFoot reward
    static const EventInfo kNone{false, false, false, 0};
    static const EventInfo kInfo[] = {
        kNone,
        {true, true, false, 150},    // Hitchhiker: waits at the kerb of a road for a driver
        {true, false, true, 120},    // BrokenCar: a car on the road, helped on foot
        {false, false, true, 80},    // StreetFight
        {false, false, false, 200},  // Thief: chased on foot or by car
        {false, false, true, 160},   // GangTax
        {true, true, false, 500},    // StreetRace
        {false, true, false, 90},    // Drunk: wants a lift
        {false, false, true, 0},     // Keys: the car is the reward (and what is in it)
    };
    auto i = static_cast<size_t>(t);
    return i < sizeof(kInfo) / sizeof(kInfo[0]) ? kInfo[i] : kNone;
}

uint32_t Rng::Next() {
    uint32_t x = m_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return m_state = x;
}

int Rng::Range(int lo, int hi) {
    if (hi <= lo) return lo;
    return lo + static_cast<int>(Next() % static_cast<uint32_t>(hi - lo + 1));
}

bool Rng::Chance(int percent) { return Range(0, 99) < percent; }

float Rng::Unit() { return static_cast<float>(Next() >> 8) / 16777216.0f; }

void Scheduler::Reset(uint32_t nowMs, uint32_t firstDelayMs) { m_nextMs = nowMs + firstDelayMs; }

void Scheduler::Finished(EventType type, uint32_t nowMs, uint32_t minMs, uint32_t maxMs, Rng& rng) {
    auto i = static_cast<int>(type);
    if (i > 0 && i < static_cast<int>(EventType::Count)) {
        m_lastByType[i] = nowMs;
        m_seen[i] = true;
    }
    uint32_t span = maxMs > minMs ? maxMs - minMs : 0;
    m_nextMs = nowMs + minMs + (span ? rng.Next() % (span + 1) : 0);
}

void Scheduler::Postpone(uint32_t nowMs, uint32_t delayMs) { m_nextMs = nowMs + delayMs; }

EventType Scheduler::Pick(uint32_t nowMs, uint32_t enabledMask, uint32_t cooldownMs, bool playerInCar, Rng& rng) const {
    EventType candidates[static_cast<int>(EventType::Count)];
    int n = 0;
    for (int i = 1; i < static_cast<int>(EventType::Count); ++i) {
        auto t = static_cast<EventType>(i);
        if (!(enabledMask & EventBit(t))) continue;
        const EventInfo& info = Info(t);
        if ((info.needsCar && !playerInCar) || (info.needsFoot && playerInCar)) continue;
        if (m_seen[i] && nowMs - m_lastByType[i] < cooldownMs) continue;
        candidates[n++] = t;
    }
    return n ? candidates[rng.Range(0, n - 1)] : EventType::None;
}

int RollReward(EventType t, Outcome o, float multiplier, Rng& rng) {
    int base = Info(t).baseReward;
    float amount = 0.0f;
    switch (o) {
        case Outcome::Helped: amount = static_cast<float>(base + rng.Range(0, base / 2)); break;
        // the selfish way pays more now and costs elsewhere (a wanted level, the victim's anger)
        case Outcome::Exploited: amount = static_cast<float>(base * 3 / 2 + rng.Range(0, base)); break;
        default: return 0;
    }
    return std::max(0, static_cast<int>(std::lround(amount * multiplier)));
}

int PartnerShare(int reward, float distance) { return reward > 0 && distance <= 60.0f ? reward / 2 : 0; }

float Distance2D(const Point& a, const Point& b) { return std::hypot(a.x - b.x, a.y - b.y); }

bool OwnsSpot(float myDistance, uint8_t myPeer, const std::vector<PeerDistance>& others) {
    for (const PeerDistance& o : others) {
        if (o.distance < myDistance) return false;
        if (o.distance == myDistance && o.peer < myPeer) return false;
    }
    return true;
}

void RemoteEvents::Started(uint8_t peer, uint16_t id, EventType type, const Point& at, uint32_t nowMs) {
    Ended(peer, id);
    m_items.push_back({peer, id, type, at, nowMs});
}

void RemoteEvents::Ended(uint8_t peer, uint16_t id) {
    std::erase_if(m_items, [&](const Item& i) { return i.peer == peer && i.id == id; });
}

void RemoteEvents::PeerLeft(uint8_t peer) {
    std::erase_if(m_items, [&](const Item& i) { return i.peer == peer; });
}

void RemoteEvents::Expire(uint32_t nowMs, uint32_t maxAgeMs) {
    std::erase_if(m_items, [&](const Item& i) { return nowMs - i.sinceMs > maxAgeMs; });
}

bool RemoteEvents::AnyWithin(const Point& at, float radius) const {
    return std::any_of(m_items.begin(), m_items.end(), [&](const Item& i) { return Distance2D(i.at, at) < radius; });
}

}  // namespace revents
