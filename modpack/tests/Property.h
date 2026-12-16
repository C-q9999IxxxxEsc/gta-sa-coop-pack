#pragma once
#include <cstdint>
#include <cstdio>
#include <map>
#include <random>
#include <string>

// Each trial owns its random stream. A failed trial can be run directly,
// independently of how many trials preceded it. Labels are literal slugs.
class Property {
    std::mt19937 random;
    std::map<std::string, int> inputs;

public:
    struct Failure {
        const char* assertion;
        int expected, actual;
    };

    explicit Property(uint32_t seed) : random(seed) {}

    int Pick(int first, int last) { return first + int(random() % (last - first + 1)); }
    int Input(const char* key, int value) { return inputs[key] = value; }

    void Check(const char* assertion, int expected, int actual) const {
        if (expected != actual) throw Failure{assertion, expected, actual};
    }

    void Report(const char* name, unsigned seed, Failure f) const {
        std::printf("{\"case\":\"%s\",\"seed\":%u,\"assertion\":\"%s\",\"expected\":%d,\"actual\":%d,\"inputs\":{",
                    name, seed, f.assertion, f.expected, f.actual);
        bool first = true;
        for (auto& [key, value] : inputs) {
            std::printf("%s\"%s\":%d", first ? "" : ",", key.c_str(), value);
            first = false;
        }
        std::puts("}}");
    }
};
