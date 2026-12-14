#include "dispatch.h"
#include <algorithm>
#include <cassert>
#include <cstring>

using namespace ambient;
using namespace police;

namespace {
Frame frame;
Ped peds[4];
Ped &victim = peds[0], &suspect = peds[1], &cop = peds[2], &other = peds[3];
bool spotted, loaded, confirmed;
int busy, assigned, grants, requests, cancelled, retired, sends, resumed, status;
Payload packet;

int Resolve(int h, Ped* out) {
    for (auto& p : peds)
        if (p.id.handle == h) { *out = p; return 1; }
    return 0;
}
int Network(uint8_t owner, uint16_t id, Ped* out) {
    for (auto& p : peds)
        if (p.id.owner == owner && p.id.netId == id && (id || p.id.player)) { *out = p; return 1; }
    return 0;
}
Api api{
    sizeof(Api), Version, [](Frame* out) { *out = frame; },
    [](Ped* out, uint32_t cap) { assert(cap >= 4); std::copy_n(peds, 4, out); return 4u; },
    Resolve, Network, [](int, int) { return int(spotted); }, nullptr,
    [](const Identity* id, uint32_t token, Task* out) {
        *out = {token ? status : 7, 912, suspect.id.handle, uint8_t(busy == id->handle), uint8_t(confirmed)};
        return 1;
    },
    [](uint8_t) { return int(loaded); }, [](uint8_t) { ++requests; },
    [](uint32_t world, const Identity* c, const Identity* s, uint8_t ranged) {
        assert(world == frame.world && c->owner == frame.local && s->handle == suspect.id.handle);
        assert(ranged == (suspect.fireType == 1 || suspect.fireType == 2));
        assigned = c->handle;
        return uint32_t(++grants);
    },
    [](uint32_t, int mode) { ++retired; cancelled += mode == Cancel; resumed += mode == ResumePatrol; }
};
int SendPacket(uint8_t channel, uint32_t tag, const void* data, uint32_t len) {
    assert(channel == 0 && tag == Tag && len == packet.size());
    std::memcpy(packet.data(), data, len);
    ++sends;
    return 1;
}
void Tick(Dispatch& d, uint32_t dt = 16) {
    frame.now += dt;
    frame.gameTime += dt;
    d.Tick(api, SendPacket, nullptr);
}
void Hit(Dispatch& d) {
    victim.event = 9;
    victim.damageTime = frame.gameTime;
    victim.source = suspect.id.handle;
    Tick(d);
}
Dispatch Start() {
    frame = {};
    frame.world = 1;
    frame.gameTime = frame.now = 2000;
    frame.ready = 1;
    frame.slots = 4;
    frame.players[0] = {{}, 0, 1, 1, 1, 0, 0};
    for (int i = 0; i < 4; ++i) {
        auto& p = peds[i];
        p = {};
        p.id.handle = (i << 8) | 1;
        p.source = -1;
        p.type = i < 2 ? 4 : Cop;
        p.alive = p.eligible = p.onFoot = 1;
    }
    cop.pos.z = 10;
    other.pos.z = 500;
    spotted = false;
    loaded = confirmed = true;
    busy = assigned = -1;
    status = 1;
    grants = requests = cancelled = retired = sends = resumed = 0;
    Dispatch d;
    Tick(d);
    return d;
}
}  // namespace

