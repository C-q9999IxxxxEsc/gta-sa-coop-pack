#pragma once
#include "trajectory_planning.h"
#include "path_geometry.h"

namespace selfdrive::planning::collision {
constexpr float kTau = 6.28318530717958647692f;

inline Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
inline Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
inline Vec2 operator*(Vec2 a, float s) { return {a.x * s, a.y * s}; }
inline Vec2 XY(Vec3 p) { return {p.x, p.y}; }
inline float Dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
// Rounds like hypot, which is several times slower here and runs for every point of every rollout.
inline float Length(Vec2 v) { return static_cast<float>(std::sqrt(double(v.x) * v.x + double(v.y) * v.y)); }
inline Vec2 HeadingDir(float h) { return {-std::sin(h), std::cos(h)}; }
inline Vec2 RightOf(Vec2 fwd) { return {fwd.y, -fwd.x}; }
inline float WrapAngle(float a) {
    if (std::abs(a) <= .5f * kTau) return a;
    float r = std::remainder(a, kTau);
    return std::isfinite(r) ? r : 0.f;
}

inline Bounds DefaultEgoBounds() {
    return {{-1.15f, -2.93f, -0.99f}, {1.15f, 2.61f, 0.87f}};
}

inline SolidPart BoundsToPart(const Bounds& b) {
    return {{0.5f * (b.min.x + b.max.x), 0.5f * (b.min.y + b.max.y), 0.5f * (b.min.z + b.max.z)},
            {0.5f * (b.max.x - b.min.x), 0.5f * (b.max.y - b.min.y), 0.5f * (b.max.z - b.min.z)},
            0.f};
}

// Oriented 2D box with vertical interval (matching local_paths.cpp SAT exactness).
struct Box2D {
    Vec2 center, right, forward, half;
    float bottom{}, top{};
    float pass{}; // a car whose bottom is higher drives over it
    Vec2 velocity{};

    // Loose objects slide to a stop.
    Vec2 Drift(float tSec) const {
        constexpr float kSlideSec = 1.f;
        if (velocity.x == 0.f && velocity.y == 0.f) return {};
        return velocity * (kSlideSec * (1.f - std::exp(-tSec / kSlideSec)));
    }

    float Radius(Vec2 axis) const {
        return std::abs(Dot(right, axis)) * half.x + std::abs(Dot(forward, axis)) * half.y;
    }

    float Gap(const Box2D& other) const {
        Vec2 d = other.center - center;
        float gap = -1e6f;
        for (Vec2 axis : {right, forward, other.right, other.forward}) {
            gap = std::max(gap, std::abs(Dot(d, axis)) - Radius(axis) - other.Radius(axis));
        }
        return gap;
    }

    // Signed gap across our width. Negative while the other box reaches past our side.
    float SideDepth(const Box2D& other) const {
        return std::abs(Dot(other.center - center, right)) - half.x - other.Radius(right);
    }
};

inline Box2D MakeFootprint(const SolidPart& part, Vec2 posRel, float headingRad, float zRel,
                    float padLat = 0.f, float padLong = 0.f) {
    Vec2 fwd = HeadingDir(headingRad);
    Vec2 right = RightOf(fwd);
    Vec2 center = posRel + right * part.center.x + fwd * part.center.y;
    return {center, right, fwd, {part.half.x + padLat, part.half.y + padLong},
            zRel + part.center.z - part.half.z, zRel + part.center.z + part.half.z,
            zRel + part.center.z + part.half.z - kStepHeightM};
}

// Bound every footprint on the interpolated pose interval. In the midpoint
// frame each corner moves by at most R * |delta heading| / 2 from rotation.
// Only subdivide if the enclosing rectangle can touch the hard margin.
inline bool SweptConflict(const SolidPart& part, const Box2D& obstacle, float margin,
                   Vec2 a, float ha, float za, Vec2 b, float hb, float zb, int depth = 0) {
    float turn = WrapAngle(hb - ha);
    Vec2 mid = (a + b) * .5f;
    float h = ha + turn * .5f, z = (za + zb) * .5f;
    Box2D box = MakeFootprint(part, mid, h, z);
    float dz = std::abs(za - zb) * .5f;
    if (obstacle.bottom > box.top + dz || box.bottom - dz > obstacle.pass) return false;
    float rotation = .5f * std::abs(turn) * std::hypot(std::abs(part.center.x) + part.half.x,
                                                       std::abs(part.center.y) + part.half.y);
    box.half.x += .5f * std::abs(Dot(b - a, box.right)) + rotation;
    box.half.y += .5f * std::abs(Dot(b - a, box.forward)) + rotation;
    if (box.Gap(obstacle) >= margin) return false;
    if (depth == 6) return true;
    return SweptConflict(part, obstacle, margin, a, ha, za, mid, h, z, depth + 1) ||
           SweptConflict(part, obstacle, margin, mid, h, z, b, hb, zb, depth + 1);
}

// Collision boxes are cruder than the game's shapes, so a stopped car can start inside a margin
// or slightly inside a box. It may leave or slide along, but not get closer.
constexpr float kCornerSwingM = .01f;
inline float AllowedGap(float startGap, float margin) { return std::min(margin, startGap - kCornerSwingM); }
// Far deeper than contact allows: the box does not match the real shape.
constexpr float kFalseOverlapM = -.5f;

std::vector<Box2D> ExtractStaticBoxes(const WorldSnapshot&, float, const std::vector<CandidateTrajectory>&,
                                      const SolidPart&, float, float stepM = kStepM);

inline int AxleSubsteps(float dt) {
    return std::max(1, static_cast<int>(std::ceil(dt / .05f)));
}

inline bool IsSkidding(const AxleState& a) {
    // Locked wheels during a stopped hold are not a moving skid.
    return std::abs(a.speedMps) > .5 && (a.front >= Grip::Skidding || a.rear >= Grip::Skidding);
}

CandidateTrajectory RolloutAxles(const CandidatePath&, SpeedProfileKind, const WorldSnapshot&,
                                 float, float, float, const TrajectoryConfig&, const AxlePhysics&);
} // namespace selfdrive::planning::collision
