#pragma once

#include "Scenario.h"
#include "Recorder.h"

namespace coop::test {

// Shared Fair Police fixture. Only the damage sample is synthetic.
class PoliceResponse : public Scenario {
protected:
    void ArrangeDriver(int model);
    bool Assigned();
    bool Exited();
    bool EndIncident();
    bool Released() const;
    bool Walking(float metres, uint32_t duration);
    void PlanPair(int model);

private:
    struct State : PedState {
        int status = -1, target = -1;
        bool eligible = false, stable = false, busy = false, foot = false, matching = false;
        bool operator==(const State&) const = default;
    } last;
    Walk walk;
    Recorder recorder;
    bool ending = false, snapshotKey = false;
    ambient::Api real{};
    int vehicle = -1, officer = -1, suspect = -1;
    int samples = 0, attempts = 0, selected = -1, assignedTarget = -1, retired = -1;
    uint32_t token = 0;
    bool triggered = false, matched = false, sawExit = false;
    int victim = -1;
    uint16_t officerNet = 0, suspectNet = 0;
    uint32_t packetTime = 0;
    flight::Packet nomination{};
    bool published = false, armed = false, expired = false;
    uint32_t rejectedAt = 0;
    bool ResolvePair(int model);
    bool MirrorWalk();
    void Signal(const char* name);
    bool Signalled(const char* name);

    void Sample(ambient::Ped* pool, uint32_t count);
    void Observe() override;
    void Reset() override;
    void Details(std::ostream& out) const override;
    void Metrics(std::ostream& out) const override;
};

}  // namespace coop::test
