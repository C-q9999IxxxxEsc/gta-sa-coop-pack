#include "../../RandomEventsFixture.h"

namespace coop::test {

// A hitchhiker who pays (variant 0): the player stops a car beside them and honks, the hitchhiker gets in as a
// passenger (TASK_ENTER_CAR_AS_PASSENGER), a destination blip appears, the car is put down there and the passenger gets
// out and pays.
struct HitchhikerRide final : RandomEventsFixture {
    game::CVector spot{2425.0f, -1668.0f, 13.4f};
    int car = -1;
    bool forced = false;
    uint32_t lastMove = 0, lastPress = 0;

    bool AllowInVehicle() const override { return true; }

    void Drive(float x, float y, float z) {
        fixture.Teleport({x, y, z + 1.0f});  // SET_CHAR_COORDINATES moves the player's car with whoever sits in it
        if (auto* v = game::GetVehicle(car)) v->MoveSpeed() = {0.0f, 0.0f, 0.0f};
    }

    void Plan() override {
        fixture.QuietStreet();
        fixture.Teleport({2370.0f, -1660.0f, 13.5f});
        Setup("car", "a car for the player", 12000, [this] {
            if (!fixture.Stream({445})) return false;
            game::CVector at{2372.0f, -1660.0f, 13.0f};
            if (!fixture.Ground(at)) return false;
            car = fixture.Vehicle(445, at);
            if (!Expect(car >= 0, "car spawn failed")) return false;
            game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(fixture.player).I(car).Run();
            auto* me = game::FindPlayerPed(0);
            return me && me->InVehicle();
        });
        Setup("spawn", "RandomEvents.asi bound and a paying hitchhiker placed 55 m away", 15000, [this] {
            if (!Bind() || !fixture.Ground(spot)) return false;
            if (!forced) forced = Expect(Force(1 /* Hitchhiker */, 0, {spot.x, spot.y, spot.z + 1.0f}), "force refused");
            return forced && st.type == 1 && st.questionBlipSprite >= 0;
        });
        Wait("activate", "the car stops beside the hitchhiker", 8000, [this] {
            if (!st.active) Drive(spot.x - 5.0f, spot.y + 6.0f, spot.z);
            return st.active == 1;
        });
        Wait("board", "a honk: the hitchhiker gets in and a destination appears", 25000, [this] {
            uint32_t now = game::TimeMs();
            if (st.phase == 0 && now - lastPress > 1000) {
                Press(false, false, true);
                lastPress = now;
            }
            return st.phase >= 2 && st.hasDest == 1;
        });
        Wait("arrive", "the car is at the destination: the passenger gets out and pays", 25000, [this] {
            uint32_t now = game::TimeMs();
            if (st.type == 1 && st.phase == 2 && now - lastMove > 2000) {
                Drive(st.destX, st.destY, st.destZ);
                lastMove = now;
            }
            return st.finished >= 1 && st.lastType == 1;
        });
        Wait("paid", "a Helped ending with a reward", 2000, [this] {
            return Expect(st.lastOutcome == 1, "the ending was not Helped") && Expect(st.lastReward > 0, "no reward");
        });
    }
};

static Registration<HitchhikerRide> hitchhikerRide(__FILE__);

}  // namespace coop::test
