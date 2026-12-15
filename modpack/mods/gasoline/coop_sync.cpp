#include "coop_sync.h"

#include <cstring>

namespace gasoline {
namespace {

void PutU16(uint8_t* dst, uint16_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void PutU32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

uint16_t GetU16(const uint8_t* src) {
    return static_cast<uint16_t>(src[0]) | (static_cast<uint16_t>(src[1]) << 8);
}

uint32_t GetU32(const uint8_t* src) {
    return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) | (static_cast<uint32_t>(src[3]) << 24);
}

}  // namespace

void EncodeFuelState(const FuelStatePacket& pkt, uint8_t out[kFuelStateSize]) {
    out[0] = kProtoVersion;
    out[1] = PKT_FUEL_STATE;
    PutU16(out + 2, pkt.netId);
    PutU16(out + 4, pkt.fuel);
    out[6] = pkt.flags & (SYNC_STALLED | SYNC_REFUELING);
    out[7] = pkt.ownerId;
    PutU32(out + 8, pkt.seq);
    PutU16(out + 12, 0);
}

void EncodeRequestRefuel(const RequestRefuelPacket& pkt, uint8_t out[kRequestRefuelSize]) {
    out[0] = kProtoVersion;
    out[1] = PKT_REQUEST_REFUEL;
    PutU16(out + 2, pkt.netId);
    PutU16(out + 4, pkt.addFuel);
    PutU32(out + 6, pkt.seq);
}

void EncodeFuelQuery(const FuelQueryPacket& pkt, uint8_t out[kFuelQuerySize]) {
    out[0] = kProtoVersion;
    out[1] = PKT_FUEL_QUERY;
    PutU32(out + 2, pkt.seq);
}

bool DecodePacket(uint8_t sender, const void* data, uint32_t len, DecodedPacket& out) {
    if (!data || len < 2) return false;
    const auto* bytes = static_cast<const uint8_t*>(data);
    if (bytes[0] != kProtoVersion) return false;

    out = {};
    out.sender = sender;
    switch (bytes[1]) {
        case PKT_FUEL_STATE: {
            if (len != kFuelStateSize) return false;
            out.kind = PKT_FUEL_STATE;
            out.state.netId = GetU16(bytes + 2);
            out.state.fuel = GetU16(bytes + 4);
            out.state.flags = bytes[6];
            out.state.ownerId = bytes[7];
            out.state.seq = GetU32(bytes + 8);
            if (out.state.netId == 0 || out.state.fuel > 1000) return false;
            if ((out.state.flags & ~(SYNC_STALLED | SYNC_REFUELING)) != 0) return false;
            return true;
        }
        case PKT_REQUEST_REFUEL: {
            if (len != kRequestRefuelSize) return false;
            out.kind = PKT_REQUEST_REFUEL;
            out.refuel.netId = GetU16(bytes + 2);
            out.refuel.addFuel = GetU16(bytes + 4);
            out.refuel.seq = GetU32(bytes + 6);
            if (out.refuel.netId == 0 || out.refuel.addFuel == 0 || out.refuel.addFuel > 1000) return false;
            return true;
        }
        case PKT_FUEL_QUERY: {
            if (len != kFuelQuerySize) return false;
            out.kind = PKT_FUEL_QUERY;
            out.query.seq = GetU32(bytes + 2);
            return true;
        }
        default:
            return false;
    }
}

}  // namespace gasoline
