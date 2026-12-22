#pragma once

#include "planner_driver.h"

#include <optional>
#include <string>

namespace selfdrive {

// Stays armed until Stop(), writing one file per trip. A trip's file survives route
// changes and driver state resets.
class RideRecorder {
public:
    void Arm(size_t maxBytes);
    bool Enabled() const { return remainingBytes != 0; }
    bool Recording() const { return lastTick.has_value(); }
    const char* TakeError();
    void Pause();
    void EndTrip();
    void Stop();
    void Observe(uint32_t now, float speed, const Config& settings,
                 const PlannerRuntimeState& planner, const PlannerRuntimeOutput& planned,
                 const WhiskerReadings& rays, const PlannerStepResult& result);

private:
    void Append(const std::vector<char>& record);
    std::vector<char> ticks;
    std::wstring file;
    std::optional<uint32_t> lastTick;
    size_t maxFileBytes{};
    size_t remainingBytes{};
    const char* error{};
};

} // namespace selfdrive
