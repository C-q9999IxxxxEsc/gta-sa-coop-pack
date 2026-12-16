#include "../../PoliceResponse.h"

namespace coop::test {
struct BikeResponse final : PoliceResponse {
    void Plan() override {
        if (Paired()) return PlanPair(523);
        ArrangeDriver(523);
        Wait("selection", "one assignment to bike rider targeting suspect", 1200, [this] { return Assigned(); });
        Wait("dismount", "matching 1000 with 704 then on foot above 912", 8000, [this] {
            return Exited() && EndIncident();
        });
        Wait("release", "response retired and script record cleared", 3000, [this] { return Released(); });
        Wait("patrol", "walk 1.5m under uninterrupted ambient wander", 15000, [this] {
            return Walking(1.5f, 800);
        });
    }
};
static Registration<BikeResponse> bikeResponse(__FILE__);
}  // namespace coop::test
