// Windows process adapter. Blood owns case names, budgets, construction and checks.
#include "../NativeCases.h"
#include "planner_batch.h"
#include <vector>

namespace {
struct Case { const char* name; unsigned id, count; };
struct Result {
    Property::Failure failure{};
    std::map<std::string, int> inputs;
};
thread_local Result* current;
}

extern "C" void lab_catalog(std::vector<Case>*);
extern "C" unsigned lab_valid(unsigned seed, unsigned trials);
extern "C" void lab_trial(unsigned id, unsigned seed);

extern "C" void lab_register(std::vector<Case>* cases, const char* name, unsigned id, unsigned count) {
    cases->push_back({name, id, count});
}
extern "C" void lab_input(const char* key, int value) {
    if (!current->failure.assertion) current->inputs[key] = value;
}
extern "C" void lab_mismatch(const char* label, int expected, int actual) {
    if (!current->failure.assertion) current->failure = {label, expected, actual};
}

void DrivingProperties(NativeCases& cases) {
    std::vector<Case> catalog;
    lab_catalog(&catalog);
    for (auto c : catalog) cases.Batch(c.name, c.count, [&](unsigned seed, unsigned count) {
        if (!lab_valid(seed, count)) return false;
        // Claim in ascending order. Once a failure is found, finish all smaller
        // seeds already in flight before publishing the first counterexample.
        std::atomic<size_t> first{count};
        std::vector<Result> results(count);
        selfdrive::planning::batch::Run(count, 1, [&](size_t i, size_t) {
            if (i >= first.load()) return;
            current = &results[i];
            lab_trial(c.id, seed + i);
            current = nullptr;
            if (results[i].failure.assertion) {
                auto old = first.load();
                while (i < old && !first.compare_exchange_weak(old, i)) {}
            }
        });
        if (first == count) return true;
        const auto i = first.load();
        Property trial(seed + i);
        for (auto& [key, value] : results[i].inputs) trial.Input(key.c_str(), value);
        trial.Report(c.name, seed + i, results[i].failure);
        return false;
    });
}
