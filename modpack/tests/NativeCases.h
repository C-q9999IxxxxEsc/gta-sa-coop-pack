#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "Property.h"

// Keep names next to their tests. --list takes the same path without executing
// the bodies, and a typo must never turn into a successful empty run.
class NativeCases {
    const char* filter;
    bool list, exact, failed = false;
    int count = 0;
    unsigned seed = 0, trials = 128;

public:
    const bool survey; // report every trial instead of stopping at the first failure

    NativeCases(int argc, char** argv)
        : filter(argc > 1 ? argv[1] : ""), list(!std::strcmp(filter, "--list")),
          exact(argc == 5 && (!std::strcmp(filter, "--property") || !std::strcmp(filter, "--survey"))),
          survey(argc == 5 && !std::strcmp(filter, "--survey")) {
        if (exact) {
            filter = argv[2];
            seed = std::strtoul(argv[3], nullptr, 10);
            trials = std::strtoul(argv[4], nullptr, 10);
        }
    }

    bool operator()(const char* name) {
        if (exact || failed || (!list && !std::strstr(name, filter))) return false;
        std::puts(name);
        std::fflush(stdout);
        ++count;
        return !list;
    }

    // Slow checks can take fewer trials in an ordinary run; --property always runs what it was asked.
    template<class Run>
    void Batch(const char* name, unsigned ordinaryTrials, Run run) {
        if (failed || (!exact && !list && !ordinaryTrials)) return; // only on request
        if (exact) {
            if (std::strcmp(filter, name) || !trials || trials > 10000) return;
            ++count;
        } else if (!(*this)(name)) return;
        const unsigned runs = exact ? trials : ordinaryTrials;
        failed = !run(seed, runs);
        if (exact && !failed) std::printf("{\"case\":\"%s\",\"seed\":%u,\"trials\":%u}\n", name, seed, trials);
    }

    void Generate(const char* name, void (*check)(Property&), unsigned ordinaryTrials = 128) {
        Batch(name, ordinaryTrials, [&](unsigned first, unsigned runs) {
            for (unsigned i = 0; i < runs; ++i) {
                Property trial(first + i);
                try {
                    check(trial);
                } catch (Property::Failure failure) {
                    trial.Report(name, first + i, failure);
                    return false;
                }
            }
            return true;
        });
    }

    int Result() const {
        if (!count) std::fprintf(stderr, "No native case matches '%s'\n", filter);
        return !count ? 2 : failed ? 1 : 0;
    }
};
