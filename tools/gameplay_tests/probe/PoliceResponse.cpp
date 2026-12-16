#include "PoliceResponse.h"
#include <windows.h>
#include <cstring>

#include "shared/game/Script.h"

namespace coop::test {
using namespace ambient;
using namespace game;
using namespace game::script;

// The C callbacks have no user-data parameter. Only the selected case installs them.
static PoliceResponse* active = nullptr;

void PoliceResponse::ArrangeDriver(int model) {
    active = this;
    real = ambientBridge;
    ambientBridge.enumerate = [](Ped* out, uint32_t size) {
        auto count = active->real.enumerate(out, size);
        active->Sample(out, count);
        return count;
    };
    ambientBridge.assign = [](uint32_t world, const Identity* cop, const Identity* target, uint8_t longRange) {
        auto& test = *active;
        auto result = test.real.assign(world, cop, target, longRange);
        if ((test.triggered || test.Paired()) && (cop->handle == test.officer || target->handle == test.suspect)) {
            ++test.attempts;
            test.selected = cop->handle;
            test.assignedTarget = target->handle;
            test.token = result;
            test.Record("assign");
        }
        return result;
    };
    ambientBridge.retire = [](uint32_t handle, int mode) {
        active->real.retire(handle, mode);
        if (handle && handle == active->token) {
            active->retired = mode;
            active->Record("retire");
        }
    };

    recorder.Install(ambientBridge, RunId(), model, [](const flight::Packet& packet, uint32_t now) {
        if (!active->Paired() || active->Finished()) return;
        active->nomination = packet;
        active->packetTime = now;
        active->Record("nomination received");
        active->packetTime = 0;
        active->triggered = true;
        uint32_t observed;
        std::memcpy(&observed, packet.bytes.data() + 12, sizeof(observed));
        if (!active->Observer() && now - observed > 1000 && !active->expired) {
            active->expired = true;
            active->Signal("expired");
        }
    });
    fixture.QuietStreet();
    fixture.Teleport({Paired() && !Observer() ? 2484.f : 2490.f, -1666, 13.5f});
    victim = fixture.player;
    if (Observer()) {
        Setup("mirrors", "matching network NPCs and stable remote driver", 12000,
              [this, model] { return ResolvePair(model); });
        Setup("baseline", "remote driver and observer baseline", 4000, [this] { return triggered; });
        return;
    }
    Setup("stream", "street collision and native driver", 8000, [this, model] {
        CVector road{2486, -1660, 12.5f}, pavement{2496, -1660, 12.5f};
        if (!fixture.Stream({model, 284, 280, 7}) || !fixture.Ground(road) || !fixture.Ground(pavement)) return false;
        if (Paired()) {
            Ped remote{};
            if (!real.network(peer, 0, &remote) || remote.age > 500 ||
                std::abs(remote.pos.x - 2490) > 3 || std::abs(remote.pos.y + 1666) > 3) return false;
            victim = remote.id.handle;
        }
        suspect = fixture.Civilian(7, pavement);
        if (!Expect(suspect >= 0, "civilian spawn failed")) return false;
        vehicle = fixture.Vehicle(model, road);
        if (!Expect(vehicle >= 0, "vehicle spawn failed")) return false;
        officer = fixture.PoliceDriver(vehicle);
        return Expect(officer >= 0, "missing solo native driver");
    });
    Setup("baseline", "stable eligible driver and observer baseline", 5000,
          [this] { return Paired() ? published : triggered; });
}

void PoliceResponse::Reset() {
    if (active == this) {
        ambientBridge = real;
        recorder.Remove();
        recorder.Flush("dispatch.fpf");
        active = nullptr;
    }
}

// Called by the actual ASI's Observe. Keep the whole pool; change exactly one victim sample.
void PoliceResponse::Sample(Ped* pool, uint32_t count) {
    if (ending) {
        recorder.Mark(flight::EndIncident, victim, suspect, officer);
        ending = false;
    }
    if (officer < 0 || triggered || published || Finished()) return;
    if (!last.stable || last.seat != -1 || (!Observer() && (last.busy || last.status != 7 ||
        last.slots != std::array{-1, -1, -1, 711, 709}))) {
        samples = 0;
        return;
    }
    Ped* victim = nullptr;
    const Ped *s = nullptr, *c = nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        Ped& p = pool[i];
        if (p.id.handle == officer) c = &p;
        if (p.id.handle == suspect) s = &p;
        if (p.id.handle == this->victim && p.id.player && p.alive && p.area == 0) victim = &p;
    }
    int owner = Observer() ? peer : frame.local;
    int sender = Paired() && !Observer() ? peer : frame.local;
    if (!victim || !s || !c || !c->patrolSeat || !c->eligible || !c->alive || c->type != Cop ||
        victim->id.owner != sender || c->id.owner != owner || !s->alive || !s->eligible || s->type != PED_TYPE_CIVMALE ||
        s->id.owner != owner || s->fireType != 0 || s->area != 0 || c->area != 0 || !FreeRoam()) return;
    if (Paired() && (!s->id.netId || !c->id.netId || s->age > 500 || c->age > 500)) return;
    if (Observer() && (s->id.netId != suspectNet || c->id.netId != officerNet)) return;
    auto range = [&](const Ped& p) {
        return CVector{p.pos.x - s->pos.x, p.pos.y - s->pos.y, p.pos.z - s->pos.z}.Length();
    };
    if (range(*c) >= 50 || range(*victim) >= 50) return;
    for (uint32_t i = 0; i < count; ++i) {
        const Ped& p = pool[i];
        if (p.id.handle != officer && p.type == Cop && p.eligible && p.alive && (p.onFoot || p.patrolSeat) &&
            p.area == s->area && (range(p) < 50 || real.spotted(p.id.handle, suspect))) {
            Expect(false, "competing patrol");
            return;
        }
    }
    if (++samples == 1) {
        recorder.Mark(flight::Baseline, this->victim, suspect, officer);
        if (Observer() && !armed) {
            armed = true;
            Signal("armed");
        }
        return Record("seeded");
    }
    if (Observer() && !Signalled("armed")) return;
    if (Paired() && !Observer()) {
        officerNet = c->id.netId;
        suspectNet = s->id.netId;
        published = true;
        Record("pair announced");
        return Signal("roster");
    }
    victim->event = 9;
    victim->source = suspect;
    victim->damageTime = frame.gameTime;
    triggered = true;
    recorder.Mark(flight::Damage, this->victim, suspect, officer);
    Record("synthetic damage");
}

