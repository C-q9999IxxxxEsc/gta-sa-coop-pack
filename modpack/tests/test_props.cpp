// What people hold, from one game's scan to the other game's copy: the real Props.cpp, twice, over a fake world. The bytes
// it sends are kept, so a test can deliver them late, twice, in another order or as another player's.
#include <cassert>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "NativeCases.h"
#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#define private public  // the local player's number
#include "shared/api/net-session/Session.h"
#undef private
#include "entities/mission/Mission.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/VehicleState.h"
#include "shared/game/Script.h"

// Props.cpp reads the game at fixed addresses: here they are a map, all zero, and its functions do nothing.
namespace game {
template <typename T>
T& FakeRef(uintptr_t at) {
    static std::map<uintptr_t, uint64_t> memory;
    return *reinterpret_cast<T*>(&memory[at]);
}
template <uintptr_t A, typename R = void, typename... Args>
R FakeCall(Args...) { return R(); }
template <uintptr_t A, typename R = void, typename C, typename... Args>
R FakeMethod(C*, Args...) { return R(); }
CPlayerPed* FakePlayer(int) { return nullptr; }
}  // namespace game
#define Ref FakeRef
#define Call FakeCall
#define CallMethod FakeMethod
#define FindPlayerPed FakePlayer
#include "features/props/Props.cpp"
#undef Ref
#undef Call
#undef CallMethod
#undef FindPlayerPed

using namespace coop;

namespace {

constexpr int kCan = 2601, kSlots = 8;

struct HoldTask {  // CTaskSimpleHoldEntity as the game lays it out
    virtual void Destroy() {}
    virtual void Clone() {}
    virtual void* GetSubTask() { return nullptr; }
    virtual void Simple() {}
    virtual int GetTaskType() { return 307; }
    void* parent = nullptr;
    void* object = nullptr;
    game::CVector offset{0.1f, 0.1f, 0};
    uint8_t bone = 5, flags = 0x10;
    float turn = 0;
};
static_assert(offsetof(HoldTask, object) == 0x08 && offsetof(HoldTask, bone) == 0x18 && offsetof(HoldTask, turn) == 0x1C);

// One player's game.
struct World {
    uint8_t id;
    int8_t pedMap[kSlots], objectMap[kSlots];
    alignas(8) uint8_t peds[kSlots * game::kPedPoolElemSize] = {}, objects[kSlots * game::kObjectPoolElemSize] = {};
    uint8_t minds[kSlots][64] = {};
    HoldTask holds[kSlots];
    game::CPoolHeader pedPool{peds, pedMap, kSlots, 0}, objectPool{objects, objectMap, kSlots, 0};
    std::map<uint16_t, NetPed> known;
    std::map<uint16_t, Owned> owned;
    std::map<uint32_t, Copy> copies;
    bool modelLoaded = true;
    bool school = false;  // our player at a school (OwnSchool)

