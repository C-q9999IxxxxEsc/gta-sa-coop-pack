// Windows process adapter. Blood owns case names, budgets, construction and checks.
#include "../NativeCases.h"
#include "planner_batch.h"
#include <vector>

namespace {
struct Case { std::string name; unsigned id, count; };
struct Result {
    std::string assertion;
    int expected{}, actual{};
    std::map<std::string, int> inputs;
};
thread_local Result* current;
}

static_assert(sizeof(uintptr_t) == 4);
extern "C" void lab_catalog(uintptr_t);
extern "C" unsigned lab_valid(unsigned seed, unsigned trials);
void RunTrial(unsigned id, unsigned seed);

extern "C" void lab_register(uintptr_t catalog, const char* name, size_t len, unsigned id, unsigned count) {
    reinterpret_cast<std::vector<Case>*>(catalog)->push_back({{name, len}, id, count});
}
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
    std::vector<Case> catalog;
    lab_catalog(reinterpret_cast<uintptr_t>(&catalog));
    for (const auto& c : catalog) cases.Batch(c.name.c_str(), c.count, [&](unsigned seed, unsigned count) {
        if (!lab_valid(seed, count)) return false;
        // Claim in ascending order. Once a failure is found, finish all smaller
        // seeds already in flight before publishing the first counterexample.
        std::atomic<size_t> first{count};
        std::vector<Result> results(count);
        selfdrive::planning::batch::Run(count, 1, [&](size_t i, size_t) {
            if (i >= first.load()) return;
            current = &results[i];
            RunTrial(c.id, seed + i);
            current = nullptr;
            if (!results[i].assertion.empty()) {
                auto old = first.load();
                while (i < old && !first.compare_exchange_weak(old, i)) {}
            }
        });
        if (first == count) return true;
        const auto i = first.load();
        Property trial(seed + i);
        for (auto& [key, value] : results[i].inputs) trial.Input(key.c_str(), value);
        const auto& f = results[i];
        trial.Report(c.name.c_str(), seed + i, {f.assertion.c_str(), f.expected, f.actual});
        return false;
    });
}
