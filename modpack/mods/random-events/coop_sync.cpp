#include "coop_sync.h"

#include <cmath>
#include <cstring>

namespace revents {
namespace {

void PutU16(uint8_t* d, uint16_t v) {
    d[0] = static_cast<uint8_t>(v);
    d[1] = static_cast<uint8_t>(v >> 8);
}
void PutU32(uint8_t* d, uint32_t v) {
    for (int i = 0; i < 4; ++i) d[i] = static_cast<uint8_t>(v >> (8 * i));
}
void PutF32(uint8_t* d, float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    PutU32(d, v);
}
uint16_t GetU16(const uint8_t* s) { return static_cast<uint16_t>(s[0] | (s[1] << 8)); }
uint32_t GetU32(const uint8_t* s) {
    return static_cast<uint32_t>(s[0]) | (static_cast<uint32_t>(s[1]) << 8) | (static_cast<uint32_t>(s[2]) << 16) |
           (static_cast<uint32_t>(s[3]) << 24);
}
float GetF32(const uint8_t* s) {
    uint32_t v = GetU32(s);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}
void PutPoint(uint8_t* d, const Point& p) {
    PutF32(d, p.x);
    PutF32(d + 4, p.y);
    PutF32(d + 8, p.z);
}
bool GetPoint(const uint8_t* s, Point& p) {
    p = {GetF32(s), GetF32(s + 4), GetF32(s + 8)};
    // inside San Andreas (the map is 6000 m square) and not NaN
    return std::fabs(p.x) <= 4000.0f && std::fabs(p.y) <= 4000.0f && std::fabs(p.z) <= 2000.0f;
}

}  // namespace

void EncodeStart(const StartPacket& p, uint8_t out[kStartSize]) {
    out[0] = kProtoVersion;
    out[1] = PKT_START;
    PutU16(out + 2, p.id);
    out[4] = static_cast<uint8_t>(p.type);
    PutPoint(out + 5, p.at);
}

void EncodeEnd(const EndPacket& p, uint8_t out[kEndSize]) {
    out[0] = kProtoVersion;
    out[1] = PKT_END;
    PutU16(out + 2, p.id);
    out[4] = static_cast<uint8_t>(p.outcome);
    PutU32(out + 5, static_cast<uint32_t>(p.reward));
    PutPoint(out + 9, p.at);
}

bool DecodePacket(const void* data, uint32_t len, DecodedPacket& out) {
    if (!data || len < 2) return false;
    const auto* b = static_cast<const uint8_t*>(data);
    if (b[0] != kProtoVersion) return false;
    out = {};
    switch (b[1]) {
        case PKT_START: {
            if (len != kStartSize) return false;
            out.kind = PKT_START;
            out.start.id = GetU16(b + 2);
            if (b[4] == 0 || b[4] >= static_cast<uint8_t>(EventType::Count)) return false;
            out.start.type = static_cast<EventType>(b[4]);
            return out.start.id != 0 && GetPoint(b + 5, out.start.at);
        }
        case PKT_END: {
            if (len != kEndSize) return false;
            out.kind = PKT_END;
            out.end.id = GetU16(b + 2);
            if (b[4] == 0 || b[4] > static_cast<uint8_t>(Outcome::Aborted)) return false;
            out.end.outcome = static_cast<Outcome>(b[4]);
            out.end.reward = static_cast<int32_t>(GetU32(b + 5));
            if (out.end.reward < 0 || out.end.reward > 100000) return false;
            return out.end.id != 0 && GetPoint(b + 9, out.end.at);
        }
        default:
            return false;
    }
}

}  // namespace revents
