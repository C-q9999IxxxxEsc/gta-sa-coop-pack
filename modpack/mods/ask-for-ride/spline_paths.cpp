#include "path_geometry.h"

namespace askride::planning {

CandidatePaths GenerateSplinePaths(const WorldSnapshot& world, const GenerationConfig& cfg) {
    using namespace geometry;
    const auto& ego = world.ego;
    const auto& pose = ego.motion.pose;
    if (!world.road.match || !(cfg.spacingM >= .05f && cfg.spacingM <= 5.f) ||
        !(cfg.minPreviewM > 0 && cfg.minPreviewM <= cfg.maxPreviewM && cfg.maxPreviewM <= 500.f) ||
        !(cfg.previewSeconds > 0) || !(cfg.lateralStepM > 0) || !std::isfinite(cfg.lateralStepM)) return {};
    float preview = std::clamp(ego.motion.SpeedMps() * cfg.previewSeconds, cfg.minPreviewM, cfg.maxPreviewM);
    auto segments = Corridor(world.road, pose.position, preview + 4.f);
    if (segments.empty()) return {};
    float horizon = std::min(preview, segments.back().end);
    if (horizon < cfg.spacingM) return {};
    float wheelbase = ego.profile.wheelbaseM.value_or(0.f);
    float curvature = wheelbase > .1f ? std::tan(ego.steerRad) / wheelbase : 0.f;
    Knot start{{}, {-std::sin(pose.headingRad), std::cos(pose.headingRad)}, 0, curvature};
    CandidatePaths paths;
    std::array<float, 3> joins{};
    for (int variant = 0; variant < int(cfg.transitionM.size()); ++variant) {
        if (!(cfg.transitionM[variant] > 0)) continue;
        float transition = std::min(horizon, cfg.transitionM[variant]);
        int pieces = std::max(0, int(std::round((horizon - transition) / 10.f)));
        if (!pieces) transition = horizon;
        // A short remaining route can collapse several joins to the same endpoint.
        if (std::find(joins.begin(), joins.end(), transition) != joins.end()) continue;
        joins[variant] = transition;
        size_t lanes = 0;
        for (const auto& s : segments)
            if (s.end >= transition && s.start < horizon) lanes = std::max(lanes, s.lanes.size());
        for (size_t lane = 0; lane < lanes; ++lane) {
            for (int step = -1; step <= 1; ++step) {
                Guide guide{segments, lane, cfg.lateralStepM * step};
                Sampler sample{pose.position, cfg.spacingM};
                sample.path.id = {int(lane), step, variant};
                sample.path.lateralOffsetM = guide.bias;
                sample.path.transitionM = transition;
                sample.path.points.reserve(size_t(horizon / cfg.spacingM) + 10);
                sample.path.points.push_back({pose.position, pose.headingRad, curvature, 0});
                sample.path.maxAbsCurvaturePerM = std::abs(curvature);
                sample.next = cfg.spacingM;
                auto from = start;
                for (int i = 0; i <= pieces; ++i) {
                    float station = pieces ? transition + (horizon - transition) * i / pieces : horizon;
                    Knot to = guide.Target(station);
                    if (!sample.Append(from, to, i == pieces)) break;
                    if (i == pieces) paths.push_back(std::move(sample.path));
                    from = to;
                }
            }
        }
    }
    return paths;
}
} // namespace askride::planning
