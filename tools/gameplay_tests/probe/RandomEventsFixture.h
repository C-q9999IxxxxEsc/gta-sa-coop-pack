#pragma once
#include "Scenario.h"
#include "shared/game/Script.h"
#include "../../../modpack/mods/random-events/random_events_api.h"

namespace coop::test {

// Live RandomEvents.asi scenarios: the probe finds the mod by its RandomEventsGetTestApiV1 export (static or a
// hot-reload shadow copy), starts an event at a chosen spot and presses its keys through the test API.
class RandomEventsFixture : public Scenario {
protected:
    bool Bind();
    bool Force(int type, int variant, game::CVector at);
    void Press(bool accept, bool decline, bool honk);
    void Observe() override;
    void Details(std::ostream& out) const override;
    void Metrics(std::ostream& out) const override;
    bool PedReleased(int handle) const;  // given back to the game: PED_GAME (MARK_CHAR_AS_NO_LONGER_NEEDED)

    const revents::RandomEventsTestApi* api = nullptr;
    revents::RandomEventsStatus st{};
    int32_t moneyBefore = 0;
    int32_t moneyDelta = 0;  // when the event ended (the fixture puts the money back afterwards)
    bool ended = false;
    int seenSprite = -1, seenType = -1;  // the "?" blip while the event waited
    int peds[4] = {-1, -1, -1, -1};      // the event's people, kept after it ends to check their release
};

}  // namespace coop::test
