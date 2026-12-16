#pragma once
// RandomEvents.asi packets over SA:COOP's G_MOD_DATA (CoopSendModPacket / CoopSetModPacketCallback), channel 0
// (reliable). The client running an event announces it and its end; the people and cars themselves travel as coop's own
// ped and vehicle replication (the mod makes them inside CoopShareScriptEntities).
#include <cstddef>
#include <cstdint>

#include "catalog.h"

namespace revents {

constexpr uint32_t kModTag = 0x45444E52u;  // "RNDE" little-endian
constexpr uint8_t kProtoVersion = 1;

enum PacketKind : uint8_t {
    PKT_START = 1,  // an event appeared: others make none within 250 m and show its "?"
    PKT_END = 2,    // it ended: a partner near enough gets a share of the reward
};

constexpr size_t kStartSize = 17;  // ver, kind, id u16, type u8, x y z f32
constexpr size_t kEndSize = 21;    // ver, kind, id u16, outcome u8, reward i32, x y z f32

struct StartPacket {
    uint16_t id = 0;
    EventType type = EventType::None;
    Point at;
};

struct EndPacket {
    uint16_t id = 0;
    Outcome outcome = Outcome::None;
    int32_t reward = 0;
    Point at;
};

struct DecodedPacket {
    PacketKind kind = PKT_START;
    StartPacket start;
    EndPacket end;
};

void EncodeStart(const StartPacket& p, uint8_t out[kStartSize]);
void EncodeEnd(const EndPacket& p, uint8_t out[kEndSize]);
bool DecodePacket(const void* data, uint32_t len, DecodedPacket& out);

}  // namespace revents
