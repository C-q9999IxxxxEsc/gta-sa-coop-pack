#pragma once
#include "../Flight.h"
#include <deque>

namespace coop::test {
class Recorder {
    flight::Header header;
    std::deque<flight::Tick> ticks;
    std::vector<flight::Packet> pending;
    ambient::Api source{};
    void Begin(const ambient::Frame& frame);
public:
    void Install(ambient::Api& bridge, const std::string& run, int model);
    void Remove();
    void Mark(flight::Marker marker, int victim, int suspect, int officer);
    void Flush(const char* path) const;
};
}  // namespace coop::test
