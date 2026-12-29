#pragma once
#include "trajectory_planning.h"
#include <cstddef>

namespace selfdrive::planning::blood {
// This is an in-process i686 C ABI, not a wasm module. Borrowed slices are
// (pointer, element count). No C++ containers or pointers escape a call.
static_assert(sizeof(void*) == 4 && sizeof(PathPoint) == 24 && offsetof(PathPoint, distanceM) == 20);
static_assert(sizeof(TrajectorySample) == 48 && offsetof(TrajectorySample, speedMps) == 20);
struct Profile {
    uint32_t kind;
    float target, brake, stop;
};
struct Ceiling {
    float speed, corner, minX, maxX, minY, maxY;
};
struct Limits {
    uint32_t profile;
    float stop, brake, cornerBrake, accel, drag;
    double poweredGravity, gravity;
};
static_assert(sizeof(Limits) == 40 && offsetof(Limits, poweredGravity) == 24);
struct Projection {
    float station, distance, alignment;
    uint32_t index;
};
static_assert(sizeof(Profile) == 16 && sizeof(Ceiling) == 24 && sizeof(Projection) == 16);
static_assert(static_cast<int>(SpeedProfileKind::EmergencyStop) == 5);

struct Leg {
    Vec2 start, axis;
    float length, from, to, minX, maxX, minY, maxY;
};
struct Weights {
    Vec2 origin;
    float left, delta, desired, horizon, progress, speed, stuck, lane, opposing, comfort, tracking, skid, cutoff;
    uint32_t hard;
    float emergency;
    uint32_t terminal;
    float tail;
};
struct Trial {
    float offset, error, slip, clear;
    uint32_t profile, blocked, people;
};
struct Verdict {
    float margin, drift;
    uint32_t violations, rank;
};
struct Choice {
    uint32_t rank, violations;
    float cost, gap, time;
    uint32_t braking, hold;
};
static_assert(sizeof(Leg) == 44 && sizeof(Weights) == 76 && sizeof(Trial) == 28);
static_assert(sizeof(Verdict) == 16 && sizeof(Choice) == 28 && sizeof(DesirabilityScore) == 36);
static_assert(kInfeasibleEmpty == 1 && kInfeasibleStatic == 2 && kInfeasibleTracking == 8 &&
              kInfeasibleTerminalStop == 16);

struct Body { Vec2 center, right, half; };
struct Obstacle {
    Body body;
    float z;
    uint32_t pedestrian;
    Vec2 hard, soft;
    float reach, motion;
};
struct Gaps {
    float nominal, hard, soft;
    uint32_t skip; // 0 checked, 1 outside swept reach, 2 different deck
};
static_assert(sizeof(Body) == 24 && sizeof(Obstacle) == 56 && sizeof(Gaps) == 16);

struct Feedback {
    float direction, speed, cap, reference, acceleration, steering, crossTrack, heading, lock, slew;
    float previousSteer, dt, previousSpeed, previousAccel, disturbance, integral, limit;
    uint32_t observe;
};
struct Command {
    float target, feedforward, steering, disturbance;
    uint32_t stop;
};
static_assert(sizeof(Feedback) == 72 && sizeof(Command) == 20);

static_assert(sizeof(PredictedPose) == 36 && offsetof(PredictedPose, sigmaLongM) == 24);
static_assert(sizeof(UncertaintyParams) == 116 && offsetof(UncertaintyParams, headingRateRadS) == 104);
enum class ForecastKind : uint32_t { Parked, Queued, Lane, Turn, Unaligned, Standing, Walking };
enum class Tick : uint32_t { Invalid, Fresh, Reset, Reroute, Replan, Preview };
extern "C" {
void sd_uncertainty(PredictedPose*, size_t, ForecastKind, const UncertaintyParams*);
uint32_t sd_demand(const PathPoint*, size_t, const Ceiling*, size_t, const Limits*, uint32_t cursor,
                   float station, float velocity, float grade, float* net);
void sd_clearances(const Body*, float z, float roadZ, float travel, const Obstacle*, size_t, Gaps*, size_t);
void sd_follow(const Feedback*, Command*);
void sd_score(const TrajectorySample*, size_t, const Leg*, size_t, const Weights*, const Trial*, DesirabilityScore*,
              Verdict*);
int sd_select(const Choice*, size_t);
Tick sd_schedule(int car, int priorCar, uint32_t now, uint32_t lastTick, uint32_t planned, uint32_t interval,
                 uint32_t cached, uint32_t rerouted, uint32_t changed);
uint32_t sd_mode(uint32_t thread, float speed, float expected, float dt, float throttle, float clear, uint32_t viable,
                 float heading, float* missed);
uint32_t sd_profiles(uint32_t follow, uint32_t stop, float length, float destination, float cruise, float speed,
                     float normal, float emergency, float leaderStop, float leaderSpeed, Profile*, size_t);
void sd_envelope(const PathPoint*, size_t, Ceiling*, size_t, float target, float brake, float stop, float grip,
                 float comfort, double gravity);
uint32_t sd_project(const PathPoint*, size_t, const Ceiling*, size_t, float x, float y, float fx, float fy,
                    Projection*);
}
} // namespace selfdrive::planning::blood
