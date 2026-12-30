#pragma once
// The planner, written in Rust: src/app/ffi.rs and records.rs. Change both sides together.
#include <cstddef>
#include <cstdint>
#include <memory>

#include "drive/RoadGeometry.h"
#include "game/game_sa.h"

namespace selfdrive {

// Tunables in settings.rs. The INI can change these.
struct PlannerSettings {
    bool hardPredictedCollisions = false;
    bool hardStaticObstacles = true;
    bool hardTrackingCutoff = true;
    float previousTailPenalty = 0.03f;
    float laneCenteringWeight = 0.25f;
    float opposingLaneWeight = 3.0f;
    float dynamicRiskBufferM = 0.55f;
    float dynamicRiskWeight = 4.5f;
    float comfortWeight = 0.025f;
    float speedWeight = 4.0f;
    float progressWeight = 12.0f;
    float staticBufferWeight = 1.0f;
    uint32_t replanIntervalMs = 75;
    float horizonSec = 1.85f;
    float predictionRangeM = 100.0f;
    float normalSpeedMps = 25.0f;
    float hurrySpeedMps = 45.0f;
    float corneringGrip = 0.70f;
    float maxAccelerationMps2 = 9.0f;
    float roadsideSearchM = 6.5f;
    float roadsideCandidateOffsetM = 2.0f;
    float hardVehicleMarginM = 0.15f;
    float hardPedMarginM = 0.40f;
    float followCrossTrackGain = 0.80f;
    float followHeadingGain = 1.05f;
    float followSpeedKp = 3.8f;
};

namespace planner {

struct Driver;
struct Scan;  // the snapshot being taken

struct Bounds {
    sa::CVector min, max;
};

// Everything is in GTA's own units.
struct Body {
    int32_t handle = -1, model = 0;
    sa::CVector position, right, forward, up, velocity, spin;
    Bounds bounds;  // zero without a collision model
};

struct Gear {
    float maxVelocity{}, changeUp{}, changeDown{};
};

struct Handling {
    float brake = -1.f, brakeBias = -1.f, traction = -1.f, tractionLoss = -1.f, tractionBias = -1.f;
    float steeringLock = -1.f, drag = -1.f, engineAcceleration = -1.f, engineInertia = -1.f;
    float maxVelocity{}, maxReverseVelocity{};
    Gear gears[6];
    uint32_t flags{};
    uint8_t drive{}, gearCount{};
};

struct Vehicle {
    Body body;
    Handling handling;
    int32_t status{};
    float steer{}, gas{}, brake{}, inertiaRatio{}, inertiaSmooth = 1.f;
    uint8_t gear{};
    bool bike{}, automobile{}, neutralHandling{}, hasDriver{}, player{};
};

struct Sphere {
    sa::CVector center;
    float radius;
    uint32_t surface;
};

struct Box {
    Bounds bounds;
    uint32_t surface;
};

struct Collision {
    const Sphere* spheres{};
    const Box* boxes{};
    const int16_t (*vertices)[3]{};
    const uint16_t (*triangles)[4]{};
    uint16_t sphereCount{}, boxCount{}, triangleCount{};
};

struct Trip {
    const drive::RoadPoint* route;
    size_t routeLength;
    float reach;
    uint32_t revision;  // changes with the route
    float targetX, targetY;
    const PlannerSettings* settings;
    uint32_t nowMs;
    bool hurry;
    bool force;  // plan now, without the last plan
    void* context;
    void (*scan)(void* context, Scan* scan);  // calls the sd_add functions for everything around
    float (*ground)(sa::CVector point);       // height below a point, or NaN
};

struct Pedals {
    float steer{}, gas{}, brake{}, targetSpeed{}, lateralError{};
    bool handbrake{};
};

enum class Activity : uint8_t { Cruise, Crawl, Manoeuvre, Push };

// For the HUD and live tests.
struct State {
    uint32_t candidates, contacts, actors, objects, plannedMs;
    float targetSpeed;
    uint8_t profile, family;
    Activity activity;
    bool active, feasible;
};

// How something is drawn, see view.rs.
enum class Paint : uint8_t { Drive, Brake, Reverse, Option, Rejected, Actor, Forecast, Solid, Count };

// In the world: a line, or an area with its corners in order.
struct Mark {
    sa::CVector points[4];
    uint8_t corners;
    Paint paint;
};

static_assert(sizeof(drive::RoadPoint) == 20 && sizeof(PlannerSettings) == 96 && sizeof(Body) == 104 &&
              sizeof(Handling) == 124 && sizeof(Vehicle) == 260 && sizeof(Sphere) == 20 && sizeof(Box) == 28 &&
              sizeof(Collision) == 24 && sizeof(Trip) == 48 && sizeof(Pedals) == 24 && sizeof(State) == 32 && sizeof(Mark) == 52);

extern "C" {
Driver* sd_new();
void sd_free(Driver*);
void sd_change_route(Driver*);
void sd_was_ignored(Driver*);  // the car never got the last pedals
void sd_step(Driver*, const Trip*, const Vehicle* ego, Pedals* out);
void sd_state(const Driver*, State* out);
void sd_view(const Driver*, uint8_t overlay, uint32_t nowMs, void* context, void (*draw)(void* context, const Mark*));

void sd_add_vehicle(Scan*, const Vehicle*);
void sd_add_person(Scan*, const Body*, bool player);
void sd_add_object(Scan*, const Body*, bool building, bool moves, const Collision*);
void sd_objects_full(Scan*);
}

struct Free {
    void operator()(Driver* driver) const { sd_free(driver); }
};
using DriverPtr = std::unique_ptr<Driver, Free>;

}  // namespace planner
}  // namespace selfdrive
