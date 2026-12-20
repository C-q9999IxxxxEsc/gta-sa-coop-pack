#include "../../VehicleCalibration.h"

namespace coop::test::calibration {
namespace {
constexpr Trial trials[] = {
    {"coast", 1, 5400, 2200, 0, 0},
    {"partial", .45f, 5500, 2000, 0, .35f},
    {"brake-low", 1, 2100, 2200, 0, 1},
    {"brake-high", 1, 4400, 2600, 0, 1},
    {"left-low", 1, 1700, 1800, .15f, 0},
    {"left-high", 1, 3300, 1300, .15f, 0},
    {"right-ramp", 1, 3000, 1700, -.5f, 0, Sweep::Ramp},
    {"turn-brake", 1, 3500, 1500, -.12f, .5f},
};
Registration<VehicleCalibration<trials>> baseline(__FILE__);
}
}