    explicit World(uint8_t id) : id(id) {
        std::memset(pedMap, -128, sizeof(pedMap));
        std::memset(objectMap, -128, sizeof(objectMap));
    }
    game::CPed* PedAt(int i) { return (game::CPed*)(peds + i * game::kPedPoolElemSize); }
    game::CObject* ObjectAt(int i) { return (game::CObject*)(objects + i * game::kObjectPoolElemSize); }
    static int8_t Next(int8_t stamp) { return (int8_t)((stamp + 1) & 0x7F); }
    int AddPed(int i) {
        pedMap[i] = Next(pedMap[i]);
        std::memset(PedAt(i), 0, game::kPedPoolElemSize);
        std::memset(minds[i], 0, sizeof(minds[i]));
        game::Field<void*>(PedAt(i), 0x47C) = minds[i];
        PedAt(i)->Flags() |= 0x80;
        return i << 8 | pedMap[i];
    }
    int AddObject(int model) {
        for (int i = 0; i < kSlots; ++i) {
            if (objectMap[i] >= 0) continue;
            objectMap[i] = Next(objectMap[i]);
            std::memset(ObjectAt(i), 0, game::kObjectPoolElemSize);
            game::Field<uint8_t>(ObjectAt(i), 0x36) = 4;  // ENTITY_TYPE_OBJECT
            ObjectAt(i)->ModelIndex() = (uint16_t)model;
            ObjectAt(i)->Flags() |= 0x80;
            return i << 8 | objectMap[i];
        }
        return -1;
    }
    void Free(int handle) { objectMap[handle >> 8] |= -128; }
    int Cans(bool shownOnly = false) {
        int n = 0;
        for (int i = 0; i < kSlots; ++i)
            n += objectMap[i] >= 0 && ObjectAt(i)->ModelIndex() == kCan && (!shownOnly || ObjectAt(i)->IsVisible());
        return n;
    }
    void Know(int i, uint16_t netId, uint8_t owner) {
        for (auto it = known.begin(); it != known.end();) it = it->second.ped == PedAt(i) ? known.erase(it) : std::next(it);
        if (!netId) return;
        NetPed& np = known[netId];
        np.netId = netId, np.owner = owner, np.ped = PedAt(i), np.handle = i << 8 | pedMap[i];
    }
    int Give(int i) {  // into the slot for partial animations, as Lively Peds does
        int can = AddObject(kCan);
        holds[i].object = ObjectAt(can >> 8);
        game::Field<void*>(minds[i], 4 + 4 * 9) = &holds[i];
        return can;
    }
    void LetGo(int i) { game::Field<void*>(minds[i], 4 + 4 * 9) = nullptr; }
};
World* w = nullptr;
uint64_t g_now = 100000;
using Message = std::vector<uint8_t>;
std::deque<Message> g_wire;
alignas(Session) uint8_t g_session[sizeof(Session)];
alignas(Peds) uint8_t g_peds[sizeof(Peds)];
alignas(Players) uint8_t g_players[sizeof(Players)];

// Runs code of Props.cpp in that player's game.
void In(World& world, const std::function<void()>& what) {
    w = &world;
    Net().m_myId = world.id;
    std::swap(g_owned, world.owned);
    std::swap(g_copies, world.copies);
    what();
    std::swap(g_owned, world.owned);
    std::swap(g_copies, world.copies);
}
void Show(World& world) {
    In(world, [] {
        g_atSchool = OwnSchool();  // as OnPostProcess
        for (auto& [k, c] : g_copies) Apply(c);
    });
}
std::vector<Message> Look(World& world) {
    g_now += 100;
    In(world, Scan);
    std::vector<Message> out(g_wire.begin(), g_wire.end());
    g_wire.clear();
    return out;
}
void Deliver(World& to, uint8_t from, const std::vector<Message>& messages) {
    In(to, [&] {
        for (const Message& m : messages) {
            assert(m[0] == proto::G_PROP);
            Reader r(m.data() + 1, m.size() - 1);
            Handle(from, r);
        }
    });
    Show(to);
}

// Players 0 and 1; ped 5 is player 0's, in slot 0 of both games.
struct Two {
    World owner{0}, other{1};
    Two() {
        for (World* world : {&owner, &other}) world->AddPed(0), world->Know(0, 5, 0);
    }
    ~Two() { g_nextId = 1; }
    void Sync() { Deliver(other, 0, Look(owner)); }
};

void OneCopy() {
    Two t;
    int can = t.owner.Give(0);
    auto first = Look(t.owner);
    assert(first.size() == 1);
    Deliver(t.other, 0, first);
    assert(t.other.Cans() == 1);
    Deliver(t.other, 0, first);  // the same word again: the same copy
    Deliver(t.other, 0, {first[0], first[0]});
    assert(t.other.Cans() == 1);
    assert(Look(t.owner).empty());  // nothing changed: nothing sent
    t.owner.LetGo(0);
    t.owner.Free(can);
    t.Sync();
    assert(t.other.Cans() == 0);
    Deliver(t.other, 0, Look(t.owner));
    assert(t.other.Cans() == 0 && t.other.copies.empty() && t.owner.owned.empty());
}

// The control: a can left behind is seen, held or lying about.
void KeptCan() {
    Two t;
    t.owner.Give(0);
    t.Sync();
    for (int i = 0; i < 20; ++i) t.Sync();
    assert(t.other.Cans() == 1);
    t.owner.LetGo(0);
    t.Sync();
    assert(t.other.Cans() == 1 && t.other.copies.begin()->second.p.hang == HANG_LOOSE);
    for (int i = 0; i < 299; ++i) t.Sync();
    assert(t.other.Cans() == 1);
    for (int i = 0; i < 3; ++i) t.Sync();
    assert(t.other.Cans() == 0 && t.owner.Cans() == 1);  // the core stops showing it after 30 s; the object is still there
}

void Reordered() {
    Two t;
    int can = t.owner.Give(0);
    auto state = Look(t.owner);
    t.owner.LetGo(0), t.owner.Free(can);
    auto gone = Look(t.owner);
    int next = t.owner.Give(0);
    assert(next != can && next >> 8 == can >> 8);  // the same slot, the next generation
    auto second = Look(t.owner);
    assert(second.size() == 1 && second[0] != state[0]);  // a number of its own
    // an end before its start, for a thing never seen: nothing happens
    Deliver(t.other, 0, gone);
    assert(t.other.Cans() == 0);
    // a late end of the last can does not touch this one
    Deliver(t.other, 0, second);
    Deliver(t.other, 0, gone);
    assert(t.other.Cans() == 1);
    // The network keeps the order of one player's reliable messages. If it did not, a start after its own end would stay:
    // this shows that the design needs that order.
    Deliver(t.other, 0, state);
    assert(t.other.Cans() == 2);
}

void WrongOwner() {
    Two t;
    t.owner.Give(0);
    auto state = Look(t.owner);
    Deliver(t.other, 2, state);  // a third player has no say about player 0's ped
    assert(t.other.Cans() == 0);
    Deliver(t.other, 1, state);
    assert(t.other.Cans() == 0);
    t.other.copies.clear();
    Deliver(t.other, 0, state);
    assert(t.other.Cans() == 1);
    // player 2 has the ped now, and player 0's end is still on its way
    t.other.Know(0, 5, 2);
    Show(t.other);
    assert(t.other.Cans() == 0);
    // or we have it ourselves
    t.other.Know(0, 5, 0);
    Show(t.other);
    assert(t.other.Cans() == 1);
    t.other.Know(0, 5, 1);
    Show(t.other);
    assert(t.other.Cans() == 0);
}

void ComesLate() {
    Two t;
    t.other.Know(0, 0, 0);
    t.owner.Give(0);
    t.Sync();
    assert(t.other.Cans() == 0);  // no such ped here yet
    t.other.Know(0, 5, 0);
    t.other.modelLoaded = false;
    Show(t.other);
    assert(t.other.Cans() == 0);
    t.other.modelLoaded = true;
    Show(t.other);
    assert(t.other.Cans() == 1);
    // the ped goes and comes back in the same slot as another: the copy goes with it
    t.other.Know(0, 0, 0);
    Show(t.other);
    assert(t.other.Cans() == 0);
    t.other.AddPed(0);
    t.other.Know(0, 6, 0);
    Show(t.other);
    assert(t.other.Cans() == 0);
    // a player who joins or starts over gets everything again
    World late{1};
    late.AddPed(3), late.Know(3, 5, 0);
    In(t.owner, [] { g_resend = true; });
    Deliver(late, 0, Look(t.owner));
    assert(late.Cans() == 1);
    In(late, [] { DeleteCopies(0); });  // its owner left
    assert(late.Cans() == 0 && late.copies.empty());
}

// No player near: the ped has no ID, then a new one. The can must not hang in the air meanwhile.
void IdComesAndGoes() {
    Two t;
    t.owner.Give(0);
    t.Sync();
    assert(t.other.Cans() == 1);
    t.owner.Know(0, 0, 0);
    t.Sync();
    assert(t.other.Cans() == 0 && t.other.copies.empty());
    t.Sync();
    assert(t.other.copies.empty());
    t.owner.Know(0, 9, 0);
    t.other.Know(0, 9, 0);
    t.Sync();
    assert(t.other.Cans() == 1 && t.other.copies.size() == 1);
    // never announced at all: nothing goes out
    World alone{0};
    alone.AddPed(0);
    alone.Give(0);
    assert(Look(alone).empty());
}

// Both players at a school: the other lesson's cones lay on our course, drawn over ours. While our player is at a school
// the other game's loose things are hidden; one in a hand still shows, and away from the school they all show again.
void SchoolApart() {
    Two t;
    t.owner.Give(0);
    t.Sync();
    t.other.school = true;
    Show(t.other);
    assert(t.other.Cans(true) == 1);  // held: shows with its holder
    t.owner.LetGo(0);
    t.Sync();
    assert(t.other.Cans() == 1 && t.other.Cans(true) == 0);
    for (int i = 0; i < 5; ++i) t.Sync();
    assert(t.other.Cans(true) == 0);
    t.other.school = false;
    Show(t.other);
    assert(t.other.Cans(true) == 1);
    // the owner at its school does not change what it sends: a friend away from the school still sees the course
    t.owner.school = true;
    t.Sync();
    assert(t.other.Cans(true) == 1);
}

void Garbled() {
    Two t;
    t.owner.Give(0);
    auto state = Look(t.owner);
    for (size_t size = 1; size < state[0].size(); ++size)
        Deliver(t.other, 0, {Message(state[0].begin(), state[0].begin() + size)});
    assert(t.other.Cans() == 0 && t.other.copies.empty());
}

}  // namespace

