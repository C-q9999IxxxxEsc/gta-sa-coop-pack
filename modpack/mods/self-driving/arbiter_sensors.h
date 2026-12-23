#pragma once
#include "trajectory_geometry.h"

namespace selfdrive::planning {

struct ArbiterSensors {
    Vec2 egoPos;
    float headingRad{}, egoSpeedMps{}, dt{};
    float commandedThrottle{}, expectedSpeedMps{};
    float clearAheadM{}, vehicleGapM = 1e6f;
    bool obliqueNpcLock{};
    bool allowManoeuvre = true;
};

struct FlowDiagnostics {
    bool hasViableForwardPath{};
    float bestPathClearanceM{}, headingErrorDeg{};
};

struct ThreadDiagnostics {
    bool hasArcOver2_5m{}, hasLateralBypass{};
    float bestArcLenM{};
};

// Keep the expensive part transforms at snapshot cadence. Test the latest
// measured ego pose against those boxes on every control tick.
class NearField {
    Vec3 origin_;
    SolidPart footprint_;
    std::vector<collision::Box2D> boxes_;
    std::vector<collision::Box2D> traffic_;
    std::vector<size_t> probeBoxes_;
    size_t firstVehicle_{};   // boxes_ from here on are parked vehicles
    bool complete_{};
public:
    void Refresh(const WorldSnapshot&);
    ArbiterSensors Sense(const Vehicle&, float dt) const;
    ThreadDiagnostics ProbeForward(const Vehicle&, const AxlePhysics&, float margin) const;
    float OpenRoad(Vec3 position, float heading) const;
};

FlowDiagnostics DiagnoseFlow(const WorldSnapshot&, const DrivingPlan&);

} // namespace selfdrive::planning
