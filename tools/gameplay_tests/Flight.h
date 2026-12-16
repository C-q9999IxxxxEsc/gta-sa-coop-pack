#pragma once
// Test-only, little-endian v1. Only value snapshots cross the process boundary.
#include "shared/api/AmbientPedApi.h"
#include <array>
#include "Trace.h"

namespace flight {
using namespace ambient;
static_assert(sizeof(Frame) == 120 && sizeof(Task) == 16 && sizeof(Ped) == 44);

struct Header {
    char magic[8] = {'F','P','F','L','T','0','0','1'};
    char run[32]{};
    int32_t model = 0, victim = -1, suspect = -1, officer = -1;
    uint32_t truncated = 0, count = 0;
};
enum Marker : uint32_t { Normal, Baseline, Damage, EndIncident, Receipt };
struct Packet {
    uint8_t sender;
    std::array<uint8_t, 18> bytes;
};
struct Lookup {
    int32_t handle; // -1 for network queries
    uint16_t netId;
    uint8_t owner, ok;
    Ped ped;
};
struct Sight { int32_t cop, target, visible; };
struct Inspection { Identity cop; uint32_t token; int32_t ok; Task task; };
struct Load { int32_t branch, ready; };
struct Tick {
    Frame frame{};
    Marker marker = Normal;
    uint32_t token = 0; // return value for a subsequent task query, never an expected decision
    std::vector<Ped> pool;
    std::vector<Packet> incoming;
    std::vector<Lookup> lookups;
    std::vector<Sight> sight;
    std::vector<Inspection> tasks;
    std::vector<Load> loading;
};

template<class IO, class T> void transfer(IO& io, T& tick) {
    io.bytes(&tick.frame, sizeof(Frame));
    io.bytes(&tick.marker, sizeof(Marker));
    io.bytes(&tick.token, sizeof(uint32_t));
    io.list(tick.pool);
    io.list(tick.incoming);
    io.list(tick.lookups);
    io.list(tick.sight);
    io.list(tick.tasks);
    io.list(tick.loading);
}

}  // namespace flight
