// Batch replay of one continuous drive. The controls observed at the end of
// each game tick are the ones applied during that tick. Only --measured-*
// uses future motion, for offline diagnosis of prediction drift.
#include "vehicle_physics.h"
#include "world_snapshot.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <fcntl.h>
#include <io.h>
#include <limits>
#include <string_view>
#include <vector>

namespace {
struct Point { double x, y, z; };
static_assert(sizeof(Point) == 3*sizeof(double));

// Experimental grade along the predicted heading. Read ONLY the GPS polyline
// available at rollout start, including when a later frame revises the route.
double RoadGrade(const std::vector<Point>& road, const askride::planning::VehicleState& state,
                 double fallback) {
    double best = std::numeric_limits<double>::infinity(), grade = fallback;
    for (size_t i=1; i<road.size(); ++i) {
        const auto& a = road[i-1];
        const auto& b = road[i];
        const double dx = b.x-a.x, dy = b.y-a.y, len2 = dx*dx+dy*dy;
        if (len2 == 0) continue;
        const double x = state.x-a.x, y = state.y-a.y;
        const double f = std::clamp((x*dx+y*dy)/len2, 0., 1.);
        const double d2 = (x-f*dx)*(x-f*dx)+(y-f*dy)*(y-f*dy);
        if (d2 >= best) continue;
        grade = (b.z-a.z)*(-dx*std::sin(state.headingRad)+dy*std::cos(state.headingRad))/len2;
        best = d2;
    }
    return grade;
}
} // namespace

