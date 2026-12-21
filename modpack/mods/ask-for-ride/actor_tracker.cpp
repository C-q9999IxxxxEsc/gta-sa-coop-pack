#include "actor_tracker.h"

namespace askride::planning {

void ActorTracker::Observe(WorldSnapshot& world) {
    const auto now = world.gameMs;
    for (auto& car : world.vehicles) {
        const auto p = car.motion.pose.position;
        const Track initial{{p.x, p.y}, now, now};
        auto& t = tracks_.try_emplace(car.handle, initial).first->second;
        if (now < t.seenMs || std::hypot(p.x - t.anchor.x, p.y - t.anchor.y) > .5f) t = initial;
        t.seenMs = now;
        car.staticObstacle = !car.hasDriver || now - t.sinceMs > 1500;
    }
    std::erase_if(tracks_, [now](const auto& entry) { return entry.second.seenMs != now; });
}

} // namespace askride::planning