// ---------------------------------------------------------------- what Props.cpp needs of the client and the game
namespace coop {
uint64_t NowMs() { return g_now; }
namespace log { void Write(Level, const char*, ...) {} }
Session& Net() { return *reinterpret_cast<Session*>(g_session); }
void NetClient::Send(uint8_t channel, const Writer& writer) {
    assert(channel == proto::CH_RELIABLE);
    g_wire.emplace_back(writer.Data(), writer.Data() + writer.Size());
}
Peds& Peds::Instance() { return *reinterpret_cast<Peds*>(g_peds); }
NetPed* Peds::Find(game::CPed* ped) {
    for (auto& [id, np] : w->known)
        if (np.ped == ped) return &np;
    return nullptr;
}
int Peds::HandleOf(uint16_t netId) {
    auto it = w->known.find(netId);
    return it == w->known.end() || !game::GetPed(it->second.handle) ? -1 : it->second.handle;
}
Players& Players::Instance() { return *reinterpret_cast<Players*>(g_players); }
RemotePlayer* Players::Get(uint8_t) { return nullptr; }
namespace core {
void RegisterModule(Module*) {}
bool IsPlayerReady() { return true; }
}  // namespace core
bool HostReplicating() { return false; }
bool OwnSchool() { return w->school; }
bool MissionObjectCopy(void*) { return false; }
bool PoolTableCopy(void*) { return false; }
bool RangeTarget(void*) { return false; }
bool RangeCopy(uint8_t, int) { return false; }
void RangeHit(uint8_t, void*, float, int) {}
float RemoteDistance(const game::CVector&, int8_t, uint8_t*) { return 1000; }
Quat Quat::FromMatrix(const game::CMatrix&) { return {}; }
void Quat::ToMatrix(game::CMatrix&) const {}
}  // namespace coop

