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
    NativeCases(int argc, char** argv)
        : filter(argc > 1 ? argv[1] : ""), list(!std::strcmp(filter, "--list")),
          exact(argc == 5 && !std::strcmp(filter, "--property")) {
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
    void Generate(const char* name, void (*check)(Property&), unsigned ordinaryTrials = 128) {
        if (exact) {
            if (std::strcmp(filter, name) || !trials || trials > 10000) return;
            ++count;
        } else if (!(*this)(name)) return;
        const unsigned runs = exact ? trials : ordinaryTrials;
        for (unsigned i = 0; i < runs; ++i) {
            Property trial(seed + i);
            try {
                check(trial);
            } catch (Property::Failure failure) {
                trial.Report(name, seed + i, failure);
                failed = true;
                return;
            }
        }
        if (exact) std::printf("{\"case\":\"%s\",\"seed\":%u,\"trials\":%u}\n", name, seed, trials);
    }

    // A generated check that is known to fail runs only when asked for by name.
    void Known(const char* name, void (*check)(Property&)) {
        if (exact) Generate(name, check);
    }

    int Result() const {
        if (!count) std::fprintf(stderr, "No native case matches '%s'\n", filter);
        return !count ? 2 : failed ? 1 : 0;
    }
};
