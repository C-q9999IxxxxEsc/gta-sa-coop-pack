#include "../../PoliceResponse.h"

namespace coop::test {
struct CarResponse final : PoliceResponse {
    void Plan() override {
        if (Paired()) return PlanPair(596);
        ArrangeDriver(596);
        Wait("selection", "one assignment to patrol car driver targeting suspect", 1200, [this] { return Assigned(); });
        Wait("exit", "driver leaves car under the matching response", 8000, [this] {
            return Exited() && EndIncident();
        });
        Wait("release", "response retired and script record cleared", 3000, [this] { return Released(); });
        Wait("patrol", "walk 1.5m under uninterrupted ambient wander", 15000, [this] {
            return Walking(1.5f, 800);
        });
    }
};
static Registration<CarResponse> carResponse(__FILE__);
}  // namespace coop::test
