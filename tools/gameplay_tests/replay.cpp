// Standalone decision replay. No game, ASI, timeline or recorded verdict is loaded.
#include "Flight.h"
#include "dispatch.h"
#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
using namespace flight;
using Trace = std::vector<const Tick*>;
using std::runtime_error;

Header header;
enum class Role { Solo, Observer, Owner };
Role role = Role::Solo;
bool stale = false;
bool hasReceipt = false;
uint8_t receiptSender = 0;
uint32_t receiptObserved = 0;
uint32_t receiptReceived = 0;
std::array<uint8_t, 18> receiptBytes{};
uint32_t metaWorld = 0;
uint8_t metaLocal = 0;
uint8_t victimOwner = 0, officerOwner = 0, suspectOwner = 0;
uint16_t officerNet = 0, suspectNet = 0;

const Ped& Find(const Tick& t, int handle) {
    for (auto& p : t.pool) if (p.id.handle == handle) return p;
    throw runtime_error("missing trigger identity");
}

// Decode independently of the mod codec. The sequence origin may change when
// reducing a trace. The live comparison checks the exact transmitted sequence.
bool Matches(const Tick& t, const uint8_t* b) {
    const auto& c = Find(t, header.officer);
    auto u16 = [&](int i) { return b[i] | b[i+1] << 8; };
    return b[0] == 1 && b[1] == c.id.owner && !u16(6) &&
           u16(8) == Find(t, header.suspect).id.netId && u16(10) == c.id.netId &&
           b[16] == c.id.owner && !b[17];
}

uint32_t Observed(const uint8_t* b) {
    uint32_t time;
    std::memcpy(&time, b + 12, sizeof(time));
    return time;
}

std::vector<Tick> Read(const char* path) {
    auto ticks = trace::Read<Tick>(path, header);
    if (header.model != 523 && header.model != 596) throw runtime_error("unsupported driver capture");
    Marker phase = Normal;
    for (auto& t : ticks) {
        auto& f = t.frame;
        if (!f.ready || f.restarting || f.local >= MaxPlayers || f.slots > 65536 ||
            t.pool.size() > f.slots || f.world != ticks.front().frame.world || f.local != ticks.front().frame.local)
            throw runtime_error("invalid frame or world change");
        bool receipt = !t.incoming.empty();
        // Original paired recordings stored the incoming packet on a Normal
        // tick. Receipt also has alternate-path samples, just like Damage.
        if (receipt && ((t.marker != Normal && t.marker != Receipt) || t.incoming.size() != 1 || phase != Baseline))
            throw runtime_error("unexpected nomination");
        if (t.marker == Normal && !receipt) continue;
        if (t.marker == Baseline && phase <= Baseline) phase = Baseline;
        else if ((t.marker == Damage || receipt) && phase == Baseline) {
            phase = Damage;
            const auto& v = Find(t, header.victim);
            const auto& c = Find(t, header.officer);
            const auto& s = Find(t, header.suspect);
            role = receipt ? Role::Owner : c.id.owner == f.local ? Role::Solo : Role::Observer;
            metaWorld = f.world;
            metaLocal = f.local;
            victimOwner = v.id.owner;
            officerOwner = c.id.owner;
            suspectOwner = s.id.owner;
            officerNet = c.id.netId;
            suspectNet = s.id.netId;
            if (!v.id.player || c.id.owner != s.id.owner || c.id.player || s.id.player ||
                c.type != Cop || !c.patrolSeat || !c.eligible || !c.alive || !s.alive || !s.eligible ||
                (role != Role::Solo && (!f.online || !c.id.netId || !s.id.netId || s.id.netId == c.id.netId ||
                 v.id.netId || v.id.owner >= MaxPlayers || c.id.owner >= MaxPlayers || v.id.owner == c.id.owner)))
                throw runtime_error("invalid seated driver trigger");
            if (receipt) {
                auto& packet = t.incoming.front();
                if (packet.sender != v.id.owner || c.id.owner != f.local || !Matches(t, packet.bytes.data()))
                    throw runtime_error("wrong nomination identities");
                hasReceipt = true;
                receiptSender = packet.sender;
                receiptObserved = Observed(packet.bytes.data());
                receiptReceived = f.now;
                receiptBytes = packet.bytes;
                stale = f.now - receiptObserved > 1000;
            } else if (v.event != 9 || v.source != s.id.handle || f.gameTime - v.damageTime > 250 ||
                       v.id.owner != f.local || t.loading.empty()) throw runtime_error("invalid damage sample");
        } else if (t.marker == EndIncident && phase == Damage && role != Role::Observer && !stale) phase = EndIncident;
        else throw runtime_error("invalid marker order");
    }
    if (phase < Damage) throw runtime_error("missing baseline or damage");
    return ticks;
}

// Each run (including a shrink trial) gets a new dispatch, clock and oracle.
struct Trial {
    const Tick* tick = nullptr;
    bool triggered = false, ended = false, dead = false;
    unsigned assigned = 0, retired = 0, requests = 0, sent = 0;
    uint32_t token = 0;
    std::string decision, failure;
    void Fail(std::string why) {
        if (failure.empty()) failure = std::move(why);
    }
};
Trial trial;

