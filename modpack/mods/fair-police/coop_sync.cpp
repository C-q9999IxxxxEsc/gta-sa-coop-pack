#include "coop_sync.h"

namespace police {

Payload Encode(const Nomination& n) {
    Payload b{};
    auto* p = b.data();
    auto u16 = [&](uint16_t v) { *p++ = uint8_t(v); *p++ = uint8_t(v >> 8); };
    auto u32 = [&](uint32_t v) { u16(uint16_t(v)); u16(uint16_t(v >> 16)); };
    *p++ = 1;
    *p++ = n.owner;
    u32(n.sequence);
    u16(n.victim);
    u16(n.suspect);
    u16(n.cop);
    u32(n.observed);
    *p++ = n.suspectOwner;
    *p = n.longRange;
    return b;
}

bool Inbox::Receive(const ambient::Frame& f, uint8_t sender, const void* data, uint32_t len) {
    if (!f.online || !f.ready || sender >= ambient::MaxPlayers || sender == f.local || !f.players[sender].present ||
        !data || len != Payload{}.size() || pending.size() >= 32) return false;
    auto p = static_cast<const uint8_t*>(data);
    if (p[0] != 1 || p[1] != f.local || p[16] >= ambient::MaxPlayers || p[17] > 1) return false;
    auto u16 = [&](int i) { return uint16_t(p[i] | (p[i + 1] << 8)); };
    auto u32 = [&](int i) { return uint32_t(u16(i)) | (uint32_t(u16(i + 2)) << 16); };
    Nomination n{sender, p[1], u32(2), u16(6), u16(8), u16(10), u32(12), p[16], p[17]};
    if (!n.suspect || !n.cop || n.cop == n.suspect || n.victim == n.suspect || n.victim == n.cop) return false;

    auto& history = seen[sender];
    while (!history.empty() && f.now - history.front().time >= 5000) history.pop_front();
    int recent = 0;
    for (auto& s : history) {
        if (s.sequence == n.sequence) return false;
        if (f.now - s.time < 1000) ++recent;
    }
    if (recent >= 8) return false;
    history.push_back({n.sequence, f.now});
    pending.push_back(n);
    return true;
}

}  // namespace police
