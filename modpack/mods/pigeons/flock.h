#pragma once
// Core Pigeon Flock simulation: ambient roosting/flying pigeons, bread-crumb feeding & bonding,
// allied combat & scavenging support, hostile swarm dive-bombing, droppings, and feather physics.
// Designed to be pure C++ (decoupled from GTA SA memory via WorldBridge) so it is 100% unit-testable.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "config.h"
#include "game_sa.h"
#include "sound.h"

namespace pigeons {

using sa::CVector;

enum class Plumage : uint8_t {
    Rock = 0,      // classic slate-grey city pigeon with iridescent green/purple neck
    White = 1,     // bright white city dove/pigeon
    Speckled = 2,  // warm brown-grey mottled pigeon
    King = 3,      // rare dark navy alpha pigeon with golden sheen
};

enum class Disposition : uint8_t {
    Neutral = 0,
    Ally = 1,
    Hostile = 2,
};

enum class PigeonState : uint8_t {
    GroundIdle = 0,
    GroundPeck = 1,
    GroundEat = 2,
    Takeoff = 3,
    FlyCruise = 4,
    FlyCircle = 5,
    AllyOrbit = 6,
    AllyDiveAttack = 7,
    AllyScavenge = 8,
    HostileCircle = 9,
    HostileDiveAttack = 10,
    Fleeing = 11,
    Falling = 12,
};

enum class AllyMode : uint8_t {
    Support = 0,     // orbit CJ, defend against attackers, scavenge small gifts
    Aggressive = 1,  // actively hunt threats & commanded targets with faster dives
    Roost = 2,       // calm perched/low-hover mode around CJ
};

struct Pigeon {
    uint32_t id = 0;
    Plumage plumage = Plumage::Rock;
    Disposition disposition = Disposition::Neutral;
    PigeonState state = PigeonState::GroundIdle;

    CVector pos{};
    CVector vel{};
    float yaw = 0.0f;    // radians: 0 = +Y (north), +pi/2 = -X (matching GTA SA heading)
    float pitch = 0.0f;  // radians: positive = nose up
    float roll = 0.0f;   // radians: positive = banking right
    float scale = 1.0f;
    float hp = 20.0f;

    float wingPhase = 0.0f;
    float wingFold = 1.0f;   // 0 = full wings spread, 1 = folded perched
    float peckPhase = 0.0f;  // 0..2pi ground head bob / peck animation
    float groundZ = 0.0f;
    float groundRefreshTimer = 0.0f;

    float stateTimer = 0.0f;
    float attackCooldown = 0.0f;
    float droppingCooldown = 0.0f;
    float scavengeCooldown = 12.0f;
    float cooTimer = 5.0f;

    int targetPedHandle = -1;
    CVector homeAnchor{};
    float orbitAngle = 0.0f;
    float orbitRadius = 4.5f;
    float orbitHeight = 3.5f;
    float aggroFlash = 0.0f;
};

struct CrumbPile {
    CVector pos{};
    int bitesRemaining = 8;
    float lifetime = 26.0f;
};

struct FeatherParticle {
    CVector pos{};
    CVector vel{};
    float yaw = 0.0f;
    float spin = 0.0f;
    float age = 0.0f;
    float maxAge = 2.4f;
    uint32_t colorArgb = 0xFFE6E8EC;
    float size = 0.14f;
};

struct DroppingProjectile {
    CVector pos{};
    CVector vel{};
    bool fromAlly = false;
    int targetPedHandle = -1;
    float age = 0.0f;
    bool active = true;
};

struct NearbyPed {
    int handle = -1;
    CVector pos{};
    float health = 100.0f;
    int pedType = 0;
    bool targetingPlayer = false;
    bool isCop = false;
};

struct FrameInput {
    uint32_t nowMs = 0;
    float dt = 0.016f;

    bool playerValid = false;
    bool playerAlive = false;
    bool playerInVehicle = false;
    int playerArea = 0;

    CVector playerPos{};
    float playerHeading = 0.0f;
    CVector playerVel{};
    float playerHealth = 100.0f;
    float playerMaxHealth = 100.0f;

    CVector camSource{};
    CVector camFront{0.0f, 1.0f, 0.0f};
    bool aiming = false;
    bool firing = false;
    int activeWeapon = 0;

    bool feedPressed = false;
    bool commandPressed = false;
    bool provokePressed = false;

    int aimedPedHandle = -1;
    int remoteNearbyFlocks = 0;  // number of remote co-op players with active flocks nearby
    std::vector<NearbyPed> nearbyPeds;
};

struct WorldBridge {
    std::function<float(float x, float y, float z, bool* found)> findGroundZ;
    std::function<bool(const CVector& from, const CVector& to)> lineOfSightClear;
    std::function<bool(int pedHandle, int damage, int bodyPart)> damagePed;
    std::function<bool(int damage, int bodyPart)> damagePlayer;
    std::function<void(float amount)> healPlayer;
    std::function<void(const CVector& pos, int amount)> spawnCashGift;
    std::function<void(int pedHandle, uint16_t speechCtx)> pedReactSpeech;
    std::function<void(uint16_t speechCtx)> playerSpeech;
    std::function<void(PigeonSound sound, const CVector& pos, float gain, bool is2D)> playSound;
    std::function<void(const CVector& pos, Plumage plumage, int count, float speedScale)> onFeathers;
};

struct HudModel {
    bool visible = false;
    float alpha = 0.0f;

