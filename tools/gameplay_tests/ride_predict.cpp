// Offline pipe harness for native 32-bit WorldPrediction evaluation and viewer export.
// Keeps the caller-side sliding history window strictly outside PredictWorld.
#include "world_prediction.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <io.h>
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
        if (left < sizeof(T)) throw std::runtime_error("short prediction packet");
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

    Vehicle ReadVehicle() {
        Vehicle v;
        v.handle = Get<int32_t>();
        v.profile.modelId = Get<int32_t>();
        v.profile.bounds = Optional<Bounds>();
        v.profile.wheelbaseM = Optional<float>();
        v.motion = Get<Motion>();
        v.steerRad = Get<float>();
        v.gas = Get<float>();
        v.brake = Get<float>();
        v.health = Get<float>();
        v.hasDriver = Get<uint8_t>() != 0;
        v.siren = Get<uint8_t>() != 0;
        v.status = Get<int32_t>();
        auto nh = Get<uint32_t>();
        if (nh > 16) throw std::runtime_error("too many hints");
        v.autopilotHints.reserve(nh);
        for (uint32_t i = 0; i < nh; ++i) {
            NavigationHint h;
            h.link = Get<int32_t>();
            h.lane = Get<int32_t>();
            h.anchor = Optional<Vec2>();
            h.direction = Optional<Vec2>();
            h.forwardLanes = Get<int32_t>();
            h.oppositeLanes = Get<int32_t>();
            h.medianHalfWidthM = Get<float>();
            v.autopilotHints.push_back(h);
        }
        return v;
    }

    WorldSnapshot ReadSnapshot() {
        static_assert(sizeof(Motion) == 19 * 4 && sizeof(Bounds) == 6 * 4);
        WorldSnapshot w;
        w.frame = Get<uint32_t>();
        w.gameMs = Get<uint32_t>();
        w.elapsedMs = Get<uint32_t>();
        w.deltaMs = Optional<uint32_t>();
        w.ego = ReadVehicle();
        auto nv = Get<uint32_t>();
        if (nv > 4096) throw std::runtime_error("too many vehicles");
        w.vehicles.reserve(nv);
        for (uint32_t i = 0; i < nv; ++i) w.vehicles.push_back(ReadVehicle());
        auto np = Get<uint32_t>();
        if (np > 4096) throw std::runtime_error("too many pedestrians");
        w.pedestrians.reserve(np);
        for (uint32_t i = 0; i < np; ++i) {
            Pedestrian p;
            p.handle = Get<int32_t>();
            p.model.modelId = Get<int32_t>();
            p.model.bounds = Optional<Bounds>();
            p.motion = Get<Motion>();
            p.player = Get<uint8_t>() != 0;
            w.pedestrians.push_back(std::move(p));
        }
        return w;
    }
};

template<class T> void Write(const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    std::fwrite(&v, sizeof(T), 1, stdout);
}

void RunBatch(Reader in) {
    if (in.Get<uint32_t>() != 1) throw std::runtime_error("unsupported prediction packet version");
    uint8_t modelCount = in.Get<uint8_t>();
    if (!modelCount || modelCount > 16) throw std::runtime_error("invalid model count");
    std::vector<PredictionModel> models(modelCount);
    for (uint8_t i = 0; i < modelCount; ++i) models[i] = static_cast<PredictionModel>(in.Get<uint8_t>());

    PredictionConfig baseCfg;
    baseCfg.horizonSec = in.Get<float>();
    baseCfg.dtSec = in.Get<float>();
    baseCfg.maxRangeM = in.Get<float>();
    baseCfg.includeEgoAsLeader = in.Get<uint8_t>() != 0;
    if (in.Get<uint8_t>()) {
        baseCfg.uncertainty = in.Get<UncertaintyParams>();
    }
    uint32_t stride = std::max<uint32_t>(1, in.Get<uint32_t>());
    uint32_t frameCount = in.Get<uint32_t>();

    static_assert(sizeof(PredictedPose) == 9 * 4);

    // Caller-side sliding history window (kept strictly outside PredictWorld).
    constexpr size_t kMaxHistory = 20;
    std::deque<WorldSnapshot> historyStorage;
    std::vector<const WorldSnapshot*> historyPtrs;
    historyPtrs.reserve(kMaxHistory);

    for (uint32_t fi = 0; fi < frameCount; ++fi) {
        WorldSnapshot cur = in.ReadSnapshot();
        if (fi % stride == 0) {
            historyPtrs.clear();
            for (const auto& h : historyStorage) historyPtrs.push_back(&h);
            Write(cur.frame);
            for (auto m : models) {
                PredictionConfig cfg = baseCfg;
                cfg.model = m;
                const auto t0 = std::chrono::steady_clock::now();
                WorldPrediction pred = PredictWorld(cur, historyPtrs, cfg);
                const auto t1 = std::chrono::steady_clock::now();
                float micros = std::chrono::duration<float, std::micro>(t1 - t0).count();
                Write(micros);
                Write(static_cast<uint32_t>(pred.actors.size()));
                for (const auto& a : pred.actors) {
                    Write(static_cast<uint8_t>(a.kind));
                    Write(static_cast<int32_t>(a.handle));
                    Write(static_cast<int32_t>(a.modelId));
                    Write(static_cast<int32_t>(a.status));
                    Write(static_cast<uint8_t>(a.hasDriver ? 1 : 0));
                    Write(a.initialSpeedMps);
                    Write(static_cast<uint8_t>(a.modes.size()));
                    for (const auto& mode : a.modes) {
                        Write(mode.probability);
                        Write(mode.flags);
                        Write(static_cast<uint32_t>(mode.samples.size()));
                        std::fwrite(mode.samples.data(), sizeof(PredictedPose), mode.samples.size(), stdout);
                    }
                }
            }
        }
        historyStorage.push_back(std::move(cur));
        while (historyStorage.size() > kMaxHistory) historyStorage.pop_front();
    }
    if (in.left != 0) throw std::runtime_error("trailing bytes in prediction packet");
    std::fflush(stdout);
}

} // namespace

int main() try {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    uint32_t size = 0;
    while (std::fread(&size, sizeof(size), 1, stdin) == 1) {
        if (!size || size > 256u * 1024u * 1024u) throw std::runtime_error("bad batch size");
        std::vector<char> buf(size);
        if (std::fread(buf.data(), 1, size, stdin) != size) throw std::runtime_error("short batch");
        RunBatch({buf.data(), buf.size()});
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "ride_predict: %s\n", e.what());
    return 1;
}
