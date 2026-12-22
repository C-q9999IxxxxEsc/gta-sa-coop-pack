// Open-loop replay: evaluate the live planner at each recorded pose.
#include "ride_planner.h"

#include <cstdio>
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
    if (in.Get<uint32_t>() != 4) throw std::runtime_error("unsupported trajectory packet version");
    uint8_t predModelRaw = in.Get<uint8_t>();
    const float desiredSpeedMps = in.Get<float>(); // zero keeps the shipped speed
    bool usePrevPlan = in.Get<uint8_t>() != 0;
    uint32_t stride = std::max<uint32_t>(1, in.Get<uint32_t>());
    uint32_t frameCount = in.Get<uint32_t>();

    auto schedule = selfdrive::ReadSchedule(in, static_cast<PredictionModel>(predModelRaw));
    // Each input is a planning observation. An elapsed interval keeps the previous
    // tail eligible; forcing a refresh disables it for the comparison benchmark.
    for (auto& entry : schedule) {
        if (desiredSpeedMps > 0.f) entry.config.trajectory.desiredSpeedMps = desiredSpeedMps;
        entry.config.replanIntervalMs = 0;
    }
    auto settings = schedule.begin();

    static_assert(sizeof(TrajectorySample) == 12 * 4);

    selfdrive::PlannerRuntimeState state;
    for (uint32_t fi = 0; fi < frameCount; ++fi) {
        if (settings + 1 != schedule.end() && (settings + 1)->index == fi) ++settings;
        auto cur = in.World();
        const auto frame = cur.frame;
        const auto ego = cur.ego;
        selfdrive::PlannerTiming timing;
        // The revision is stable across trimmed previews of the same route.
        const auto tick = selfdrive::StepPlanner(ego, [&] { return std::move(cur); }, cur.road.revision,
                                                settings->hurry, settings->config, state, cur.gameMs,
                                                !usePrevPlan, false, &timing);
        if (!tick.replanned) throw std::runtime_error("invalid ego in trajectory packet");
        // Stride only limits output. Skipping observations would change the supervisor's state.
        if (fi % stride == 0) {
            const auto& plan = state.plan;
            Write(frame);
            Write(timing.predictionUs);
            Write(timing.planningUs);
            Write(static_cast<uint8_t>(state.supervisor.Mode()));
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
        }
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
