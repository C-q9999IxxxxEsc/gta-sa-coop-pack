#include "../../RandomEventsFixture.h"

namespace coop::test {

// A running thief on Ganton's main road: the "?" waits as a coordinate blip with the question-mark sprite (never coop's
// story contact point), the thief runs when the player comes, the player catches up, returns the bag to the victim and
// is paid; afterwards both people belong to the game again (MARK_CHAR_AS_NO_LONGER_NEEDED).
struct ThiefReturn final : RandomEventsFixture {
    game::CVector spot{2425.0f, -1660.0f, 13.4f};
    bool forced = false;
    uint32_t lastMove = 0, lastPress = 0;

    void MoveNear(int handle, float dx) {
        auto* p = handle >= 0 ? game::GetPed(handle) : nullptr;
        if (!p) return;
        game::CVector at = p->GetPosition();
        fixture.Teleport({at.x + dx, at.y, at.z + 1.0f});
    }

    void Plan() override {
        fixture.QuietStreet();
        fixture.Teleport({2370.0f, -1660.0f, 13.5f});
        Setup("spawn", "RandomEvents.asi bound and a thief event placed 55 m away", 15000, [this] {
            if (!Bind() || !fixture.Ground(spot)) return false;
            if (!forced) forced = Expect(Force(4 /* Thief */, -1, {spot.x, spot.y, spot.z + 1.0f}), "force refused");
            return forced && st.type == 4 && st.questionBlipSprite >= 0;
        });
        Wait("question", "the waiting event shows a coordinate blip with RADAR_SPRITE_QMARK", 4000, [this] {
            return Expect(st.active == 0, "event activated too early") && seenSprite == 37 && seenType == 4;
        });
        Wait("activate", "the player comes within 35 m: the thief runs", 8000, [this] {
            if (!st.active) fixture.Teleport({spot.x - 15.0f, spot.y, spot.z + 1.0f});
            return st.active == 1 && st.phase == 1;
        });
        Wait("catch", "the player reaches the thief and gets the bag back", 20000, [this] {
            uint32_t now = game::TimeMs();
            if (st.phase == 1 && now - lastMove > 400) {
                MoveNear(st.peds[1], 1.0f);
                lastMove = now;
            }
            return st.phase == 2;
        });
        Wait("return", "the bag goes back to the victim and the player is paid", 12000, [this] {
            uint32_t now = game::TimeMs();
            if (st.type == 4 && now - lastMove > 1500) {
                MoveNear(peds[0], 1.5f);
                lastMove = now;
            }
            if (st.type == 4 && now - lastPress > 700) {
                Press(true, false, false);
                lastPress = now;
            }
            return st.finished >= 1 && st.lastType == 4;
        });
        Wait("release", "a paid Helped ending, and both people handed back to the game", 3000, [this] {
            return Expect(st.lastOutcome == 1, "the ending was not Helped") &&
                   Expect(st.lastReward > 0, "no reward") && PedReleased(peds[0]) && PedReleased(peds[1]);
        });
    }
};

static Registration<ThiefReturn> thiefReturn(__FILE__);

}  // namespace coop::test
