#pragma once
#include "world_snapshot.h"
#include "../../../src/client/shared/api/RoadGeometry.h"

#include <limits>

namespace selfdrive::planning {

// Project either a live RoadPoint list or a recorded Waypoint list. Penalize
// other decks during selection, then reject a winner on the wrong deck.
template<class Position>
std::optional<RoadMatch> ProjectRoute(Vec3 ego, size_t count, Position position) {
    std::optional<RoadMatch> match;
    float best = std::numeric_limits<float>::max();
    for (size_t i = 0; i + 1 < count; ++i) {
        const auto a = position(i), b = position(i + 1);
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float len2 = dx * dx + dy * dy;
        if (len2 < .01f) continue;
        const float t = std::clamp(((ego.x - a.x) * dx + (ego.y - a.y) * dy) / len2, 0.f, 1.f);
        const Vec3 q{a.x + t * dx, a.y + t * dy, a.z + t * (b.z - a.z)};
        const float d = std::hypot(ego.x - q.x, ego.y - q.y);
        const float dz = ego.z - q.z;
        const float score = d + (std::abs(dz) > drive::kDeckTolerance ? 50.f : 0.f);
        if (score >= best) continue;
        best = score;
        const float lateral = ((ego.x - q.x) * dy - (ego.y - q.y) * dx) / std::sqrt(len2);
        match = RoadMatch{static_cast<uint32_t>(i), q, t, d, lateral, dz};
    }
    if (!match || !(std::abs(match->elevationErrorM) <= drive::kDeckTolerance)) return {};
    return match;
}

} // namespace selfdrive::planning
