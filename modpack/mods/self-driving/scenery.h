#pragma once
#include "path_geometry.h"

#include <map>
#include <tuple>

namespace selfdrive::planning {

// Heights of a part's top above the ground beside it. `ground(x, y, z)` returns the highest surface below z.
// tools/gameplay_tests/ride_ground.py does the same for recordings made before version 12.
template<class Ground>
void MeasureSides(const Pose& pose, SolidPart& part, Ground ground) {
    using namespace geometry;
    const auto box = Upright(pose, part, {});
    float low = 0.f, high = 1e6f;
    auto side = [&](Vec2 out, float depth, Vec2 along, float half) {
        std::array<float, 3> found{};
        int n = 0;
        for (float at : {0.f, -.7f, .7f}) {
            if (at && half < .5f) break;
            const Vec2 p = box.center + out * (depth + .2f) + along * (at * half);
            if (const std::optional<float> z = ground(p.x, p.y, box.top + kStepM))
                found[n++] = std::max(0.f, box.top - *z);
        }
        if (!n) return false;
        std::sort(found.begin(), found.begin() + n);
        // A short piece on a steep street is as high as at its upper end. A long wall can run on under a road.
        const float height = found[half < 1.5f ? 0 : n / 2];
        low = std::max(low, height);
        high = std::min(high, height);
        return true;
    };
    const bool wide = std::min(box.half.x, box.half.y) > .3f; // not a face: a car can come from any side
    bool known = true;
    if (wide || box.half.x < box.half.y)
        for (float s : {1.f, -1.f}) known = known && side(box.right * s, box.half.x, box.forward, box.half.y);
    if (wide || box.half.x >= box.half.y)
        for (float s : {1.f, -1.f}) known = known && side(box.forward * s, box.half.y, box.right, box.half.x);
    if (known) part.lowSideM = low, part.highSideM = high;
}

// Scenery the car has seen, kept after it leaves the 60 m view. A way out of a dead end is often longer.
class SceneryMemory {
public:
    struct Entry {
        WorldObject object;
        Vec2 center;            // of its solids, in world coordinates
        float radius{};
        std::vector<bool> measured; // parts whose sides were looked up, one per solid
    };
    static constexpr float kKeepM = 100.f;

    void Observe(const WorldSnapshot& world);
    Entry* Find(const WorldObject& object);
    size_t Size() const { return entries_.size(); }
    // Where the car has been, every 2 m: the ground there was good enough to drive on.
    const std::vector<Vec3>& Trail() const { return trail_; }
    template<class F> void ForEach(F f) const { for (const auto& [key, entry] : entries_) f(entry); }

private:
    using Key = std::tuple<int, float, float, float>;
    static Key KeyOf(const WorldObject& o) {
        return {o.model.modelId, o.pose.position.x, o.pose.position.y, o.pose.position.z};
    }
    std::map<Key, Entry> entries_;
    std::vector<Vec3> trail_;
};

} // namespace selfdrive::planning
