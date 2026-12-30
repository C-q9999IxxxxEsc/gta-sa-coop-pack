// A copy that replays its owner's animation becomes this game's own ped: the real Peds.cpp over a fake game. Its
// animations follow CAnimManager::BlendAnimation (0x4D4410): a clip that is already on the body is used again, with
// whatever callback it has; a new one has none, also at the address of one that is gone.
#include <cassert>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "NativeCases.h"
#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#define private public
#include "entities/ped/PedAdopt.h"
#include "entities/ped/Peds.h"
#include "shared/api/net-session/Session.h"
#undef private
#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Script.h"

namespace game {
struct Anim {  // CAnimBlendAssociation
    void* vtable;
    void *next, *prev;
    int16_t nodes, group;
    void* nodeArray;
    void* clip;
    float amount, delta, time, speed, step;
    int16_t id;
    uint16_t flags;
    int callbackType;
    void* callback;
    void* data;
};
static_assert(sizeof(Anim) == 0x3C && offsetof(Anim, clip) == 0x14 && offsetof(Anim, flags) == 0x2E && offsetof(Anim, callback) == 0x34);
struct Clip {  // CAnimBlendHierarchy
    uint32_t key;
    void* sequences;
    int16_t count, flags;
    int32_t block;
    float total;
    int32_t link;
};
static_assert(sizeof(Clip) == 0x18);
struct Block {  // CAnimBlock
    char name[16];
    uint8_t loaded, pad;
    int16_t refs;
    int32_t first, count, group;
};
static_assert(sizeof(Block) == 0x20);
struct Body {
    std::vector<Anim*> anims;
    std::vector<Anim*> freed;
};

Clip g_clips[] = {{0xD2, nullptr, 0, 0, 0, 2.5f, 0}, {0xF1, nullptr, 0, 0, 0, 1.0f, 0}, {0xF2, nullptr, 0, 0, 0, 1.0f, 0}};
Block g_blocks[] = {{"VENDING", 1, 0, 1, 0, 3, 0}};
enum { DRINK, STANCE, PUNCH };

template <typename T>
T& FakeRef(uintptr_t at) {
    auto own = [at](auto& table) { return at >= (uintptr_t)table && at < (uintptr_t)table + sizeof(table); };
    if (own(g_clips) || own(g_blocks)) return *reinterpret_cast<T*>(at);
    static std::map<uintptr_t, std::vector<uint64_t>> memory;
    auto& cell = memory[at];
    if (cell.empty()) cell.resize(512);
    if (at == 0xB4EA30) *(int32_t*)cell.data() = 1;  // ms_numAnimBlocks
    return *reinterpret_cast<T*>(cell.data());
}

Anim* Add(Body* body, void* clip, int group, int id, int flags) {
    Anim* a = body->freed.empty() ? new Anim : body->freed.back();
    if (!body->freed.empty()) body->freed.pop_back();
    *a = {};
    a->clip = clip, a->group = (int16_t)group, a->id = (int16_t)id, a->flags = (uint16_t)flags, a->speed = 1;
    body->anims.push_back(a);
    return a;
}
void Free(Body* body, Anim* a) {
    std::erase(body->anims, a);
    body->freed.push_back(a);
}

template <uintptr_t A, typename R = void, typename... Args>
R FakeCall(Args... args) {
    if constexpr (A == 0x4D15E0) {  // RpAnimBlendClumpGetFirstAssociation
        auto* body = (Body*)(args, ...);
        return body && !body->anims.empty() ? body->anims[0] : nullptr;
    } else if constexpr (A == 0x4D6AB0) {  // RpAnimBlendGetNextAssociation
        void* a = (args, ...);
        extern std::vector<Body*> g_bodies;
        for (Body* body : g_bodies)
            for (size_t i = 0; i + 1 < body->anims.size(); ++i)
                if (body->anims[i] == a) return body->anims[i + 1];
        return nullptr;
    } else if constexpr (A == 0x4D4410) {  // CAnimManager::BlendAnimation(clump, clip, flags, delta)
        return [](void* clump, void* clip, int flags, float delta) -> void* {
            auto* body = (Body*)clump;
            for (Anim* a : body->anims)
                if (a->clip == clip) {
                    a->delta = (1 - a->amount) * delta;
                    return a;
                }
            Anim* a = Add(body, clip, -1, -1, flags);
            a->delta = delta;
            return a;
        }(args...);
    } else if constexpr (A == 0x4D4610) {  // the same with a group and a number
        return [](void* clump, int group, int id, float delta) -> void* {
            Anim* a = Add((Body*)clump, &g_clips[STANCE], group, id, 2);
            a->delta = delta;
            return a;
        }(args...);
    } else {
        return R();
    }
}
template <uintptr_t A, typename R = void, typename C, typename... Args>
R FakeMethod(C* self, Args... args) {
    if constexpr (A == 0x4CEA80) ((Anim*)self)->time = (float)(args, ...);
    if constexpr (A == 0x4CEBC0 || A == 0x4CEBE0) {  // SetDeleteCallback, SetFinishCallback
        void* given[] = {(void*)args...};
        ((Anim*)self)->callbackType = A == 0x4CEBC0 ? 2 : 1, ((Anim*)self)->callback = given[0], ((Anim*)self)->data = given[1];
    }
    return R();
}
std::vector<Body*> g_bodies;
CPlayerPed* FakePlayer(int) {
    static uint8_t me[0x7C4];
    return (CPlayerPed*)me;
}
uint32_t FakeTimeMs() { return 19126595u; }
}  // namespace game
#define Ref FakeRef
#define Call FakeCall
#define CallMethod FakeMethod
#define FindPlayerPed FakePlayer
#define TimeMs FakeTimeMs
#include "entities/ped/Peds.cpp"
#undef Ref
#undef Call
#undef CallMethod
#undef FindPlayerPed
#undef TimeMs

