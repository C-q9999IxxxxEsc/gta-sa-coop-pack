#include "driver_ai.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace askride {
namespace {

struct Sample {
    RoadPoint p;
    float dx, dy; // route tangent
    float distance;
};

struct Corridor {
    std::array<Sample, 26> samples;
    int count = 0;
    float turn = 100.f;
};

// Follow the same 3D polyline as pursuit. Sparse links and several short
// links around a turn should give the same stopping distance.
Corridor Preview(const VehiclePose& pose, const std::vector<RoadPoint>& lane, size_t hint) {
    Corridor out{};
    auto match = drive::MatchRoad({pose.x, pose.y, pose.z}, lane, hint > 3 ? hint - 3 : 0, hint + 14);
    if (match.distance > 10.f) return out;
    auto a = match.point;
    float horizon = std::clamp(20.f + 1.4f * pose.forwardSpeedMps, 20.f, 50.f);
    float walked = 0;
    for (size_t i = match.segment + 1; i < lane.size() && walked < horizon; ++i) {
        auto b = lane[i];
        float length = std::hypot(b.x - a.x, b.y - a.y);
        if (length < .01f) continue;
        float dx = (b.x - a.x) / length, dy = (b.y - a.y) / length;
        while (out.count * 2.f <= std::min(horizon, walked + length)) {
            float s = out.count * 2.f, t = s - walked;
            auto& at = out.samples[out.count];
            RoadPoint sp{a.x + t * dx, a.y + t * dy, a.z + t * (b.z - a.z) / length};
            sp.laneOffset = a.laneOffset + (t / length) * (b.laneOffset - a.laneOffset);
            sp.forwardLanes = a.forwardLanes;
            sp.oppositeLanes = a.oppositeLanes;
            at = {sp, dx, dy, s};
            // Look for a substantial change of heading over the next 12 m.
            auto& prev = out.samples[std::max(0, out.count - 6)];
            if (dx * prev.dx + dy * prev.dy < .81f) out.turn = std::min(out.turn, s);
            ++out.count;
        }
        walked += length;
        a = b;
    }
    return out;
}

struct Obstruction {
    float distance = 100.f;
    Conflict reason = Conflict::None;
    float speed = 0;
    bool passable = false;
};

// Transition from actual lateral position, not the last commanded offset.
// Check the diagonal as well as the destination lane. A car already drawing
// alongside from behind can cut off the diagonal before the shift completes.
Obstruction Inspect(const Corridor& road, const VehiclePose& pose, const std::vector<DynamicObstacle>& obstacles,
                    bool hurry, const WhiskerReadings& rays, float shift) {
    Obstruction hit;
    if (road.count < 2) return hit;
    const auto& start = road.samples[0];
    float initial = (pose.x - start.p.x) * start.dy - (pose.y - start.p.y) * start.dx;
    float transition = std::clamp(7.f + .35f * pose.forwardSpeedMps, 7.f, 16.f);
    if (shift != 0) {
        bool left = shift < 0;
        float inner = left ? rays.frontLeftInnerDist : rays.frontRightInnerDist;
        float outer = left ? rays.frontLeftOuterDist : rays.frontRightOuterDist;
        if (inner < 5.5f || outer < 3.8f) return {std::min(inner, outer), Conflict::Wall};
        for (const auto& ob : obstacles) {
            if (std::fabs(ob.z - pose.z) > drive::kDeckTolerance) continue;
            float dx = ob.x - pose.x, dy = ob.y - pose.y;
            float ahead = dx * start.dx + dy * start.dy;
            float side = initial + dx * start.dy - dy * start.dx;
            float closing = ob.vx * start.dx + ob.vy * start.dy - pose.forwardSpeedMps;
            if (ahead <= 1.f && ahead + std::max(0.f, closing) * 1.2f >= -5.f &&
                std::fabs(side - shift) < pose.halfWidth + ob.radius + .4f) return {0.f, Conflict::Rear};
        }
    }
    for (int i = 1; i < road.count; ++i) {
        const auto& at = road.samples[i];
        if (at.distance > hit.distance + 7.f) break;
        // Estimate arrival along the turn, not along today's heading.
        float eta = at.distance / std::max(6.f, pose.forwardSpeedMps);
        float t = std::min(at.distance / transition, 1.f);
        float offset = initial + (shift - initial) * t * t * (3.f - 2.f * t);
        for (const auto& ob : obstacles) {
            if (std::fabs(ob.z - at.p.z) > drive::kDeckTolerance) continue;
            float along = ob.vx * at.dx + ob.vy * at.dy;
            float across = ob.vx * at.dy - ob.vy * at.dx;
            bool ped = ob.kind == ObstacleKind::Pedestrian;
            bool crossing = std::fabs(across) > std::max(2.f, 1.3f * std::fabs(along));
            bool walking = ped && std::hypot(ob.vx, ob.vy) > .5f;
            bool oncoming = !ped && !crossing && along < -1.0f;
            if ((crossing || walking) && eta > 2.5f) continue;
            float dx = ob.x - at.p.x, dy = ob.y - at.p.y;
            float fwd = dx * at.dx + dy * at.dy;
            float side = dx * at.dy - dy * at.dx - offset;
            float halfLength = ped ? ob.radius : std::max(2.2f, ob.radius * 2.f);
            float skew = std::fabs(ob.dirX * at.dy - ob.dirY * at.dx);
            float width = pose.halfWidth + (crossing ? halfLength : ob.radius + (halfLength - ob.radius) * skew)
                          + (ped ? .8f : .2f);
            if (oncoming) {
                // Predict head-on meeting point along the corridor (both cars closing toward each other).
                float predictedSide = side + across * std::min(eta, 2.0f);
                if (std::min(side, predictedSide) > width + .35f || std::max(side, predictedSide) < -(width + .35f)) {
                    continue;
                }
                float initialDist = at.distance + fwd;
                if (initialDist < 0.f) continue;
                float ourSpd = std::max(6.f, pose.forwardSpeedMps);
                float closingSpd = ourSpd - along;  // along < 0 -> sum of speeds
                float meetDist = initialDist * (ourSpd / std::max(1.f, closingSpd));
                float gap = std::max(0.f, meetDist - pose.halfLength - halfLength - (hurry ? 2.5f : 4.5f));
                if (gap < hit.distance) {
                    hit = {gap, Conflict::Traffic, 0.f, true};
                }
                continue;
            }
            if (crossing || ped) {
                if (std::fabs(side + across * eta) > width + std::fabs(across) * (hurry ? .15f : .35f)) continue;
                fwd += along * eta;
            } else {
                if (along > std::max(3.f, pose.forwardSpeedMps - 1.f)) continue;
                float predicted = side + across * std::min(eta, 1.f);
                if (std::min(side, predicted) > width || std::max(side, predicted) < -width) continue;
                // A fender next to the car isn't an obstacle straight ahead.
                if (at.distance <= 4 && std::fabs(side) >= width - .2f) continue;
            }
            float center = at.distance + fwd;
            if (std::fabs(fwd) > 1.1f || center < 1.8f) continue;
            float gap = center - pose.halfLength - (crossing ? ob.radius : halfLength);
            if (gap < hit.distance)
                hit = {gap, ped ? Conflict::Pedestrian : crossing ? Conflict::Crossing : Conflict::Traffic,
                       crossing || ped ? 0.f : std::max(0.f, along), !crossing && !walking && along >= -1.f};
        }
    }
    return hit;
}

} // namespace