bool Same(const Identity& a, const Identity& b) {
    return a.handle == b.handle && a.owner == b.owner && a.netId == b.netId && a.player == b.player;
}

// Preserve successive answers for repeated queries. At the trigger the first
// sample is a fallback for the alternate path; prefer actual ASI reads.
std::vector<const void*> consumed;
template<class T, class Match>
const T& Answer(const std::vector<T>& items, Match matches, const char* name, bool fallback = false) {
    const T* first = nullptr;
    for (const auto& item : items) {
        if (!matches(item)) continue;
        if (fallback && (trial.tick->marker == Damage || trial.tick->marker == Receipt) && !first) {
            first = &item;
            continue;
        }
        if (std::find(consumed.begin(), consumed.end(), &item) != consumed.end()) continue;
        consumed.push_back(&item);
        return item;
    }
    if (first) return *first;
    throw runtime_error(std::string("missing input: ") + name);
}

int LookupPed(int handle, uint8_t owner, uint16_t id, Ped* out) {
    const auto& a = Answer(trial.tick->lookups, [&](auto& q) {
        return q.handle == handle && q.owner == owner && q.netId == id;
    }, "ped lookup", handle == -1 || handle == header.victim || handle == header.officer || handle == header.suspect);
    if (a.ok) *out = a.ped;
    return a.ok;
}

const Api api{
    sizeof(Api), Version, [](Frame* out) { *out = trial.tick->frame; },
    [](Ped* out, uint32_t cap) {
        auto& pool = trial.tick->pool;
        if (pool.size() > cap) throw runtime_error("pool overflow");
        std::copy(pool.begin(), pool.end(), out);
        return uint32_t(pool.size());
    },
    [](int h, Ped* out) { return LookupPed(h, 0, 0, out); },
    [](uint8_t owner, uint16_t id, Ped* out) { return LookupPed(-1, owner, id, out); },
    [](int c, int s) {
        return Answer(trial.tick->sight, [&](auto& q) { return q.cop == c && q.target == s; }, "visibility").visible;
    }, nullptr,
    [](const Identity* id, uint32_t token, Task* out) {
        auto& a = Answer(trial.tick->tasks, [&](auto& q) {
            return Same(q.cop, *id) && q.token == token;
        }, "task", !token && id->handle == header.officer);
        if (a.ok) *out = a.task;
        return a.ok;
    },
    [](uint8_t branch) {
        return Answer(trial.tick->loading, [&](auto& q) { return q.branch == branch; }, "loading", !branch).ready;
    },
    [](uint8_t branch) {
        if (branch || ++trial.requests > 1 || !trial.triggered) trial.Fail("unexpected streaming request");
    },
    [](uint32_t world, const Identity* c, const Identity* s, uint8_t branch) {
        auto& f = trial.tick->frame;
        auto expected = [&](const Identity& id, int handle) {
            return id.handle == handle && id.owner == f.local &&
                   std::any_of(trial.tick->pool.begin(), trial.tick->pool.end(),
                               [&](auto& p) { return Same(id, p.id); });
        };
        ++trial.assigned;
        if (!trial.triggered || stale || trial.ended || trial.assigned != 1 || branch || world != f.world ||
            !expected(*c, header.officer) || !expected(*s, header.suspect))
            trial.Fail("invalid assignment " + std::to_string(c->handle) + " -> " + std::to_string(s->handle));
        // A selection-only trace ends at the request. Never fabricate a task or token.
        return trial.token = trial.tick->token;
    },
    [](uint32_t token, int mode) {
        ++trial.retired;
        if (!trial.dead || trial.retired != 1 || !token || token != trial.token || mode != ResumePatrol)
            trial.Fail("unexpected retirement mode " + std::to_string(mode));
    }
};

std::string Replay(const Trace& ticks) {
    trial = {};
    police::Dispatch dispatch;
    for (auto t : ticks) {
        trial.tick = t;
        consumed.clear();
        bool trigger = t->marker == Damage || !t->incoming.empty();
        trial.triggered |= trigger;
        trial.ended |= t->marker == EndIncident;
        // The script request can precede the first dead snapshot by a game tick.
        if (trial.ended && !trial.dead) {
            trial.dead = std::any_of(t->pool.begin(), t->pool.end(), [](const Ped& p) {
                return p.id.handle == header.suspect && !p.alive;
            });
        }
        for (auto& p : t->incoming) dispatch.Receive(p.sender, p.bytes.data(), p.bytes.size());
        dispatch.Tick(api, [](uint8_t channel, uint32_t tag, const void* data, uint32_t size) {
            auto b = static_cast<const uint8_t*>(data);
            auto& tick = *trial.tick;
            if (++trial.sent != 1 || role != Role::Observer || tick.marker != Damage ||
                channel || tag != 0x4C4F5046 || size != 18 || !b || !Matches(tick, b) ||
                Observed(b) != Find(tick, header.officer).stateTime)
                trial.Fail("unexpected or conflicting nomination");
            return 1;
        }, [](const char* line) {
            if (trial.triggered) trial.decision = line;
        });
        if (trigger && role == Role::Observer && !trial.sent)
            trial.Fail("nomination: " + trial.decision);
        if (trigger && stale && !trial.decision.ends_with(" stale or unresolved"))
            trial.Fail("missing stale rejection: " + trial.decision);
        if (trigger && role != Role::Observer && !stale && !trial.assigned &&
            (!trial.requests || (!t->loading.empty() && t->loading.front().ready)))
            trial.Fail("selection: " + trial.decision);
        if (trial.dead && !trial.retired) trial.Fail("missing patrol retirement: " + trial.decision);
        if (!trial.failure.empty()) return trial.failure;
        if (trial.assigned && !trial.token) {
            if (std::any_of(ticks.begin(), ticks.end(), [](auto t) { return t->marker == EndIncident; }))
                throw runtime_error("missing assignment token for follow-up");
            break;
        }
    }
    if (role == Role::Observer || stale) return {};
    if (!trial.assigned) return "selection: " + trial.decision;
    if (trial.ended && !trial.retired) throw runtime_error("capture ended before suspect death");
    return {};
}

