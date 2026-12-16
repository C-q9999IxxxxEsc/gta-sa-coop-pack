#pragma once
#include "Trace.h"
#include "shared/api/VehicleFuelApi.h"

namespace fueltrace {
enum Scenario : uint32_t { Drain = 1, Station, Canister };
struct Header {
    char magic[8] = {'G','A','S','F','L','T','0','1'};
    char run[32]{};
    int32_t handle = -1;
    Scenario scenario{};
    uint32_t prefix = 0, recorded = 0, truncated = 0, count = 0;
};

// Solo host, default configuration, controlled inputs. No reported fuel,
// inventory, requested debits, engine commands or verdicts are serialized.
struct Tick {
    fuel::Frame frame{};
    fuel::Vehicle car{}, nearest{};
    uint32_t index = 0;
    int32_t seedHandle = -1, seed = -1;
    uint8_t buy = 0, held = 0;
    int8_t pump = -1, nearby = -1; // -1 means no query, distinct from "not found"
};
static_assert(sizeof(Header) == 64 && sizeof(Tick) == 188);

template<class IO, class T> void transfer(IO& io, T& tick) {
    io.bytes(&tick, sizeof(Tick));
}
}  // namespace fueltrace
