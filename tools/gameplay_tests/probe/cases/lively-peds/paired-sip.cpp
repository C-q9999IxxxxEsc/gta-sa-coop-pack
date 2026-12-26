#include "../../LivelyPair.h"

namespace coop::test {
// The sip itself, with the mod on both clients.
struct PairedSip final : LivelyPair {
    void Plan() override {
        emote = true;
        Play({
            {"drink2-cold", D2, false, 0, Trouble::None},
            {"drink-released", D1, true, 0, Trouble::None},
            {"owner-shot", D2, false, 0, Trouble::OwnerShot},
            {"peer-shot", D2, false, 0, Trouble::PeerShot},
            {"shot-standing", D2, false, 2500, Trouble::ShotWhileStanding},
            {"new-order", D2, false, 0, Trouble::NewOrder},
            {"early-cut", D2, false, 0, Trouble::Cut},
            {"late-view", D2, false, 0, Trouble::LateView},
        });
    }
};
static Registration<PairedSip> pairedSip(__FILE__);
}  // namespace coop::test
