#include "../../TrafficRide.h"

namespace coop::test {

struct OvertakeStoppedCar final : TrafficRide {
    game::CVector blockerPos{};
    float maxLateralOffset = 0;
    bool overtookCleanly = false;

    void Plan() override {
        StartRide(false);
        Setup("spawn-stopped-car", "spawn a stationary car directly ahead", 2000, [this] {
            auto* v = game::GetVehicle(carHandle);
            if (!v || !v->Matrix()) return false;
            blockerPos = v->GetPosition() + v->Matrix()->forward * 25.f;
            if (!Expect(SpawnBlocker(blockerPos) >= 0, "blocker car spawn failed")) return false;
            Record("stopped car spawned ahead");
            return true;
        });
        Wait("overtake-cleanly", "pass without reversing or GPS flicker", 14000, [this] {
            auto* v = game::GetVehicle(carHandle);
            if (!CheckPass(v)) return false;
            auto p = v->GetPosition();
            if (std::fabs(p.x - blockerPos.x) < 10.f)
                maxLateralOffset = std::max(maxLateralOffset, std::fabs(p.y - blockerPos.y));
            if (p.x >= blockerPos.x - 15.f) return false;
            overtookCleanly = true;
            Record("overtook stopped car cleanly");
            return true;
        });
    }

    void Metrics(std::ostream& out) const override {
        TrafficRide::Metrics(out);
        out << ",\"overtook_cleanly\":" << int(overtookCleanly) << ",\"max_lateral_offset\":" << maxLateralOffset;
    }
};

static Registration<OvertakeStoppedCar> overtakeStoppedCar(__FILE__);
}  // namespace coop::test
