#pragma once
// One planned way out of a place the car cannot leave forwards, or round to the route behind it. The search runs while
// the car stands. The path is then driven to its end; every replan only checks it against traffic and new scenery.
#include "manoeuvre_search.h"
#include "scenery.h"

#include <memory>
#include <thread>

namespace selfdrive::planning {

struct ManoeuvreSource {
    const SceneryMemory* scenery{}; // without it, only what the snapshot shows
    bool worker{};                  // search on another thread. Replays search at once and wait a fixed time instead.
};

[[nodiscard]] ManoeuvreProblem BuildManoeuvre(const WorldSnapshot& world, const SceneryMemory* scenery,
                                              const AxlePhysics& physics, int blockedGear = 0);

class Manoeuvre {
public:
    bool Active() const { return state_ != State::None; }
    bool Driving() const { return state_ == State::Driving; }
    bool Failed() const { return failed_; } // the last search found no way

    void Start(const WorldSnapshot& world);
    // Empty once it has ended: the car is on the lane, there is no way, or the target changed.
    std::optional<DrivingPlan> Plan(const WorldSnapshot& world, const WorldPrediction& prediction, TrajectoryConfig config,
                                    const AxlePhysics& physics, const ManoeuvreSource& source);

private:
    enum class State { None, Stopping, Searching, Driving };
    struct Job {
        ManoeuvreProblem problem;
        std::optional<ManoeuvrePath> path;
        std::atomic<bool> cancel{false}, done{false};
        std::thread thread;
        bool climb{};
        void Run();
        ~Job() {
            cancel = true;
            if (thread.joinable()) thread.join();
        }
    };

    void Search(const WorldSnapshot& world, const AxlePhysics& physics, const ManoeuvreSource& source, int blockedGear);
    bool Advance(const Vehicle& ego, const AxlePhysics& physics);
    CandidateTrajectory Rollout(const Vehicle& ego, const AxlePhysics& physics, float steerRate, float stopAfterM) const;
    size_t LegEnd() const;

    State state_ = State::None;
    std::unique_ptr<Job> job_;
    std::vector<ManoeuvrePoint> path_; // in world coordinates
    size_t next_{};                    // the point the car drives to
    Vec2 target_, searchedAt_;
    uint32_t searchMs_{}, lastMs_{}, blockedMs_{};
    float missedM_{};                  // travel the throttle asked for and the car did not make
    int searches_{};                   // since the start, without driving a path to its end
    bool failed_{}, climbs_{}, snagged_{}; // the path climbs a step; one has held the car
};

} // namespace selfdrive::planning
