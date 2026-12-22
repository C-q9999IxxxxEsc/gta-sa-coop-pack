#pragma once
// GTA narrows a player-driven car's steering at speed (CAutomobile::ProcessControl, 1.0 US 0x6B2928-0x6B2A34):
//   m_fSteerAngle *= min(1, asin(min(1, 16 * adhesion * traction / forwardSpeed^2)) / steeringLock)
// with no reduction under the handbrake or when the car already slides away from the turn,
// nor while both left wheels are in the air. NPC drivers are exempt.
// An AI driving from the player's seat asks for a wheel angle, so its command must reach the wheels unchanged.
// The input hook names the car in CoopFullSteerCar; the stub replaces only that car's next factor with 1.
#include <cstdint>

extern "C" {
__attribute__((used)) inline void* CoopFullSteerCar = nullptr;

// Called at 0x6B2A2E in place of "fmul dword ptr [esi+494h]" (esi: the car, st0: the finished factor).
__attribute__((naked, used)) inline void CoopPlayerSteerStub() {
    __asm__ volatile(
        "cmpl %esi, _CoopFullSteerCar\n\t"
        "jne 1f\n\t"
        "movl $0, _CoopFullSteerCar\n\t"
        "fstp %st(0)\n\t"
        "fld1\n\t"
        "1:\n\t"
        "fmuls 0x494(%esi)\n\t"
        "ret\n\t");
}
}

namespace coop {
constexpr uintptr_t kPlayerSteerFactorAt = 0x6B2A2E;
constexpr uint8_t kPlayerSteerFactorCode[6] = {0xD8, 0x8E, 0x94, 0x04, 0x00, 0x00};
}  // namespace coop