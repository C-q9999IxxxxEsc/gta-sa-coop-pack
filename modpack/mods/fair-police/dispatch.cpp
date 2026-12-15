#include "dispatch.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace police {
using namespace ambient;
namespace {

float Distance(Position a, Position b) {
    float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return std::sqrt(x*x + y*y + z*z);
}
bool Live(const Ped& p) { return p.alive && p.age <= 1000 && (p.id.player || p.eligible); }
bool Officer(const Ped& p) { return Live(p) && !p.id.player && p.type == Cop; }
bool Candidate(const Ped& p) { return Officer(p) && (p.onFoot || p.patrolSeat); }
bool Victim(const Ped& p) { return Live(p) && p.type != Cop; }
bool Suspect(const Ped& p) {
    return Live(p) && !p.id.player && p.type >= 4 && p.type != Cop && p.fireType >= 0;
}
bool LongRange(const Ped& p) { return p.fireType == 1 || p.fireType == 2; }
bool Same(Identity& id, const Ped& p) {
    if (id.handle != p.id.handle || id.owner != p.id.owner || id.player != p.id.player ||
        (id.netId && id.netId != p.id.netId)) return false;
    id.netId = p.id.netId;  // a local ped's first announcement
    return true;
}
}  // namespace

void Dispatch::Trace(const Incident& h, const char* outcome, int status) const {
    if (!log) return;
    char line[256];
    std::snprintf(line, sizeof(line),
        "seq=%u victim=%u:%04x/%d suspect=%u:%04x/%d cop=%u:%04x/%d branch=%s d=%.2f status=%d %s",
        h.sequence, h.victim.owner, h.victim.netId, h.victim.handle, h.suspect.owner, h.suspect.netId,
        h.suspect.handle, h.cop.owner, h.cop.netId, h.cop.handle, h.longRange ? "long" : "short",
        h.distance, status, outcome);
    log(line);
}

bool Dispatch::Clear(const Ped& suspect) const {
    const Player& me = frame.players[frame.local];
    if (!me.known || me.wanted || frame.mission || frame.scene || frame.saving || frame.prologue) return false;
    for (const Player& p : frame.players) {
        if (!p.present) continue;
        if (!p.known) return false;
        if (!p.alive || p.area != suspect.area || Distance(p.pos, suspect.pos) > 200) continue;
        if (p.age > 1000 || p.wanted) return false;
    }
    return true;
}

bool Dispatch::InRange(const Ped& c, const Ped& s, float d, bool longRange) const {
    return c.area == s.area && d < 9999.9f &&
           (d < (longRange ? 200.f : 50.f) || api->spotted(c.id.handle, s.id.handle));
}

bool Dispatch::Validate(Incident& h) const {
    Ped v, s, c;
    if (!api->resolve(h.victim.handle, &v) || !Same(h.victim, v) || !Victim(v) ||
        !api->resolve(h.suspect.handle, &s) || !Same(h.suspect, s) || !Suspect(s) ||
        !api->resolve(h.cop.handle, &c) || !Same(h.cop, c) || !Candidate(c) ||
        v.id.handle == s.id.handle || v.area != s.area || LongRange(s) != h.longRange || !Clear(s)) return false;
    h.distance = Distance(c.pos, s.pos);
    return InRange(c, s, h.distance, h.longRange);
}

void Dispatch::Observe() {
    pool.resize(frame.slots);
    samples.resize(frame.slots, {-1, -1, 0});
    pool.resize(api->enumerate(pool.data(), frame.slots));
    cops.clear();
    bool ranked = false;
    for (const Ped& v : pool) {
        if (v.id.owner != frame.local || v.id.handle < 0) continue;
        auto slot = uint32_t(v.id.handle) >> 8;
        if (slot >= samples.size()) continue;
        auto& last = samples[slot];
        if (last.handle == v.id.handle && last.time == v.damageTime && last.source == v.source) continue;
        if (seeded && v.event != 9) continue;
        last = {v.id.handle, v.source, v.damageTime};  // consume before any gate, even while wanted
        if (!seeded || v.source < 0 || frame.gameTime - v.damageTime > 250) continue;
        Ped s{};
        Incident h{++sequence, frame.now, v.id, {v.source}, {-1}};
        if (!api->resolve(v.source, &s)) { Trace(h, "missing source"); continue; }
        h.suspect = s.id;
        h.longRange = LongRange(s);
        if (!Victim(v) || !Suspect(s) || v.id.handle == v.source || v.area != s.area || !Clear(s)) {
            Trace(h, "blocked");
            continue;
        }
        if (!ranked) {
            for (const auto& c : pool)
                if (Candidate(c)) cops.push_back(&c);
            ranked = true;
        }
        h.distance = 9999.9f;
        for (auto* c : cops) {
            float d = Distance(c->pos, s.pos);
            if (d < h.distance && InRange(*c, s, d, h.longRange)) {
                h.cop = c->id;
                h.distance = d;
                h.observed = c->stateTime;
            }
        }
        if (h.cop.handle < 0) Trace(h, "no officer");
        else if (h.cop.owner == frame.local) Commit(h);
        else if (!Forward(h)) waiting.push_back(h);
    }
    seeded = true;
}