using namespace coop;
using game::Anim;

namespace {
constexpr uint8_t kMe = 1, kOther = 0, kThird = 2;
constexpr uint16_t kId = 0x1001;
constexpr int kPartial = game::anim::F_PARTIAL;
uint64_t g_now = 100000;
struct Being {
    alignas(8) uint8_t ped[game::kPedPoolElemSize] = {};
    uint8_t mind[0x400] = {};
    game::Body body;
    bool here = true;
};
std::vector<Being*> g_beings;
std::vector<uint16_t> g_commands;
alignas(Session) uint8_t g_session[sizeof(Session)];
alignas(Players) uint8_t g_players[sizeof(Players)];
alignas(Vehicles) uint8_t g_vehicles[sizeof(Vehicles)];
bool g_keepsCar = false;
uint8_t g_car[0xA18];

int AddBeing() {
    auto* b = new Being;
    auto* ped = (game::CPed*)b->ped;
    game::Field<void*>(ped, 0x18) = &b->body;
    game::Field<void*>(ped, 0x47C) = b->mind;
    game::Field<uint8_t>(ped, 0x36) = 3;  // ENTITY_TYPE_PED
    game::Field<int32_t>(ped, 0x4D4) = 54;
    ped->Health() = 100;
    ped->PedType() = 4;
    game::g_bodies.push_back(&b->body);
    g_beings.push_back(b);
    return (int)g_beings.size() - 1;
}

// The other player's walker as a copy here, with its walk.
struct Copy {
    int handle = AddBeing();
    Being& being = *g_beings[handle];
    game::CPed* ped = (game::CPed*)being.ped;
    Peds& peds = Peds::Instance();
    Anim* walk = game::Add(&being.body, &game::g_clips[STANCE], 54, 0, 2);
    explicit Copy(uint8_t type = 4) {
        Net().m_state = Session::State::Online;
        Net().m_myId = kMe, Net().m_hostId = kOther;
        for (uint8_t id : {kOther, kThird}) Net().m_peers[id].id = id;
        peds.m_byId.clear(), peds.m_byPtr.clear();
        g_commands.clear();
        g_keepsCar = false;
        walk->amount = 1;
        NetPed& np = peds.m_byId[kId];
        np.netId = kId, np.owner = kOther, np.ped = ped, np.handle = handle, np.model = 7, np.pedType = type;
        np.hasState = true, np.recvMs = g_now;
        peds.m_byPtr[ped] = kId;
    }
    NetPed& Net_() { return peds.m_byId.at(kId); }
    // its owner's ped plays that clip now, -1: none
    void Owner(int clip, int flags = kPartial, float time = 0.1f) {
        PedSyncState& st = Net_().state;
        st.animBlock = clip < 0 ? 0xFFFF : 0;
        st.animKey = clip < 0 ? 0 : game::g_clips[clip].key;
        st.animFlags = (uint16_t)flags, st.animTime = time;
        peds.ApplyMirror(Net_());
    }
    Anim* Playing(int clip) {
        for (Anim* a : being.body.anims)
            if (a->clip == &game::g_clips[clip] && a->group < 0) return a;
        return nullptr;
    }
    // as a script's or an attractor's task (CTaskSimpleRunNamedAnim, 0x61BB4B to 0x61BBA3)
    Anim* Native(int clip) {
        auto* a = (Anim*)game::FakeCall<0x4D4410, void*>((void*)&being.body, (void*)&game::g_clips[clip], kPartial, 4.0f);
        game::FakeMethod<0x4CEBE0>(a, (void*)0x61AAA0, (void*)being.mind);
        return a;
    }
    void HandOver(uint8_t to = kMe, uint8_t from = kOther) {
        Writer msg(0);
        msg.U16(kId), msg.U8(to);
        Reader r(msg.Data() + 1, msg.Size() - 1);
        peds.HandleOwner(from, r);
    }
    void Gone() {
        Writer msg(0);
        msg.U16(kId);
        Reader r(msg.Data() + 1, msg.Size() - 1);
        peds.HandleRemove(kOther, r);
    }
    bool Ours() { return being.here && !peds.Find(ped); }
    void IntoCar() {
        ped->PedFlags() |= 1u << 8;
        ped->Vehicle() = (game::CVehicle*)g_car;
        g_keepsCar = true;
    }
};
bool Fades(Anim* a) { return a->delta < 0 && (a->flags & game::anim::F_AUTO_REMOVE); }
bool Same(const Anim& a, const Anim& b) { return !std::memcmp(&a, &b, sizeof(a)); }

void WithReplay() {
    Copy c;
    c.Owner(DRINK);
    Anim* drink = c.Playing(DRINK);
    assert(drink && drink->delta > 0);
    drink->amount = 1, drink->delta = 0;
    Anim walk = *c.walk;
    c.HandOver();
    assert(c.Ours());
    assert(Fades(drink));  // 2026-12-26: it went on for 2.6 s in the new owner's game
    assert(c.ped->TimeTillWeNeed() == game::FakeTimeMs() + pedadopt::kAdoptGraceMs);  // not removed off-screen at once
    assert(Same(walk, *c.walk) && c.being.body.anims.size() == 2);
}

void WithoutReplay() {
    for (bool native : {false, true}) {
        Copy c;
        c.Owner(-1);
        Anim* own = native ? c.Native(DRINK) : nullptr;
        std::vector<Anim> before;
        for (Anim* a : c.being.body.anims) before.push_back(*a);
        c.HandOver();
        assert(c.Ours() && c.being.body.anims.size() == before.size() && (!own || !Fades(own)));
        for (size_t i = 0; i < before.size(); ++i) assert(Same(before[i], *c.being.body.anims[i]));
    }
}

// a fight stance with a punch over it: both are the replay's, and a body is never left without an animation
void FullBody() {
    Copy c;
    game::Free(&c.being.body, c.walk);
    c.Owner(STANCE, 2);
    c.Owner(PUNCH);
    Anim *stance = c.Playing(STANCE), *punch = c.Playing(PUNCH);
    assert(stance && punch && c.Net_().animFull);
    c.HandOver();
    assert(c.Ours() && Fades(stance) && Fades(punch));
    Anim* idle = c.being.body.anims.back();
    assert(idle->group == 54 && idle->id == 3 && idle->delta > 0 && HasLastingBodyAnim(c.ped));
}

void Replaced() {
    {  // the game's own task took the same association: its callback, its clip
        Copy c;
        c.Owner(DRINK);
        Anim *mine = c.Playing(DRINK), *native = c.Native(DRINK);
        assert(mine == native);
        Anim before = *native;
        c.HandOver();
        assert(c.Ours() && Same(before, *native));
    }
    {  // it was there before the replay, with a callback or without one
        for (int type : {0, 1}) {
            Copy c;
            Anim* native = c.Native(DRINK);
            if (!type) native->callbackType = 0, native->callback = nullptr;
            c.Owner(DRINK);
            Anim before = *native;
            c.HandOver();
            assert(c.Ours() && Same(before, *native));
        }
    }
    {  // ours is gone, and a new one of that name got its memory
        Copy c;
        c.Owner(DRINK);
        Anim* mine = c.Playing(DRINK);
        game::Free(&c.being.body, mine);
        auto* next = (Anim*)game::FakeCall<0x4D4410, void*>((void*)&c.being.body, (void*)&game::g_clips[DRINK], kPartial, 4.0f);
        assert(next == mine);
        Anim before = *next;
        c.HandOver();
        assert(c.Ours() && Same(before, *next));
    }
    {  // another clip of the game beside the replay
        Copy c;
        c.Owner(DRINK);
        Anim* native = c.Native(PUNCH);
        Anim before = *native;
        c.HandOver();
        assert(c.Ours() && Fades(c.Playing(DRINK)) && Same(before, *native));
    }
    {  // the owner's next clip: the last one fades already, the new one stops
        Copy c;
        c.Owner(DRINK);
        c.Owner(PUNCH);
        assert(Fades(c.Playing(DRINK)) && !Fades(c.Playing(PUNCH)));
        c.HandOver();
        assert(c.Ours() && Fades(c.Playing(DRINK)) && Fades(c.Playing(PUNCH)));
    }
}

void OtherWaysToAdopt() {
    {  // its player left
        Copy c;
        c.Owner(DRINK);
        c.peds.DropMirrorsOf(kOther, true, true);
        assert(c.Ours() && Fades(c.Playing(DRINK)));
    }
    {  // the session is over
        Copy c;
        c.Owner(DRINK);
        Anim* native = c.Native(PUNCH);
        Anim before = *native;
        c.peds.OnSessionEnd();
        assert(c.Ours() && Fades(c.Playing(DRINK)) && Same(before, *native));
    }
    {  // deleted by its owner in a car we keep: no stance for one who sits
        Copy c;
        c.Owner(DRINK);
        c.IntoCar();
        size_t count = c.being.body.anims.size();
        c.Gone();
        assert(c.Ours() && Fades(c.Playing(DRINK)) && c.being.body.anims.size() == count);
    }
    {  // a cop's copy is deleted and a real one made in its place
        Copy c(6);
        c.Owner(DRINK);
        c.HandOver();
        assert(!c.being.here && g_beings.back()->here && g_beings.back()->body.anims.empty());
    }
}

void StillACopy() {
    {  // said by one who does not own it
        Copy c;
        c.Owner(DRINK);
        Anim before = *c.Playing(DRINK);
        c.HandOver(kMe, kThird);
        assert(c.peds.Find(c.ped) && Same(before, *c.Playing(DRINK)));
    }
    {  // to a third player: it goes on as that one's copy, and its clip ends when that game says so
        Copy c;
        c.Owner(DRINK);
        Anim before = *c.Playing(DRINK);
        c.HandOver(kThird);
        assert(Same(before, *c.Playing(DRINK)));
        c.Owner(-1);
        assert(Fades(c.Playing(DRINK)));
    }
}
}  // namespace