int main(int argc, char** argv) {
    using namespace askride::planning;
    const bool axles = argc > 1 && std::string_view(argv[argc-1]) == "--axles";
    if (axles) --argc;
    if (argc > 2) return 2;
    const std::string_view mode = argc > 1 ? argv[1] : "";
    const bool surface = mode == "--measured-surface" || mode == "--route-surface";
    const bool route = mode == "--route-grade" || mode == "--route-surface";
    const bool measured = mode == "--measured-grade" || mode == "--measured-surface";
    const bool measuredSpeed = mode == "--measured-speed";
    if (axles && measuredSpeed) return 2;
    if (mode != "" && mode != "--flat" && !measured && !route && !measuredSpeed)
        return 2;
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    uint8_t hasTransmission{};
    double handling[13]{}, gearValues[18]{};
    int32_t transmission[3]{};
    if (std::fread(&hasTransmission, sizeof(hasTransmission), 1, stdin) != 1 ||
        std::fread(handling, sizeof(handling), 1, stdin) != 1 ||
        std::fread(transmission, sizeof(transmission), 1, stdin) != 1 ||
        std::fread(gearValues, sizeof(gearValues), 1, stdin) != 1) return 1;
    VehicleProfile profile;
    if (handling[0] > 0) profile.wheelbaseM = static_cast<float>(handling[0]);
    if (handling[1] != 0) profile.rearAxleYM = static_cast<float>(handling[1]);
    if (handling[2] > 0) profile.steeringLockRad = static_cast<float>(handling[2]);
    if (handling[3] > 0) profile.brakeCoefficient = static_cast<float>(handling[3]);
    if (handling[4] >= 0) profile.brakeBias = static_cast<float>(handling[4]);
    if (handling[5] > 0) profile.tractionMultiplier = static_cast<float>(handling[5]);
    if (handling[6] > 0) profile.tractionLoss = static_cast<float>(handling[6]);
    if (handling[7] > 0) profile.tractionBias = static_cast<float>(handling[7]);
    if (handling[8] >= 0) profile.dragMultiplier = static_cast<float>(handling[8]);
    if (hasTransmission) {
        profile.engineAcceleration = static_cast<float>(handling[9]);
        profile.engineInertia = static_cast<float>(handling[10]);
        profile.maxVelocityMps = static_cast<float>(handling[11]);
        profile.maxReverseVelocityMps = static_cast<float>(handling[12]);
        profile.driveType = transmission[0];
        profile.gearCount = transmission[1];
        profile.boostMultiplier = transmission[2];
        for (size_t i = 0; i < profile.transmissionGears.size(); ++i)
            profile.transmissionGears[i] = {static_cast<float>(gearValues[i*3]),
                                            static_cast<float>(gearValues[i*3+1]),
                                            static_cast<float>(gearValues[i*3+2])};
    }
    struct Tick {
        double ms, dt, x, y, heading, speed, yaw, steer, gas, brake, handbrake, z;
        double right, gear, front, rear, pitchGrade, inertiaRatio, inertiaSmooth;
    };
    static_assert(sizeof(Tick) == 19*sizeof(double));
    struct Command { double dt, steer, gas, brake, handbrake; };
    static_assert(sizeof(Command) == 5*sizeof(double));
    std::vector<std::vector<Command>> inputs;
    std::vector<Tick> ticks;
    std::vector<std::vector<Point>> roads;
    Tick t;
    while (auto bytes = std::fread(&t, 1, sizeof(t), stdin)) {
        if (bytes != sizeof(t)) return 1;
        ticks.push_back(t);
        uint32_t commands;
        if (std::fread(&commands, sizeof(commands), 1, stdin) != 1 || commands > 1024) return 1;
        auto& interval = inputs.emplace_back(commands);
        if (commands && std::fread(interval.data(), sizeof(Command), commands, stdin) != commands) return 1;
        if (interval.empty()) interval.push_back({t.dt, t.steer, t.gas, t.brake, t.handbrake});
        if (route) {
            uint32_t count;
            if (std::fread(&count, sizeof(count), 1, stdin) != 1 || count > 21) return 1;
            auto& points = roads.emplace_back(count);
            if (count && std::fread(points.data(), sizeof(Point), count, stdin) != count) return 1;
        }
    }
    auto physics = AdmiralPhysics();
    auto axlePhysics = WithVehicleProfile(AdmiralAxlePhysics(), profile);
    physics.wheelbaseM = axlePhysics.vehicle.wheelbaseM;
    physics.rearAxleYM = axlePhysics.vehicle.rearAxleYM;
    physics.steeringLockRad = axlePhysics.vehicle.steeringLockRad;
    physics.brakeGainMps2 = axlePhysics.vehicle.brakeGainMps2;
    physics.brakeLimitMps2 = axlePhysics.vehicle.brakeLimitMps2;
    physics.dragPerM = axlePhysics.vehicle.dragPerM;
    auto freeRolling = physics;
    freeRolling.coastLossMpsPerTick = freeRolling.dragPerM = 0;
    std::vector<double> grades;
    for (size_t i = 0; i < ticks.size(); ++i) {
        const auto& start = ticks[i];
        // Estimate grade from the last wheelbase of travel. Shorter histories
        // have less influence so suspension bounce at launch is not a hill.
        size_t past = i;
        double travel = 0;
        while (past && travel < physics.wheelbaseM && start.ms-ticks[past].ms < 1000) {
            const auto& a = ticks[past-1];
            const auto& b = ticks[past];
            travel += std::hypot(b.x-a.x, b.y-a.y);
            --past;
        }
        grades.push_back((start.z-ticks[past].z) / std::max(travel,physics.wheelbaseM)
                         * (start.speed < 0 ? -1 : 1));
        // Fill only the missing part of the wheelbase with the oldest
        // available pitch. At launch this precedes acceleration-induced tilt.
        if (axles && travel < physics.wheelbaseM)
            grades.back() += (1-travel/physics.wheelbaseM)*ticks[past].pitchGrade;
    }
    for (size_t i = 0; i < ticks.size(); ++i) {
        const auto& start = ticks[i];
        auto initialGrip = [&](double code, double brakeShare, double gripShare) {
            if (code >= 0) return Grip(int(code));
            // Legacy recordings have no wheel telemetry. Infer lock only
            // when the starting brake demand exceeds static traction.
            return start.speed != 0 && start.brake*axlePhysics.vehicle.brakeGainMps2*brakeShare >
                   axlePhysics.gripMps2*gripShare
                ? Grip::Locked : Grip::Rolling;
        };
        AxleState state{{start.x, start.y, start.heading, start.speed, start.yaw},
                        start.right, int(start.gear),
                        initialGrip(start.front, axlePhysics.frontBrakeShare, axlePhysics.frontGripShare),
                        initialGrip(start.rear, 1-axlePhysics.frontBrakeShare, 1-axlePhysics.frontGripShare)};
        state.inertiaRatio = start.inertiaRatio;
        state.inertiaSmooth = start.inertiaSmooth;
        double previousGrade = grades[i];
        for (size_t j = i + 1; j < ticks.size(); ++j) {
            const auto& end = ticks[j];
            double grade = grades[i];
            if (mode == "--flat") grade = 0;
            if (measured) grade = grades[j];
            if (measuredSpeed) {
                // Bypass longitudinal dynamics. The integrator translates at
                // end-of-step speed; steering and yaw still run open loop.
                state.speedMps = end.speed;
                static_cast<VehicleState&>(state) = SimulateVehicle(state, {.steerRad=end.steer}, freeRolling, end.dt);
            }
            for (const auto& cmd : inputs[j]) {
                if (measuredSpeed) break;
                if (route) grade = RoadGrade(roads[i], state, grades[i]);
                ControlInput input{cmd.steer, cmd.gas, cmd.brake, cmd.handbrake != 0, grade};
                // Diagnostic: apply longitudinal forces to speed along the
                // slope. ds/dXY = sec(pitch). Project the resulting travel
                // back to the map, leaving the yaw response model unchanged.
                const double sec = surface ? std::hypot(1., grade) : 1.;
                auto next = state;
                if (surface) next.speedMps *= std::hypot(1., previousGrade);
                if (axles) {
                    auto p = axlePhysics;
                    p.vehicle.gravityMps2 *= sec;
                    p.poweredGradeMps2 *= sec;
                    next = SimulateAxles(next, input, p, cmd.dt);
                } else {
                    auto p = physics;
                    p.gravityMps2 *= sec;
                    static_cast<VehicleState&>(next) = SimulateVehicle(next, input, p, cmd.dt);
                }
                if (surface) {
                    next.x = state.x + (next.x-state.x)/sec;
                    next.y = state.y + (next.y-state.y)/sec;
                    next.speedMps /= sec;
                }
                state = next;
                previousGrade = grade;
            }
            double result[]{state.x, state.y, state.headingRad, state.speedMps};
            if (std::fwrite(result, sizeof(result), 1, stdout) != 1) return 1;
            if (end.ms - start.ms >= 3000) break;
        }
    }
    return std::ferror(stdin) || std::fflush(stdout) != 0;
}
