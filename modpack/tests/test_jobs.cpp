// A joint burglary's noise meter, from the sound events of a frame to the residents waking: the real Jobs.cpp over a fake
// world. GET_SOUND_LEVEL_AT_COORDS goes through Jobs' hook as the game's command does (its call at 0x47123F), and the
// hook's original is the game's sum of every event (CEventGlobalGroup::GetSoundLevel).
#include <cassert>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "NativeCases.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "features/story/missions/Missions.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"

namespace {
// One sound event of the world's global group (CEventSoundQuiet: its source, its local level).
struct Event {
    game::CEntity* by;
    float local;
    game::CVector at;
};
struct Group {  // CEventGroup as the game lays it out
    void* vtable = nullptr;
    void* ped = nullptr;
    int32_t count = 0;
    Event* events[16] = {};
};
static_assert(offsetof(Group, count) == 0x08 && offsetof(Group, events) == 0x0C);
Group g_group;

float Increment(float level, float add) {  // CEvent::CalcSoundLevelIncrement (0x4AC050)
    if (add == 0.0f) return 0.0f;
    if (level == 0.0f) return add;
    float a = std::pow(10.0f, level * 0.1f), b = std::pow(10.0f, add * 0.1f);
    return std::log10((a + b) / a) * 10.0f;
}
float LevelAt(const Event& e, const game::CVector& at) {  // CEvent::GetSoundLevel: fainter with distance
    game::CVector d = at - e.at;
    float dist = std::max(std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z), 1.0f);
    return e.local - 20.0f * std::log10(dist) - dist / 100.0f;
}
}  // namespace

// Jobs.cpp reads the game at fixed addresses: here they are a map, all zero, and its functions do nothing but these.
namespace game {
template <typename T>
T& FakeRef(uintptr_t at) {
    static std::map<uintptr_t, uint64_t> memory;
    return *reinterpret_cast<T*>(&memory[at]);
}
template <uintptr_t A, typename R = void, typename... Args>
R FakeCall(Args... args) {
    if constexpr (A == 0x4AC050) return Increment(args...);
    else return R();
}
template <uintptr_t A, typename R = void, typename C, typename... Args>
R FakeMethod(C* self, Args... args) {
    if constexpr (A == 0x4B2850) {
        auto pick = [](CEntity*, CVector* at) { return *at; };
        return LevelAt(*reinterpret_cast<Event*>(self), pick(args...));
    } else {
        return R();
    }
}
template <int Index, typename R = void, typename C, typename... Args>
R FakeVirtual(C* self, Args...) {
    static_assert(Index == 10, "only CEvent::GetSourceEntity");
    return reinterpret_cast<Event*>(self)->by;
}
CPlayerPed* FakePlayer(int);
}  // namespace game
#define Ref FakeRef
#define Call FakeCall
#define CallMethod FakeMethod
#define CallVirtual FakeVirtual
#define FindPlayerPed FakePlayer
#include "features/story/jobs/Jobs.cpp"
#undef Ref
#undef Call
#undef CallMethod
#undef CallVirtual
#undef FindPlayerPed

using namespace coop;

