#include "../../LivelyPair.h"

namespace coop::test {
// The can in the hand and every way it has to go. The observer does not have the mod: the client alone shows the can.
struct PairedDrink final : LivelyPair {
    void Plan() override {
        observerHasMod = false;
        Play({
            {"man", D2, false, 0, Trouble::None, 101, 0, true},
            {"woman", D2, false, 0, Trouble::None, 93, 0, true},
            {"short-clip", D1, false, 0, Trouble::None, 14, 0, true},
            {"raise-shot", D2, false, 0, Trouble::OwnerShot, 7, 0.05f},
            {"lower-shot", D2, false, 0, Trouble::PeerShot, 7, 1.2f},
            {"switched-off", D2, false, 0, Trouble::SwitchedOff},
            {"dies", D2, false, 0, Trouble::Dies},
            {"removed", D2, false, 0, Trouble::Removed},
            {"handed-over", D2, false, 0, Trouble::HandedOver},
            {"goes-away", D2, false, 0, Trouble::GoesAway, 7, 0.3f},
            {"kept-drink", D2, false, 0, Trouble::KeepsDrink},
        });
    }
};
static Registration<PairedDrink> pairedDrink(__FILE__);
}  // namespace coop::test
