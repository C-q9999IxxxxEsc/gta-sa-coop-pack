// Windows batch adapter for the tests discovered by `blood test --list`.
#include "../NativeCases.h"
#include "planner_batch.h"
#include <vector>

namespace {
struct Case { const char* name; void (*test)(unsigned); unsigned count; };
#include "../../../build/driving_cases.inc"
struct Result {
    std::string assertion;
    int expected{}, actual{};
    std::map<std::string, int> inputs;
};
thread_local Result* current;
}

extern "C" unsigned lab_valid(unsigned seed, unsigned trials);
void RunTrial(void (*test)(unsigned), unsigned seed);

extern "C" void lab_input(const char* key, size_t len, int value) {
    if (current->assertion.empty()) current->inputs[{key, len}] = value;
}
extern "C" void lab_mismatch(const char* label, size_t len, int expected, int actual) {
    if (!current->assertion.empty()) return;
    current->assertion.assign(label, len);
    current->expected = expected;
    current->actual = actual;
}

void DrivingProperties(NativeCases& cases) {
    for (const auto& c : catalog) cases.Batch(c.name, c.count, [&](unsigned seed, unsigned count) {
        if (!lab_valid(seed, count)) return false;
        // Claim in ascending order. Once a failure is found, finish all smaller
        // seeds already in flight before publishing the first counterexample.
        std::atomic<size_t> first{count};
        std::vector<Result> results(count);
        selfdrive::planning::batch::Run(count, 1, [&](size_t i, size_t) {
            if (!cases.survey && i >= first.load()) return;
            current = &results[i];
            RunTrial(c.test, seed + i);
            current = nullptr;
            if (!results[i].assertion.empty()) {
                auto old = first.load();
                while (i < old && !first.compare_exchange_weak(old, i)) {}
            }
        });
        if (cases.survey) {
            for (size_t i = 0; i < count; ++i) {
                const auto& f = results[i];
                Property trial(seed + i);
                for (auto& [key, value] : f.inputs) trial.Input(key.c_str(), value);
                trial.Report(c.name, seed + i, {f.assertion.c_str(), f.expected, f.actual});
            }
            return true;
        }
        if (first == count) return true;
        const auto i = first.load();
        Property trial(seed + i);
        for (auto& [key, value] : results[i].inputs) trial.Input(key.c_str(), value);
        const auto& f = results[i];
        trial.Report(c.name, seed + i, {f.assertion.c_str(), f.expected, f.actual});
        return false;
    });
}
