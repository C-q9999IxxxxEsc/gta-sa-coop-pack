// Offline pipe adapter for the 32-bit native planner. No I/O or timing in the algorithm itself.
#include "path_generation.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <io.h>
#include <stdexcept>
#include <type_traits>

namespace {
using namespace askride::planning;

// Little-endian, length-prefixed frames. See encode() in ride_paths.py.
struct Reader {
    const char* data;
    size_t left;

    template<class T> T Get() {
        static_assert(std::is_trivially_copyable_v<T>);
        if (left < sizeof(T)) throw std::runtime_error("short frame");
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

    template<class T, class F> std::vector<T> List(F read) {
        auto n = Get<uint32_t>();
        if (n > 65536 || n > left) throw std::runtime_error("bad list length");
        std::vector<T> result;
        result.reserve(n);
        while (n--) result.push_back(read());
        return result;
    }

    Model Shape() { return {Get<int>(), Text(), Optional<Bounds>()}; }

    Vehicle Car() {
        Vehicle v;
        v.handle = Get<int>();
        auto& p = v.profile;
        static_cast<Model&>(p) = Shape();
        p.subclass = Get<int>();
        p.massKg = Get<float>();
        for (auto* field : {&p.wheelbaseM, &p.steeringLockRad, &p.estimatedRadiusM, &p.maxBrakingMps2,
                            &p.maxLateralMps2, &p.tractionMultiplier, &p.tractionLoss, &p.tractionBias,
                            &p.brakeCoefficient, &p.brakeBias, &p.rearAxleYM}) *field = Optional<float>();
        v.motion = Get<Motion>();
        v.steerRad = Get<float>();
        v.gas = Get<float>();
        v.brake = Get<float>();
        v.health = Get<float>();
        v.hasDriver = Get<uint8_t>();
        v.siren = Get<uint8_t>();
        v.status = Get<int>();
        v.autopilotHints = List<NavigationHint>([&] {
            return NavigationHint{Get<int>(), Get<int>(), Optional<Vec2>(), Optional<Vec2>(),
                                  Get<int>(), Get<int>(), Get<float>()};
        });
        return v;
    }

    RoadLink Link() {
        RoadLink link{Get<uint32_t>(), Get<Vec3>(), Get<int>(), Get<float>(), Optional<Vec2>(), {}};
        if (Get<uint8_t>()) link.lanes = List<Lane>([&] { return Get<Lane>(); });
        return link;
    }

    WorldSnapshot World() {
        static_assert(sizeof(Motion) == 19*4 && sizeof(Pose) == 13*4 && sizeof(RoadMatch) == 8*4 &&
                      sizeof(Lane) == 5*4 && sizeof(Bounds) == 6*4);
        WorldSnapshot w;
        w.runId = Text();
        w.frame = Get<uint32_t>();
        w.gameMs = Get<uint32_t>();
        w.elapsedMs = Get<uint32_t>();
        w.deltaMs = Optional<uint32_t>();
        w.ego = Car();
        auto& road = w.road;
        road.routeVersion = Get<uint32_t>();
        road.revision = Get<uint32_t>();
        road.target = Get<Vec2>();
        road.reach = Get<float>();
        road.match = Optional<RoadMatch>();
        road.waypoints = List<Waypoint>([&] {
            return Waypoint{Get<uint32_t>(), Get<Vec3>(), Get<uint32_t>(), Text(), Get<int>(),
                            Optional<float>(), Optional<float>(), List<RoadLink>([&] { return Link(); })};
        });
        road.truncated = Get<uint8_t>();
        road.availableM = Optional<float>();
        w.vehicles = List<Vehicle>([&] { return Car(); });
        w.pedestrians = List<Pedestrian>([&] {
            return Pedestrian{Get<int>(), Shape(), Get<Motion>(), Get<uint8_t>() != 0};
        });
        w.objects = List<WorldObject>([&] {
            WorldObject o{Shape(), Get<Pose>(), Get<int>(), Get<uint8_t>() != 0, Optional<Vec3>()};
            if (Get<uint8_t>()) o.solids=List<SolidPart>([&]{return Get<SolidPart>();});
            return o;
        });
        w.raysM = Optional<std::array<float, 7>>();
        w.coverage = {Get<float>(), Get<float>(), Get<float>(), Get<uint8_t>() != 0};
        if (left) throw std::runtime_error("unexpected frame bytes");
        return w;
    }
};

template<class T> void Write(T value) { std::fwrite(&value, sizeof(value), 1, stdout); }

void Run(Reader in) {
    if (in.Get<uint32_t>() != 4) throw std::runtime_error("unsupported packet version");
    auto algorithm=in.Get<uint8_t>();
    PathGenerator generate = algorithm==1 ? GenerateSplinePaths : GeneratePaths;
    GenerationConfig cfg;
    for (auto* field : {&cfg.previewSeconds, &cfg.minPreviewM, &cfg.maxPreviewM, &cfg.spacingM, &cfg.lateralStepM,
                        &cfg.transitionM[0], &cfg.transitionM[1], &cfg.transitionM[2], &cfg.steerRateRadS,
                        &cfg.turnDegrees[0], &cfg.turnDegrees[1], &cfg.turnDegrees[2], &cfg.turnDegrees[3],
                        &cfg.shiftDegrees[0], &cfg.shiftDegrees[1], &cfg.avoidDegrees,
                        &cfg.clearanceM, &cfg.roadsideM, &cfg.localPreviewM})
        if (auto overrideValue = in.Optional<float>()) *field = *overrideValue;
    const auto world = in.World();
    const auto start = std::chrono::steady_clock::now();
    Lattice lattice;
    if (algorithm==2) lattice=BuildLattice(world,cfg);
    else lattice.paths=generate(world,cfg);
    const auto& paths=lattice.paths;
    const auto duration = std::chrono::steady_clock::now() - start;
    Write(world.frame);
    Write(std::chrono::duration<float, std::micro>(duration).count());
    Write(uint32_t(paths.size()));
    static_assert(sizeof(PathPoint) == 6*4);
    for (const auto& p : paths) {
        Write(static_cast<int>(p.id.family));
        Write(p.id.maneuver);
        Write(p.id.lane);
        Write(p.id.lateralStep);
        Write(p.id.transition);
        Write(p.lateralOffsetM);
        Write(p.transitionM);
        Write(p.maxAbsCurvaturePerM);
        Write(p.staticGapM);
        Write(p.trafficGapM);
        Write(uint8_t(p.trafficOverlap));
        Write(uint32_t(p.points.size()));
        std::fwrite(p.points.data(), sizeof(PathPoint), p.points.size(), stdout);
    }
    if (algorithm==2) {
        static_assert(sizeof(LatticeNode)==12 && sizeof(LatticeEdge)==12 && sizeof(SolidPart)==28);
        Write(uint32_t(lattice.nodes.size()));
        Write(uint32_t(lattice.edges.size()));
        Write(uint32_t(lattice.obstacles.size()));
        for (auto node : lattice.nodes) Write(node);
        for (auto edge : lattice.edges) Write(edge);
        for (auto box : lattice.obstacles) Write(box);
    }
    std::fflush(stdout);
}
} // namespace

int main() try {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    uint32_t size;
    while (std::fread(&size, sizeof(size), 1, stdin)) {
        if (!size || size > 16 * 1024 * 1024) throw std::runtime_error("bad packet length");
        std::vector<char> packet(size);
        if (std::fread(packet.data(), 1, size, stdin) != size) throw std::runtime_error("short packet");
        Run({packet.data(), size});
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "ride_paths: %s\n", e.what());
    return 1;
}
