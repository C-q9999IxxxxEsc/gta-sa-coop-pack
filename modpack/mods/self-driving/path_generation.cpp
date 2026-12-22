#include "path_generation.h"

#include <algorithm>
#include <numbers>

namespace selfdrive::planning {
namespace {

// Each lobe ramps up, holds and unwinds. Equal opposite lobes restore
// heading; mirroring that pair also brings the vehicle back across.
struct SteeringProfile {
    float initial, ramp, lobe, peak;
    int count;

    float Curvature(float distance) const {
        float release = initial * std::max(0.f, 1.f - distance / ramp);
        if (distance >= count * lobe) return release;
        int i = int(distance / lobe);
        float t = distance - i * lobe;
        float sign = (i == 1 || i == 2) ? -1.f : 1.f; // +, −, −, +
        return release + sign * peak * std::min({1.f, t / ramp, (lobe - t) / ramp});
    }

    // Exact integral of the piecewise-linear curvature profile. This keeps
    // the final heading independent of the output sample spacing.
    float Rotation(float distance) const {
        float t = std::min(distance, ramp);
        float release = initial * t * (1.f - .5f * t / ramp);
        float area = lobe - ramp;
        if (distance >= count * lobe) return release + (count == 1 ? peak * area : 0.f);
        int i = int(distance / lobe);
        t = distance - i * lobe;
        float remaining = lobe - t;
        float partial = t < ramp ? .5f * t * t / ramp :
                        remaining < ramp ? area - .5f * remaining * remaining / ramp : t - .5f * ramp;
        if (i == 1 || i == 3) partial = area - partial;
        return release + peak * (i >= 2 ? -partial : partial);
    }
};

struct Bicycle {
    Vec3 origin;
    float heading, rearY, direction, horizon, spacing;

    CandidatePath Trace(PathId id, const SteeringProfile& steer) const {
        CandidatePath path;
        path.id = id;
        int samples = int(std::ceil(horizon / spacing));
        path.points.reserve(samples + 1);
        path.points.push_back({origin, heading, steer.initial, 0});
        path.maxAbsCurvaturePerM = std::abs(steer.initial);

        // Integrate the rear axle, reporting the original vehicle reference
        // point for footprint placement. Work relative to the starting pose.
        float x = -std::sin(heading) * rearY, y = std::cos(heading) * rearY;
        float previous = 0;
        const float unwindEnd = steer.count ? steer.count * steer.lobe : steer.ramp;
        Vec3 settled, tangent;
        float straightStart = 0;
        for (int i = 1; i <= samples; ++i) {
            float s = i == samples ? horizon : std::min(i * spacing, horizon);
            if (s <= previous) break;
            if (previous >= unwindEnd) {
                // Continue along the settled heading without further integration.
                Vec3 p{settled.x + tangent.x * (s - straightStart),
                       settled.y + tangent.y * (s - straightStart), origin.z};
                path.points.push_back({p, path.points.back().headingRad, 0, s});
                previous = s;
                continue;
            }
            int steps = std::max(1, int(std::ceil((s - previous) / .5f)));
            float ds = (s - previous) / steps;
            for (int j = 0; j < steps; ++j) {
                float mid = heading + direction * steer.Rotation(previous + (j + .5f) * ds);
                x -= direction * ds * std::sin(mid);
                y += direction * ds * std::cos(mid);
            }
            float angle = heading + direction * steer.Rotation(s);
            float dx = -std::sin(angle), dy = std::cos(angle);
            Vec3 p{origin.x + (x - dx * rearY), origin.y + (y - dy * rearY), origin.z};
            if (s >= unwindEnd) {
                settled = p;
                tangent = {direction * dx, direction * dy, 0};
                straightStart = s;
            }
            float curvature = steer.Curvature(s);
            path.points.push_back({p, std::remainder(angle, 2 * std::numbers::pi_v<float>), curvature, s});
            path.maxAbsCurvaturePerM = std::max(path.maxAbsCurvaturePerM, std::abs(curvature));
            previous = s;
        }
        return path;
    }
};

} // namespace

CandidatePaths GeneratePaths(const WorldSnapshot& world, const GenerationConfig& cfg) {
    // Deliberately use only the vehicle. Route, traffic, prior commands and
    // recorded future positions have no role in enumerating steering choices.
    const auto& car = world.ego;
    const auto& pose = car.motion.pose;
    float base = car.profile.wheelbaseM.value_or(0);
    float lock = car.profile.steeringLockRad.value_or(0);
    float speed = car.motion.SpeedMps();
    if (!(base > .1f && std::isfinite(base) && lock > 0 && lock < std::numbers::pi_v<float> / 2) ||
        !(cfg.spacingM >= .05f && cfg.spacingM <= 5 && cfg.minPreviewM >= cfg.spacingM &&
          cfg.minPreviewM <= cfg.maxPreviewM && cfg.maxPreviewM <= 500 && cfg.previewSeconds > 0 &&
          cfg.steerRateRadS > 0) || !std::isfinite(speed) || !std::isfinite(car.steerRad)) return {};

    float horizon = std::clamp(speed * cfg.previewSeconds, cfg.minPreviewM, cfg.maxPreviewM);
    const auto& v = car.motion.velocityMps;
    float forward = v.x * pose.forward.x + v.y * pose.forward.y + v.z * pose.forward.z;
    Bicycle bike{pose.position, pose.headingRad, car.profile.rearAxleYM.value_or(-base / 2),
                 forward < -.5f ? -1.f : 1.f, horizon, cfg.spacingM};
    float limit = std::tan(lock) / base;
    float initial = std::tan(std::clamp(car.steerRad, -lock, lock)) / base;
    // delta = atan(wheelbase * curvature). Bound even a sweep from the
    // observed steer to opposite lock. At rest assume a low-speed departure.
    float ramp = std::max(1.5f, (limit + std::abs(initial)) * base * std::max(speed, 2.f) / cfg.steerRateRadS);
    CandidatePaths paths;
    paths.reserve(15);
    paths.push_back(bike.Trace({.family = PathFamily::Straighten}, {initial, ramp, 2*ramp, 0, 0}));
    auto pair = [&](PathFamily family, int variant, float degrees, int count, float length) {
        if (!(degrees > 0 && degrees <= 180)) return;
        float lobe = std::max(length, 2 * ramp);
        float peak = std::min(limit, degrees * (std::numbers::pi_v<float> / 180) / (lobe - ramp));
        for (int sign : {1, -1}) {
            PathId id{.family = family, .maneuver = sign * variant};
            paths.push_back(bike.Trace(id, {initial, ramp, lobe, sign * peak, count}));
        }
    };
    // Broad bends use more of the horizon. Tight turns unwind early so
    // they continue along the exit heading instead of tracing circles.
    constexpr float fractions[]{.95f, .8f, .65f, .45f};
    for (int i = 0; i < int(cfg.turnDegrees.size()); ++i)
        pair(PathFamily::Turn, i+1, cfg.turnDegrees[i], 1, fractions[i] * horizon);
    for (int i = 0; i < int(cfg.shiftDegrees.size()); ++i)
        pair(PathFamily::Shift, i+1, cfg.shiftDegrees[i], 2, std::min(12.f, horizon / 2));
    pair(PathFamily::Avoid, 1, cfg.avoidDegrees, 4, std::min(9.f, horizon / 4));
    return paths;
}

} // namespace selfdrive::planning