namespace game {
CPoolHeader* PedPool() { return &w->pedPool; }
CPoolHeader* ObjectPool() { return &w->objectPool; }
CPed* GetPed(int handle) { return handle >= 0 && w->pedMap[handle >> 8] == (handle & 0xFF) ? w->PedAt(handle >> 8) : nullptr; }
CObject* GetObject(int handle) {
    return handle >= 0 && w->objectMap[handle >> 8] == (handle & 0xFF) ? w->ObjectAt(handle >> 8) : nullptr;
}
int GetObjectRef(CObject* o) {
    int i = int(((uint8_t*)o - w->objects) / kObjectPoolElemSize);
    return i << 8 | w->objectMap[i];
}
bool IsObjectValid(CObject* o) { return w->objectMap[((uint8_t*)o - w->objects) / kObjectPoolElemSize] >= 0; }
bool HasRoom(CPoolHeader*, int, const char*) { return true; }
bool IsObjectModel(int model) { return model == kCan; }
bool IsModelLoaded(int) { return w->modelLoaded; }
void RequestModel(int, int) {}
void MarkModelNotNeeded(int) {}
void WorldRemove(CEntity*) {}
int IfpBase() { return 25575; }
uintptr_t AnimBlocksTable() { return 0; }
uintptr_t AnimationsTable() { return 0; }

namespace script {
Cmd::Cmd(uint16_t opcode) { std::memcpy(m_code, &opcode, 2); }
Cmd& Cmd::I(int32_t v) {  // the first two integers
    if (m_size < 2) std::memcpy(m_code + 4 + 4 * m_size, &v, 4), ++m_size;
    return *this;
}
Cmd& Cmd::F(float) { return *this; }
Cmd& Cmd::Out(int32_t* out) {
    m_outs[0].ptr = out;
    return *this;
}
bool Cmd::Run() {
    uint16_t opcode;
    int32_t first, second;
    std::memcpy(&opcode, m_code, 2);
    std::memcpy(&first, m_code + 4, 4);
    std::memcpy(&second, m_code + 8, 4);
    if (opcode == 0x029B) *(int32_t*)m_outs[0].ptr = w->AddObject(first);
    if (opcode == 0x0108) w->Free(first);
    if (opcode == 0x0750 && m_size == 2 && game::GetObject(first)) {  // SET_OBJECT_VISIBLE: CEntity::m_bIsVisible
        if (second) game::GetObject(first)->Flags() |= 0x80;
        else game::GetObject(first)->Flags() &= ~0x80u;
    }
    return true;
}
}  // namespace script
}  // namespace game

int main(int argc, char** argv) {
    NativeCases run(argc, argv);
    if (run("one-copy")) OneCopy();
    if (run("kept-can")) KeptCan();
    if (run("reordered")) Reordered();
    if (run("wrong-owner")) WrongOwner();
    if (run("comes-late")) ComesLate();
    if (run("id-comes-and-goes")) IdComesAndGoes();
    if (run("school-apart")) SchoolApart();
    if (run("garbled")) Garbled();
    return run.Result();
}