namespace {

// Peds as the game lays them out: their place (the CPlaceable's, no matrix), their type, their area.
constexpr int kPeds = 5;  // ours, then the other players' copies
alignas(8) uint8_t g_peds[kPeds][game::kPedPoolElemSize];
game::CPed* Ped(int i) { return (game::CPed*)g_peds[i]; }
bool g_copy[kPeds] = {};
uint64_t g_now = 100000;
bool g_running = false;  // our own BURGJB runs (the owner)
uint8_t g_mission[0x100];

void Reset() {
    std::memset(g_peds, 0, sizeof g_peds);
    for (int i = 0; i < kPeds; ++i) {
        game::Field<uint8_t>(Ped(i), 0x36) = game::ENTITY_TYPE_PED;
        Ped(i)->AreaCode() = 15;  // all in one burglary house
        Ped(i)->SetPositionRaw({328.0f + i, 1480.0f, 1084.0f});
        g_copy[i] = i > 0;
    }
    g_group = {};
    g_running = false;
    std::memcpy(g_mission + 0x08, "burgjb\0\0", 8);
    jobs::Update("", "");  // no burglary: the houses shut, the meter gone
}

void Fill(std::vector<Event>& events) {
    g_group.count = (int32_t)std::min<size_t>(events.size(), 16);
    for (int i = 0; i < g_group.count; ++i) g_group.events[i] = &events[i];
}

// A frame: these events in the global group, then the job's update. True: the residents woke for us.
bool Frame(std::vector<Event> events, const char* joined = "burgjb", const char* owned = "") {
    g_now += 20;
    Fill(events);
    bool woke = false;
    for (const jobs::Tell& t : jobs::Update(joined, owned)) woke = woke || t.alarm;
    g_group.count = 0;
    return woke;
}
Event Step(int ped, float local) { return {(game::CEntity*)Ped(ped), local, Ped(ped)->GetPosition()}; }
int32_t Meter() { return game::FakeRef<int32_t>(game::addr::ScriptSpace + jobs::kNoiseMeter); }
float Sum(game::CEntity* entity = nullptr) {  // the command's answer at our player
    game::CVector at = Ped(0)->GetPosition();
    return jobs::HookScriptSoundLevel(&g_group, nullptr, entity, &at);
}

// The control: our own player sprinting in the balaclava (65, a step every 6 frames) wakes the house.
void OurNoiseWakes() {
    Reset();
    bool woke = false;
    for (int f = 0; f < 250 && !woke; ++f) woke = Frame(f % 6 ? std::vector<Event>{} : std::vector<Event>{Step(0, 65.0f)});
    assert(woke);
}

// Three copies sprinting by us while we stand still: their games measure them, ours stays quiet (13.12: the residents
// woke 5 s after the way in, and nobody could unload at the lockup with the police on).
void CopiesQuiet() {
    Reset();
    int most = 0;
    for (int f = 0; f < 1000; ++f) {
        std::vector<Event> steps;
        for (int i = 1; i < kPeds; ++i)
            if ((f + i) % 6 == 0) steps.push_back(Step(i, 65.0f));
        assert(!Frame(steps));
        most = std::max(most, Meter());
    }
    assert(most == 0);
}

// What the command adds up while a burglary is joint: every source but the copies, as the game does.
void SumLeavesCopiesOut() {
    Reset();
    Frame({});  // joined: the houses open
    std::vector<Event> events = {Step(0, 40.0f), Step(1, 65.0f), {nullptr, 50.0f, Ped(0)->GetPosition()}, Step(2, 55.0f)};
    Fill(events);
    float own = LevelAt(events[0], Ped(0)->GetPosition());
    float expected = own + Increment(own, LevelAt(events[2], Ped(0)->GetPosition()));
    assert(std::fabs(Sum() - expected) < 1e-3f);
    // no burglary: the game's own sum, the copies' too
    jobs::Update("", "");
    float all = 0.0f;
    for (const Event& e : events) all += Increment(all, LevelAt(e, Ped(0)->GetPosition()));
    assert(std::fabs(Sum() - all) < 1e-3f);
    // a command that asks for one source's sounds is the game's
    Frame({});
    Fill(events);
    assert(std::fabs(Sum((game::CEntity*)Ped(1)) - LevelAt(events[1], Ped(0)->GetPosition())) < 1e-3f);
    g_group.count = 0;
}

// The owner's BURGJB keeps its own meter (41@): the command it asks is ours too while its burglary runs.
void OwnerLeavesCopiesOut() {
    Reset();
    g_running = true;
    std::vector<Event> events = {Step(1, 65.0f), Step(2, 65.0f)};
    Fill(events);
    assert(Sum() == 0.0f);
    g_running = false;
    assert(Sum() > 60.0f);
    g_group.count = 0;
}

}  // namespace

