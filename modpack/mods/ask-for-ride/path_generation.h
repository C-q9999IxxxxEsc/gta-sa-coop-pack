#pragma once
#include "world_snapshot.h"

namespace askride::planning {

struct GenerationConfig {
    float previewSeconds = 3.5f;
    float minPreviewM = 30.f;
    float maxPreviewM = 120.f;
    float spacingM = .5f;
    float lateralStepM = .75f;
    std::array<float, 3> transitionM{10.f, 16.f, 22.f};
    float steerRateRadS = 4.2f;
    std::array<float, 4> turnDegrees{12, 30, 55, 90};
    std::array<float, 2> shiftDegrees{12, 26};
    float avoidDegrees = 30;
    float clearanceM = .35f;
    float roadsideM = 5.4f; // maximum extra search beyond the outer lane guide
    float roadsideCandidateOffsetM = 0.f; // optional path centers beyond the outer lane guides
    float localPreviewM = 48.f;
    bool allowOccupiedBypass = false; // keep t=0 traffic-occupied bypasses for spatiotemporal checks
};

struct PathPoint {
    Vec3 position;
    float headingRad{}, curvaturePerM{}, distanceM{};
};

enum class PathFamily : int { Lane, Straighten, Turn, Shift, Avoid, Follow, Bypass, Stop };

struct PathId {
    int lane{}, lateralStep{}, transition{}; // geometric variant, independent of rank or frame
    PathFamily family = PathFamily::Lane;
    int maneuver{}; // signed one-based steering variant (+ left, - right), zero for straighten
    bool operator==(const PathId&) const = default;
};

struct CandidatePath {
    PathId id;
    float lateralOffsetM{}, transitionM{}, maxAbsCurvaturePerM{};
    std::vector<PathPoint> points;
    float staticGapM = -1, trafficGapM = -1; // minimum sampled separating-axis gap; -1 if out of range
    bool trafficOverlap{};
    float LengthM() const { return points.empty() ? 0.f : points.back().distanceM; }
};

using CandidatePaths = std::vector<CandidatePath>;
using PathGenerator = CandidatePaths (*)(const WorldSnapshot&, const GenerationConfig&);

// Pure: callers choose the implementation and own the result. No time, randomness, caches or I/O.
[[nodiscard]] CandidatePaths GeneratePaths(const WorldSnapshot& world, const GenerationConfig& config);
[[nodiscard]] CandidatePaths GenerateSplinePaths(const WorldSnapshot& world, const GenerationConfig& config);

struct LatticeNode { Vec2 point; int status{}; }; // 0 open, 1 occupied, 2 solid
struct LatticeEdge { int from, to, status; }; // additionally 3 = steering limit
struct Lattice {
    CandidatePaths paths;
    std::vector<LatticeNode> nodes;
    std::vector<LatticeEdge> edges;
    std::vector<SolidPart> obstacles; // local to ego position, world axes
};
[[nodiscard]] Lattice BuildLattice(const WorldSnapshot& world, const GenerationConfig& config);
[[nodiscard]] CandidatePaths GenerateLocalPaths(const WorldSnapshot& world, const GenerationConfig& config);

} // namespace askride::planning
