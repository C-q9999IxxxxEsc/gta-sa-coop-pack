#include "coop_sync.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pigeons {

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kTwoPi = 6.28318530f;

void PutU8(std::vector<uint8_t>& out, uint8_t v) { out.push_back(v); }
void PutI8(std::vector<uint8_t>& out, int8_t v) { out.push_back(static_cast<uint8_t>(v)); }
void PutU16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}
void PutU32(std::vector<uint8_t>& out, uint32_t v) {
    uint8_t b[4];
    std::memcpy(b, &v, 4);
    out.insert(out.end(), b, b + 4);
}
void PutF32(std::vector<uint8_t>& out, float v) {
    uint8_t b[4];
    std::memcpy(b, &v, 4);
    out.insert(out.end(), b, b + 4);
}
void PutVec(std::vector<uint8_t>& out, const sa::CVector& v) {
    PutF32(out, v.x);
    PutF32(out, v.y);
    PutF32(out, v.z);
}

struct ByteReader {
    const uint8_t* p = nullptr;
    const uint8_t* end = nullptr;
    bool ok = true;

    bool Take(void* dst, size_t n) {
        if (!ok || static_cast<size_t>(end - p) < n) {
            ok = false;
            return false;
        }
        std::memcpy(dst, p, n);
        p += n;
        return true;
    }
    uint8_t U8() { uint8_t v = 0; Take(&v, 1); return v; }
    int8_t I8() { int8_t v = 0; Take(&v, 1); return v; }
    uint16_t U16() { uint16_t v = 0; Take(&v, 2); return v; }
    uint32_t U32() { uint32_t v = 0; Take(&v, 4); return v; }
    float F32() { float v = 0.0f; Take(&v, 4); return std::isfinite(v) ? v : 0.0f; }
    sa::CVector Vec() { return {F32(), F32(), F32()}; }
};

float WrapAngle(float a) {
    while (a > kPi) a -= kTwoPi;
    while (a < -kPi) a += kTwoPi;
    return a;
}

float LerpAngle(float a, float b, float t) {
    return WrapAngle(a + WrapAngle(b - a) * t);
}

int8_t QuantAngle(float rad) {
    float a = WrapAngle(rad) / kPi;
    return static_cast<int8_t>(std::clamp(std::lround(a * 127.0f), -127L, 127L));
}

float DequantAngle(int8_t q) {
    return (static_cast<float>(q) / 127.0f) * kPi;
}

uint8_t QuantUnit(float v) {
    return static_cast<uint8_t>(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0L, 255L));
}

float DequantUnit(uint8_t q) {
    return static_cast<float>(q) / 255.0f;
}

uint8_t QuantPhase(float rad) {
    float p = std::fmod(rad, kTwoPi);
    if (p < 0.0f) p += kTwoPi;
    return QuantUnit(p / kTwoPi);
}

float DequantPhase(uint8_t q) {
    return DequantUnit(q) * kTwoPi;
}

uint32_t FeatherColorFor(Plumage plumage, int variant) {
    switch (plumage) {
        case Plumage::White:
            return (variant % 2 == 0) ? 0xFFF7F5EE : 0xFFE2E0D8;
        case Plumage::Speckled:
            return (variant % 2 == 0) ? 0xFF8C7765 : 0xFFC2B29F;
        case Plumage::King:
            return (variant % 3 == 0) ? 0xFF3E4A5E : ((variant % 3 == 1) ? 0xFF6B8A72 : 0xFF2B313E);
        case Plumage::Rock:
        default:
            return (variant % 3 == 0) ? 0xFF8B949E : ((variant % 3 == 1) ? 0xFF474E57 : 0xFFC6CCD2);
    }
}

}  // namespace

