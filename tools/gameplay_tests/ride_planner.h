#pragma once
#include "planner_runtime.h"
#include "ride_packet.h"

namespace selfdrive {

// ride_planner.py reads the same declarations for JSON validation. Bind the actual
// members by reference so renames and type changes fail the native build.
inline void ReadConfigOverrides(planning::RideReader& in, PlannerConfig& config) {
    auto count = in.Get<uint32_t>();
    if (count > 256) throw std::runtime_error("too many simulation config overrides");
    while (count--) {
        const auto key = in.Text();
        const float value = in.Get<float>();
        if (!std::isfinite(value)) throw std::runtime_error("non-finite config override: " + key);
        auto number = [&](float& field) { field = value; };
        auto boolean = [&](bool& field) {
            if (value != 0.f && value != 1.f) throw std::runtime_error("boolean config override must be 0 or 1: " + key);
            field = value != 0.f;
        };
#define FLOAT(member) if (key == #member) { number(config.member); continue; }
#define BOOL(member) if (key == #member) { boolean(config.member); continue; }
#include "ride_config.inc"
#undef BOOL
#undef FLOAT
        throw std::runtime_error("unknown simulation config override: " + key);
    }
}

struct ReplaySettings {
    uint32_t index;
    bool hurry;
    PlannerConfig config;
};

inline std::vector<ReplaySettings> ReadSchedule(planning::RideReader& in, planning::PredictionModel model) {
    auto schedule = in.List<ReplaySettings>([&] {
        const auto index = in.Get<uint32_t>();
        const bool hurry = in.Get<uint8_t>() != 0;
        auto config = MakePlannerConfig({}, hurry);
        config.prediction.model = model;
        ReadConfigOverrides(in, config);
        return ReplaySettings{index, hurry, config};
    });
    if (schedule.empty() || schedule.front().index != 0) throw std::runtime_error("missing initial planner settings");
    return schedule;
}

} // namespace selfdrive