// False only while waiting for the normal ped sync announcement. Never re-elect or resend.
bool Dispatch::Forward(Incident& h) {
    if (frame.now - h.since > 100 || !Validate(h)) { Trace(h, "expired"); return true; }
    if (!h.cop.netId || !h.suspect.netId || (!h.victim.player && !h.victim.netId)) return false;
    Payload b = Encode({frame.local, h.cop.owner, h.sequence, h.victim.netId, h.suspect.netId,
                        h.cop.netId, h.observed, h.suspect.owner, h.longRange});
    Trace(h, send && send(0, Tag, b.data(), b.size()) ? "nominated" : "send failed");
    return true;
}

void Dispatch::Drain() {
    for (auto& n : inbox.pending) {
        Incident h{n.sequence, frame.now, {-1, n.victim, n.sender}, {-1, n.suspect, n.suspectOwner},
                   {-1, n.cop, n.owner}, n.observed, n.longRange};
        Ped v, s, c;
        // Only this owner's clock can be compared to the echoed cop state time.
        if (!frame.online || n.owner != frame.local || frame.now - n.observed > 1000 ||
            !frame.players[n.sender].present || !frame.players[n.suspectOwner].present ||
            !api->network(n.sender, n.victim, &v) || bool(v.id.player) != !n.victim ||
            !api->network(n.suspectOwner, n.suspect, &s) || !api->network(n.owner, n.cop, &c)) {
            Trace(h, "stale or unresolved");
            continue;
        }
        h.victim = v.id;
        h.suspect = s.id;
        h.cop = c.id;
        Commit(h);
    }
    inbox.pending.clear();
}

void Dispatch::Commit(Incident h) {
    Task t{};
    if (h.cop.owner != frame.local || !Validate(h)) { Trace(h, "invalid"); return; }
    for (auto& j : jobs) {
        if (j.hit.cop.handle == h.cop.handle || j.hit.suspect.handle == h.suspect.handle) {
            Trace(h, "reserved");
            return;
        }
    }
    if (cooldown.count(h.suspect.handle)) { Trace(h, "cooldown"); return; }
    if (!api->inspect(&h.cop, 0, &t) || t.status != 7 || t.busy) { Trace(h, "busy", t.status); return; }
    cooldown[h.suspect.handle] = frame.now;
    jobs.push_back({h});
    if (!api->loaded(h.longRange)) {
        api->request(h.longRange);
        Trace(h, "streaming", t.status);
    }
}

// Return true to retire. A script command is issued at most once, even if its event waits indefinitely.
bool Dispatch::Update(Job& job) {
    auto& h = job.hit;
    Task t{};
    if (!job.token) {
        if (frame.now - h.since > 500 || !Validate(h) || !api->inspect(&h.cop, 0, &t) || t.status != 7 || t.busy) {
            Trace(h, "cancelled", t.status);
            return true;
        }
        if (!api->loaded(h.longRange)) return false;
        h.since = frame.now;
        job.token = api->assign(frame.world, &h.cop, &h.suspect, h.longRange);
        Trace(h, job.token ? "issued" : "not recorded", t.status);
        return !job.token;
    }
    Ped c, s;
    // A seated officer's own 05E2 starts with an exit. Only gate mobility before assignment.
    bool valid = api->resolve(h.cop.handle, &c) && Same(h.cop, c) && Officer(c) &&
                 api->resolve(h.suspect.handle, &s) && Same(h.suspect, s) && s.eligible && s.age <= 1000 &&
                 api->inspect(&h.cop, job.token, &t);
    auto retire = [&](RetireMode mode, const char* outcome) {
        api->retire(job.token, mode);
        Trace(h, outcome, t.status);
        return true;
    };
    if (!valid) return retire(Forget, "retired");
    if (!Clear(s) || c.area != s.area) return retire(Cancel, "yielded");
    bool matching = t.matching && t.target == h.suspect.handle;
    // Death can precede GTA removing 05E2, or both can happen in the same frame.
    if (!s.alive || t.status == 7) {
        if (matching || job.confirmed) return retire(ResumePatrol, "finished");
        return retire(s.alive ? Forget : Cancel, "unconfirmed");
    }
    if (job.confirmed && !matching) return retire(Forget, "replaced");
    if (matching && !job.confirmed && !job.timedOut) {
        job.confirmed = true;
        Trace(h, "confirmed", t.status);
    } else if (!job.confirmed && !job.timedOut && frame.now - h.since >= 500) {
        job.timedOut = true;
        Trace(h, "waiting for record to clear", t.status);
    }
    return false;
}

void Dispatch::Stop() {
    for (auto& job : jobs)
        if (job.token) api->retire(job.token, Cancel);
    jobs.clear();
    waiting.clear();
    cooldown.clear();
    samples.clear();
    inbox = {};
    seeded = false;
}

void Dispatch::Tick(const Api& bridge, Send transmit, Log debug) {
    api = &bridge;
    send = transmit;
    log = debug;
    Frame next;
    api->frame(&next);
    if (!sequence) sequence = next.now;  // hot reload can occur inside the recipient's replay window
    if (frame.world != next.world || !next.ready || next.restarting) Stop();
    frame = next;
    if (!frame.ready || frame.restarting) return;
    std::erase_if(cooldown, [&](auto& e) { return frame.now - e.second >= 1000; });
    std::erase_if(waiting, [&](auto& h) { return Forward(h); });
    Drain();
    Observe();
    std::erase_if(jobs, [&](auto& j) { return Update(j); });
}

}  // namespace police
