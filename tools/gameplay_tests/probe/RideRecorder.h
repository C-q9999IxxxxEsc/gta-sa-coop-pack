#pragma once

#include <fstream>
#include <set>
#include <vector>

#include "shared/game/Game.h"
#include "../../../modpack/mods/ask-for-ride/ask_for_ride_probe.h"

namespace coop::test {

// One recorder per scenario, including when a warm GTA process is reused.
class RideRecorder {
public:
    void Start(const std::string& runId);
    void Sample(uint32_t now, uint32_t elapsed, game::CVehicle* car, const askride::probe::State& ride,
                const askride::probe::Plan* plan);
    void Close();

private:
    std::ofstream world, routes, models;
    std::string run;
    std::set<uint16_t> seen;
    std::vector<uint32_t> previous;
    uint32_t frame = 0, route = 0, lastTime = 0;

    void Route(uint32_t now);
    void Model(game::CEntity* e);
    void Vehicle(game::CVehicle* v);
};

}  // namespace coop::test
