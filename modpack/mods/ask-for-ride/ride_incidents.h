#pragma once

#include "planner_runtime.h"

#include <optional>
#include <string>

namespace askride {

struct WhiskerReadings;
struct RuntimeStepResult;
struct DriverAiSettings;

// One capture survives route changes and driver state resets.
class RideRecorder {
public:
    void Arm(size_t maxBytes);
    bool Enabled() const { return remainingBytes != 0; }
    bool Recording() const { return lastTick.has_value(); }
    const char* TakeError();
    void Pause();
    void Stop();
    void Observe(uint32_t now, float speed, const DriverAiSettings& settings,
                 const PlannerRuntimeState& planner, const PlannerRuntimeOutput& planned,
                 const WhiskerReadings& rays, bool hardStop, const RuntimeStepResult& result);

private:
    void Append(const std::vector<char>& record);
    std::vector<char> ticks;
    std::wstring file;
    std::optional<uint32_t> lastTick;
    size_t remainingBytes{};
    const char* error{};
};

} // namespace askride
