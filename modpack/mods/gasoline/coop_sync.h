#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gasoline {

// Little-endian 'GASF' mod packet tag for SA:COOP G_MOD_DATA.
constexpr uint32_t kModTag = 0x46534147u;
constexpr uint8_t kProtoVersion = 1;

enum PacketKind : uint8_t {
    PKT_FUEL_STATE = 1,
    PKT_REQUEST_REFUEL = 2,
    PKT_FUEL_QUERY = 3,
};

enum SyncFlags : uint8_t {
    SYNC_STALLED = 1 << 0,
    SYNC_REFUELING = 1 << 1,
};

constexpr size_t kFuelStateSize = 14;
constexpr size_t kRequestRefuelSize = 10;
constexpr size_t kFuelQuerySize = 6;

struct FuelStatePacket {
    uint16_t netId = 0;
    uint16_t fuel = 0;
    uint8_t flags = 0;
    uint8_t ownerId = 0;
    uint32_t seq = 0;
};

struct RequestRefuelPacket {
    uint16_t netId = 0;
    uint16_t addFuel = 0;
    uint32_t seq = 0;
};

struct FuelQueryPacket {
    uint32_t seq = 0;
};

struct DecodedPacket {
    uint8_t sender = 0;
    PacketKind kind = PKT_FUEL_STATE;
    FuelStatePacket state{};
    RequestRefuelPacket refuel{};
    FuelQueryPacket query{};
};

using SendFn = int(__cdecl*)(uint8_t channel, uint32_t modTag, const void* data, uint32_t len);

void EncodeFuelState(const FuelStatePacket& pkt, uint8_t out[kFuelStateSize]);
void EncodeRequestRefuel(const RequestRefuelPacket& pkt, uint8_t out[kRequestRefuelSize]);
void EncodeFuelQuery(const FuelQueryPacket& pkt, uint8_t out[kFuelQuerySize]);

bool DecodePacket(uint8_t sender, const void* data, uint32_t len, DecodedPacket& out);

}  // namespace gasoline
