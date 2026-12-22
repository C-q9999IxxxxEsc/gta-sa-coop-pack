#pragma once
// Owning values only. No game pointers, borrowed buffers, previous plans or driver decisions.
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace selfdrive::planning {

struct Vec2 { float x{}, y{}; };
struct Vec3 { float x{}, y{}, z{}; };

// Anything lower above the ground passes under the car or its wheels climb it. The tallest road
// curbs in San Andreas are about .32 m, and a car settles up to .1 m on its springs.
constexpr float kStepHeightM = .45f;
struct Bounds { Vec3 min, max; }; // local +X right, +Y forward, +Z up

struct Pose {
    Vec3 position;
    float headingRad{}; // zero north, positive left
    Vec3 right{1, 0, 0}, forward{0, 1, 0}, up{0, 0, 1};
};

struct Motion {
    Pose pose;
    Vec3 velocityMps, angularVelocityRadS;
    float SpeedMps() const { return std::hypot(velocityMps.x, velocityMps.y); }
};

struct Model {
    int modelId{};
    std::string name;
    std::optional<Bounds> bounds;
};

struct TransmissionGear {
    float maxVelocityMps{}, changeUpMps{}, changeDownMps{};
};

struct VehicleProfile : Model {
    int subclass{};
    float massKg{};
    std::optional<float> wheelbaseM, steeringLockRad, estimatedRadiusM;
    std::optional<float> rearAxleYM; // local +Y forward, typically negative
    std::optional<float> maxBrakingMps2, maxLateralMps2;
    std::optional<float> tractionMultiplier, tractionLoss, tractionBias, brakeCoefficient, brakeBias;
    // Runtime-converted tHandlingData/cTransmission values. Engine acceleration
    // uses GTA's internal units; gear speeds are converted to metres per second.
    std::optional<float> dragMultiplier, engineAcceleration, engineInertia;
    std::optional<float> maxVelocityMps, maxReverseVelocityMps;
    std::optional<int> driveType, gearCount, boostMultiplier;
    std::array<TransmissionGear, 6> transmissionGears{};
};

struct NavigationHint {
    int link{}, lane{};
    std::optional<Vec2> anchor;
    std::optional<Vec2> direction; // stored link direction; travel may be + or - this
    int forwardLanes{}, oppositeLanes{}; // relative to stored direction; 0 if unknown
    float medianHalfWidthM{}; // half-median offset from GTA width byte (width / 16 m)
};

struct Vehicle {
    int handle{};
    VehicleProfile profile;
    Motion motion;
    float steerRad{}, gas{}, brake{}, health{};
    bool hasDriver{}, siren{};
    bool playerDriven{}; // never pushed aside
    int status{};
    int gear{-1};
    float transmissionInertiaRatio{}, transmissionAccelSmooth{1.f};
    std::vector<NavigationHint> autopilotHints; // possibly stale
    bool staticObstacle{}; // classification for this snapshot, from ActorTracker

    bool IsParked() const {
        return staticObstacle || ((!hasDriver || status == 4 /* STATUS_ABANDONED */) && motion.SpeedMps() < .25f);
    }
};

struct Pedestrian {
    int handle{};
    Model model;
    Motion motion;
    bool player{};
};

struct SolidPart {
    Vec3 center, half;
    float yaw{};
};

struct WorldObject {
    Model model;
    Pose pose;
    int entityType{};
    bool collisionEnabled{};
    std::optional<Vec3> velocityMps;
    std::optional<std::vector<SolidPart>> solids;
};

struct Lane {
    int index{}, direction{}; // +1 along the directed link, -1 opposite
    Vec2 anchor;
    float offsetM{};
};

struct RoadLink {
    uint32_t destinationId{};
    Vec3 end;
    int linkId{};
    float lengthM{};
    std::optional<Vec2> direction;
    std::optional<std::vector<Lane>> lanes;
};

struct Waypoint {
    uint32_t nodeId{};
    Vec3 position;
    uint32_t assetFlags{};
    std::string classHint;
    int trafficLevel{};
    std::optional<float> widthM, speedLimitMps;
    std::vector<RoadLink> exits;

    const RoadLink* LinkTo(uint32_t id) const {
        for (const auto& link : exits)
            if (link.destinationId == id) return &link;
        return nullptr;
    }
};

struct RoadMatch {
    uint32_t segmentIndex{}; // original recording index, not an index into the trimmed preview
    Vec3 projected;
    float fraction{}, distanceXYM{}, lateralM{}, elevationErrorM{};
};

struct RoadAhead {
    uint32_t routeVersion{}, revision{};
    Vec2 target;
    float reach{};
    std::optional<RoadMatch> match;
    std::vector<Waypoint> waypoints; // first point starts the matched segment
    bool truncated{};
    std::optional<float> availableM;
};

struct Coverage {
    float vehiclesM{}, pedestriansM{}, objectsM{};
    bool objectsAtCapacity{};
};

struct WorldSnapshot {
    std::string runId;
    uint32_t frame{}, gameMs{}, elapsedMs{};
    std::optional<uint32_t> deltaMs;
    Vehicle ego;
    RoadAhead road;
    std::vector<Vehicle> vehicles;
    std::vector<Pedestrian> pedestrians;
    std::vector<WorldObject> objects;
    std::optional<std::array<float, 7>> raysM;
    Coverage coverage;
};

} // namespace selfdrive::planning
