#include "../../VehicleCalibration.h"

namespace coop::test::calibration {
namespace {
constexpr Trial trials[] = {
    // Same approach speed; isolate brake duration, release torque and grip.
    {"pulse-coast", 1, 4400, 2000, 0, 1, Sweep::Pulse, 1},
    {"pulse-gas", 1, 4400, 2000, 0, 1, Sweep::Pulse, 1, 1},
    {"pulse-held", 1, 4400, 1600, 0, 1, Sweep::Pulse, 3, 1},
    {"pulse-turn", 1, 4400, 1600, .08f, 1, Sweep::Pulse, 3, 1},
    // Vary frequency at fixed amplitude, then amplitude at fixed frequency.
    {"steer-fast", 1, 2000, 3200, .11f, 0, Sweep::Alternate, 4, .24f},
    {"steer-slow", 1, 2000, 3200, .11f, 0, Sweep::Alternate, 10, .24f},
    {"steer-grip", 1, 2000, 3200, .30f, 0, Sweep::Alternate, 10, .24f},
    // Start from rest, brake through to rest, then launch forwards.
    {"reverse-partial", -.6f, 3000, 3200, 0, 1, Sweep::BrakeLaunch, 1000, 1},
    {"reverse-full", -1, 3000, 3200, 0, 1, Sweep::BrakeLaunch, 1000, 1},
    {"shift-cycle", 1, 5200, 4800, 0, .35f, Sweep::BrakeLaunch, 1600, 1},
};
Registration<VehicleCalibration<trials>> response(__FILE__);
}
}
