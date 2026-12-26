#include <cassert>
#include <cstdint>

#include "NativeCases.h"
#include "PedAdopt.h"

int main(int argc, char** argv) {
    using namespace coop::pedadopt;
    NativeCases run(argc, argv);

    if (run("unfixed-stale-grace-removes-offscreen")) {
        // Reproduces T11 Run 2 (5891 at 34.62 m, off-screen, spawned 14.2 s before Adopt -> deleted 1 ms later).
        const uint32_t nowMs = 19126595u;
        const uint32_t staleZero = 0u;
        const uint32_t staleExpired = nowMs - 14223u;
        assert(ManagePedWouldRemoveOffscreen(34.62f, 1.0f, false, staleZero, nowMs));
        assert(ManagePedWouldRemoveOffscreen(34.62f, 1.0f, false, staleExpired, nowMs));
    }

    if (run("adopt-refreshes-stale-and-zero-grace")) {
        const uint32_t nowMs = 19126595u;
        const uint32_t fromZero = RefreshAdoptGraceMs(0u, nowMs);
        assert(fromZero == nowMs + kAdoptGraceMs);
        // Survives frame 1 and the 6000 ms aftermath dwell at 34.62 m off-screen.
        assert(!ManagePedWouldRemoveOffscreen(34.62f, 1.0f, false, fromZero, nowMs + 1u));
        assert(!ManagePedWouldRemoveOffscreen(34.62f, 1.0f, false, fromZero, nowMs + 6000u));
        assert(!ManagePedWouldRemoveOffscreen(34.62f, 1.0f, false, fromZero, nowMs + kAdoptGraceMs));
        // Normal street-ped cleanup still happens once the grace window elapses off-screen.
        assert(ManagePedWouldRemoveOffscreen(34.62f, 1.0f, false, fromZero, nowMs + kAdoptGraceMs + 1u));

        // Short remaining grace (< kAdoptGraceMs) is also extended to full street-ped grace.
        const uint32_t shortGrace = RefreshAdoptGraceMs(nowMs + 500u, nowMs);
        assert(shortGrace == nowMs + kAdoptGraceMs);
    }

    if (run("adopt-preserves-longer-grace")) {
        const uint32_t nowMs = 19126595u;
        const uint32_t longer = nowMs + 60000u;
        assert(RefreshAdoptGraceMs(longer, nowMs) == longer);
    }

    if (run("adopt-onscreen-and-near-behavior")) {
        const uint32_t nowMs = 19126595u;
        // On-screen or within 25 m * mult is never removed by the medium-range off-screen branch.
        assert(!ManagePedWouldRemoveOffscreen(34.62f, 1.0f, true, 0u, nowMs));
        assert(!ManagePedWouldRemoveOffscreen(25.0f, 1.0f, false, 0u, nowMs));
        assert(!ManagePedWouldRemoveOffscreen(34.62f, 1.5f, false, 0u, nowMs));
        assert(ManagePedWouldRemoveOffscreen(37.6f, 1.5f, false, 0u, nowMs));
    }

    if (run("adopt-auto-recruit-null-guards")) {
        constexpr uint8_t kGang2 = 8;
        assert(!CanAutoRecruitOnAdopt(true, kGang2, kGang2, false, false, false));
        assert(!CanAutoRecruitOnAdopt(true, kGang2, kGang2, true, false, false));
        assert(!CanAutoRecruitOnAdopt(true, kGang2, kGang2, true, true, true));
        assert(!CanAutoRecruitOnAdopt(false, kGang2, kGang2, true, true, false));
        assert(!CanAutoRecruitOnAdopt(true, 4, kGang2, true, true, false));
        assert(CanAutoRecruitOnAdopt(true, kGang2, kGang2, true, true, false));
    }

    return run.Result();
}