    std::string attitude = "NEUTRAL";
    uint32_t attitudeColor = 0xD8BE86;
    std::string modeLabel = "SUPPORT";

    int allyCount = 0;
    int hostileCount = 0;
    int totalCount = 0;
    int trust = 0;  // -100..+100

    std::string feedKey = "J";
    std::string commandKey = "K";
    std::string provokeKey = "L";
    std::string commandAction = "Whistle Flock";
    bool aimingTarget = false;

    std::string toastText;
    uint32_t toastColor = 0xF5F1E6;
    float toastAlpha = 0.0f;
};

// Pure geometric ray-vs-sphere hit test used for shooting pigeons out of the sky.
// Returns hit distance along the ray (>= 0) or -1.0f if no intersection within maxDist.
float RaySphereHit(const CVector& rayOrigin, const CVector& rayDir,
                   const CVector& sphereCenter, float radius, float maxDist);

class FlockSimulation {
public:
    FlockSimulation() = default;

    void Init(const Config& cfg);
    void SetIdPrefix(uint16_t prefix);
    void ReloadConfig(const Config& cfg);
    void Reset();

    void Tick(const FrameInput& in, const WorldBridge& world);
    HudModel BuildHudModel(uint32_t nowMs) const;

    const Config& GetConfig() const { return m_cfg; }
    const std::vector<Pigeon>& Pigeons() const { return m_pigeons; }
    const std::vector<CrumbPile>& Crumbs() const { return m_crumbs; }
    const std::vector<FeatherParticle>& Feathers() const { return m_feathers; }
    const std::vector<DroppingProjectile>& Droppings() const { return m_droppings; }

    int Trust() const { return m_trust; }
    AllyMode CurrentAllyMode() const { return m_allyMode; }
    int CountDisposition(Disposition d) const;
    int CommandTargetHandle() const { return m_commandTargetHandle; }

    // Exposed helpers for deterministic unit testing and co-op remote client actions.
    void SpawnPigeonAt(const CVector& pos, Disposition disp, Plumage plumage, bool airborne);
    void ApplyRemoteAction(uint8_t actionKind, uint32_t targetPigeonId, const CVector& pos,
                           const CVector& dir, uint32_t nowMs, const WorldBridge& world);

private:
    float NextRand01();
    float RandRange(float lo, float hi);
    int RandInt(int lo, int hi);

    void ShowToast(const std::string& text, uint32_t rgb, uint32_t nowMs, uint32_t durationMs = 2600);
    void PlaySfx(const WorldBridge& world, PigeonSound sound, const CVector& pos,
                 float gain = 1.0f, bool is2D = false) const;
    void EmitFeathers(const CVector& pos, Plumage plumage, int count, float speedScale = 1.0f);
    void AdjustTrust(int delta);

    void HandleFeedAction(const FrameInput& in, const WorldBridge& world);
    void HandleCommandAction(const FrameInput& in, const WorldBridge& world);
    void HandleProvokeAction(const FrameInput& in, const WorldBridge& world);
    void HandlePlayerAttackChecks(const FrameInput& in, const WorldBridge& world);
    void ProvokeNearbyPigeons(const CVector& origin, float radius, int maxConvert,
                              uint32_t nowMs, const WorldBridge& world, const char* toastMsg);

    void MaintainFlockPopulation(const FrameInput& in, const WorldBridge& world);
    int PickAllyTargetPed(const FrameInput& in, const Pigeon& p) const;
    const NearbyPed* FindNearbyPed(const FrameInput& in, int handle) const;

    void UpdatePigeon(Pigeon& p, const FrameInput& in, const WorldBridge& world);
    void UpdateCrumbs(float dt);
    void UpdateFeathers(float dt);
    void UpdateDroppings(const FrameInput& in, const WorldBridge& world);
    void SteerToward(Pigeon& p, const CVector& target, float desiredSpeed, float turnAccel, float dt);
    void ApplyFlockSeparation(Pigeon& p, float dt);

    Config m_cfg;
    uint32_t m_rng = 0x5A17C0DEu;
    uint32_t m_idPrefix = 0;
    uint32_t m_nextId = 1;

    std::vector<Pigeon> m_pigeons;
    std::vector<CrumbPile> m_crumbs;
    std::vector<FeatherParticle> m_feathers;
    std::vector<DroppingProjectile> m_droppings;

    int m_trust = 0;  // -100..+100
    AllyMode m_allyMode = AllyMode::Support;
    int m_commandTargetHandle = -1;
    uint32_t m_commandTargetUntilMs = 0;

    float m_lastPlayerHealth = 100.0f;
    bool m_hasPrevHealth = false;
    uint32_t m_lastPlayerHurtMs = 0;
    uint32_t m_lastShotCheckMs = 0;
    uint32_t m_lastAmbientCooMs = 0;
    uint32_t m_lastWingFlapMs = 0;
    uint32_t m_lastSwooshMs = 0;
    bool m_prevFiring = false;
    float m_spawnCooldown = 0.4f;
    float m_hudAlpha = 0.0f;
    uint32_t m_lastHudActivityMs = 0;
    bool m_lastAimingTarget = false;

    std::string m_toastText;
    uint32_t m_toastColor = 0xF5F1E6;
    uint32_t m_toastUntilMs = 0;
    const WorldBridge* m_activeWorld = nullptr;
};

}  // namespace pigeons
