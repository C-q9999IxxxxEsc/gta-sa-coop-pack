// Offline native 32-bit harness for full PredictWorld -> GeneratePaths -> GenerateTrajectories -> EvaluateTrajectories.
#include "trajectory_planning.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <io.h>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace {
using namespace askride::planning;

struct Reader {
    const char* data;
    size_t left;

    template<class T> T Get() {
        static_assert(std::is_trivially_copyable_v<T>);
        if (left < sizeof(T)) throw std::runtime_error("short trajectory packet");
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
                            &p.brakeCoefficient, &p.brakeBias, &p.rearAxleYM}) *field = Optional<float>();
        p.dragMultiplier = Optional<float>();
        p.engineAcceleration = Optional<float>();
        p.engineInertia = Optional<float>();
        p.maxVelocityMps = Optional<float>();
        p.maxReverseVelocityMps = Optional<float>();
        p.driveType = Optional<int32_t>();
        p.gearCount = Optional<int32_t>();
        p.boostMultiplier = Optional<int32_t>();
        for (auto& gear : p.transmissionGears) gear = Get<TransmissionGear>();
        v.motion = Get<Motion>();
        v.steerRad = Get<float>();
        v.gas = Get<float>();
        v.brake = Get<float>();
        v.health = Get<float>();
        v.hasDriver = Get<uint8_t>() != 0;
        v.siren = Get<uint8_t>() != 0;
        v.status = Get<int32_t>();
        v.gear = Get<int32_t>();
        v.transmissionInertiaRatio = Get<float>();
        v.transmissionAccelSmooth = Get<float>();
        v.autopilotHints = List<NavigationHint>([&] {
            return NavigationHint{Get<int32_t>(), Get<int32_t>(), Optional<Vec2>(), Optional<Vec2>(),
                                  Get<int32_t>(), Get<int32_t>(), Get<float>()};
        });
        return v;
    }

    RoadLink Link() {
        RoadLink link{Get<uint32_t>(), Get<Vec3>(), Get<int32_t>(), Get<float>(), Optional<Vec2>(), {}};
        if (Get<uint8_t>()) link.lanes = List<Lane>([&] { return Get<Lane>(); });
        return link;
    }

    WorldSnapshot ReadSnapshot() {
        static_assert(sizeof(Motion) == 19 * 4 && sizeof(Pose) == 13 * 4 && sizeof(RoadMatch) == 8 * 4 &&
                      sizeof(Lane) == 5 * 4 && sizeof(Bounds) == 6 * 4 && sizeof(SolidPart) == 7 * 4);
        WorldSnapshot w;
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
            return Waypoint{Get<uint32_t>(), Get<Vec3>(), Get<uint32_t>(), Text(), Get<int32_t>(),
                            Optional<float>(), Optional<float>(), List<RoadLink>([&] { return Link(); })};
        });
        road.truncated = Get<uint8_t>() != 0;
        road.availableM = Optional<float>();
        w.vehicles = List<Vehicle>([&] { return Car(); });
        w.pedestrians = List<Pedestrian>([&] {
            return Pedestrian{Get<int32_t>(), Shape(), Get<Motion>(), Get<uint8_t>() != 0};
        });
        w.objects = List<WorldObject>([&] {
            WorldObject o{Shape(), Get<Pose>(), Get<int32_t>(), Get<uint8_t>() != 0, Optional<Vec3>()};
            if (Get<uint8_t>()) o.solids = List<SolidPart>([&] { return Get<SolidPart>(); });
            return o;
        });
        return w;
    }
};

template<class T> void Write(const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    std::fwrite(&v, sizeof(T), 1, stdout);
}

