#include "scenery.h"

#include <set>

namespace selfdrive::planning {
using namespace geometry;

SceneryMemory::Entry* SceneryMemory::Find(const WorldObject& object) {
    const auto it = entries_.find(KeyOf(object));
    return it == entries_.end() ? nullptr : &it->second;
}

void SceneryMemory::Observe(const WorldSnapshot& world) {
    const Vec3 ego = world.ego.motion.pose.position;
    std::erase_if(trail_, [&](Vec3 p) { return Length(XY(p) - XY(ego)) > kKeepM; });
    if (trail_.empty() || Length(XY(trail_.back()) - XY(ego)) > 2.f) trail_.push_back(ego);
    if (trail_.size() > 400) trail_.erase(trail_.begin());
    std::set<Key> seen;
    for (const auto& o : world.objects) {
        if (!o.collisionEnabled || !o.solids) continue;
        const Key key = KeyOf(o);
        seen.insert(key);
        auto& entry = entries_[key];
        const bool same = entry.object.solids && entry.object.solids->size() == o.solids->size();
        entry.object = o;
        if (same) continue;
        entry.measured.assign(o.solids->size(), false);
        Vec2 lo{1e9f, 1e9f}, hi{-1e9f, -1e9f};
        for (const auto& part : *o.solids) {
            const auto box = Upright(o.pose, part, {});
            const float r = Length(box.half);
            lo = {std::min(lo.x, box.center.x - r), std::min(lo.y, box.center.y - r)};
            hi = {std::max(hi.x, box.center.x + r), std::max(hi.y, box.center.y + r)};
        }
        if (o.solids->empty()) lo = hi = XY(o.pose.position);
        entry.center = (lo + hi) * .5f;
        entry.radius = Length(hi - lo) * .5f;
    }
    // Anything missing well inside the view has moved, broken or been switched off.
    const float view = world.coverage.objectsAtCapacity ? 0.f : world.coverage.objectsM - 10.f;
    for (auto it = entries_.begin(); it != entries_.end();) {
        const auto& e = it->second;
        const float away = Length(e.center - XY(ego));
        const bool gone = !seen.count(it->first) && away + e.radius < view &&
                          std::abs(e.object.pose.position.z - ego.z) < view;
        it = gone || away - e.radius > kKeepM ? entries_.erase(it) : std::next(it);
    }
}

} // namespace selfdrive::planning