// ---------------------------------------------------------------- what Jobs.cpp needs of the client and the game
namespace game {
CPlayerPed* FakePlayer(int) { return (CPlayerPed*)Ped(0); }
CPed* GetPed(int) { return nullptr; }
int GetPedRef(CPed* ped) { return ped ? 1 : -1; }
CVehicle* GetVehicle(int) { return nullptr; }
int GetVehicleRef(CVehicle*) { return -1; }
CObject* GetObject(int) { return nullptr; }
int GetObjectRef(CObject*) { return -1; }
bool IsObjectValid(CObject*) { return false; }
bool IsPedValid(CPed*) { return false; }
CPoolHeader* VehiclePool() { return nullptr; }
int8_t PlayerArea(CEntity*) { return 0; }
bool LoadModelNow(int) { return true; }
void GiveGun(int, int, int) {}

namespace script {
Cmd::Cmd(uint16_t opcode) { std::memcpy(m_code, &opcode, 2); }
Cmd& Cmd::I(int32_t v) {
    if (m_size < 16) std::memcpy(m_code + 4 + 4 * m_size++, &v, 4);
    return *this;
}
Cmd& Cmd::F(float v) {
    if (m_size < 16) std::memcpy(m_code + 4 + 4 * m_size++, &v, 4);
    return *this;
}
Cmd& Cmd::S(const char*) { return *this; }
Cmd& Cmd::S8(const char*) { return *this; }
Cmd& Cmd::Out(int32_t* out) {
    if (m_numOuts < 16) m_outs[m_numOuts++].ptr = out;
    return *this;
}
Cmd& Cmd::Out(float* out) {
    if (m_numOuts < 16) m_outs[m_numOuts++].ptr = out;
    return *this;
}
bool Cmd::Run() {
    uint16_t opcode;
    std::memcpy(&opcode, m_code, 2);
    auto arg = [this](int i) {
        int32_t v;
        std::memcpy(&v, m_code + 4 + 4 * i, 4);
        return v;
    };
    auto farg = [this](int i) {
        float v;
        std::memcpy(&v, m_code + 4 + 4 * i, 4);
        return v;
    };
    if (opcode == 0x0926) *(int32_t*)m_outs[0].ptr = 1;  // GET_NUMBER_OF_INSTANCES_OF_STREAMED_SCRIPT: a resident's brain
    if (opcode == 0x0855) {                              // GET_SOUND_LEVEL_AT_COORDS, through its call at 0x47123F
        CVector at{farg(1), farg(2), farg(3)};
        CEntity* by = arg(0) == -1 ? nullptr : (CEntity*)Ped(0);
        *(float*)m_outs[0].ptr = coop::jobs::HookScriptSoundLevel(&g_group, nullptr, by, &at);
    }
    if (opcode == 0x010F) return false;  // IS_WANTED_LEVEL_GREATER
    return true;                         // IS_PROCEDURAL_INTERIOR_ACTIVE and the rest
}
int32_t* OutVar(const uint8_t*) { return nullptr; }
const uint8_t* NextArg(const uint8_t* p) { return p; }
bool ArgValue(const uint8_t*, int32_t&) { return false; }
}  // namespace script
}  // namespace game

namespace coop {
namespace i18n { const char* Tr(const char*, const char* en) { return en; } }
uint64_t NowMs() { return g_now; }
namespace log { void Write(Level, const char*, ...) {} }
namespace mem {
bool RedirectCall(uintptr_t, const void*, void** previous) {
    // the game's own sum: every event, whoever made it (CEventGlobalGroup::GetSoundLevel 0x4AB900)
    *previous = (void*)+[](void* group, void*, game::CEntity* entity, game::CVector* at) __fastcall {
        float level = 0.0f;
        auto* g = (Group*)group;
        for (int i = 0; i < g->count; ++i)
            if (!entity || g->events[i]->by == entity) level += Increment(level, LevelAt(*g->events[i], *at));
        return level;
    };
    return true;
}
}  // namespace mem
Players& Players::Instance() {
    alignas(Players) static uint8_t players[sizeof(Players)];
    return *reinterpret_cast<Players*>(players);
}
RemotePlayer* Players::FindByPed(game::CPed* ped) {  // a copy: any record will do, it is only tested for null
    for (int i = 0; i < kPeds; ++i)
        if (ped == Ped(i) && g_copy[i]) return reinterpret_cast<RemotePlayer*>(g_peds[i]);
    return nullptr;
}
RemotePlayer* Players::Get(uint8_t) { return nullptr; }
void* RunningMission() { return g_running ? g_mission : nullptr; }
bool SideLeading() { return false; }
uint8_t SideLeader() { return 0xFF; }
std::vector<uint8_t> SideHelpers() { return {}; }
void ShowOwnCounter(uint32_t, const char*, bool) {}
}  // namespace coop

int main(int argc, char** argv) {
    NativeCases run(argc, argv);
    coop::jobs::InstallHooks();
    if (run("our-noise-wakes")) OurNoiseWakes();
    if (run("copies-quiet")) CopiesQuiet();
    if (run("sum-leaves-copies-out")) SumLeavesCopiesOut();
    if (run("owner-leaves-copies-out")) OwnerLeavesCopiesOut();
    return run.Result();
}