void PoliceResponse::Observe() {
    bool down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    if (down && !snapshotKey) recorder.Flush("snapshot.fpf");
    snapshotKey = down;
    if (officer < 0) return;
    Ped c;
    Task t;
    State now;
    if (!Expect(real.resolve(officer, &c) && c.alive && now.Read(officer, vehicle), "lost officer")) return;
    if (officerNet && !Expect(c.id.owner == (Observer() ? peer : frame.local) && c.id.netId == officerNet,
                              "officer ownership changed")) return;
    if (!Observer() && !Expect(real.inspect(&c.id, retired < 0 ? token : 0, &t), "lost task lookup")) return;
    now.eligible = c.eligible;
    now.stable = c.patrolSeat;
    now.foot = c.onFoot;
    if (!Observer()) {
        now.busy = t.busy;
        now.status = t.status;
        now.target = t.target;
        now.matching = t.matching;
    }
    if (now != last) {
        last = now;
        Record("transition");
    }
    Expect(attempts <= (Observer() || expired ? 0 : 1), "unexpected assignment");
}

bool PoliceResponse::Assigned() {
    return attempts && Expect(selected == officer && assignedTarget == suspect && token, "wrong or rejected assignment");
}

bool PoliceResponse::Exited() {
    bool exact = last.matching && last.target == suspect && last.slots[3] == 1000;
    if (!Expect(retired < 0 && (!matched || exact), "interrupted response")) return false;
    matched |= exact;
    sawExit |= exact && last.child == 704;
    return exact && sawExit && last.foot && last.seat == -2 && last.child != 704 && last.slots[4] == 912;
}

bool PoliceResponse::EndIncident() {
    if (!Expect(GetPed(suspect), "lost suspect")) return false;
    Cmd(OP_SET_CHAR_HEALTH).I(suspect).I(0).Run();
    ending = true;
    return true;
}

bool PoliceResponse::Released() const {
    return retired == ResumePatrol && last.status == 7 && last.slots[3] == -1;
}

bool PoliceResponse::Walking(float metres, uint32_t duration) {
    bool clear = last.slots == std::array{-1, -1, -1, -1, 912} && last.foot && !last.busy &&
                 last.status == 7 && last.eligible;
    bool starting = !walk.since;
    bool done = walk.Update(officer, clear, frame.gameTime, metres, duration);
    if (starting && walk.since) Record("walk start");
    return done;
}

void PoliceResponse::Metrics(std::ostream& out) const {
    out << ",\"assignments\":" << attempts << ",\"walk_m\":" << walk.distance;
}

void PoliceResponse::Details(std::ostream& out) const {
    out << ",\"selected\":" << selected << ",\"assigned_target\":" << assignedTarget
        << ",\"token\":" << token << ",\"retire_mode\":" << retired;
    if (packetTime) {
        out << ",\"sender\":" << int(nomination.sender) << ",\"received_ms\":" << packetTime << ",\"packet\":[";
        for (size_t i = 0; i < nomination.bytes.size(); ++i) out << (i ? "," : "") << int(nomination.bytes[i]);
        out << "]";
    }
    for (auto [role, handle] : {std::pair{"officer", officer}, {"suspect", suspect}, {"victim", victim}}) {
        Ped p;
        if (!real.resolve(handle, &p)) continue;
        out << ",\"" << role << "\":{\"handle\":" << handle << ",\"owner\":" << int(p.id.owner)
            << ",\"net_id\":" << p.id.netId << ",\"state_ms\":" << p.stateTime << ",\"age_ms\":" << p.age
            << ",\"area\":" << int(p.area) << ",\"alive\":" << int(p.alive)
            << ",\"type\":" << int(p.type) << ",\"eligible\":" << int(p.eligible)
            << ",\"pos\":[" << p.pos.x << ',' << p.pos.y << ',' << p.pos.z << "]}";
    }
    if (auto* v = GetVehicle(vehicle))
        out << ",\"vehicle\":" << vehicle << ",\"vehicle_model\":" << v->ModelIndex()
            << ",\"speed\":" << v->MoveSpeed().Length() << ",\"created_by\":" << int(v->CreatedBy());
    out << ",\"seat\":" << last.seat << ",\"patrol_seat\":" << last.stable << ",\"foot\":" << last.foot
        << ",\"eligible\":" << last.eligible << ",\"busy\":" << last.busy << ",\"move\":" << last.move
        << ",\"slots\":[" << last.slots[0] << ',' << last.slots[1] << ',' << last.slots[2] << ','
        << last.slots[3] << ',' << last.slots[4] << "],\"child\":" << last.child
        << ",\"status\":" << last.status << ",\"target\":" << last.target;
}

}  // namespace coop::test
