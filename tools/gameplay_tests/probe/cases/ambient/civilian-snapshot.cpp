#include "../../Scenario.h"

namespace coop::test {
struct CivilianSnapshot final : Scenario {
    int handle = -1;
    ambient::Ped ped{};

    void Plan() override {
        fixture.Teleport({2490, -1666, 13.5f});
        Setup("spawn", "ground and civilian model loaded", 8000, [this] {
            game::CVector ground{2496, -1660, 12.5f};
            if (!fixture.Stream({7}) || !fixture.Ground(ground)) return false;
            handle = fixture.Civilian(7, ground);
            return Expect(handle >= 0, "civilian spawn failed");
        });
        Wait("snapshot", "released civilian is eligible and locally owned", 2000, [this] {
            if (!ambientBridge.resolve(handle, &ped)) return false;
            return Expect(ped.id.handle == handle && !ped.id.player && ped.id.owner == frame.local,
                          "wrong ambient identity") && ped.alive && ped.eligible && ped.onFoot;
        });
    }

    void Details(std::ostream& out) const override {
        out << ",\"handle\":" << handle << ",\"owner\":" << int(ped.id.owner)
            << ",\"eligible\":" << int(ped.eligible) << ",\"on_foot\":" << int(ped.onFoot);
    }
};
static Registration<CivilianSnapshot> civilianSnapshot(__FILE__);
}  // namespace coop::test
