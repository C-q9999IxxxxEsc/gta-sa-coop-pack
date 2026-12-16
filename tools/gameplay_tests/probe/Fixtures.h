#pragma once

#include <array>
#include <initializer_list>
#include <vector>

#include "shared/api/AmbientPedApi.h"
#include "shared/game/Game.h"

namespace coop::test {

// Keep handles, not borrowed pointers, between ticks. Restore only in the original world.
class Fixtures {
public:
    int player = -1;
    uint32_t world = 0;
    void Begin(uint32_t generation);
    void SetTraffic(float cars, float peds);
    void QuietStreet() { SetTraffic(0, 0); }
    void Teleport(game::CVector to, int area = 0);
    bool Stream(std::initializer_list<int> models);
    bool Ground(game::CVector& point);
    int Civilian(int model, game::CVector position);
    int Vehicle(int model, game::CVector position, bool keepUntilReset = false);
    int PoliceDriver(int vehicle);
    bool Restore(const ambient::Frame& frame);

private:
    int oldArea = 0;
    int32_t oldMoney = 0;
    game::CVector oldPos;
    bool moved = false;
    bool savedDensity = false;
    float oldPeds = 0, oldCars = 0;
    std::vector<int> peds, vehicles;
};

struct PedState {
    std::array<int, 5> slots{-1, -1, -1, -1, -1};
    int seat = -2, child = -1, move = -1;
    bool operator==(const PedState&) const = default;
    bool Read(int handle, int vehicle = -1);
};

struct Walk {
    uint32_t since = 0;
    game::CVector origin;
    float distance = 0;
    bool Update(int ped, bool continuous, uint32_t now, float metres, uint32_t duration);
};

}  // namespace coop::test