std::vector<uint8_t> EncodeSnapshot(const FlockSimulation& sim, const sa::CVector& hostPos) {
    const auto& pigeons = sim.Pigeons();
    const auto& crumbs = sim.Crumbs();
    const auto& droppings = sim.Droppings();

    uint8_t pCount = static_cast<uint8_t>(std::min<size_t>(pigeons.size(), 48));
    uint8_t cCount = static_cast<uint8_t>(std::min<size_t>(crumbs.size(), 8));
    uint8_t dCount = static_cast<uint8_t>(std::min<size_t>(droppings.size(), 12));

    std::vector<uint8_t> out;
    out.reserve(20 + pCount * 24 + cCount * 12 + dCount * 12);

    PutU8(out, static_cast<uint8_t>(PigeonNetMsg::Snapshot));
    PutU8(out, kPigeonNetVersion);
    PutI8(out, static_cast<int8_t>(std::clamp(sim.Trust(), -100, 100)));
    PutU8(out, static_cast<uint8_t>(sim.CurrentAllyMode()));
    PutVec(out, hostPos);
    PutU8(out, pCount);
    PutU8(out, cCount);
    PutU8(out, dCount);
    PutU8(out, 0);

    for (uint8_t i = 0; i < pCount; ++i) {
        const Pigeon& p = pigeons[i];
        PutU32(out, p.id);
        PutVec(out, p.pos);
        PutI8(out, QuantAngle(p.yaw));
        PutI8(out, QuantAngle(p.pitch));
        PutI8(out, QuantAngle(p.roll));
        PutU8(out, static_cast<uint8_t>(std::clamp(std::lround(p.scale * 100.0f), 40L, 250L)));
        PutU8(out, QuantUnit(p.wingFold));
        PutU8(out, QuantPhase(p.wingPhase));
        PutU8(out, QuantPhase(p.peckPhase));
        uint8_t meta = (static_cast<uint8_t>(p.plumage) & 0x03u) |
                       ((static_cast<uint8_t>(p.disposition) & 0x03u) << 2) |
                       ((static_cast<uint8_t>(p.state) & 0x0Fu) << 4);
        PutU8(out, meta);
    }

    for (uint8_t i = 0; i < cCount; ++i) {
        PutVec(out, crumbs[i].pos);
    }
    for (uint8_t i = 0; i < dCount; ++i) {
        PutVec(out, droppings[i].pos);
    }
    return out;
}

bool DecodeSnapshot(const uint8_t* data, size_t len, FlockSnapshot& out) {
    if (!data || len < 20) return false;
    ByteReader r{data, data + len, true};
    if (r.U8() != static_cast<uint8_t>(PigeonNetMsg::Snapshot)) return false;
    if (r.U8() != kPigeonNetVersion) return false;

    out = FlockSnapshot{};
    out.trust = std::clamp<int>(r.I8(), -100, 100);
    uint8_t mode = r.U8();
    out.allyMode = (mode <= static_cast<uint8_t>(AllyMode::Roost)) ? static_cast<AllyMode>(mode) : AllyMode::Support;
    out.hostPos = r.Vec();

    uint8_t pCount = r.U8();
    uint8_t cCount = r.U8();
    uint8_t dCount = r.U8();
    (void)r.U8();  // pad
    if (!r.ok || pCount > 48 || cCount > 8 || dCount > 12) return false;

    out.pigeons.reserve(pCount);
    for (uint8_t i = 0; i < pCount; ++i) {
        NetPigeonRecord rec;
        rec.id = r.U32();
        rec.pos = r.Vec();
        rec.yaw = DequantAngle(r.I8());
        rec.pitch = DequantAngle(r.I8());
        rec.roll = DequantAngle(r.I8());
        rec.scale = std::clamp(static_cast<float>(r.U8()) / 100.0f, 0.4f, 2.5f);
        rec.wingFold = DequantUnit(r.U8());
        rec.wingPhase = DequantPhase(r.U8());
        rec.peckPhase = DequantPhase(r.U8());
        uint8_t meta = r.U8();
        rec.plumage = static_cast<Plumage>(meta & 0x03u);
        uint8_t disp = (meta >> 2) & 0x03u;
        rec.disposition = (disp <= 2) ? static_cast<Disposition>(disp) : Disposition::Neutral;
        uint8_t st = (meta >> 4) & 0x0Fu;
        rec.state = (st <= static_cast<uint8_t>(PigeonState::Falling)) ? static_cast<PigeonState>(st)
                                                                        : PigeonState::GroundIdle;
        if (!r.ok) return false;
        out.pigeons.push_back(rec);
    }

    out.crumbs.reserve(cCount);
    for (uint8_t i = 0; i < cCount; ++i) {
        sa::CVector p = r.Vec();
        if (!r.ok) return false;
        out.crumbs.push_back(p);
    }

    out.droppings.reserve(dCount);
    for (uint8_t i = 0; i < dCount; ++i) {
        sa::CVector p = r.Vec();
        if (!r.ok) return false;
        out.droppings.push_back(p);
    }
    return r.ok;
}

