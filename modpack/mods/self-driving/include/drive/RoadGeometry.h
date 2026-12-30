#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace drive {

struct RoadPoint {
    float x = 0.f, y = 0.f, z = 0.f;
    float laneOffset = 2.0f;    // recommended right-hand lane center (+ = right of node centerline)
    uint8_t forwardLanes = 1;   // legal lanes in travel direction (0 = wrong-way, 1..7 = forward)
    uint8_t oppositeLanes = 1;  // oncoming lanes on left (0 = one-way carriageway)
    uint8_t pad[2] = {};
};

// Path nodes sit slightly below the vehicle origin. Allow for suspension, road camber
// and imperfect node placement, but not another deck at an interchange.
constexpr float kDeckTolerance = 3.5f;

inline RoadPoint Project(RoadPoint p, RoadPoint a, RoadPoint b) {
    float dx = b.x - a.x, dy = b.y - a.y;
    float len2 = dx * dx + dy * dy;
    float t = len2 > 1e-6f ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / len2, 0.f, 1.f) : 0.f;
    RoadPoint out{a.x + t * dx, a.y + t * dy, a.z + t * (b.z - a.z)};
    out.laneOffset = a.laneOffset + t * (b.laneOffset - a.laneOffset);
    out.forwardLanes = a.forwardLanes;
    out.oppositeLanes = a.oppositeLanes;
    return out;
}

struct RoadMatch {
    size_t segment = 0;
    RoadPoint point{};
    float distance = 1e30f;
};

inline RoadMatch MatchRoad(RoadPoint p, const std::vector<RoadPoint>& path, size_t first, size_t end) {
    RoadMatch best;
    for (size_t i = first; i < end && i + 1 < path.size(); ++i) {
        RoadPoint at = Project(p, path[i], path[i + 1]);
        float distance = std::hypot(p.x - at.x, p.y - at.y);
        if (std::fabs(p.z - at.z) > kDeckTolerance) distance += 40.f;
        if (distance < best.distance) best = {i, at, distance};
    }
    return best;
}

}  // namespace drive
