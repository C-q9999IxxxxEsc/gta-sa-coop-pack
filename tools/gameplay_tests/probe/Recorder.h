#pragma once
#include "../Flight.h"
#include <deque>

namespace coop::test {
class Recorder : private trace::Ring<flight::Header, flight::Tick> {
    std::vector<flight::Packet> pending;
    ambient::Api source{};
    void (*received)(const flight::Packet&, uint32_t) = nullptr;
    void Begin(const ambient::Frame& frame);
    void Alternatives(flight::Tick& tick, bool network);
public:
    void Install(ambient::Api& bridge, const std::string& run, int model,
                 void (*onPacket)(const flight::Packet&, uint32_t) = nullptr);
    void Remove();
    void Mark(flight::Marker marker, int victim, int suspect, int officer);
    using Ring::Flush;
};
}  // namespace coop::test