void RunBatch(Reader in) {
    if (in.Get<uint32_t>() != 1) throw std::runtime_error("unsupported trajectory packet version");
    uint8_t trajModelRaw = in.Get<uint8_t>();
    uint8_t predModelRaw = in.Get<uint8_t>();
    float horizonSec = in.Get<float>();
    float dtSec = in.Get<float>();
    float desiredSpeedMps = in.Get<float>();
    bool usePrevPlan = in.Get<uint8_t>() != 0;
    bool allowOccupiedBypass = in.Get<uint8_t>() != 0;
    bool checkTerminalStop = in.Get<uint8_t>() != 0;
    uint32_t stride = std::max<uint32_t>(1, in.Get<uint32_t>());
    uint32_t frameCount = in.Get<uint32_t>();

    PredictionConfig predCfg;
    predCfg.model = static_cast<PredictionModel>(predModelRaw);
    predCfg.horizonSec = std::max(4.0f, horizonSec + 0.5f);
    predCfg.dtSec = 0.20f;
    predCfg.maxRangeM = 85.0f;

    GenerationConfig pathCfg;
    pathCfg.allowOccupiedBypass = allowOccupiedBypass;
    pathCfg.localPreviewM = 56.f;
    pathCfg.minPreviewM = 42.f;

    TrajectoryConfig trajCfg;
    trajCfg.model = static_cast<TrajectoryModel>(trajModelRaw);
    trajCfg.horizonSec = horizonSec;
    trajCfg.dtSec = dtSec;
    trajCfg.desiredSpeedMps = desiredSpeedMps;
    trajCfg.checkTerminalStop = checkTerminalStop;

    static_assert(sizeof(TrajectorySample) == 12 * 4);

    constexpr size_t kMaxHistory = 20;
    std::deque<WorldSnapshot> historyStorage;
    std::vector<const WorldSnapshot*> historyPtrs;
    historyPtrs.reserve(kMaxHistory);
    std::optional<DrivingPlan> prevPlan;

    for (uint32_t fi = 0; fi < frameCount; ++fi) {
        WorldSnapshot cur = in.ReadSnapshot();
        if (fi % stride == 0) {
            const AxlePhysics physics = WithVehicleProfile(AdmiralAxlePhysics(), cur.ego.profile);
            historyPtrs.clear();
            for (const auto& h : historyStorage) historyPtrs.push_back(&h);

            auto t0 = std::chrono::steady_clock::now();
            auto pred = PredictWorld(cur, historyPtrs, predCfg);
            auto t1 = std::chrono::steady_clock::now();
            auto paths = GenerateLocalPaths(cur, pathCfg);
            if (paths.empty()) {
                auto fan = GeneratePaths(cur, pathCfg);
                for (auto& fp : fan) {
                    if (fp.id.family == PathFamily::Straighten ||
                        (fp.id.family == PathFamily::Turn && std::abs(fp.id.maneuver) <= 2)) {
                        paths.push_back(std::move(fp));
                    }
                }
            }
            auto t2 = std::chrono::steady_clock::now();
            const DrivingPlan* prevPtr = (usePrevPlan && prevPlan) ? &(*prevPlan) : nullptr;
            auto trajs = GenerateTrajectories(cur, pred, paths, trajCfg, physics, prevPtr);
            auto t3 = std::chrono::steady_clock::now();
            auto plan = EvaluateTrajectories(cur, pred, std::move(trajs), trajCfg);
            auto t4 = std::chrono::steady_clock::now();

            auto us = [](auto a, auto b) {
                return std::chrono::duration<float, std::micro>(b - a).count();
            };

            Write(cur.frame);
            Write(us(t0, t1));
            Write(us(t1, t2));
            Write(us(t2, t3));
            Write(us(t3, t4));
            Write(static_cast<uint8_t>(plan.status));
            Write(static_cast<int32_t>(plan.selectedIndex));
            Write(static_cast<uint32_t>(plan.candidates.size()));

            for (const auto& c : plan.candidates) {
                const auto& tr = c.trajectory;
                const auto& f = c.feasibility;
                const auto& sc = c.score;
                Write(static_cast<int32_t>(tr.pathId.family));
                Write(static_cast<int32_t>(tr.pathId.maneuver));
                Write(static_cast<uint8_t>(tr.profile));
                Write(tr.lateralOffsetM);
                Write(tr.targetSpeedMps);
                Write(tr.maxTrackingErrorM);
                Write(static_cast<int32_t>(tr.skiddingSteps));
                Write(f.violations);
                Write(f.minStaticClearanceM);
                Write(f.minDynamicClearanceM);
                Write(f.minUncClearanceM);
                Write(f.firstStaticCollisionS);
                Write(f.firstDynamicCollisionS);
                Write(static_cast<int32_t>(f.conflictActorHandle));
                Write(static_cast<uint8_t>(f.conflictActorKind));
                Write(f.terminalBrakeMarginM);
                Write(sc.progressCost);
                Write(sc.speedCost);
                Write(sc.laneCost);
                Write(sc.comfortCost);
                Write(sc.staticBufferCost);
                Write(sc.dynamicRiskCost);
                Write(sc.totalCost);
                Write(static_cast<uint32_t>(tr.samples.size()));
                std::fwrite(tr.samples.data(), sizeof(TrajectorySample), tr.samples.size(), stdout);
            }
            if (usePrevPlan) prevPlan = std::move(plan);
        }
        // Only keep vehicles/pedestrians/ego in history (no heavy static objects needed for PredictWorld!)
        cur.objects.clear();
        cur.objects.shrink_to_fit();
        cur.road.waypoints.clear();
        historyStorage.push_back(std::move(cur));
        while (historyStorage.size() > kMaxHistory) historyStorage.pop_front();
    }
    if (in.left != 0) throw std::runtime_error("trailing bytes in trajectory packet");
    std::fflush(stdout);
}

} // namespace

int main() try {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    uint32_t size = 0;
    while (std::fread(&size, sizeof(size), 1, stdin) == 1) {
        if (!size || size > 512u * 1024u * 1024u) throw std::runtime_error("bad batch size");
        std::vector<char> buf(size);
        if (std::fread(buf.data(), 1, size, stdin) != size) throw std::runtime_error("short batch");
        RunBatch({buf.data(), buf.size()});
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "ride_trajectories: %s\n", e.what());
    return 1;
}
