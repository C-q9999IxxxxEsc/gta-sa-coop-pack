#include "arbiter_sensors.h"

namespace selfdrive::planning {
using namespace collision;
namespace {

// Clip the interval of signed travel along the car's forward axis against
// all four SAT axes. This measures bumper clearance even for oblique walls.
bool Corridor(const Box2D& car, const Box2D& box, float& lo, float& hi) {
    if (box.bottom > car.top || box.top < car.bottom + kStepHeightM) return false;
    const auto delta = box.center - car.center;
    for (Vec2 axis : {car.right, car.forward, box.right, box.forward}) {
        const float d = Dot(delta, axis), r = car.Radius(axis) + box.Radius(axis);
        const float v = Dot(car.forward, axis);
        if (std::abs(v) < 1e-5f) {
            if (std::abs(d) > r) return false;
        } else {
            const float a = (d - r) / v, b = (d + r) / v;
            lo = std::max(lo, std::min(a,b));
            hi = std::min(hi, std::max(a,b));
            if (lo > hi) return false;
        }
    }
    return true;
}

} // namespace

void NearField::Refresh(const WorldSnapshot& world) {
    origin_ = world.ego.motion.pose.position;
    footprint_ = BoundsToPart(world.ego.profile.bounds.value_or(DefaultEgoBounds()));
    boxes_ = ExtractStaticBoxes(world, 32.f, {}, footprint_, 26.f);
    rearTraffic_.clear();
    firstVehicle_ = boxes_.size();
    complete_ = !world.coverage.objectsAtCapacity;
    for (const auto& actor : world.vehicles) {
        const auto& pose = actor.motion.pose;
        auto& dst = actor.IsParked() ? boxes_ : rearTraffic_;
        dst.push_back(MakeFootprint(BoundsToPart(actor.profile.bounds.value_or(DefaultEgoBounds())),
                                    XY(pose.position)-XY(origin_), pose.headingRad, pose.position.z-origin_.z));
    }
    movingVehicles_ = rearTraffic_.size();
    for (const auto& actor : world.pedestrians) {
        const auto& pose = actor.motion.pose;
        const Bounds fallback{{-.35f,-.35f,-1.f},{.35f,.35f,1.f}};
        rearTraffic_.push_back(MakeFootprint(BoundsToPart(actor.model.bounds.value_or(fallback)),
                                             XY(pose.position)-XY(origin_), pose.headingRad, pose.position.z-origin_.z));
    }
    // At crawl speed even the outer corner of a 7 m turn only sweeps
    // a small subset of the boxes in the longer straight corridor.
    probeBoxes_.clear();
    const float reach = 9.f + footprint_.half.x + footprint_.half.y +
                        std::abs(footprint_.center.x) + std::abs(footprint_.center.y) +
                        2.f*std::abs(world.ego.profile.rearAxleYM.value_or(-2.f));
    for (size_t i = 0; i < boxes_.size(); ++i) {
        const auto& b = boxes_[i];
        if (std::abs(b.center.x) <= reach+b.half.x+b.half.y &&
            std::abs(b.center.y) <= reach+b.half.x+b.half.y)
            probeBoxes_.push_back(i);
    }
}

ArbiterSensors NearField::Sense(const Vehicle& ego, float dt) const {
    const auto& pose = ego.motion.pose;
    ArbiterSensors s;
    s.dt = dt;
    s.egoPos = XY(pose.position);
    s.headingRad = pose.headingRad;
    s.egoSpeedMps = ego.motion.SpeedMps();
    s.commandedThrottle = ego.gas;
    // Conservative free creep speed. Ordinary acceleration past 1.5 m/s
    // repays the deficit before a clean launch can become a snag.
    s.expectedSpeedMps = 1.5f * std::clamp(std::abs(ego.gas), 0.f, 1.f);
    s.clearAheadM = 24.f;
    s.clearBehindM = 10.f;
    s.allowUnstick = complete_;
    auto car = MakeFootprint(footprint_, s.egoPos-XY(origin_), pose.headingRad, pose.position.z-origin_.z);
    for (size_t i = 0; i < boxes_.size(); ++i) {
        const auto& b = boxes_[i];
        if (b.bottom > car.top || b.top < car.bottom + kStepHeightM) continue;
        s.initialFixedGapM = std::min(s.initialFixedGapM, car.Gap(b));
        // Touching something with the side leaves both directions free. Only an overlap at the
        // nose or tail blocks, and only that way.
        float lo = -10.f, hi = 24.f;
        auto body = car;
        if (car.Gap(b) <= 0.f) body.half.x = std::max(.1f, car.half.x + car.SideDepth(b) - .05f);
        if (!Corridor(body,b,lo,hi)) continue;
        const bool ahead = lo >= 0.f || (hi > 0.f && Dot(b.center-car.center,car.forward) > 0.f);
        if (ahead) s.clearAheadM = std::min(s.clearAheadM, std::max(0.f,lo));
        else s.clearBehindM = std::min(s.clearBehindM, std::max(0.f,-hi));
        if (i >= firstVehicle_ && ahead && lo < 6.f && Dot(car.forward,b.forward) < .5f)
            s.obliqueNpcLock = true;
    }
    auto touch = [&](const Box2D& b) {
        if (b.bottom <= car.top && b.top >= car.bottom + kStepHeightM) s.vehicleGapM = std::min(s.vehicleGapM, car.Gap(b));
    };
    for (size_t i = firstVehicle_; i < boxes_.size(); ++i) touch(boxes_[i]);
    for (size_t i = 0; i < movingVehicles_; ++i) touch(rearTraffic_[i]);
    // Straight clearance is diagnostic only. Retreats use swept forecasts.
    for (const auto& b : rearTraffic_) {
        float lo = -s.clearBehindM, hi = 0.f;
        auto body = car;
        if (car.Gap(b) <= 0.f) body.half.x = std::max(.1f, car.half.x + car.SideDepth(b) - .05f);
        if (Corridor(body,b,lo,hi) && Dot(b.center-car.center,car.forward) < 0.f) s.clearBehindM = -hi;
    }
    return s;
}

bool NearField::WallBeside(const Vehicle& ego, const AxlePhysics& physics, int side) const {
    // Sweep the body sideways by a turning radius. Ignore
    // traffic and parked cars: only fixed walls can justify a long back-out.
    const auto& pose = ego.motion.pose;
    auto body = MakeFootprint(footprint_, XY(pose.position)-XY(origin_), pose.headingRad, pose.position.z-origin_.z);
    std::swap(body.forward,body.right);
    std::swap(body.half.x,body.half.y);
    body.forward = body.forward * float(side);
    const float radius = float(physics.vehicle.wheelbaseM / std::tan(physics.vehicle.steeringLockRad));
    for (const auto i : probeBoxes_) {
        if (i >= firstVehicle_) break;
        float lo = 0.f, hi = radius;
        if (Corridor(body,boxes_[i],lo,hi) && lo > 0.f) return true;
    }
    return false;
}

bool NearField::RearOccupied(const Vehicle& ego) const {
    // The rollout permits sliding out of an initial overlap. Do not use
    // that allowance beside a person or against traffic at the tail.
    const auto& pose = ego.motion.pose;
    const auto car = MakeFootprint(footprint_, XY(pose.position)-XY(origin_), pose.headingRad, pose.position.z-origin_.z);
    for (size_t i = 0; i < rearTraffic_.size(); ++i) {
        const auto& b = rearTraffic_[i];
        if (b.bottom > car.top || b.top < car.bottom + kStepHeightM) continue;
        const bool person = i >= movingVehicles_;
        const float along = Dot(b.center-car.center,car.forward);
        if (along <= (person ? car.half.y : 0.f) && car.Gap(b) < (person ? .25f : .10f)) return true;
    }
    return false;
}

float NearField::OpenRoad(Vec3 position, float heading) const {
    auto car = MakeFootprint(footprint_, XY(position)-XY(origin_), heading, position.z-origin_.z);
    float open = 12.f;
    for (const auto& b : boxes_) {
        float lo = 0.f, hi = open;
        if (Corridor(car,b,lo,hi)) open = lo;
    }
    return open;
}

ThreadDiagnostics NearField::ProbeForward(const Vehicle& ego, const AxlePhysics& physics, float margin) const {
    // Geometric witnesses only. THREAD still checks its actual axle rollouts.
    ThreadDiagnostics result;
    const auto& pose = ego.motion.pose;
    const Vec2 pos = XY(pose.position)-XY(origin_), fwd = HeadingDir(pose.headingRad);
    const float z = pose.position.z-origin_.z;
    const auto initial = MakeFootprint(footprint_, pos, pose.headingRad, z);
    const float rear = float(physics.vehicle.rearAxleYM);
    const float maxK = float(std::tan(physics.vehicle.steeringLockRad) / physics.vehicle.wheelbaseM);
    for (int turn : {0, 1, -1, 2, -2, 3, -3}) {
        Vec2 axle = pos + fwd * rear;
        float h = pose.headingRad;
        for (int step = 1; step <= 14; ++step) {
            const float d = step * .5f;
            // Same 1.5 m steering ramp as the low-speed fan. An instant
            // lock can falsely report a bypass while the nose is wedged.
            const float k = maxK * turn / 3.f * std::min(1.f,(d-.25f)/1.5f);
            axle = axle + HeadingDir(h+.25f*k)*.5f;
            h += .5f*k;
            const Vec2 p = axle - HeadingDir(h)*rear;
            const auto car = MakeFootprint(footprint_, p, h, z);
            bool blocked = false;
            for (const size_t i : probeBoxes_) {
                const auto& b = boxes_[i];
                if (b.bottom > car.top || b.top < car.bottom + kStepHeightM) continue;
                const float allowed = AllowedGap(initial.Gap(b), i < firstVehicle_ ? margin : .12f);
                if (car.Gap(b) < allowed) {
                    blocked = true;
                    break;
                }
            }
            if (blocked) break;
            result.bestArcLenM = std::max(result.bestArcLenM,d);
            if (d > 2.5f) result.hasArcOver2_5m = true;
            if (d >= 4.f && std::abs(Dot(p-pos, RightOf(fwd))) > 1.f) result.hasLateralBypass = true;
        }
        if (result.bestArcLenM > 6.f && result.hasLateralBypass) break;
    }
    return result;
}

FlowDiagnostics DiagnoseFlow(const WorldSnapshot& world, const DrivingPlan& plan) {
    FlowDiagnostics result;
    if (world.road.waypoints.size() >= 2) {
        const auto& nodes = world.road.waypoints;
        const auto axis = XY(nodes[1].position)-XY(nodes[0].position);
        result.headingErrorDeg = WrapAngle(std::atan2(-axis.x,axis.y)-world.ego.motion.pose.headingRad)*57.29578f;
    }
    for (const auto& c : plan.candidates) {
        const auto& t = c.trajectory;
        if (!c.feasibility.Feasible() || t.samples.empty() || t.profile == SpeedProfileKind::ComfortStop ||
            t.profile == SpeedProfileKind::EmergencyStop || t.samples.back().speedMps <= .25f) continue;
        result.bestPathClearanceM = std::max(result.bestPathClearanceM, t.samples.back().distanceM);
    }
    result.hasViableForwardPath = result.bestPathClearanceM > 12.f;
    return result;
}

} // namespace selfdrive::planning
