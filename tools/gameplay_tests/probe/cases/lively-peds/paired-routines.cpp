#include "../../LivelyRoutines.h"

namespace coop::test {
// T6 paired live verification of the experimental moving shopper and scheduled street cleaner routines.
// Run with --coop --observer guest (both clients run LivelyPeds.asi with Debug=1 and Auto=0).
struct PairedRoutines final : LivelyRoutines {
    void Plan() override { RunAll(); }
};
static Registration<PairedRoutines> pairedRoutines(__FILE__);
}  // namespace coop::test