int main() {
    for (int type : {0, 1, 2, 3}) {
        auto d = Start();
        suspect.fireType = type;
        cop.pos.z = type == 1 || type == 2 ? 200.f : 50.f;
        Hit(d);
        assert(!grants);
        cop.pos.z -= 0.1f;
        Hit(d);
        assert(grants == 1 && assigned == cop.id.handle);
    }
    {
        auto d = Start();
        cop.pos.z = other.pos.z = 100;
        spotted = true;
        busy = cop.id.handle;
        Hit(d);
        assert(!grants);
        busy = -1;
        for (int i = 0; i < 60; ++i) Tick(d);
        assert(!grants);  // no fallback and no replay
        Hit(d);
        assert(grants == 1 && assigned == cop.id.handle);
        other.pos.z = 5;
        Tick(d, 1200);
        Hit(d);
        assert(grants == 1);  // same suspect, different cop
        frame.players[0].wanted = 1;
        Tick(d);
        assert(cancelled == 1);
        Hit(d);
        frame.players[0].wanted = 0;
        Tick(d);
        assert(grants == 1);
    }
    {
        auto d = Start();
        victim.id.player = 1;
        victim.type = 0;
        victim.eligible = 0;
        suspect.id.player = 1;
        Hit(d);
        suspect.id.player = 0;
        suspect.type = Cop;
        Hit(d);
        suspect.type = 4;
        victim.alive = 0;
        Hit(d);
        victim.alive = 1;
        frame.mission = 1;
        Hit(d);
        frame.mission = 0;
        cop.onFoot = 0;  // transitioning, no stable seat
        Hit(d);
        cop.onFoot = 1;
        victim.damageTime = frame.gameTime - 251;
        Tick(d);
        assert(!grants);
        frame.online = 1;
        auto& peer = frame.players[1];
        peer = {{}, 0, 1, 1, 1, 1, 0};
        Hit(d);
        peer.wanted = 0;
        peer.age = 1001;
        Hit(d);
        assert(!grants);
        peer.area = 1;
        Hit(d);
        assert(grants == 1);
        d.Stop();
        Tick(d);
        assert(grants == 1 && cancelled == 1);
    }
    {
        auto d = Start();
        loaded = false;
        Hit(d);
        Tick(d, 501);
        loaded = true;
        Tick(d);
        assert(requests == 1 && !grants);
        Tick(d, 1000);
        loaded = false;
        Hit(d);
        ++cop.id.handle;
        loaded = true;
        Tick(d);
        assert(!grants);  // reused slot
        Tick(d, 1000);
        confirmed = false;
        Hit(d);
        Tick(d, 1100);
        Hit(d);
        assert(grants == 1);  // pending script record still holds the cop
    }
    {
        auto d = Start();
        suspect.eligible = 0;  // scripted ped or a legacy mirror without X_AMBIENT
        Hit(d);
        suspect.eligible = 1;
        suspect.fireType = -1;
        Hit(d);
        suspect.fireType = 1;
        frame.gameTime = 0xfffffff8;
        loaded = false;
        Hit(d);
        assert(requests == 1 && !grants);  // unsigned game-time rollover
        frame.scene = 1;
        Tick(d);
        frame.scene = 0;
        loaded = true;
        Tick(d);
        assert(!grants);
        Tick(d, 1100);
        Hit(d);
        Tick(d);
        confirmed = false;  // a successor task must not be cleared
        Tick(d);
        d.Stop();
        assert(grants == 1 && retired == 1 && !cancelled && !resumed);
    }
    for (bool alreadyFinished : {true, false}) {
        auto d = Start();
        Hit(d);
        Tick(d);  // confirmed intervention
        suspect.alive = 0;
        confirmed = !alreadyFinished;
        status = alreadyFinished ? 7 : 1;
        Tick(d);
        Tick(d);
        assert(retired == 1 && resumed == 1 && !cancelled);
        suspect.alive = confirmed = true;
        Tick(d, 1100);
        Hit(d);
        assert(grants == 2);  // available for the next incident
    }
    {
        auto d = Start();
        confirmed = false;
        Hit(d);
        suspect.alive = 0;
        Tick(d);
        assert(cancelled == 1 && !resumed);  // still queued: no patrol displaced
    }
    {
        auto d = Start();
        Hit(d);
        Tick(d);
        suspect.alive = 0;
        frame.mission = 1;
        Tick(d);
        assert(cancelled == 1 && !resumed);
    }
    {
        auto d = Start();
        Hit(d);
        Tick(d);
        suspect.alive = 0;
        cop.id.owner = 1;
        Tick(d);
        assert(retired == 1 && !cancelled && !resumed);
    }
    {
        auto d = Start();
        cop.onFoot = 0;
        cop.patrolSeat = 1;
        other.pos.z = 20;
        Hit(d);
        assert(grants == 1 && assigned == cop.id.handle);
        cop.patrolSeat = 0;  // GTA starts the leave-car subtask before confirmation
        Tick(d);
        Tick(d, 1200);
        Hit(d);
        assert(!retired && grants == 1);  // still reserved during the exit
        cop.onFoot = 1;
        Tick(d);
        suspect.alive = 0;
        Tick(d);
        assert(retired == 1 && resumed == 1);
    }
    {
        auto d = Start();
        cop.onFoot = 0;
        cop.patrolSeat = 1;
        loaded = false;
        Hit(d);
        assert(requests == 1);
        cop.patrolSeat = 0;  // another task started the exit before assignment
        loaded = true;
        Tick(d);
        assert(!grants);
        Tick(d, 1100);
        cop.patrolSeat = 1;
        Hit(d);
        cop.patrolSeat = 0;
        frame.players[0].wanted = 1;
        Tick(d);
        assert(grants == 1 && cancelled == 1);
    }
    for (bool player : {true, false}) {
        auto observer = Start();
        frame.online = 1;
        frame.players[1] = frame.players[0];
        victim.id.player = player;
        cop.id.owner = 1;
        cop.onFoot = !player;
        cop.patrolSeat = player;
        cop.id.netId = 0x2001;
        cop.stateTime = 50000;  // independent officer owner's clock
        suspect.id.owner = player ? 1 : 0;
        suspect.id.netId = player ? 0x2002 : 0x1002;
        Hit(observer);
        assert(!grants && sends == int(player));
        if (!player) victim.id.netId = 0x1003;
        Tick(observer, 50);
        assert(sends == 1 && !grants);
        Dispatch owner;
        frame.local = 1;
        frame.now = 50000;
        Tick(owner);
        owner.Receive(0, packet.data(), packet.size());
        owner.Receive(0, packet.data(), packet.size());
        Tick(owner);
        assert(grants == 1 && assigned == cop.id.handle && sends == 1);
        owner.Stop();
        Tick(owner, 1100);
        owner.Receive(0, packet.data(), packet.size());
        Tick(owner);
        assert(grants == 1);  // stale echo
    }
    {
        Inbox q;
        frame.local = 1;
        Nomination n{0, 1, 0x12345678, 0, 0x1002, 0x2001, 0xabcdef10, 0, 1};
        auto b = Encode(n);
        assert((b == Payload{1,1,0x78,0x56,0x34,0x12,0,0,2,0x10,1,0x20,0x10,0xef,0xcd,0xab,0,1}));
        assert(!q.Receive(frame, 0, b.data(), 17));
        b[17] = 2;
        assert(!q.Receive(frame, 0, b.data(), 18));
        for (int i = 0; i < 9; ++i) {
            n.sequence = i;
            b = Encode(n);
            assert(q.Receive(frame, 0, b.data(), 18) == (i < 8));
        }
        frame.now += 1000;
        assert(q.Receive(frame, 0, b.data(), 18));
        assert(!q.Receive(frame, 0, b.data(), 18));
    }
}
