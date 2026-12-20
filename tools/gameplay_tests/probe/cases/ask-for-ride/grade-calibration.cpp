#include "../../VehicleCalibration.h"

namespace coop::test::calibration {
namespace {
// Opposite directions on the same straight rise at the start of Downtown.
constexpr Start bottom{{2344.625f, -1643.5f, 14.3f}, 0};
constexpr Start top{{2344.625f, -1582.f, 23.6f}, 180};
constexpr Trial trials[] = {
    {"uphill-full", 1, 4400, 500, 0, 0, Sweep::Step, 0, 0, bottom},
    {"downhill-full", 1, 3100, 500, 0, 0, Sweep::Step, 0, 0, top},
    {"uphill-partial", .65f, 5600, 500, 0, 0, Sweep::Step, 0, 0, bottom},
    {"downhill-partial", .65f, 3500, 500, 0, 0, Sweep::Step, 0, 0, top},
};
Registration<VehicleCalibration<trials>> grade(__FILE__);
}
}