void PlanTraffic(const VehiclePose& pose, const std::vector<RoadPoint>& lane, size_t hint,
                 const std::vector<DynamicObstacle>& obstacles, bool hurry, uint32_t nowMs, TrafficPlan& plan,
                 const WhiskerReadings& rays, float laneOffset) {
    auto road = Preview(pose, lane, hint);
    plan.nextMs = nowMs + 120;
    plan.evaluated = road.count >= 6;
    auto& trace = plan.trace;
    float previous = trace.shift;
    trace = {};
    trace.turnMeters = road.turn;
    trace.speedCap = 100.f;
    if (road.turn <= 10) plan.clearUntilMs = nowMs + 1800;
    plan.decision = road.turn <= 10 ? Decision::Commit : nowMs < plan.clearUntilMs ? Decision::Clear :
                    road.turn <= 32 ? Decision::Approach : Decision::Cruise;
    if (plan.decision == Decision::Approach)
        trace.speedCap = std::sqrt((hurry ? 110.f : 64.f) + 10.f * (road.turn - 10.f));
    // Score clear progress minus the lateral manoeuvre and merge cost.
    // Respect GTA SA road lane counts: prefer same-direction adjacent lanes over crossing into oncoming traffic.
    const auto& baseNode = road.count > 0 ? road.samples[0].p : RoadPoint{};
    const bool leftIsOncoming = (baseNode.oppositeLanes > 0u);
    const bool rightIsSameDir = (baseNode.forwardLanes >= 2u && baseNode.oppositeLanes > 0u) ||
                                (baseNode.forwardLanes >= 3u && baseNode.oppositeLanes == 0u && baseNode.laneOffset <= 0.5f);
    const bool singleLaneRamp = (baseNode.forwardLanes == 1u && baseNode.oppositeLanes == 0u);
    float width = (road.turn <= 32.f || singleLaneRamp) ? 2.f : 3.4f;
    float baseOff = std::fabs(laneOffset) < 0.05f ? 0.f : (baseNode.laneOffset * (laneOffset * 0.5f));
    float maxRightShift = rightIsSameDir ? std::min(3.8f, 6.8f - baseOff) : std::min(width, 4.5f - baseOff);
    float maxLeftShift = std::max(-width, -4.5f - baseOff);
    float offsets[] = {0.f, maxLeftShift, std::max(0.f, maxRightShift)};
    Obstruction hit;
    float best = 0;
    for (int i = 0; i < 3; ++i) {
        float shift = offsets[i];
        auto candidate = Inspect(road, pose, obstacles, hurry, rays, shift);
        if (i && (road.turn <= 10 || !plan.evaluated)) candidate = {0, Conflict::Bend};
        trace.freeMeters[i] = candidate.distance;
        trace.reason[i] = static_cast<uint32_t>(candidate.reason);
        float progress = std::min(2.f * (road.count - 1), candidate.distance);
        if (!i) {
            best = progress;
            hit = candidate;
            continue;
        }
        if (!hit.passable || progress < 12.f || shift == 0) continue;
        if (previous * shift < 0 && nowMs < plan.holdUntilMs) continue;
        // Penalize crossing into oncoming traffic when a legal same-direction lane exists on the right;
        // on a 2-lane road (no right lane), prefer passing left when oncoming is clear over mounting the curb.
        float laneRiskPenalty = 0.f;
        if (shift > 0.f) laneRiskPenalty = rightIsSameDir ? 0.f : 2.f;
        else if (shift < 0.f && leftIsOncoming && rightIsSameDir) laneRiskPenalty = 4.f;
        float score = progress - 1.5f * std::fabs(shift) - laneRiskPenalty;
        if (previous * shift > 0) score += nowMs < plan.holdUntilMs ? 4.f : 1.f;
        if (score > best) {
            best = score;
            trace.shift = shift;
        }
    }
    if (trace.shift != 0) {
        if (trace.shift * previous <= 0) plan.holdUntilMs = nowMs + 850;
        float free = trace.freeMeters[trace.shift < 0 ? 1 : 2];
        trace.speedCap = std::min(trace.speedCap, std::sqrt(16.f * (free - 2.f)));
        return;
    }
    if (hit.reason == Conflict::None) return;
    bool yield = hit.reason == Conflict::Crossing || hit.reason == Conflict::Pedestrian;
    // Reserve room on the far side before entering a blocked turn.
    float space = hit.distance - (hurry ? 2.f : 3.f);
    if (!yield && hit.speed < 1 && road.turn > 7 && road.turn < hit.distance && hit.distance < road.turn + 9)
        space = road.turn - 6.f;
    float cap = std::sqrt(hit.speed * hit.speed + (hurry ? 11.f : 8.f) * std::max(0.f, space));
    trace.speedCap = std::min(trace.speedCap, cap);
    plan.decision = yield ? Decision::Yield : Decision::Queue;
}

} // namespace askride
