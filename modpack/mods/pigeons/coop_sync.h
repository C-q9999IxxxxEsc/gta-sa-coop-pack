#pragma once
// Co-op network serialization and client-side interpolated mirror for Pigeons.asi.
// Pure C++ (no Win32 / GTA SA memory calls) so packet encoding, decoding, and interpolation
// are 100% unit-testable offline.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "config.h"
#include "flock.h"
#include "game_sa.h"
#include "sound.h"

namespace pigeons {

constexpr uint32_t kModTagPigeons = 0x4E474950u;  // "PIGN"
constexpr uint8_t kPigeonNetVersion = 1;

enum class PigeonNetMsg : uint8_t {
    Snapshot = 1,
    SoundEvent = 2,
    FeathersEvent = 3,
    ClientAction = 4,
};

enum class RemoteActionKind : uint8_t {
    Feed = 1,
    Command = 2,
    Provoke = 3,
    HitPigeon = 4,
    StartleNear = 5,
};

struct NetPigeonRecord {
    uint32_t id = 0;
    sa::CVector pos{};
    float yaw = 0.0f;
    float pitch = 0.0f;
    float roll = 0.0f;
    float scale = 1.0f;
    float wingFold = 0.0f;
    float wingPhase = 0.0f;
    float peckPhase = 0.0f;
    Plumage plumage = Plumage::Rock;
    Disposition disposition = Disposition::Neutral;
    PigeonState state = PigeonState::GroundIdle;
};

struct FlockSnapshot {
    int trust = 0;
    AllyMode allyMode = AllyMode::Support;
    sa::CVector hostPos{};
    std::vector<NetPigeonRecord> pigeons;
    std::vector<sa::CVector> crumbs;
    std::vector<sa::CVector> droppings;
};

struct NetSoundEvent {
    PigeonSound sound = PigeonSound::Coo;
    float gain = 1.0f;
    bool is2D = false;
    sa::CVector pos{};
};

struct NetFeathersEvent {
    Plumage plumage = Plumage::Rock;
    int count = 4;
    float speedScale = 1.0f;
    sa::CVector pos{};
};

struct NetClientAction {
    RemoteActionKind kind = RemoteActionKind::Feed;
    uint32_t targetPigeonId = 0;
    sa::CVector pos{};
    sa::CVector dir{};
};

// Pure binary wire codecs (little-endian, bounds-checked).
std::vector<uint8_t> EncodeSnapshot(const FlockSimulation& sim, const sa::CVector& hostPos);
bool DecodeSnapshot(const uint8_t* data, size_t len, FlockSnapshot& out);

std::vector<uint8_t> EncodeSoundEvent(const NetSoundEvent& ev);
bool DecodeSoundEvent(const uint8_t* data, size_t len, NetSoundEvent& out);

std::vector<uint8_t> EncodeFeathersEvent(const NetFeathersEvent& ev);
bool DecodeFeathersEvent(const uint8_t* data, size_t len, NetFeathersEvent& out);

std::vector<uint8_t> EncodeClientAction(const NetClientAction& act);
bool DecodeClientAction(const uint8_t* data, size_t len, NetClientAction& out);

// Connected-client mirror that smoothly interpolates host pigeon snapshots at 60 FPS,
// animates local feather bursts, and detects ray-sphere hits against synced pigeons.
class CoopFlockMirror {
public:
    void Reset();
    void ApplySnapshot(const FlockSnapshot& snap, uint32_t nowMs);
    void AddFeathers(const NetFeathersEvent& ev);
    void ShowToast(const std::string& text, uint32_t rgb, uint32_t nowMs, uint32_t durationMs = 2400);

    // Advances smooth interpolation, feather physics, and ground shadow heights.
    void Tick(float dt, uint32_t nowMs, const Config& cfg, const sa::CVector& playerPos,
              const std::function<float(float, float, float, bool*)>& findGroundZ);

    // Returns true when we have a fresh snapshot and the remote peer is within visibility range.
    bool IsActiveFor(const sa::CVector& clientPos, uint32_t nowMs, float maxHostDist = 115.0f) const;

    // Returns true when this peer mirror has stopped receiving snapshots and can be pruned.
    bool IsStale(uint32_t nowMs, uint32_t maxAgeMs = 4000) const;

    // Ray-sphere hit test against mirrored pigeons (returns pigeon id > 0, or 0 on miss).
    uint32_t FindHitPigeon(const sa::CVector& rayOrigin, const sa::CVector& rayDir, float maxDist) const;

    // Melee sphere hit test against mirrored pigeons (returns pigeon id > 0, or 0 on miss).
    uint32_t FindMeleePigeon(const sa::CVector& strikePos, float radius) const;

    HudModel BuildHudModel(const Config& cfg, uint32_t nowMs, bool aimingTarget) const;

    const std::vector<Pigeon>& Pigeons() const { return m_renderPigeons; }
    const std::vector<CrumbPile>& Crumbs() const { return m_crumbs; }
    const std::vector<FeatherParticle>& Feathers() const { return m_feathers; }
    const std::vector<DroppingProjectile>& Droppings() const { return m_droppings; }
    const sa::CVector& HostPos() const { return m_hostPos; }
    int Trust() const { return m_trust; }
    AllyMode CurrentAllyMode() const { return m_allyMode; }

private:
    struct MirroredEntry {
        Pigeon render;
        NetPigeonRecord target;
        uint32_t lastSeenMs = 0;
        float groundRefreshTimer = 0.0f;
    };

    std::vector<MirroredEntry> m_entries;
    std::vector<Pigeon> m_renderPigeons;
    std::vector<CrumbPile> m_crumbs;
    std::vector<FeatherParticle> m_feathers;
    std::vector<DroppingProjectile> m_droppings;

    sa::CVector m_hostPos{};
    uint32_t m_lastSnapshotMs = 0;
    bool m_hasSnapshot = false;
    int m_trust = 0;
    AllyMode m_allyMode = AllyMode::Support;
    float m_hudAlpha = 0.0f;
    uint32_t m_lastHudActivityMs = 0;
    std::string m_toastText;
    uint32_t m_toastColor = 0xF5F1E6;
    uint32_t m_toastUntilMs = 0;
    uint32_t m_rng = 0x71C00123u;
};

}  // namespace pigeons
