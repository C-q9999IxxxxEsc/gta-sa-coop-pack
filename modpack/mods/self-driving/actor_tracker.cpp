#include "actor_tracker.h"

namespace selfdrive::planning {

void ActorTracker::Observe(WorldSnapshot& world) {
    const auto now = world.gameMs;
    for (auto& car : world.vehicles) {
        const auto p = car.motion.pose.position;
        const Track initial{{p.x, p.y}, now, now};
        auto& t = tracks_.try_emplace(car.handle, initial).first->second;
        if (now < t.seenMs || std::hypot(p.x - t.anchor.x, p.y - t.anchor.y) > .5f) t = initial;
        t.seenMs = now;
        // Traffic facing our way is probably queueing, so give it longer to move off.
        const float turn = car.motion.pose.headingRad - world.ego.motion.pose.headingRad;
        const uint32_t patienceMs = std::cos(turn) > .7f ? 5000 : 1500;
        car.staticObstacle = car.hasDriver ? now - t.sinceMs > patienceMs : car.motion.SpeedMps() < .25f;
    }
    std::erase_if(tracks_, [now](const auto& entry) { return entry.second.seenMs != now; });
}

} // namespace selfdrive::planning
