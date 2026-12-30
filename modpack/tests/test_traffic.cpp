// More traffic and rarer cars more often: the real Traffic.cpp over the game's data at its addresses, a flat block here.
#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>

#include "NativeCases.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"

namespace game {
constexpr uintptr_t kFakeFrom = 0x800000, kFakeTo = 0xD00000;  // the game's data: CCarCtrl, CPopCycle, CModelInfo
alignas(8) uint8_t g_memory[kFakeTo - kFakeFrom];
template <typename T>
T& FakeRef(uintptr_t at) {
    assert(at >= kFakeFrom && at + sizeof(T) <= kFakeTo);
    return *reinterpret_cast<T*>(g_memory + (at - kFakeFrom));
}
}  // namespace game
#define Ref FakeRef
#include "features/population/Traffic.cpp"
#undef Ref

using namespace coop;

namespace {
int g_copies = 0;
uint8_t g_models[6][0x60];
const int16_t kFrq[6] = {10, 4, 5, 7, 0, 1};  // a common car, Turismo, Infernus, Sultan, Emperor (never), Caddy

template <typename T>
T& At(uintptr_t at) { return game::FakeRef<T>(at); }
float Zone(int i) { return At<float>(0xC0BC30 + i * 4); }
int16_t Frq(int i) { return game::Field<int16_t>(g_models[i], 0x52); }

void World(float density, int mission, int copies) {
    std::memset(game::g_memory, 0, sizeof game::g_memory);
    Cfg().trafficDensity = density;
    At<uint32_t>(0x8A5B24) = 12;
    At<float>(0xC0BC30) = 9.0f, At<float>(0xC0BC34) = 0.5f;  // a zone of 9.5 cars at this hour
    At<int32_t>(0x96909C) = mission;
    g_copies = copies;
}

std::function<void()> g_generate;
void Generate() { g_generate(); }

// While the game makes its cars: twice its limits, and the copies of the others' cars are not its mission cars. After:
// the zone's share as it was, the mission cars with what the call changed.
void LimitsForTheCall() {
    World(2.0f, 3, 2);
    bool called = false;
    g_generate = [&] {
        called = true;
        assert(At<uint32_t>(0x8A5B24) == 24);
        assert(Zone(0) == 18.0f && Zone(1) == 1.0f && Zone(2) == 0.0f);
        assert(At<int32_t>(0x96909C) == 1);
        At<int32_t>(0x96909C) += 1;  // a script's car was made meanwhile
    };
    traffic::Generate(&Generate);
    assert(called);
    assert(Zone(0) == 9.0f && Zone(1) == 0.5f);
    assert(At<int32_t>(0x96909C) == 4);
    assert(At<uint32_t>(0x8A5B24) == 24);  // the game's other readers go by it too
}

// more copies than the count says (a copy made a mission car by a script that let it go): never below 0
void CopiesClamped() {
    World(1.0f, 1, 3);
    g_generate = [] {
        assert(At<int32_t>(0x96909C) == 0);
        assert(At<uint32_t>(0x8A5B24) == 12 && Zone(0) == 9.0f);  // 1: the game's own limits
    };
    traffic::Generate(&Generate);
    assert(At<int32_t>(0x96909C) == 1);
}

// The rare models weigh more, up to the common ones' 10; never stays never. Again with the same setting: no change.
// Back to 1: vehicles.ide's own.
void RareCars() {
    std::memset(game::g_memory, 0, sizeof game::g_memory);
    for (int i = 0; i < 6; ++i) {
        game::Field<int16_t>(g_models[i], 0x52) = kFrq[i];
        At<uint8_t*>(0xA9B0C8 + (uintptr_t)(411 + i) * 4) = g_models[i];  // model 400 and others: no model info
    }
    Cfg().rareCars = 2.0f;
    traffic::ApplyRareCars();
    const int16_t doubled[6] = {10, 8, 10, 10, 0, 2};
    for (int i = 0; i < 6; ++i) assert(Frq(i) == doubled[i]);
    traffic::ApplyRareCars();
    for (int i = 0; i < 6; ++i) assert(Frq(i) == doubled[i]);
    Cfg().rareCars = 1.5f;
    traffic::ApplyRareCars();
    const int16_t more[6] = {10, 6, 8, 10, 0, 2};  // from vehicles.ide's, not from the doubled ones
    for (int i = 0; i < 6; ++i) assert(Frq(i) == more[i]);
    Cfg().rareCars = 1.0f;
    traffic::ApplyRareCars();
    for (int i = 0; i < 6; ++i) assert(Frq(i) == kFrq[i]);
}
}  // namespace

// ---------------------------------------------------------------- what Traffic.cpp needs of the client
namespace coop {
ClientConfig& Cfg() {
    static ClientConfig c;
    return c;
}
namespace log { void Write(Level, const char*, ...) {} }
namespace core { void RegisterModule(Module*) {} }
Vehicles& Vehicles::Instance() {
    alignas(Vehicles) static uint8_t vehicles[sizeof(Vehicles)];
    return *reinterpret_cast<Vehicles*>(vehicles);
}
int Vehicles::MissionCopies() { return g_copies; }
}  // namespace coop

int main(int argc, char** argv) {
    NativeCases run(argc, argv);
    if (run("limits-for-the-call")) LimitsForTheCall();
    if (run("copies-clamped")) CopiesClamped();
    if (run("rare-cars")) RareCars();
    return run.Result();
}