// ---------------------------------------------------------------- what Peds.cpp needs of the client and the game
namespace coop {
uint64_t NowMs() { return g_now; }
std::string Format(const char*, ...) { return {}; }
namespace log { void Write(Level, const char*, ...) {} }
namespace mem { bool Hook(uintptr_t, void*, void**, const char*) { return true; } }
Session& Net() { return *reinterpret_cast<Session*>(g_session); }
void NetClient::Send(uint8_t, const Writer&) {}
Players& Players::Instance() { return *reinterpret_cast<Players*>(g_players); }
RemotePlayer* Players::Get(uint8_t) { return nullptr; }
RemotePlayer* Players::FindByPed(game::CPed*) { return nullptr; }
bool Players::SetModel(game::CPlayerPed*, int) { return true; }
Vehicles& Vehicles::Instance() { return *reinterpret_cast<Vehicles*>(g_vehicles); }
NetVehicle* Vehicles::Find(game::CVehicle*) { return nullptr; }
NetVehicle* Vehicles::Find(uint16_t) { return nullptr; }
NetVehicle* Vehicles::EnsureNetworked(game::CVehicle*) { return nullptr; }
bool Vehicles::IsMirror(const NetVehicle&) const { return true; }
bool Vehicles::KeepsWhenDeleted(const NetVehicle&) const { return g_keepsCar; }
bool Vehicles::OccupantKept(game::CVehicle*, uint8_t, bool keep) { return keep; }
void Vehicles::ForgetOwnedBy(uint8_t) {}
void Vehicles::Reannounce() {}
namespace core {
void RegisterModule(Module*) {}
bool IsPlayerReady() { return true; }
void PeerResynced(uint8_t) {}
}  // namespace core
bool HostReplicating() { return false; }
bool HostMissionRecent(uint64_t) { return false; }
bool StoryMission(void*) { return false; }
bool CourierThread(void*) { return false; }
void* CurrentScript() { return nullptr; }
void* RunningMission() { return nullptr; }
bool WeInherit(uint8_t) { return true; }
bool FarFromUs(const game::CVector&, int8_t, float) { return false; }
float RemoteViewDistance(const game::CVector&, int8_t) { return 0; }
bool IsSyncableVehicle(game::CVehicle*) { return true; }
int PassengerSeatOf(game::CVehicle*, game::CPed*) { return -2; }
int SeatOrAny(game::CVehicle*, int) { return -1; }
int SeatOfTargetDoor(int) { return -1; }
}  // namespace coop

