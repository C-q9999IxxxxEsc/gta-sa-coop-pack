#include "../../LivelyRoam.h"

namespace coop::test {
// Natural outdoor free-roam drink break on a busy street with gangs and traffic, plus disable/reset cleanup.
// Run with --coop --observer guest (host owns shared street pedestrians; guest observes with mod also enabled).
struct PairedRoam final : LivelyRoam {
    void Plan() override { RunRoam(false); }
};
static Registration<PairedRoam> pairedRoam(__FILE__);
}  // namespace coop::test
