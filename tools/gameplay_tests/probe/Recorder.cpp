#include "Recorder.h"
#include <algorithm>
#include <cstring>

namespace coop {
extern void (__cdecl *modPacketObserver)(uint8_t, uint32_t, const void*, uint32_t);
}

namespace coop::test {
using namespace flight;
static Recorder* current;

void Recorder::Begin(const Frame& frame) {
    auto& tick = Ring::Begin(frame, [](auto& t) { return t.marker == Normal && t.incoming.empty(); });
    tick.incoming.swap(pending);
    // Drain runs before enumeration. A build rejecting the packet early
    // won't ask for the lookups needed to replay a corrected decision.
    if (!tick.incoming.empty() && header.officer >= 0) {
        tick.marker = Receipt;
        Alternatives(tick, true);
    }
    if (received) for (auto& packet : tick.incoming) received(packet, frame.now);
}

void Recorder::Install(Api& bridge, const std::string& run, int model,
                       void (*onPacket)(const Packet&, uint32_t)) {
    current = this;
    received = onPacket;
    std::memcpy(header.run, run.data(), sizeof(header.run));
    header.model = model;
    source = bridge;
    modPacketObserver = [](uint8_t sender, uint32_t tag, const void* data, uint32_t size) {
        if (tag != 0x4C4F5046 || size != 18) return; // FPOL v1
        if (current->pending.size() >= 256) {
            current->header.truncated = 1;
            return;
        }
        auto& packet = current->pending.emplace_back();
        packet.sender = sender;
        std::memcpy(packet.bytes.data(), data, size);
    };
    bridge.frame = [](Frame* out) {
        current->source.frame(out);
        current->Begin(*out);
    };
    bridge.enumerate = [](Ped* out, uint32_t cap) {
        uint32_t n = current->source.enumerate(out, cap);
        current->ticks.back().pool.assign(out, out + n); // after damage injection
        return n;
    };
    bridge.resolve = [](int h, Ped* out) {
        int ok = current->source.resolve(h, out);
        current->ticks.back().lookups.push_back({h, 0, 0, uint8_t(ok), ok ? *out : Ped{}});
        return ok;
    };
    bridge.network = [](uint8_t owner, uint16_t id, Ped* out) {
        int ok = current->source.network(owner, id, out);
        current->ticks.back().lookups.push_back({-1, id, owner, uint8_t(ok), ok ? *out : Ped{}});
        return ok;
    };
    bridge.spotted = [](int c, int s) {
        int result = current->source.spotted(c, s);
        current->ticks.back().sight.push_back({c, s, result});
        return result;
    };
    bridge.inspect = [](const Identity* id, uint32_t token, Task* out) {
        int ok = current->source.inspect(id, token, out);
        current->ticks.back().tasks.push_back({*id, token, ok, ok ? *out : Task{}});
        return ok;
    };
    bridge.loaded = [](uint8_t branch) {
        int ready = current->source.loaded(branch);
        current->ticks.back().loading.push_back({branch, ready});
        return ready;
    };
    bridge.assign = [](uint32_t world, const Identity* c, const Identity* s, uint8_t branch) {
        auto token = current->source.assign(world, c, s, branch);
        if (c->handle == current->header.officer && s->handle == current->header.suspect)
            current->ticks.back().token = token;
        return token;
    };
}

void Recorder::Mark(Marker marker, int victim, int suspect, int officer) {
    auto& tick = ticks.back();
    if (marker == Baseline) {
        // A brief loss of fixture stability can restart baseline sampling.
        for (auto& old : ticks) if (old.marker == Baseline) old.marker = Normal;
    }
    tick.marker = marker;
    header.victim = victim;
    header.suspect = suspect;
    header.officer = officer;
    if (marker == Damage) Alternatives(tick, false);
}

void Recorder::Alternatives(Tick& tick, bool network) {
    // v0.5.5 never queried the seated candidate. Sample the alternate path
    // separately (last-resort answers), before a native assignment mutates it.
    for (int h : {header.victim, header.suspect, header.officer}) {
        Ped p{};
        int ok = source.resolve(h, &p);
        tick.lookups.push_back({h, 0, 0, uint8_t(ok), p});
        if (ok && network) {
            Ped net{};
            int found = source.network(p.id.owner, p.id.netId, &net);
            tick.lookups.push_back({-1, p.id.netId, p.id.owner, uint8_t(found), net});
        }
        if (ok && h == header.officer) {
            Task t{};
            int inspected = source.inspect(&p.id, 0, &t);
            tick.tasks.push_back({p.id, 0, inspected, t});
        }
    }
    tick.loading.push_back({0, source.loaded(0)});
}

void Recorder::Remove() {
    modPacketObserver = nullptr;
    current = nullptr;
}
}  // namespace coop::test