namespace game {
CPoolHeader* PedPool() { return nullptr; }
CPed* GetPed(int handle) { return handle >= 0 && handle < (int)g_beings.size() && g_beings[handle]->here ? (CPed*)g_beings[handle]->ped : nullptr; }
int GetPedRef(CPed* ped) {
    for (size_t i = 0; i < g_beings.size(); ++i)
        if ((CPed*)g_beings[i]->ped == ped) return (int)i;
    return -1;
}
bool IsPedValid(CPed* ped) { return GetPed(GetPedRef(ped)) == ped; }
CVehicle* GetVehicle(int) { return nullptr; }
int GetVehicleRef(CVehicle*) { return -1; }
bool IsVehicleValid(CVehicle*) { return false; }
bool HasRoom(CPoolHeader*, int, const char*) { return true; }
bool IsPedModel(int) { return true; }
bool IsModelLoaded(int) { return true; }
int ModelLoadState(int) { return 1; }
void RequestModel(int, int) {}
void RequestCopyModel(int, bool) {}
void MarkModelNotNeeded(int) {}
bool WeaponInTable(int) { return true; }
void SetEntityPosition(CEntity*, const CVector&) {}
int8_t TrueArea(CEntity*) { return 0; }
int8_t PlayerArea(CEntity*) { return 0; }
int IfpBase() { return 25575; }
uintptr_t AnimBlocksTable() { return (uintptr_t)g_blocks; }
uintptr_t AnimationsTable() { return (uintptr_t)g_clips; }

namespace script {
bool Running() { return false; }
Cmd::Cmd(uint16_t opcode) { std::memcpy(m_code, &opcode, 2); }
Cmd& Cmd::I(int32_t v) {
    if (!m_size) std::memcpy(m_code + 4, &v, 4), m_size = 1;
    return *this;
}
Cmd& Cmd::F(float) { return *this; }
Cmd& Cmd::Out(int32_t* out) {
    m_outs[0].ptr = out;
    return *this;
}
bool Cmd::Run() {
    uint16_t opcode;
    int32_t first;
    std::memcpy(&opcode, m_code, 2);
    std::memcpy(&first, m_code + 4, 4);
    g_commands.push_back(opcode);
    if (opcode == 0x009A) {  // CREATE_CHAR, its first argument the type
        int made = AddBeing();
        ((CPed*)g_beings[made]->ped)->PedType() = first;
        *(int32_t*)m_outs[0].ptr = made;
    }
    if (opcode == 0x009B) g_beings[first]->here = false;
    return true;
}
}  // namespace script
}  // namespace game

