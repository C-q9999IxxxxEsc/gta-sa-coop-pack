#pragma once
#include <array>
#include <deque>
#include <vector>
#include "AmbientPedApi.h"

namespace police {

constexpr uint32_t Tag = 0x4C4F5046;  // FPOL
using Send = int (__cdecl *)(uint8_t, uint32_t, const void*, uint32_t);
using Payload = std::array<uint8_t, 18>;
struct Nomination {
    uint8_t sender, owner;
    uint32_t sequence;
    uint16_t victim, suspect, cop;
    uint32_t observed;
    uint8_t suspectOwner, longRange;
};
Payload Encode(const Nomination& n);

// Session::Update dispatches callbacks on the game thread, before the next tick.
class Inbox {
    struct Seen { uint32_t sequence, time; };
    std::deque<Seen> seen[ambient::MaxPlayers];
public:
    std::vector<Nomination> pending;
    bool Receive(const ambient::Frame& frame, uint8_t sender, const void* data, uint32_t len);
};

}  // namespace police