std::vector<uint8_t> EncodeSoundEvent(const NetSoundEvent& ev) {
    std::vector<uint8_t> out;
    out.reserve(16);
    PutU8(out, static_cast<uint8_t>(PigeonNetMsg::SoundEvent));
    PutU8(out, static_cast<uint8_t>(ev.sound));
    PutU8(out, QuantUnit(ev.gain));
    PutU8(out, ev.is2D ? 1 : 0);
    PutVec(out, ev.pos);
    return out;
}

bool DecodeSoundEvent(const uint8_t* data, size_t len, NetSoundEvent& out) {
    if (!data || len < 16) return false;
    ByteReader r{data, data + len, true};
    if (r.U8() != static_cast<uint8_t>(PigeonNetMsg::SoundEvent)) return false;
    uint8_t sid = r.U8();
    if (sid >= static_cast<uint8_t>(PigeonSound::Count)) return false;
    out.sound = static_cast<PigeonSound>(sid);
    out.gain = DequantUnit(r.U8());
    out.is2D = (r.U8() & 1u) != 0;
    out.pos = r.Vec();
    return r.ok;
}

std::vector<uint8_t> EncodeFeathersEvent(const NetFeathersEvent& ev) {
    std::vector<uint8_t> out;
    out.reserve(16);
    PutU8(out, static_cast<uint8_t>(PigeonNetMsg::FeathersEvent));
    PutU8(out, static_cast<uint8_t>(ev.plumage));
    PutU8(out, static_cast<uint8_t>(std::clamp(ev.count, 1, 24)));
    PutU8(out, static_cast<uint8_t>(std::clamp(std::lround(ev.speedScale * 100.0f), 20L, 250L)));
    PutVec(out, ev.pos);
    return out;
}

bool DecodeFeathersEvent(const uint8_t* data, size_t len, NetFeathersEvent& out) {
    if (!data || len < 16) return false;
    ByteReader r{data, data + len, true};
    if (r.U8() != static_cast<uint8_t>(PigeonNetMsg::FeathersEvent)) return false;
    out.plumage = static_cast<Plumage>(r.U8() & 0x03u);
    out.count = std::clamp<int>(r.U8(), 1, 24);
    out.speedScale = std::clamp(static_cast<float>(r.U8()) / 100.0f, 0.2f, 2.5f);
    out.pos = r.Vec();
    return r.ok;
}

std::vector<uint8_t> EncodeClientAction(const NetClientAction& act) {
    std::vector<uint8_t> out;
    out.reserve(32);
    PutU8(out, static_cast<uint8_t>(PigeonNetMsg::ClientAction));
    PutU8(out, static_cast<uint8_t>(act.kind));
    PutU16(out, 0);
    PutU32(out, act.targetPigeonId);
    PutVec(out, act.pos);
    PutVec(out, act.dir);
    return out;
}

bool DecodeClientAction(const uint8_t* data, size_t len, NetClientAction& out) {
    if (!data || len < 32) return false;
    ByteReader r{data, data + len, true};
    if (r.U8() != static_cast<uint8_t>(PigeonNetMsg::ClientAction)) return false;
    uint8_t k = r.U8();
    if (k < static_cast<uint8_t>(RemoteActionKind::Feed) || k > static_cast<uint8_t>(RemoteActionKind::StartleNear)) {
        return false;
    }
    (void)r.U16();
    out.kind = static_cast<RemoteActionKind>(k);
    out.targetPigeonId = r.U32();
    out.pos = r.Vec();
    out.dir = r.Vec();
    return r.ok;
}

