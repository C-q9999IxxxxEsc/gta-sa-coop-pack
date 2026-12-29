#pragma once
#include "trajectory_planning.h"
#include <cstddef>

namespace selfdrive::planning::blood {
// This is an in-process i686 C ABI, not a wasm module. Borrowed slices are
// (pointer, element count). No C++ containers or pointers escape a call.
static_assert(sizeof(void*) == 4 && sizeof(PathPoint) == 24 && offsetof(PathPoint, distanceM) == 20);
static_assert(sizeof(TrajectorySample) == 48 && offsetof(TrajectorySample, speedMps) == 20);
struct Profile { uint32_t kind; float target, brake, stop; };
struct Ceiling { float speed, corner, minX, maxX, minY, maxY; };
struct Projection { float station, distance, alignment; uint32_t index; };
static_assert(sizeof(Profile) == 16 && sizeof(Ceiling) == 24 && sizeof(Projection) == 16);
static_assert(static_cast<int>(SpeedProfileKind::EmergencyStop) == 5);

enum class Tick : uint32_t { Invalid, Fresh, Reset, Reroute, Replan, Preview };
extern "C" {
Tick sd_schedule(int car, int priorCar, uint32_t now, uint32_t lastTick, uint32_t planned, uint32_t interval,
                 uint32_t cached, uint32_t rerouted, uint32_t changed);
uint32_t sd_mode(uint32_t thread, float speed, float expected, float dt, float throttle, float clear,
                 uint32_t viable, float heading, float* missed);
uint32_t sd_profiles(uint32_t follow, uint32_t stop, float length, float destination, float cruise, float speed,
                     float normal, float emergency, float leaderStop, float leaderSpeed, Profile*, size_t);
void sd_envelope(const PathPoint*, size_t, Ceiling*, size_t, float target, float brake, float stop,
                 float grip, float comfort, double gravity);
uint32_t sd_project(const PathPoint*, size_t, const Ceiling*, size_t, float x, float y, float fx, float fy, Projection*);
}
} // namespace selfdrive::planning::blood
