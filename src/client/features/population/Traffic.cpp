// More traffic and more of the rare cars (see Traffic.h)
#include "features/population/Traffic.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "common/lib/log/Log.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"

namespace coop::traffic {

namespace {
using namespace game;

constexpr uintptr_t kMaxCarsInUse = 0x8A5B24;  // CCarCtrl::MaxNumberOfCarsInUse (CIniFile::LoadIniFile sets 12)
constexpr uintptr_t kMissionCars = 0x96909C;   // CCarCtrl::NumMissionCars
constexpr uintptr_t kZoneCars = 0xC0BC30;      // CPopCycle::m_NumOther_Cars, _Cops_, _Gangs_, _Dealers_Cars (floats)
constexpr uintptr_t kModelInfos = 0xA9B0C8;    // CModelInfo::ms_modelInfoPtrs
constexpr int kGameMaxCars = 12, kFirstVehicle = 400, kLastVehicle = 611, kCommon = 10;

float Density() { return std::clamp(Cfg().trafficDensity, 0.25f, 4.0f); }

int16_t g_frq[kLastVehicle - kFirstVehicle + 1];  // vehicles.ide's frq, as read (-1: not read yet)
bool g_frqRead = false;
float g_rareApplied = 1.0f;
}  // namespace

void Generate(void (*generate)()) {
    float k = Density();
    Ref<uint32_t>(kMaxCarsInUse) = (uint32_t)std::lround(kGameMaxCars * k);
    float zone[4];
    std::memcpy(zone, &Ref<float>(kZoneCars), sizeof zone);
    for (int i = 0; i < 4; ++i) Ref<float>(kZoneCars + i * 4) = zone[i] * k;
    int32_t& mission = Ref<int32_t>(kMissionCars);
    int copies = std::clamp(Vehicles::Instance().MissionCopies(), 0, std::max(0, mission));
    mission -= copies;
    generate();
    mission += copies;  // what the call changed stays
    std::memcpy(&Ref<float>(kZoneCars), zone, sizeof zone);
}

void ApplyRareCars() {
    float boost = std::clamp(Cfg().rareCars, 1.0f, 5.0f);
    if (g_frqRead && boost == g_rareApplied) return;
    int changed = 0;
    for (int id = kFirstVehicle; id <= kLastVehicle; ++id) {
        auto* mi = Ref<uint8_t*>(kModelInfos + (uintptr_t)id * 4);
        int16_t& frq = g_frq[id - kFirstVehicle];
        if (!g_frqRead) frq = mi ? Field<int16_t>(mi, 0x52) : (int16_t)-1;  // CVehicleModelInfo::m_nFrq
        if (!mi || frq <= 0) continue;
        int16_t now = frq >= kCommon ? frq : (int16_t)std::min<long>(kCommon, std::lround(frq * boost));
        if (now != frq) ++changed;
        Field<int16_t>(mi, 0x52) = now;
    }
    g_frqRead = true;
    g_rareApplied = boost;
    LOGI("Traffic: %.2f x the cars, %d rarer models %.2f x as often", Density(), changed, boost);
}

namespace {
class Traffic : public Module {
public:
    const char* Name() const override { return "Traffic"; }
    // the game reads vehicles.ide before a game starts, and puts 12 back at its start
    void OnGameStarted() override {
        ApplyRareCars();
        Ref<uint32_t>(kMaxCarsInUse) = (uint32_t)std::lround(kGameMaxCars * Density());
    }
};
Traffic g_traffic;
struct Reg {
    Reg() { core::RegisterModule(&g_traffic); }
} g_reg;
}  // namespace

}  // namespace coop::traffic