void Shrink(Trace& ticks, const std::string& failure) {
    // A selection failure precedes the retirement phase. Keeping an unused
    // EndIncident marker while dropping the death tick produces a trace the
    // corrected dispatch cannot complete. Scope this regression to selection.
    if (!trial.ended && failure.starts_with("selection:")) {
        auto end = std::find(ticks.begin(), ticks.end(), trial.tick);
        Trace prefix(ticks.begin(), end + 1);
        if (Replay(prefix) == failure) ticks.swap(prefix);
    }
    // Keep the scenario's pinned inputs. Sequence numbers start at the first
    // clock sample; compare the entities and decision, not that clock origin.
    auto key = [](const std::string& text) {
        auto seq = text.find("seq=");
        return seq == std::string::npos ? text : text.substr(0, seq) + text.substr(text.find(' ', seq));
    };
    trace::Shrink(ticks, [](auto t) { return t->marker == Normal && t->incoming.empty(); },
                  [&](const Trace& candidate) { return key(Replay(candidate)) == key(failure); });
}
}  // namespace

int main(int argc, char** argv) try {
    if (argc == 3 && std::string(argv[1]) == "--validate") {
        auto inputs = Read(argv[2]);
        const char* roleName = role == Role::Solo ? "solo" : role == Role::Observer ? "observer" : "owner";
        std::cout << "{\"world\":" << metaWorld << ",\"local\":" << int(metaLocal)
                  << ",\"model\":" << header.model << ",\"victim\":" << header.victim
                  << ",\"suspect\":" << header.suspect << ",\"officer\":" << header.officer
                  << ",\"victim_owner\":" << int(victimOwner)
                  << ",\"suspect_owner\":" << int(suspectOwner) << ",\"suspect_net_id\":" << suspectNet
                  << ",\"officer_owner\":" << int(officerOwner) << ",\"officer_net_id\":" << officerNet
                  << ",\"ticks\":" << inputs.size() << ",\"role\":\"" << roleName
                  << "\",\"truncated\":" << (header.truncated ? "true" : "false")
                  << ",\"stale\":" << (stale ? "true" : "false")
                  << ",\"has_receipt\":" << (hasReceipt ? "true" : "false");
        if (hasReceipt) {
            std::cout << ",\"sender\":" << int(receiptSender)
                      << ",\"observed_ms\":" << receiptObserved
                      << ",\"received_ms\":" << receiptReceived
                      << ",\"packet\":[";
            for (size_t i = 0; i < receiptBytes.size(); ++i)
                std::cout << (i ? "," : "") << int(receiptBytes[i]);
            std::cout << ']';
        }
        std::cout << "}\n";
        return 0;
    }
    if (argc != 2 && argc != 3) throw runtime_error("expected capture [reduced-output] or --validate capture");
    auto inputs = Read(argv[1]);
    Trace ticks;
    for (auto& t : inputs) ticks.push_back(&t);
    auto failure = Replay(ticks);
    std::cout << (failure.empty() ? "PASS" : "FAIL")
              << (role == Role::Observer ? " nomination" : stale ? " stale rejection" :
                  trial.ended ? " selection + retirement" : " selection")
              << " / driver " << header.model << " / "
              << header.officer << " -> " << header.suspect << " / " << ticks.size() << " ticks / "
              << trial.assigned << " assignment(s), " << trial.retired << " patrol retirement(s), "
              << trial.sent << " nomination(s)\n";
    if (failure.empty()) return 0;
    std::cout << failure << '\n';
    if (argc == 3) {
        Shrink(ticks, failure);
        if (!trace::Save(argv[2], header, ticks)) throw runtime_error("cannot save reduced trace");
        std::cout << "Reduced to " << ticks.size() << " ticks: " << argv[2] << '\n';
    }
    return 1;
} catch (const std::exception& e) {
    std::cerr << "SETUP_ERROR: " << e.what() << '\n';
    return 2;
}