// The grace period of an adopted ped, without a game.
void GraceCases(NativeCases& run) {
    using namespace coop::pedadopt;
    if (run("unfixed-stale-grace-removes-offscreen")) {
        // Reproduces T11 Run 2 (5891 at 34.62 m, off-screen, spawned 14.2 s before Adopt -> deleted 1 ms later).
        const uint32_t nowMs = 19126595u;
        const uint32_t staleZero = 0u;
        const uint32_t staleExpired = nowMs - 14223u;
        assert(ManagePedWouldRemoveOffscreen(34.62f, 1.0f, false, staleZero, nowMs));
        assert(ManagePedWouldRemoveOffscreen(34.62f, 1.0f, false, staleExpired, nowMs));
    }

    if (run("adopt-refreshes-stale-and-zero-grace")) {
        const uint32_t nowMs = 19126595u;
        const uint32_t fromZero = RefreshAdoptGraceMs(0u, nowMs);
        assert(fromZero == nowMs + kAdoptGraceMs);
        // Survives frame 1 and the 6000 ms aftermath dwell at 34.62 m off-screen.
        assert(!ManagePedWouldRemoveOffscreen(34.62f, 1.0f, false, fromZero, nowMs + 1u));
        assert(!ManagePedWouldRemoveOffscreen(34.62f, 1.0f, false, fromZero, nowMs + 6000u));
        assert(!ManagePedWouldRemoveOffscreen(34.62f, 1.0f, false, fromZero, nowMs + kAdoptGraceMs));
        // Normal street-ped cleanup still happens once the grace window elapses off-screen.
        assert(ManagePedWouldRemoveOffscreen(34.62f, 1.0f, false, fromZero, nowMs + kAdoptGraceMs + 1u));

        // Short remaining grace (< kAdoptGraceMs) is also extended to full street-ped grace.
        const uint32_t shortGrace = RefreshAdoptGraceMs(nowMs + 500u, nowMs);
        assert(shortGrace == nowMs + kAdoptGraceMs);
    }

    if (run("adopt-preserves-longer-grace")) {
        const uint32_t nowMs = 19126595u;
        const uint32_t longer = nowMs + 60000u;
        assert(RefreshAdoptGraceMs(longer, nowMs) == longer);
    }

    if (run("adopt-onscreen-and-near-behavior")) {
        const uint32_t nowMs = 19126595u;
        // On-screen or within 25 m * mult is never removed by the medium-range off-screen branch.
        assert(!ManagePedWouldRemoveOffscreen(34.62f, 1.0f, true, 0u, nowMs));
        assert(!ManagePedWouldRemoveOffscreen(25.0f, 1.0f, false, 0u, nowMs));
        assert(!ManagePedWouldRemoveOffscreen(34.62f, 1.5f, false, 0u, nowMs));
        assert(ManagePedWouldRemoveOffscreen(37.6f, 1.5f, false, 0u, nowMs));
    }

    if (run("adopt-auto-recruit-null-guards")) {
        constexpr uint8_t kGang2 = 8;
        assert(!CanAutoRecruitOnAdopt(true, kGang2, kGang2, false, false, false));
        assert(!CanAutoRecruitOnAdopt(true, kGang2, kGang2, true, false, false));
        assert(!CanAutoRecruitOnAdopt(true, kGang2, kGang2, true, true, true));
        assert(!CanAutoRecruitOnAdopt(false, kGang2, kGang2, true, true, false));
        assert(!CanAutoRecruitOnAdopt(true, 4, kGang2, true, true, false));
        assert(CanAutoRecruitOnAdopt(true, kGang2, kGang2, true, true, false));
    }
}

int main(int argc, char** argv) {
    new (g_session) Session;
    NativeCases run(argc, argv);
    if (run("handover-with-replay")) WithReplay();
    if (run("handover-without-replay")) WithoutReplay();
    if (run("full-body")) FullBody();
    if (run("replaced")) Replaced();
    if (run("other-ways-to-adopt")) OtherWaysToAdopt();
    if (run("still-a-copy")) StillACopy();
    GraceCases(run);
    return run.Result();
}
