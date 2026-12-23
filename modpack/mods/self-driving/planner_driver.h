#pragma once

#include "config.h"
#include "planner_runtime.h"
#include "../../../src/client/shared/api/RoadGeometry.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace drive {
struct Api;
}

namespace selfdrive {

namespace sa {
struct CPed;
struct CVehicle;
}

class RideRecorder;

enum class RideDriveMode : uint8_t {
    HoldStopped = 0,
    DrivingNormal,
    DrivingHurry,
    PulledOver,
};

// Who drives. After a takeover the planner keeps planning for the recording but no longer steers.
// The values are stored in recordings.
enum class Takeover : uint8_t { None = 0, ManualInput = 3, Shortcut = 4 };

struct DriveTarget {
    float x{};
    float y{};
    bool valid{};
};

struct PlannerVehiclePose {
    float x{};
    float y{};
    float z{};
    float fwdX{};
    float fwdY{1.f};
    float fwdZ{};
    float rightX{1.f};
    float rightY{};
    float speedMps{};
    float forwardSpeedMps{};
    float halfLength{2.45f};
};

struct WhiskerReadings {
    float frontRange{18.f};
    float rearRange{6.5f};
    float frontCenterDist{18.f};
    float frontLeftInnerDist{15.f};
    float frontRightInnerDist{15.f};
    float frontLeftOuterDist{10.f};
    float frontRightOuterDist{10.f};
    float rearLeftDist{6.5f};
    float rearRightDist{6.5f};
};

// The GPS keeps the route stable. The driver follows its latest one.
struct PlannerDriverState {
    uint32_t lastRoutePlanMs{};
    bool hasRoute{};               // false: a straight line until the GPS has one
    drive::RoadPoint routeTarget{};
    float routeReach{-1.f};
    uint32_t routeSinceMs{};       // unchanged while the GPS stays on one route
    std::vector<drive::RoadPoint> route;
    PlannerRuntimeState planner;
};

struct PlannerStepResult {
    bool usingDirectPhysics{};
    bool usingGpsRoute{};
    bool usingPlanner{};
    float steerAngle{};
    float gasPedal{};
    float brakePedal{};
    bool handbrake{};
    float targetSpeedMps{};
    uint32_t plannerCandidates{};
    uint32_t plannerActors{};
    uint32_t plannerObjects{};
    uint32_t plannerContactRisks{};
    uint8_t plannerStatus{};
    uint8_t plannerSelectedProfile{255};
    uint8_t plannerSelectedPathFamily{255};
    float plannerSelectedTargetSpeedMps{};
    float plannerLateralErrorM{};
    Takeover takeover{};
};

bool IsDrivableGroundHit(float hitNormalZ, float hitZ, float vehicleZ, bool isVehicleEntity);

// Whether both are one route: points passed are dropped, and come back when the car goes back along it. More may
// also appear at the far end.
bool ContinuesRoute(const std::vector<drive::RoadPoint>& current, const std::vector<drive::RoadPoint>& next);

// The route ends at a closed road and the car is there: at its end, or held up just before it.
bool AtClosedRoad(const PlannerDriverState& state, drive::RoadPoint position, float speedMps);

void ResetPlannerDriverState(PlannerDriverState& state);

// Without usingDirectPhysics in the result, the car did not take the command and the trip must end.
PlannerStepResult TickLivePlannerDriver(sa::CVehicle* vehicle, int vehicleHandle, RideDriveMode mode,
                                        const DriveTarget& target,
                                        const Config& config, RideRecorder* recorder,
                                        PlannerDriverState& state, const drive::Api* driveApi,
                                        uint32_t nowMs, bool forceRouteRefresh,
                                        Takeover takeover = Takeover::None);

}  // namespace selfdrive
