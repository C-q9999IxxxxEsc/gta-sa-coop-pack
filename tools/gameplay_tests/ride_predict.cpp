// Offline pipe harness for native 32-bit WorldPrediction evaluation and viewer export.
// Keeps the caller-side sliding history window strictly outside PredictWorld.
#include "planner_runtime.h"
#include "ride_packet.h"

#include <chrono>
#include <cstdio>
#include <deque>
#include <fcntl.h>
#include <io.h>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace {
using namespace selfdrive::planning;

template<class T> void Write(const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    std::fwrite(&v, sizeof(T), 1, stdout);
}

void RunBatch(RideReader in) {
    if (in.Get<uint32_t>() != 3) throw std::runtime_error("unsupported prediction packet version");
    uint8_t modelCount = in.Get<uint8_t>();
    if (!modelCount || modelCount > 16) throw std::runtime_error("invalid model count");
    std::vector<PredictionModel> models(modelCount);
    for (uint8_t i = 0; i < modelCount; ++i) models[i] = static_cast<PredictionModel>(in.Get<uint8_t>());

    PredictionConfig baseCfg;
    baseCfg.horizonSec = in.Get<float>();
    baseCfg.dtSec = in.Get<float>();
    baseCfg.maxRangeM = in.Get<float>();
    baseCfg.includeEgoAsLeader = in.Get<uint8_t>() != 0;
    baseCfg.forecastStops = in.Get<uint8_t>() != 0;
    baseCfg.forecastTurns = in.Get<uint8_t>() != 0;
    if (in.Get<uint8_t>()) {
        baseCfg.uncertainty = in.Get<UncertaintyParams>();
    }
    uint32_t stride = std::max<uint32_t>(1, in.Get<uint32_t>());
    uint32_t frameCount = in.Get<uint32_t>();
    const auto stopLines = in.StopLines();

    static_assert(sizeof(PredictedPose) == 9 * 4);

    // Caller-side sliding history window (kept strictly outside PredictWorld).
    std::deque<WorldSnapshot> historyStorage;
    std::vector<const WorldSnapshot*> historyPtrs;
    historyPtrs.reserve(selfdrive::kPlannerHistory);

    for (uint32_t fi = 0; fi < frameCount; ++fi) {
        WorldSnapshot cur = in.World(/*trafficOnly=*/true);
        cur.stopLines = stopLines;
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
        while (historyStorage.size() > selfdrive::kPlannerHistory) historyStorage.pop_front();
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
