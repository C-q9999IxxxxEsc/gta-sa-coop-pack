// Deterministic FLOW workloads. Measure stages separately without GTA or a recording.
#include "trajectory_planning.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string_view>

namespace p = selfdrive::planning;
using Clock = std::chrono::steady_clock;

static p::WorldSnapshot Scene(int traffic) {
    p::WorldSnapshot w;
    auto& car = w.ego;
    car.handle = 1;
    car.profile.modelId = 445;
    car.profile.bounds = p::Bounds{{-1.14f, -2.93f, -.99f}, {1.15f, 2.61f, .87f}};
    car.profile.wheelbaseM = 3.48f;
    car.profile.steeringLockRad = .5236f;
    car.profile.rearAxleYM = -1.74f;
    car.motion.velocityMps.y = 12.f;
    car.hasDriver = true;
    car.status = 3;
    w.road.match = p::RoadMatch{};
    w.road.availableM = 120.f;
    w.road.truncated = true;
    for (unsigned i = 0; i < 4; ++i) {
        p::Waypoint wp;
        wp.nodeId = i + 1;
        wp.position.y = i * 40.f;
        if (i < 3) {
            p::RoadLink link;
            link.destinationId = i + 2;
            link.end.y = wp.position.y + 40.f;
            link.linkId = i + 1;
            link.lengthM = 40.f;
            link.direction = p::Vec2{0, 1};
            link.lanes = std::vector<p::Lane>{{0, 1, {0, wp.position.y + 20.f}, 0}};
            wp.exits.push_back(link);
        }
        w.road.waypoints.push_back(wp);
    }
    for (int i = 0; i < traffic; ++i) {
        auto other = car;
        other.handle = i + 2;
        other.motion.pose.position = {(i % 2 ? -1.f : 1.f) * (4.f + 4.f * (i % 6 / 2)), 4.f + 10.f * (i / 6), 0};
        other.motion.velocityMps.y = 5.f;
        w.vehicles.push_back(other);
    }
    return w;
}

int main(int argc, char** argv) {
    // Keep the historical benchmark workload stable across tuning changes.
    p::TrajectoryConfig settings;
    if (argc == 1) settings.desiredSpeedMps = 18.f;
    else if (argc != 2 || std::string_view(argv[1]) != "--default-speed") return 2;
    for (int traffic : {0, 36}) {
        auto world = Scene(traffic);
        std::vector<double> times[5];
        int selected = -1;
        size_t count = 0;
        for (int i = -20; i < 301; ++i) {
            auto a = Clock::now();
            auto pred = p::PredictWorld(world, {});
            auto b = Clock::now();
            auto paths = p::GenerateLocalPaths(world, {});
            auto c = Clock::now();
            auto trials = p::GenerateTrajectories(world, pred, paths, settings);
            auto d = Clock::now();
            auto plan = p::EvaluateTrajectories(world, pred, std::move(trials), settings);
            auto e = Clock::now();
            if (!plan.Output().valid || (i >= 0 && (plan.selectedIndex != selected || plan.candidates.size() != count)))
                return 1;
            count = plan.candidates.size();
            selected = plan.selectedIndex;
            if (i < 0) continue;
            int k = 0;
            for (auto elapsed : {b - a, c - b, d - c, e - d, e - a})
                times[k++].push_back(std::chrono::duration<double, std::micro>(elapsed).count());
        }
        std::printf("%.1f m/s, %d actors, index %d of %zu; median us predict/paths/rollout/evaluate/total:",
                    settings.desiredSpeedMps, traffic, selected, count);
        for (auto& t : times) {
            std::sort(t.begin(), t.end());
            std::printf(" %.1f", t[t.size() / 2]);
        }
        std::puts("");
    }
}
