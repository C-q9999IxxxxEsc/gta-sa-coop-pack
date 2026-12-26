#include "../../LivelyRoam.h"

namespace coop::test {
// Distant-owner initiation on an unannounced civilian (netId == 0) at ~555 m, followed by peer approach convergence
// (ID 0 -> announced on the same handle/model without restart or duplicate can).
// Run with --coop --observer host (distant guest owns far street; host approaches mid-break).
struct PairedFar final : LivelyRoam {
    void Plan() override { RunRoam(true); }
};
static Registration<PairedFar> pairedFar(__FILE__);
}  // namespace coop::test
