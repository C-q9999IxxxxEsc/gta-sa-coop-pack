#pragma once
#include <map>
#include "coop_sync.h"

namespace police {

using Log = void (*)(const char*);
struct Incident {
    uint32_t sequence, since;
    ambient::Identity victim, suspect, cop;
    uint32_t observed;
    uint8_t longRange;
    float distance;
};

class Dispatch {
    struct Sample { int handle, source; uint32_t time; };
    struct Job {
        Incident hit;
        uint32_t token = 0;
        bool confirmed = false, timedOut = false;
    };
    const ambient::Api* api = nullptr;
    ambient::Frame frame{};
    Send send = nullptr;
    Log log = nullptr;
    uint32_t sequence = 0;
    bool seeded = false;
    Inbox inbox;
    std::vector<Sample> samples;
    std::vector<ambient::Ped> pool;
    std::vector<const ambient::Ped*> cops;
    std::vector<Incident> waiting;
    std::vector<Job> jobs;
    std::map<int, uint32_t> cooldown;

    void Trace(const Incident& h, const char* outcome, int status = -1) const;
    bool Clear(const ambient::Ped& suspect) const;
    bool Validate(Incident& h) const;
    bool InRange(const ambient::Ped& cop, const ambient::Ped& suspect, float d, bool longRange) const;
    void Observe();
    bool Forward(Incident& h);
    void Commit(Incident h);
    bool Update(Job& job);
    void Drain();
public:
    void Tick(const ambient::Api& api, Send send, Log log);
    void Receive(uint8_t sender, const void* data, uint32_t size) { inbox.Receive(frame, sender, data, size); }
    void Stop();
};

}  // namespace police
