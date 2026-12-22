#pragma once
#include "world_snapshot.h"

#include <unordered_map>

namespace selfdrive::planning {

class ActorTracker {
    struct Track {
        Vec2 anchor;
        uint32_t sinceMs{}, seenMs{};
    };
    std::unordered_map<int, Track> tracks_;
public:
    // Tag the owned snapshot before prediction and lattice generation.
    void Observe(WorldSnapshot& world);
};

} // namespace selfdrive::planning
