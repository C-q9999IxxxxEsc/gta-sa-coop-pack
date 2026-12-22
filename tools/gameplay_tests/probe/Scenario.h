#pragma once

#include <fstream>
#include <functional>
#include <memory>
#include <string>

#include "Fixtures.h"

namespace coop {
extern ambient::Api ambientBridge;
}

namespace coop::test {

// Register factories, not instances: no step closures, handles or observations
// survive a second request in the same process.
class Scenario {
public:
    using Factory = std::unique_ptr<Scenario> (*)();
    static void Register(const char* source, Factory make);
    virtual ~Scenario() = default;

protected:
    Fixtures fixture;
    ambient::Frame frame{};
    virtual void Plan() = 0;
    virtual bool AllowInVehicle() const { return false; }
    virtual void Observe() {}  // once per frame, before testing the active condition
    virtual void Reset() {}
    virtual void Details(std::ostream& out) const {}
    virtual void Metrics(std::ostream& out) const {}

    using Condition = std::function<bool()>;
    void Setup(const char* name, const char* goal, uint32_t ms, Condition ready);
    void Wait(const char* name, const char* goal, uint32_t ms, Condition done);
    bool Expect(bool condition, const char* reason);
    void Record(const char* event, const char* step = nullptr);
    bool FreeRoam() const;
    bool Finished() const { return !verdict.empty(); }
    const std::string& RunId() const { return run; }
    const std::string& Args() const { return args; }  // from this request, not the environment: GTA outlives it
    bool Paired() const { return !role.empty(); }
    bool Observer() const { return role == "observer"; }
    int peer = -1;

private:
    friend struct Runtime;
    struct Step {
        const char* name;
        const char* goal;
        uint32_t limit;
        Condition done;
        bool setup;
    };
    std::vector<Step> steps;
    size_t index = 0;
    std::string id, run, verdict, actual, shadow, role, args;
    std::ofstream trace;
    uint32_t start = 0, since = 0, arranged = 0;

    void Enter();
    void Tick();
    void Finish(const char* status, const char* reason);
    void Cleanup();
};

template <typename Case>
struct Registration {
    explicit Registration(const char* source) {
        Scenario::Register(source, []() -> std::unique_ptr<Scenario> { return std::make_unique<Case>(); });
    }
};

}  // namespace coop::test
