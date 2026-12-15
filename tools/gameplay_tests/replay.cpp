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

struct Reader {
    std::ifstream in;
    uint32_t hash = 2166136261u;
    void bytes(void* data, size_t n) {
        auto p = static_cast<char*>(data);
        if (!in.read(p, n)) throw runtime_error("incomplete capture");
        for (size_t i = 0; i < n; ++i) hash = (hash ^ uint8_t(p[i])) * 16777619u;
    }
    template<class T> void list(std::vector<T>& items) {
        uint32_t size;
        bytes(&size, sizeof(size));
        if (size > 65536) throw runtime_error("oversized input list");
        items.resize(size);
        if (size) bytes(items.data(), size * sizeof(T));
    }
};

Header header;
std::vector<Tick> Read(const char* path) {
    Reader r{std::ifstream(path, std::ios::binary | std::ios::ate)};
    if (!r.in || r.in.tellg() > 64 * 1024 * 1024) throw runtime_error("missing or oversized capture");
    r.in.seekg(0);
    r.bytes(&header, sizeof(header));
    if (std::memcmp(header.magic, Header{}.magic, 8) || !header.count || header.count > 4096 ||
        (header.model != 523 && header.model != 596)) throw runtime_error("unsupported driver capture");
    if (header.truncated) throw runtime_error("ring truncated; dispatch history incomplete");
    std::vector<Tick> ticks(header.count);
    Marker phase = Normal;
    for (auto& t : ticks) {
        transfer(r, t);
        auto& f = t.frame;
        if (!f.ready || f.restarting || f.local >= MaxPlayers || f.slots > 65536 ||
            t.pool.size() > f.slots || f.world != ticks.front().frame.world)
            throw runtime_error("invalid frame or world change");
        if (t.marker == Normal) continue;
        if (t.marker == Baseline && phase <= Baseline) phase = Baseline;
        else if (t.marker == Damage && phase == Baseline) {
            phase = Damage;
            auto find = [&](int handle) -> const Ped& {
                for (auto& p : t.pool) if (p.id.handle == handle) return p;
                throw runtime_error("missing trigger identity");
            };
            const auto& v = find(header.victim);
            const auto& c = find(header.officer);
            const auto& s = find(header.suspect);
            if (!v.id.player || v.event != 9 || v.source != s.id.handle || f.gameTime - v.damageTime > 250 ||
                v.id.owner != f.local || c.id.owner != f.local || s.id.owner != f.local ||
                c.type != Cop || !c.patrolSeat || !c.eligible || !c.alive || !s.alive || !s.eligible ||
                t.loading.empty()) throw runtime_error("invalid seated driver trigger");
        } else if (t.marker == EndIncident && phase == Damage) phase = EndIncident;
        else throw runtime_error("invalid marker order");
    }
    uint32_t hash;
    if (!r.in.read(reinterpret_cast<char*>(&hash), sizeof(hash)) || hash != r.hash || r.in.peek() != EOF)
        throw runtime_error("capture checksum or length mismatch");
    if (phase < Damage) throw runtime_error("missing baseline or damage");
    return ticks;
}

// Each run (including a shrink trial) gets a new dispatch, clock and oracle.
struct Trial {
    const Tick* tick = nullptr;
    bool triggered = false, ended = false, dead = false;
    unsigned assigned = 0, retired = 0, requests = 0;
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
        if (fallback && trial.tick->marker == Damage && !first) {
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
    }, "ped lookup", handle == header.victim || handle == header.officer || handle == header.suspect);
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
        if (!trial.triggered || trial.ended || trial.assigned != 1 || branch || world != f.world ||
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
        trial.triggered |= t->marker == Damage;
        trial.ended |= t->marker == EndIncident;
        // The script request can precede the first dead snapshot by a game tick.
        if (trial.ended && !trial.dead) {
            trial.dead = std::any_of(t->pool.begin(), t->pool.end(), [](const Ped& p) {
                return p.id.handle == header.suspect && !p.alive;
            });
        }
        for (auto& p : t->incoming) dispatch.Receive(p.sender, p.bytes.data(), p.bytes.size());
        dispatch.Tick(api, [](uint8_t, uint32_t, const void*, uint32_t) {
            trial.Fail("unexpected nomination for local driver");
            return 0;
        }, [](const char* line) {
            if (trial.triggered) trial.decision = line;
        });
        if (t->marker == Damage && !trial.assigned && (t->loading.front().ready || !trial.requests))
            trial.Fail("selection: " + trial.decision);
        if (trial.dead && !trial.retired) trial.Fail("missing patrol retirement: " + trial.decision);
        if (!trial.failure.empty()) return trial.failure;
        if (trial.assigned && !trial.token) {
            if (std::any_of(ticks.begin(), ticks.end(), [](auto t) { return t->marker == EndIncident; }))
                throw runtime_error("missing assignment token for follow-up");
            break;
        }
    }
    if (!trial.assigned) return "selection: " + trial.decision;
    if (trial.ended && !trial.retired) throw runtime_error("capture ended before suspect death");
    return {};
}

void Shrink(Trace& ticks, const std::string& failure) {
    // Keep the scenario's pinned inputs. Sequence numbers start at the first
    // clock sample; compare the entities and decision, not that clock origin.
    auto key = [](const std::string& text) {
        auto seq = text.find("seq=");
        return seq == std::string::npos ? text : text.substr(0, seq) + text.substr(text.find(' ', seq));
    };
    for (size_t chunk = ticks.size(); chunk; chunk /= 2) {
        for (size_t i = 0; i < ticks.size();) {
            Trace candidate = ticks;
            auto first = candidate.begin() + i;
            auto last = candidate.begin() + std::min(i + chunk, candidate.size());
            candidate.erase(std::remove_if(first, last, [](auto t) { return t->marker == Normal; }), last);
            if (candidate.size() < ticks.size()) {
                try {
                    if (key(Replay(candidate)) == key(failure)) {
                        ticks.swap(candidate);
                        continue;
                    }
                } catch (const runtime_error&) {} // removing inputs made this candidate invalid
            }
            i += chunk;
        }
    }
}
}  // namespace

int main(int argc, char** argv) try {
    if (argc != 2 && argc != 3) throw runtime_error("expected capture [reduced-output]");
    auto inputs = Read(argv[1]);
    Trace ticks;
    for (auto& t : inputs) ticks.push_back(&t);
    auto failure = Replay(ticks);
    std::cout << (failure.empty() ? "PASS" : "FAIL") << (trial.ended ? " selection + retirement" : " selection")
              << " / driver " << header.model << " / "
              << header.officer << " -> " << header.suspect << " / " << ticks.size() << " ticks / "
              << trial.assigned << " assignment(s), " << trial.retired << " patrol retirement(s)\n";
    if (failure.empty()) return 0;
    std::cout << failure << '\n';
    if (argc == 3) {
        Shrink(ticks, failure);
        if (!Save(argv[2], header, ticks)) throw runtime_error("cannot save reduced trace");
        std::cout << "Reduced to " << ticks.size() << " ticks: " << argv[2] << '\n';
    }
    return 1;
} catch (const std::exception& e) {
    std::cerr << "SETUP_ERROR: " << e.what() << '\n';
    return 2;
}
