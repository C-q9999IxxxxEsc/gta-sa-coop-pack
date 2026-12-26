#include "../../LivelyRoutines.h"

namespace coop::test {
// T13 mixed-client verification: owner has LivelyPeds.asi + custom lively_peds.ifp (C_LIVELY_PEDS),
// observer has neither. Verifies observer safely ignores the unknown IFP block without crashing.
struct PairedRoutinesNoIfp final : LivelyRoutines {
    void Plan() override { RunNoIfp(); }
};
static Registration<PairedRoutinesNoIfp> pairedRoutinesNoIfp(__FILE__);
}  // namespace coop::test