void CoopFlockMirror::Reset() {
    m_entries.clear();
    m_renderPigeons.clear();
    m_crumbs.clear();
    m_feathers.clear();
    m_droppings.clear();
    m_hasSnapshot = false;
    m_lastSnapshotMs = 0;
    m_trust = 0;
    m_allyMode = AllyMode::Support;
    m_hudAlpha = 0.0f;
    m_lastHudActivityMs = 0;
    m_toastText.clear();
    m_toastUntilMs = 0;
}

void CoopFlockMirror::ShowToast(const std::string& text, uint32_t rgb, uint32_t nowMs, uint32_t durationMs) {
    m_toastText = text;
    m_toastColor = rgb;
    m_toastUntilMs = nowMs + durationMs;
    m_lastHudActivityMs = nowMs;
}

void CoopFlockMirror::ApplySnapshot(const FlockSnapshot& snap, uint32_t nowMs) {
    m_hasSnapshot = true;
    m_lastSnapshotMs = nowMs;
    m_hostPos = snap.hostPos;
    m_trust = snap.trust;
    m_allyMode = snap.allyMode;

    for (const NetPigeonRecord& rec : snap.pigeons) {
        auto it = std::find_if(m_entries.begin(), m_entries.end(),
                               [&](const MirroredEntry& e) { return e.render.id == rec.id; });
        if (it != m_entries.end()) {
            it->target = rec;
            it->lastSeenMs = nowMs;
            it->render.plumage = rec.plumage;
            it->render.disposition = rec.disposition;
            it->render.state = rec.state;
            it->render.scale = rec.scale;
            if ((rec.pos - it->render.pos).LengthSq() > 144.0f) {
                // Snap immediately if pigeon teleported / respawned far away.
                it->render.pos = rec.pos;
                it->render.yaw = rec.yaw;
                it->render.pitch = rec.pitch;
                it->render.roll = rec.roll;
                it->render.wingFold = rec.wingFold;
            }
        } else {
            MirroredEntry entry;
            entry.target = rec;
            entry.lastSeenMs = nowMs;
            entry.render.id = rec.id;
            entry.render.plumage = rec.plumage;
            entry.render.disposition = rec.disposition;
            entry.render.state = rec.state;
            entry.render.pos = rec.pos;
            entry.render.groundZ = rec.pos.z - 0.04f;
            entry.render.yaw = rec.yaw;
            entry.render.pitch = rec.pitch;
            entry.render.roll = rec.roll;
            entry.render.scale = rec.scale;
            entry.render.wingFold = rec.wingFold;
            entry.render.wingPhase = rec.wingPhase;
            entry.render.peckPhase = rec.peckPhase;
            m_entries.push_back(entry);
        }
    }

    // Remove pigeons no longer present in the host's snapshot.
    m_entries.erase(
        std::remove_if(m_entries.begin(), m_entries.end(),
                       [&](const MirroredEntry& e) { return e.lastSeenMs != nowMs; }),
        m_entries.end());

    m_crumbs.clear();
    m_crumbs.reserve(snap.crumbs.size());
    for (const sa::CVector& cp : snap.crumbs) {
        CrumbPile c;
        c.pos = cp;
        c.bitesRemaining = 4;
        m_crumbs.push_back(c);
    }

    m_droppings.clear();
    m_droppings.reserve(snap.droppings.size());
    for (const sa::CVector& dp : snap.droppings) {
        DroppingProjectile d;
        d.pos = dp;
        d.active = true;
        m_droppings.push_back(d);
    }
}

