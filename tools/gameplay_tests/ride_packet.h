#pragma once
// Little-endian input for the offline native tools. See ride_packet.py.
#include "world_snapshot.h"

#include <cstring>
#include <stdexcept>
#include <type_traits>

namespace selfdrive::planning {

struct RideReader {
    const char* data;
    size_t left;

    template<class T> T Get() {
        static_assert(std::is_trivially_copyable_v<T>);
        if (left < sizeof(T)) throw std::runtime_error("short ride packet");
        T value;
        std::memcpy(&value, data, sizeof(T));
        data += sizeof(T);
        left -= sizeof(T);
        return value;
    }

    template<class T> std::optional<T> Optional() {
        if (Get<uint8_t>()) return Get<T>();
        return {};
    }

    std::string Text() {
        auto n = Get<uint32_t>();
        if (n > left) throw std::runtime_error("short string");
        std::string s(data, n);
        data += n;
        left -= n;
        return s;
    }

    template<class T, class F> std::vector<T> List(F read, uint32_t limit = 65536) {
        auto n = Get<uint32_t>();
        if (n > limit || n > left) throw std::runtime_error("bad list length");
        std::vector<T> result;
        result.reserve(n);
        while (n--) result.push_back(read());
        return result;
    }

    Model Shape() { return {Get<int32_t>(), Text(), Optional<Bounds>()}; }

    Vehicle Car() {
        Vehicle v;
        v.handle = Get<int32_t>();
        auto& p = v.profile;
        static_cast<Model&>(p) = Shape();
        p.subclass = Get<int32_t>();
        p.massKg = Get<float>();
        for (auto* field : {&p.wheelbaseM, &p.steeringLockRad, &p.estimatedRadiusM, &p.maxBrakingMps2,
                            &p.maxLateralMps2, &p.tractionMultiplier, &p.tractionLoss, &p.tractionBias,
                            &p.brakeCoefficient, &p.brakeBias, &p.rearAxleYM, &p.dragMultiplier,
                            &p.engineAcceleration, &p.engineInertia, &p.maxVelocityMps, &p.maxReverseVelocityMps})
            *field = Optional<float>();
        p.driveType = Optional<int32_t>();
        p.gearCount = Optional<int32_t>();
        p.boostMultiplier = Optional<int32_t>();
        p.transmissionGears = Get<decltype(p.transmissionGears)>();
        v.motion = Get<Motion>();
        v.steerRad = Get<float>();
        v.gas = Get<float>();
        v.brake = Get<float>();
        v.health = Get<float>();
        v.hasDriver = Get<uint8_t>() != 0;
        v.siren = Get<uint8_t>() != 0;
        v.playerDriven = Get<uint8_t>() != 0;
        v.status = Get<int32_t>();
        v.gear = Get<int32_t>();
        v.transmissionInertiaRatio = Get<float>();
        v.transmissionAccelSmooth = Get<float>();
        v.autopilotHints = List<NavigationHint>([&] {
            return NavigationHint{Get<int32_t>(), Get<int32_t>(), Optional<Vec2>(), Optional<Vec2>(),
                                  Get<int32_t>(), Get<int32_t>(), Get<float>()};
        }, 16);
        return v;
    }

    RoadLink Link() {
        RoadLink link{Get<uint32_t>(), Get<Vec3>(), Get<int32_t>(), Get<float>(), Optional<Vec2>(), {}};
        if (Get<uint8_t>()) link.lanes = List<Lane>([&] { return Get<Lane>(); });
        return link;
    }

    std::vector<Waypoint> Nodes() {
        return List<Waypoint>([&] {
            return Waypoint{Get<uint32_t>(), Get<Vec3>(), Get<uint32_t>(), Text(), Get<int32_t>(),
                            Optional<float>(), Optional<float>(), List<RoadLink>([&] { return Link(); })};
        }, 200000);
    }

    std::vector<WorldObject> Objects() {
        return List<WorldObject>([&] {
            WorldObject o{Shape(), Get<Pose>(), Get<int32_t>(), Get<uint8_t>() != 0, Optional<Vec3>()};
            if (Get<uint8_t>()) o.solids = List<SolidPart>([&] { return Get<SolidPart>(); });
            return o;
        }, 200000);
    }

    std::vector<StopLine> StopLines() {
        static_assert(sizeof(StopLine) == 6 * 4);
        return List<StopLine>([&] { return Get<StopLine>(); });
    }

    template<class Frame> void Traffic(Frame& w) {
        w.frame = Get<uint32_t>();
        w.gameMs = Get<uint32_t>();
        w.elapsedMs = Get<uint32_t>();
        w.coverage = {Get<float>(), Get<float>(), Get<float>(), Get<uint8_t>() != 0};
        w.vehicles = List<Vehicle>([&] { return Car(); }, 4096);
        w.pedestrians = List<Pedestrian>([&] {
            return Pedestrian{Get<int32_t>(), Shape(), Get<Motion>(), Get<uint8_t>() != 0};
        }, 4096);
    }

    WorldSnapshot World(bool trafficOnly = false) {
        static_assert(sizeof(Motion) == 19 * 4 && sizeof(Pose) == 13 * 4 && sizeof(RoadMatch) == 8 * 4 &&
                      sizeof(Lane) == 5 * 4 && sizeof(Bounds) == 6 * 4 && sizeof(SolidPart) == 9 * 4 &&
                      sizeof(TransmissionGear) == 3 * 4);
        WorldSnapshot w;
        Traffic(w);
        w.deltaMs = Optional<uint32_t>();
        w.ego = Car();
        if (trafficOnly) return w;

        w.runId = Text();
        auto& road = w.road;
        road.routeVersion = Get<uint32_t>();
        road.revision = Get<uint32_t>();
        road.target = Get<Vec2>();
        road.reach = Get<float>();
        road.match = Optional<RoadMatch>();
        road.waypoints = Nodes();
        road.truncated = Get<uint8_t>() != 0;
        road.availableM = Optional<float>();
        w.objects = Objects();
        w.raysM = Optional<std::array<float, 7>>();
        return w;
    }
};

} // namespace selfdrive::planning