void CoopFlockMirror::AddFeathers(const NetFeathersEvent& ev) {
    constexpr size_t kMaxFeathers = 140;
    auto next01 = [&]() -> float {
        uint32_t x = m_rng;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        m_rng = x ? x : 0x5A17C0DEu;
        return static_cast<float>(m_rng & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
    };

    for (int i = 0; i < ev.count; ++i) {
        if (m_feathers.size() >= kMaxFeathers) m_feathers.erase(m_feathers.begin());
        float ang = next01() * kTwoPi;
        float spd = (0.7f + 2.1f * next01()) * ev.speedScale;
        FeatherParticle f;
        f.pos = ev.pos + sa::CVector{(next01() - 0.5f) * 0.3f, (next01() - 0.5f) * 0.3f, (next01() - 0.25f) * 0.3f};
        f.vel = {std::cos(ang) * spd, std::sin(ang) * spd, (0.5f + 1.9f * next01()) * ev.speedScale};
        f.yaw = next01() * kTwoPi;
        f.spin = (next01() - 0.5f) * 16.0f;
        f.age = 0.0f;
        f.maxAge = 1.5f + 1.4f * next01();
        f.colorArgb = FeatherColorFor(ev.plumage, i);
        f.size = 0.10f + 0.08f * next01();
        m_feathers.push_back(f);
    }
}

void CoopFlockMirror::Tick(float dt, uint32_t nowMs, const Config& cfg, const sa::CVector& playerPos,
                           const std::function<float(float, float, float, bool*)>& findGroundZ) {
    float alpha = std::min(1.0f, 16.0f * dt);
    m_renderPigeons.clear();
    m_renderPigeons.reserve(m_entries.size());

    bool nearPigeon = false;
    int allies = 0;
    int hostiles = 0;

    for (MirroredEntry& e : m_entries) {
        Pigeon& r = e.render;
        const NetPigeonRecord& t = e.target;

        r.pos += (t.pos - r.pos) * alpha;
        r.yaw = LerpAngle(r.yaw, t.yaw, alpha);
        r.pitch += (t.pitch - r.pitch) * alpha;
        r.roll += (t.roll - r.roll) * alpha;
        r.wingFold += (t.wingFold - r.wingFold) * alpha;

        if (r.wingFold < 0.5f && r.state != PigeonState::Falling) {
            r.wingPhase = std::fmod(r.wingPhase + 20.0f * dt, kTwoPi);
        } else {
            r.wingPhase = t.wingPhase;
            r.peckPhase = std::fmod(r.peckPhase + 7.5f * dt, kTwoPi);
        }

        e.groundRefreshTimer -= dt;
        if (e.groundRefreshTimer <= 0.0f && findGroundZ) {
            bool found = false;
            float gz = findGroundZ(r.pos.x, r.pos.y, r.pos.z + 2.5f, &found);
            if (found) r.groundZ = gz;
            e.groundRefreshTimer = 0.35f;
        }

        if (r.state != PigeonState::Falling) {
            if (r.disposition == Disposition::Ally) ++allies;
            else if (r.disposition == Disposition::Hostile) ++hostiles;
            if ((r.pos - playerPos).Length() < 16.0f) nearPigeon = true;
        }
        m_renderPigeons.push_back(r);
    }

    for (FeatherParticle& f : m_feathers) {
        f.age += dt;
        f.vel.x *= std::max(0.0f, 1.0f - 2.2f * dt);
        f.vel.y *= std::max(0.0f, 1.0f - 2.2f * dt);
        f.vel.z = std::max(-0.95f, f.vel.z - 2.8f * dt);
        f.pos += f.vel * dt;
        f.pos.x += std::sin(f.age * 5.0f + f.yaw) * 0.25f * dt;
        f.yaw += f.spin * dt;
    }
    m_feathers.erase(
        std::remove_if(m_feathers.begin(), m_feathers.end(),
                       [](const FeatherParticle& f) { return f.age >= f.maxAge; }),
        m_feathers.end());

    bool recentActivity = (m_lastHudActivityMs > 0) && (nowMs - m_lastHudActivityMs < 7500);
    bool wantHud = cfg.showHud &&
                   (cfg.alwaysShowHud || allies > 0 || hostiles > 0 || !m_crumbs.empty() ||
                    recentActivity || nearPigeon);
    float targetAlpha = wantHud ? 1.0f : 0.0f;
    m_hudAlpha += (targetAlpha - m_hudAlpha) * std::min(1.0f, (wantHud ? 7.0f : 3.5f) * dt);
    if (m_hudAlpha < 0.005f) m_hudAlpha = 0.0f;
}

bool CoopFlockMirror::IsActiveFor(const sa::CVector& clientPos, uint32_t nowMs, float maxHostDist) const {
    if (!m_hasSnapshot) return false;
    if (nowMs >= m_lastSnapshotMs && (nowMs - m_lastSnapshotMs) > 2500) return false;
    return (clientPos - m_hostPos).Length() <= maxHostDist;
}

bool CoopFlockMirror::IsStale(uint32_t nowMs, uint32_t maxAgeMs) const {
    if (!m_hasSnapshot) return true;
    return nowMs >= m_lastSnapshotMs && (nowMs - m_lastSnapshotMs) > maxAgeMs;
}

uint32_t CoopFlockMirror::FindHitPigeon(const sa::CVector& rayOrigin, const sa::CVector& rayDir, float maxDist) const {
    uint32_t bestId = 0;
    float bestDist = maxDist;
    for (const Pigeon& p : m_renderPigeons) {
        if (p.state == PigeonState::Falling) continue;
        float t = RaySphereHit(rayOrigin, rayDir, p.pos + sa::CVector{0.0f, 0.0f, 0.12f}, 0.65f * p.scale, bestDist);
        if (t >= 0.0f && t < bestDist) {
            bestDist = t;
            bestId = p.id;
        }
    }
    return bestId;
}

uint32_t CoopFlockMirror::FindMeleePigeon(const sa::CVector& strikePos, float radius) const {
    for (const Pigeon& p : m_renderPigeons) {
        if (p.state == PigeonState::Falling) continue;
        if ((p.pos - strikePos).Length() <= radius) return p.id;
    }
    return 0;
}

HudModel CoopFlockMirror::BuildHudModel(const Config& cfg, uint32_t nowMs, bool aimingTarget) const {
    HudModel h;
    for (const Pigeon& p : m_renderPigeons) {
        if (p.state == PigeonState::Falling) continue;
        ++h.totalCount;
        if (p.disposition == Disposition::Ally) ++h.allyCount;
        else if (p.disposition == Disposition::Hostile) ++h.hostileCount;
    }
    h.trust = m_trust;
    h.alpha = m_hudAlpha;
    h.visible = cfg.showHud && m_hudAlpha > 0.01f;

    if (h.hostileCount >= 4) {
        h.attitude = "SWARM!";
        h.attitudeColor = 0xF05850;
    } else if (h.hostileCount > 0) {
        h.attitude = "HOSTILE";
        h.attitudeColor = 0xEE7A52;
    } else if (h.allyCount > 0) {
        h.attitude = "ALLIED";
        h.attitudeColor = 0x8BE0A4;
    } else if (m_trust >= 15) {
        h.attitude = "FRIENDLY";
        h.attitudeColor = 0xB8E098;
    } else if (m_trust <= -20) {
        h.attitude = "WARY";
        h.attitudeColor = 0xE6A05A;
    } else {
        h.attitude = "NEUTRAL";
        h.attitudeColor = 0xD8BE86;
    }

    switch (m_allyMode) {
        case AllyMode::Aggressive: h.modeLabel = "ASSAULT"; break;
        case AllyMode::Roost: h.modeLabel = "ROOST"; break;
        case AllyMode::Support:
        default: h.modeLabel = "SUPPORT"; break;
    }

    h.feedKey = KeyLabel(cfg.feedKey);
    h.commandKey = KeyLabel(cfg.commandKey);
    h.provokeKey = KeyLabel(cfg.provokeKey);
    h.aimingTarget = aimingTarget && h.allyCount > 0;
    h.commandAction = (h.allyCount > 0) ? ("Mode: " + h.modeLabel) : "Whistle Flock";

    if (!m_toastText.empty() && nowMs < m_toastUntilMs) {
        uint32_t remain = m_toastUntilMs - nowMs;
        h.toastText = m_toastText;
        h.toastColor = m_toastColor;
        h.toastAlpha = (remain < 450) ? (static_cast<float>(remain) / 450.0f) : 1.0f;
    }
    return h;
}

}  // namespace pigeons
