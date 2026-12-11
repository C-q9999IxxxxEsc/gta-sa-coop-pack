#include "flock.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace pigeons {

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kTwoPi = 6.28318530f;

// GTA SA native global speech contexts (CPed::Say).
constexpr uint16_t kSpeechPedPanic = 319;
constexpr uint16_t kSpeechPedPain = 340;
constexpr uint16_t kSpeechPlayerPositive = 37;
constexpr uint16_t kSpeechPlayerNegative = 36;

float WrapAngle(float a) {
    while (a > kPi) a -= kTwoPi;
    while (a < -kPi) a += kTwoPi;
    return a;
}

float HeadingFromXY(float dx, float dy) {
    return std::atan2(-dx, dy);
}

CVector ForwardFromHeading(float heading) {
    return {-std::sin(heading), std::cos(heading), 0.0f};
}

bool IsGunWeapon(int weapon) {
    return weapon >= 22 && weapon <= 38;
}

bool IsMeleeWeapon(int weapon) {
    return weapon >= 0 && weapon <= 15;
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

float SafeGroundZ(const WorldBridge& world, float x, float y, float z, bool* foundOut = nullptr) {
    if (world.findGroundZ) {
        bool found = false;
        float gz = world.findGroundZ(x, y, z, &found);
        if (foundOut) *foundOut = found;
        if (found) return gz;
    }
    if (foundOut) *foundOut = false;
    return z - 1.0f;
}

}  // namespace

float RaySphereHit(const CVector& rayOrigin, const CVector& rayDir,
                   const CVector& sphereCenter, float radius, float maxDist) {
    CVector d = rayDir.Normalized();
    CVector oc = sphereCenter - rayOrigin;
    float proj = oc.Dot(d);
    if (proj < 0.0f || proj > maxDist + radius) return -1.0f;
    CVector closest = rayOrigin + d * proj;
    float distSq = (sphereCenter - closest).LengthSq();
    float rSq = radius * radius;
    if (distSq > rSq) return -1.0f;
    float halfChord = std::sqrt(std::max(0.0f, rSq - distSq));
    float hitT = std::max(0.0f, proj - halfChord);
    return (hitT <= maxDist) ? hitT : -1.0f;
}

void FlockSimulation::Init(const Config& cfg) {
    m_cfg = cfg;
    Reset();
}

void FlockSimulation::SetIdPrefix(uint16_t prefix) {
    m_idPrefix = static_cast<uint32_t>(prefix) << 16;
    m_nextId = 1;
}

void FlockSimulation::ReloadConfig(const Config& cfg) {
    m_cfg = cfg;
    if (static_cast<int>(m_pigeons.size()) > m_cfg.maxPigeons) {
        m_pigeons.resize(static_cast<size_t>(m_cfg.maxPigeons));
    }
}

void FlockSimulation::Reset() {
    m_pigeons.clear();
    m_crumbs.clear();
    m_feathers.clear();
    m_droppings.clear();
    m_trust = 0;
    m_allyMode = AllyMode::Support;
    m_commandTargetHandle = -1;
    m_commandTargetUntilMs = 0;
    m_hasPrevHealth = false;
    m_lastPlayerHurtMs = 0;
    m_lastShotCheckMs = 0;
    m_lastAmbientCooMs = 0;
    m_lastWingFlapMs = 0;
    m_lastSwooshMs = 0;
    m_prevFiring = false;
    m_spawnCooldown = 0.25f;
    m_hudAlpha = 0.0f;
    m_lastHudActivityMs = 0;
    m_lastAimingTarget = false;
    m_toastText.clear();
    m_toastUntilMs = 0;
}

float FlockSimulation::NextRand01() {
    // Xorshift32 PRNG (deterministic, fast, zero heap allocation).
    uint32_t x = m_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    m_rng = x ? x : 0xA341316Cu;
    return static_cast<float>(m_rng & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

float FlockSimulation::RandRange(float lo, float hi) {
    return lo + (hi - lo) * NextRand01();
}

int FlockSimulation::RandInt(int lo, int hi) {
    if (hi <= lo) return lo;
    return lo + static_cast<int>(NextRand01() * static_cast<float>(hi - lo + 1));
}

void FlockSimulation::ShowToast(const std::string& text, uint32_t rgb, uint32_t nowMs, uint32_t durationMs) {
    m_toastText = text;
    m_toastColor = rgb;
    m_toastUntilMs = nowMs + durationMs;
    m_lastHudActivityMs = nowMs;
}

void FlockSimulation::PlaySfx(const WorldBridge& world, PigeonSound sound, const CVector& pos,
                              float gain, bool is2D) const {
    if (m_cfg.enableSound && world.playSound) {
        world.playSound(sound, pos, gain, is2D);
    }
}

void FlockSimulation::AdjustTrust(int delta) {
    m_trust = std::clamp(m_trust + delta, -100, 100);
}

int FlockSimulation::CountDisposition(Disposition d) const {
    int n = 0;
    for (const Pigeon& p : m_pigeons) {
        if (p.state == PigeonState::Falling) continue;
        if (p.disposition == d) ++n;
    }
    return n;
}

void FlockSimulation::EmitFeathers(const CVector& pos, Plumage plumage, int count, float speedScale) {
    constexpr size_t kMaxFeathers = 140;
    if (m_activeWorld && m_activeWorld->onFeathers && count > 0) {
        m_activeWorld->onFeathers(pos, plumage, count, speedScale);
    }
    for (int i = 0; i < count; ++i) {
        if (m_feathers.size() >= kMaxFeathers) {
            m_feathers.erase(m_feathers.begin());
        }
        float ang = RandRange(0.0f, kTwoPi);
        float spd = RandRange(0.7f, 2.8f) * speedScale;
        FeatherParticle f;
        f.pos = pos + CVector{RandRange(-0.15f, 0.15f), RandRange(-0.15f, 0.15f), RandRange(-0.08f, 0.22f)};
        f.vel = {std::cos(ang) * spd, std::sin(ang) * spd, RandRange(0.5f, 2.4f) * speedScale};
        f.yaw = RandRange(0.0f, kTwoPi);
        f.spin = RandRange(-8.0f, 8.0f);
        f.age = 0.0f;
        f.maxAge = RandRange(1.5f, 2.9f);
        f.colorArgb = FeatherColorFor(plumage, i);
        f.size = RandRange(0.10f, 0.18f);
        m_feathers.push_back(f);
    }
}

void FlockSimulation::SpawnPigeonAt(const CVector& pos, Disposition disp, Plumage plumage, bool airborne) {
    Pigeon p;
    p.id = m_idPrefix | (m_nextId++ & 0xFFFFu);
    p.plumage = plumage;
    p.disposition = disp;
    p.pos = pos;
    p.groundZ = airborne ? (pos.z - 4.0f) : pos.z;
    p.yaw = RandRange(-kPi, kPi);
    p.scale = (plumage == Plumage::King) ? RandRange(1.12f, 1.24f) : RandRange(0.92f, 1.12f);
    p.hp = (plumage == Plumage::King) ? 35.0f : 20.0f;
    p.wingPhase = RandRange(0.0f, kTwoPi);
    p.peckPhase = RandRange(0.0f, kTwoPi);
    p.homeAnchor = pos;
    p.orbitAngle = RandRange(0.0f, kTwoPi);
    p.orbitRadius = RandRange(3.2f, 7.0f);
    p.orbitHeight = RandRange(2.8f, 5.8f);
    p.scavengeCooldown = RandRange(12.0f, 26.0f);
    p.droppingCooldown = RandRange(2.5f, 6.5f);
    p.cooTimer = RandRange(1.2f, 6.5f);

    if (disp == Disposition::Ally) {
        p.state = airborne ? PigeonState::AllyOrbit : PigeonState::GroundIdle;
        p.wingFold = airborne ? 0.0f : 1.0f;
    } else if (disp == Disposition::Hostile) {
        p.state = PigeonState::HostileCircle;
        p.wingFold = 0.0f;
        p.aggroFlash = 1.0f;
    } else if (airborne) {
        p.state = PigeonState::FlyCircle;
        p.wingFold = 0.0f;
        p.vel = ForwardFromHeading(p.yaw) * RandRange(5.5f, 8.0f);
    } else {
        p.state = (NextRand01() < 0.6f) ? PigeonState::GroundPeck : PigeonState::GroundIdle;
        p.wingFold = 1.0f;
    }
    p.stateTimer = RandRange(2.5f, 7.5f);
    m_pigeons.push_back(p);
}

const NearbyPed* FlockSimulation::FindNearbyPed(const FrameInput& in, int handle) const {
    if (handle < 0) return nullptr;
    for (const NearbyPed& np : in.nearbyPeds) {
        if (np.handle == handle && np.health > 0.0f) return &np;
    }
    return nullptr;
}

void FlockSimulation::HandleFeedAction(const FrameInput& in, const WorldBridge& world) {
    if (!in.feedPressed || !in.playerAlive || in.playerInVehicle) return;

    CVector fwd = ForwardFromHeading(in.playerHeading);
    CVector dropPos = in.playerPos + fwd * 2.1f;
    bool found = false;
    float gz = SafeGroundZ(world, dropPos.x, dropPos.y, in.playerPos.z + 1.5f, &found);
    dropPos.z = found ? (gz + 0.03f) : (in.playerPos.z - 0.95f);

    if (m_crumbs.size() >= 6) {
        m_crumbs.erase(m_crumbs.begin());
    }
    m_crumbs.push_back(CrumbPile{dropPos, 9, 26.0f});

    int attracted = 0;
    int calmed = 0;
    for (Pigeon& p : m_pigeons) {
        if (p.state == PigeonState::Falling) continue;
        float dist = (p.pos - dropPos).Length();
        if (dist > 28.0f) continue;

        if (p.disposition == Disposition::Neutral) {
            if (p.state == PigeonState::GroundIdle || p.state == PigeonState::GroundPeck ||
                p.state == PigeonState::FlyCircle || p.state == PigeonState::FlyCruise ||
                p.state == PigeonState::Fleeing) {
                p.state = PigeonState::GroundEat;
                p.stateTimer = RandRange(4.0f, 7.0f);
                ++attracted;
            }
        } else if (p.disposition == Disposition::Hostile && calmed < 2 && m_trust > -70) {
            p.disposition = Disposition::Neutral;
            p.state = PigeonState::GroundEat;
            p.stateTimer = 4.5f;
            p.aggroFlash = 0.0f;
            ++calmed;
        }
    }

    // If no pigeons are nearby yet, flutter 2-3 eager city pigeons in from nearby roofs!
    if (attracted == 0 && static_cast<int>(m_pigeons.size()) < m_cfg.maxPigeons) {
        int toSpawn = std::min(3, m_cfg.maxPigeons - static_cast<int>(m_pigeons.size()));
        for (int i = 0; i < toSpawn; ++i) {
            float ang = RandRange(0.0f, kTwoPi);
            float r = RandRange(9.0f, 16.0f);
            CVector sp = dropPos + CVector{std::cos(ang) * r, std::sin(ang) * r, RandRange(4.0f, 8.5f)};
            Plumage plum = (NextRand01() < 0.2f) ? Plumage::White : Plumage::Rock;
            SpawnPigeonAt(sp, Disposition::Neutral, plum, true);
            m_pigeons.back().state = PigeonState::GroundEat;
            m_pigeons.back().stateTimer = 6.0f;
            ++attracted;
        }
    }

    if (attracted > 0 || calmed > 0) AdjustTrust(6);
    PlaySfx(world, PigeonSound::FeedToss, dropPos, 0.85f, true);
    if (attracted > 0) {
        PlaySfx(world, PigeonSound::WingFlap, dropPos, 0.72f);
    }
    if (world.playerSpeech) world.playerSpeech(kSpeechPlayerPositive);

    if (calmed > 0) {
        ShowToast("CRUMBS TOSSED - CALMED ANGRY PIGEONS", 0x9CE08E, in.nowMs);
    } else if (attracted > 0) {
        ShowToast("CRUMBS TOSSED - PIGEONS FLOCKING!", 0xEED484, in.nowMs);
    } else {
        ShowToast("CRUMBS TOSSED ON GROUND", 0xD8BE86, in.nowMs);
    }
}

void FlockSimulation::HandleCommandAction(const FrameInput& in, const WorldBridge& world) {
    if (!in.commandPressed || !in.playerAlive) return;

    int allyCount = CountDisposition(Disposition::Ally);
    if (allyCount == 0) {
        // Whistle to rally nearby neutral pigeons if trust is positive!
        int recruited = 0;
        if (m_trust >= 12) {
            for (Pigeon& p : m_pigeons) {
                if (recruited >= 2 || CountDisposition(Disposition::Ally) >= m_cfg.maxAllies) break;
                if (p.disposition == Disposition::Neutral && p.state != PigeonState::Falling &&
                    (p.pos - in.playerPos).Length() <= 30.0f) {
                    p.disposition = Disposition::Ally;
                    p.state = PigeonState::AllyOrbit;
                    p.stateTimer = 4.0f;
                    ++recruited;
                }
            }
        }
        if (recruited > 0) {
            PlaySfx(world, PigeonSound::Whistle, in.playerPos, 0.85f, true);
            PlaySfx(world, PigeonSound::BondChirp, in.playerPos, 0.80f);
            ShowToast("WHISTLED - ALLIED PIGEONS RALLIED!", 0x8BE0A4, in.nowMs);
        } else {
            PlaySfx(world, PigeonSound::Whistle, in.playerPos, 0.75f, true);
            ShowToast("FEED PIGEONS [" + KeyLabel(m_cfg.feedKey) + "] TO BOND ALLIES", 0xEED484, in.nowMs);
        }
        return;
    }

    // If aiming at a valid NPC, lock the allied flock onto that target immediately!
    if (in.aimedPedHandle >= 0 && FindNearbyPed(in, in.aimedPedHandle)) {
        m_commandTargetHandle = in.aimedPedHandle;
        m_commandTargetUntilMs = in.nowMs + 18000;
        int launched = 0;
        for (Pigeon& p : m_pigeons) {
            if (p.disposition != Disposition::Ally || p.state == PigeonState::Falling) continue;
            p.targetPedHandle = in.aimedPedHandle;
            p.state = PigeonState::AllyDiveAttack;
            p.attackCooldown = RandRange(0.0f, 0.55f);
            p.stateTimer = 5.0f;
            ++launched;
        }
        PlaySfx(world, PigeonSound::Whistle, in.playerPos, 0.90f, true);
        if (launched > 0) {
            PlaySfx(world, PigeonSound::WingFlap, in.playerPos, 0.80f);
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "FLOCK ATTACKING TARGET! (%d ALLIES)", launched);
        ShowToast(buf, 0x7BE6B8, in.nowMs);
        return;
    }

    // Otherwise cycle ally command mode: Support -> Aggressive -> Roost -> Support.
    switch (m_allyMode) {
        case AllyMode::Support:
            m_allyMode = AllyMode::Aggressive;
            ShowToast("FLOCK MODE: ASSAULT (HUNT THREATS)", 0xF0B866, in.nowMs);
            break;
        case AllyMode::Aggressive:
            m_allyMode = AllyMode::Roost;
            m_commandTargetHandle = -1;
            ShowToast("FLOCK MODE: ROOST (STAY CALM)", 0xA8C8E8, in.nowMs);
            break;
        case AllyMode::Roost:
        default:
            m_allyMode = AllyMode::Support;
            ShowToast("FLOCK MODE: SUPPORT (DEFEND & SCAVENGE)", 0x8BE0A4, in.nowMs);
            break;
    }
    PlaySfx(world, PigeonSound::Whistle, in.playerPos, 0.85f, true);
}

void FlockSimulation::ProvokeNearbyPigeons(const CVector& origin, float radius, int maxConvert,
                                           uint32_t nowMs, const WorldBridge& world, const char* toastMsg) {
    if (!m_cfg.enableHostileRetaliation) return;

    int turned = 0;
    for (Pigeon& p : m_pigeons) {
        if (turned >= maxConvert) break;
        if (p.state == PigeonState::Falling) continue;
        if ((p.pos - origin).Length() > radius) continue;
        if (p.disposition == Disposition::Neutral) {
            p.disposition = Disposition::Hostile;
            p.state = PigeonState::HostileCircle;
            p.stateTimer = RandRange(0.6f, 2.0f);
            p.attackCooldown = RandRange(0.4f, 1.8f);
            p.aggroFlash = 1.0f;
            p.vel.z = std::max(p.vel.z, 3.2f);
            EmitFeathers(p.pos, p.plumage, 4, 0.7f);
            ++turned;
        }
    }

    if (turned > 0) {
        PlaySfx(world, PigeonSound::AngrySquawk, origin, 0.92f);
        PlaySfx(world, PigeonSound::WingFlap, origin, 0.85f);
        ShowToast(toastMsg, 0xF06860, nowMs);
    }
}

void FlockSimulation::HandleProvokeAction(const FrameInput& in, const WorldBridge& world) {
    if (!in.provokePressed || !in.playerAlive) return;

    AdjustTrust(-18);
    if (world.playerSpeech) world.playerSpeech(kSpeechPlayerNegative);

    int turned = 0;
    if (m_cfg.enableHostileRetaliation) {
        for (Pigeon& p : m_pigeons) {
            if (p.state == PigeonState::Falling) continue;
            if ((p.pos - in.playerPos).Length() > 38.0f) continue;
            if (p.disposition == Disposition::Neutral) {
                p.disposition = Disposition::Hostile;
                p.state = PigeonState::HostileCircle;
                p.stateTimer = RandRange(0.5f, 1.6f);
                p.attackCooldown = RandRange(0.4f, 1.5f);
                p.aggroFlash = 1.0f;
                p.vel.z = std::max(p.vel.z, 3.5f);
                EmitFeathers(p.pos, p.plumage, 4, 0.8f);
                ++turned;
            }
        }
        // If fewer than 4 hostile pigeons exist around CJ, summon an angry rooftop swarm!
        int existingHostile = CountDisposition(Disposition::Hostile);
        if (existingHostile < 4) {
            int toSpawn = std::min(4 - existingHostile, std::max(0, m_cfg.maxPigeons - static_cast<int>(m_pigeons.size())));
            for (int i = 0; i < toSpawn; ++i) {
                float ang = RandRange(0.0f, kTwoPi);
                float r = RandRange(12.0f, 20.0f);
                CVector sp = in.playerPos + CVector{std::cos(ang) * r, std::sin(ang) * r, RandRange(6.0f, 11.0f)};
                Plumage plum = (i == 0 && NextRand01() < 0.35f) ? Plumage::King : Plumage::Rock;
                SpawnPigeonAt(sp, Disposition::Hostile, plum, true);
                m_pigeons.back().attackCooldown = RandRange(0.6f, 2.0f);
                ++turned;
            }
        }
    }

    PlaySfx(world, PigeonSound::AngrySquawk, in.playerPos, 0.95f);
    PlaySfx(world, PigeonSound::WingFlap, in.playerPos, 0.85f);
    if (turned > 0) {
        ShowToast("PIGEON SWARM PROVOKED - INCOMING!", 0xF06860, in.nowMs, 3000);
    } else {
        ShowToast("SHOOED PIGEONS AWAY", 0xE0A868, in.nowMs);
    }
}

void FlockSimulation::HandlePlayerAttackChecks(const FrameInput& in, const WorldBridge& world) {
    if (!in.playerAlive) {
        m_prevFiring = false;
        return;
    }

    // 1. Vehicle impact against ground/low-flying pigeons.
    if (in.playerInVehicle && in.playerVel.Length2D() > 4.5f) {
        for (Pigeon& p : m_pigeons) {
            if (p.state == PigeonState::Falling) continue;
            float dist = (p.pos - in.playerPos).Length();
            if (dist < 2.3f) {
                p.hp = 0.0f;
                p.state = PigeonState::Falling;
                p.vel = in.playerVel * 0.45f + CVector{0.0f, 0.0f, 3.0f};
                EmitFeathers(p.pos, p.plumage, 12, 1.3f);
                PlaySfx(world, PigeonSound::Hurt, p.pos, 0.95f);
                AdjustTrust(-15);
                ProvokeNearbyPigeons(p.pos, 26.0f, 4, in.nowMs, world, "PIGEON HIT - FLOCK ANGERED!");
            }
        }
    }

    // 2. Shooting or melee swatting pigeons when player attacks on foot.
    bool fireTrigger = in.firing && (!m_prevFiring || (in.nowMs - m_lastShotCheckMs >= 110));
    m_prevFiring = in.firing;
    if (!fireTrigger || in.playerInVehicle) return;
    m_lastShotCheckMs = in.nowMs;

    bool hitAny = false;
    bool killedAlly = false;
    CVector hitPos{};

    if (IsGunWeapon(in.activeWeapon)) {
        // Startle very close unbonded neutral pigeons on gunshot.
        bool startledAny = false;
        CVector startlePos{};
        for (Pigeon& p : m_pigeons) {
            if (p.disposition == Disposition::Neutral &&
                (p.state == PigeonState::GroundIdle || p.state == PigeonState::GroundPeck) &&
                (p.pos - in.playerPos).Length() < 16.0f) {
                p.state = PigeonState::Fleeing;
                p.stateTimer = RandRange(2.5f, 4.5f);
                p.vel.z = 3.5f;
                EmitFeathers(p.pos, p.plumage, 2, 0.5f);
                if (!startledAny) {
                    startledAny = true;
                    startlePos = p.pos;
                }
            }
        }
        if (startledAny && in.nowMs - m_lastWingFlapMs >= 260) {
            m_lastWingFlapMs = in.nowMs;
            PlaySfx(world, PigeonSound::WingFlap, startlePos, 0.85f);
        }

        // Ray-sphere intersection from camera along aim direction.
        int bestIdx = -1;
        float bestDist = 65.0f;
        for (size_t i = 0; i < m_pigeons.size(); ++i) {
            const Pigeon& p = m_pigeons[i];
            if (p.state == PigeonState::Falling) continue;
            float hitRadius = 0.65f * p.scale;
            float t = RaySphereHit(in.camSource, in.camFront, p.pos + CVector{0.0f, 0.0f, 0.12f}, hitRadius, bestDist);
            if (t >= 0.0f && t < bestDist) {
                bestDist = t;
                bestIdx = static_cast<int>(i);
            }
        }
        if (bestIdx >= 0) {
            Pigeon& target = m_pigeons[static_cast<size_t>(bestIdx)];
            target.hp -= 25.0f;
            hitAny = true;
            hitPos = target.pos;
            EmitFeathers(target.pos, target.plumage, 14, 1.35f);
            if (target.hp <= 0.0f) {
                killedAlly = (target.disposition == Disposition::Ally);
                target.state = PigeonState::Falling;
                target.vel = in.camFront.Normalized() * 4.5f + CVector{0.0f, 0.0f, 1.8f};
            }
        }
    } else if (IsMeleeWeapon(in.activeWeapon)) {
        CVector strikePos = in.playerPos + ForwardFromHeading(in.playerHeading) * 1.4f + CVector{0.0f, 0.0f, 0.4f};
        for (Pigeon& p : m_pigeons) {
            if (p.state == PigeonState::Falling) continue;
            if ((p.pos - strikePos).Length() <= 2.3f) {
                p.hp -= 22.0f;
                hitAny = true;
                hitPos = p.pos;
                EmitFeathers(p.pos, p.plumage, 12, 1.1f);
                if (p.hp <= 0.0f) {
                    killedAlly = (p.disposition == Disposition::Ally);
                    p.state = PigeonState::Falling;
                    p.vel = ForwardFromHeading(in.playerHeading) * 5.0f + CVector{0.0f, 0.0f, 2.2f};
                }
                break;
            }
        }
    }

    if (hitAny) {
        PlaySfx(world, PigeonSound::Hurt, hitPos, 0.95f);
        AdjustTrust(killedAlly ? -30 : -20);
        if (killedAlly && m_cfg.enableHostileRetaliation) {
            // Betraying an ally turns nearby allies against you too!
            for (Pigeon& p : m_pigeons) {
                if (p.disposition == Disposition::Ally && p.state != PigeonState::Falling &&
                    (p.pos - hitPos).Length() < 26.0f) {
                    p.disposition = Disposition::Hostile;
                    p.state = PigeonState::HostileCircle;
                    p.aggroFlash = 1.0f;
                }
            }
            ShowToast("ALLY BETRAYED! FLOCK TURNED HOSTILE!", 0xF05850, in.nowMs, 3200);
            PlaySfx(world, PigeonSound::AngrySquawk, hitPos, 0.95f);
        } else {
            ProvokeNearbyPigeons(hitPos, 32.0f, 6, in.nowMs, world, "PIGEON DOWN! FLOCK RETALIATING!");
        }
    }
}

void FlockSimulation::MaintainFlockPopulation(const FrameInput& in, const WorldBridge& world) {
    // Despawn pigeons that fell and settled or drifted past DespawnRadius.
    m_pigeons.erase(
        std::remove_if(m_pigeons.begin(), m_pigeons.end(), [&](const Pigeon& p) {
            float dist = (p.pos - in.playerPos).Length();
            if (p.state == PigeonState::Falling && p.stateTimer <= 0.0f) return true;
            // Allies teleport/catch up more generously than wild pigeons.
            float limit = (p.disposition == Disposition::Ally) ? (m_cfg.despawnRadius * 1.35f) : m_cfg.despawnRadius;
            return dist > limit;
        }),
        m_pigeons.end());

    m_spawnCooldown -= in.dt;
    if (m_spawnCooldown > 0.0f) return;
    // When co-op partners with their own flocks are nearby, softly reduce neutral ambient cap
    // so the street isn't overcrowded while still allowing full personal MaxAllies squads.
    int ambientCap = m_cfg.maxPigeons;
    if (in.remoteNearbyFlocks > 0) {
        ambientCap = std::max(m_cfg.maxAllies, (m_cfg.maxPigeons + 1) / 2);
    }
    if (static_cast<int>(m_pigeons.size()) >= ambientCap) {
        m_spawnCooldown = 1.0f;
        return;
    }

    // Spawn a small natural cluster (2-3) or solo overhead flyer.
    float ang = RandRange(0.0f, kTwoPi);
    float dist = RandRange(14.0f, std::max(18.0f, m_cfg.spawnRadius));
    CVector basePos = in.playerPos + CVector{std::cos(ang) * dist, std::sin(ang) * dist, 0.0f};
    bool found = false;
    float gz = SafeGroundZ(world, basePos.x, basePos.y, in.playerPos.z + 18.0f, &found);

    bool spawnFlying = !found || (NextRand01() < 0.35f);
    int clusterSize = spawnFlying ? 1 : std::min(3, ambientCap - static_cast<int>(m_pigeons.size()));

    // Very low trust makes newly arriving city pigeons immediately wary/hostile!
    Disposition initialDisp = Disposition::Neutral;
    if (m_cfg.enableHostileRetaliation && m_trust <= -45 && NextRand01() < 0.45f) {
        initialDisp = Disposition::Hostile;
        spawnFlying = true;
    }

    for (int i = 0; i < clusterSize; ++i) {
        float roll = NextRand01();
        Plumage plum = Plumage::Rock;
        if (roll < 0.08f) plum = Plumage::King;
        else if (roll < 0.28f) plum = Plumage::White;
        else if (roll < 0.50f) plum = Plumage::Speckled;

        CVector pos = basePos;
        if (spawnFlying) {
            pos.z = (found ? gz : in.playerPos.z) + RandRange(7.0f, 17.0f);
        } else {
            pos.x += RandRange(-1.8f, 1.8f);
            pos.y += RandRange(-1.8f, 1.8f);
            bool f2 = false;
            float gz2 = SafeGroundZ(world, pos.x, pos.y, gz + 3.0f, &f2);
            pos.z = (f2 ? gz2 : gz) + 0.04f;
        }
        SpawnPigeonAt(pos, initialDisp, plum, spawnFlying);
    }
    m_spawnCooldown = RandRange(1.2f, 2.8f);
}

int FlockSimulation::PickAllyTargetPed(const FrameInput& in, const Pigeon& p) const {
    if (m_allyMode == AllyMode::Roost) return -1;

    // 1. Explicit commanded target takes highest priority.
    if (m_commandTargetHandle >= 0 && in.nowMs <= m_commandTargetUntilMs) {
        if (const NearbyPed* np = FindNearbyPed(in, m_commandTargetHandle)) {
            if ((np->pos - in.playerPos).Length() <= m_cfg.allyRange * 1.25f) {
                return np->handle;
            }
        }
    }

    // 2. Otherwise automatically defend CJ against peds actively targeting CJ (or cops when CJ was just hurt).
    bool playerRecentlyHurt = (m_lastPlayerHurtMs > 0) && (in.nowMs - m_lastPlayerHurtMs <= 7000);
    int bestHandle = -1;
    float bestScore = 1e9f;

    for (const NearbyPed& np : in.nearbyPeds) {
        if (np.health <= 0.0f) continue;
        float distToPlayer = (np.pos - in.playerPos).Length();
        if (distToPlayer > m_cfg.allyRange) continue;

        bool isThreat = np.targetingPlayer || (m_allyMode == AllyMode::Aggressive && np.isCop && playerRecentlyHurt);
        if (!isThreat && m_allyMode == AllyMode::Aggressive && playerRecentlyHurt && distToPlayer < 16.0f) {
            isThreat = true;
        }
        if (!isThreat) continue;

        float score = distToPlayer + (np.pos - p.pos).Length() * 0.35f;
        if (np.targetingPlayer) score *= 0.6f;
        if (score < bestScore) {
            bestScore = score;
            bestHandle = np.handle;
        }
    }
    return bestHandle;
}

void FlockSimulation::SteerToward(Pigeon& p, const CVector& target, float desiredSpeed, float turnAccel, float dt) {
    CVector to = target - p.pos;
    float dist = to.Length();
    CVector desiredVel = (dist > 0.05f) ? (to * (desiredSpeed / dist)) : CVector{0.0f, 0.0f, 0.0f};
    CVector delta = desiredVel - p.vel;
    float maxDelta = turnAccel * dt;
    float dl = delta.Length();
    if (dl > maxDelta && dl > 1e-5f) {
        delta = delta * (maxDelta / dl);
    }
    p.vel += delta;
}

void FlockSimulation::ApplyFlockSeparation(Pigeon& p, float dt) {
    CVector push{};
    for (const Pigeon& other : m_pigeons) {
        if (other.id == p.id || other.state == PigeonState::Falling) continue;
        CVector diff = p.pos - other.pos;
        float dSq = diff.LengthSq();
        if (dSq > 1e-4f && dSq < 1.35f * 1.35f) {
            float d = std::sqrt(dSq);
            push += diff * ((1.35f - d) / d);
        }
    }
    p.vel += push * (3.2f * dt);
}

void FlockSimulation::UpdatePigeon(Pigeon& p, const FrameInput& in, const WorldBridge& world) {
    const float dt = in.dt;
    p.stateTimer -= dt;
    p.attackCooldown = std::max(0.0f, p.attackCooldown - dt);
    p.droppingCooldown = std::max(0.0f, p.droppingCooldown - dt);
    p.scavengeCooldown = std::max(0.0f, p.scavengeCooldown - dt);
    p.cooTimer -= dt;
    p.aggroFlash = std::max(0.0f, p.aggroFlash - dt * 1.4f);

    // Refresh ground height underneath periodically so shadows & landings stay crisp.
    p.groundRefreshTimer -= dt;
    if (p.groundRefreshTimer <= 0.0f) {
        bool found = false;
        float gz = SafeGroundZ(world, p.pos.x, p.pos.y, p.pos.z + 2.5f, &found);
        if (found) p.groundZ = gz;
        p.groundRefreshTimer = RandRange(0.25f, 0.45f);
    }

    // Falling / shot-down pigeon state.
    if (p.state == PigeonState::Falling) {
        p.vel.z -= 12.0f * dt;
        p.pos += p.vel * dt;
        p.roll += 9.0f * dt;
        p.pitch = std::clamp(p.pitch - 3.0f * dt, -1.2f, 1.2f);
        p.wingFold = 0.25f;
        if (p.pos.z <= p.groundZ + 0.05f) {
            p.pos.z = p.groundZ + 0.05f;
            p.vel = {0.0f, 0.0f, 0.0f};
            if (p.stateTimer > 1.8f || p.stateTimer <= 0.0f) p.stateTimer = 1.6f;
        } else if (p.stateTimer <= 0.0f) {
            p.stateTimer = 3.0f;
        }
        return;
    }

    // Natural ambient vocalizations (cooing when calm/allied, angry squawks when hostile).
    if (p.cooTimer <= 0.0f) {
        p.cooTimer = (p.disposition == Disposition::Hostile) ? RandRange(2.8f, 6.2f) : RandRange(5.5f, 13.5f);
        float playerDist = (p.pos - in.playerPos).Length();
        uint32_t minGap = (p.disposition == Disposition::Hostile) ? 900u : 1700u;
        if (playerDist < 28.0f && (m_lastAmbientCooMs == 0 || in.nowMs - m_lastAmbientCooMs >= minGap)) {
            m_lastAmbientCooMs = in.nowMs;
            if (p.disposition == Disposition::Hostile) {
                PlaySfx(world, PigeonSound::AngrySquawk, p.pos, 0.78f);
            } else {
                PlaySfx(world, PigeonSound::Coo, p.pos, 0.68f);
            }
        }
    }

    // Check if neutral ground pigeon is startled by sprinting player.
    if (p.disposition == Disposition::Neutral &&
        (p.state == PigeonState::GroundIdle || p.state == PigeonState::GroundPeck)) {
        float playerDist = (p.pos - in.playerPos).Length();
        float playerSpeed = in.playerVel.Length2D();
        if (playerDist < 2.2f || (playerDist < 4.5f && playerSpeed > 4.2f)) {
            p.state = PigeonState::Fleeing;
            p.stateTimer = RandRange(2.4f, 4.2f);
            p.vel = (p.pos - in.playerPos).Normalized() * 5.0f + CVector{0.0f, 0.0f, 3.8f};
            EmitFeathers(p.pos, p.plumage, 2, 0.6f);
            if (m_lastWingFlapMs == 0 || in.nowMs - m_lastWingFlapMs >= 260) {
                m_lastWingFlapMs = in.nowMs;
                PlaySfx(world, PigeonSound::WingFlap, p.pos, 0.85f);
            }
        }
    }

    // State transitions & steering per disposition.
    if (p.disposition == Disposition::Ally) {
        int targetHandle = PickAllyTargetPed(in, p);
        if (targetHandle >= 0) {
            p.targetPedHandle = targetHandle;
            if (p.state != PigeonState::AllyDiveAttack) {
                p.state = PigeonState::AllyDiveAttack;
                p.stateTimer = 5.5f;
            }
        } else if (p.state == PigeonState::AllyDiveAttack) {
            p.targetPedHandle = -1;
            p.state = (m_allyMode == AllyMode::Roost) ? PigeonState::GroundIdle : PigeonState::AllyOrbit;
            p.stateTimer = 3.5f;
        }

        if (p.state == PigeonState::AllyDiveAttack) {
            const NearbyPed* target = FindNearbyPed(in, p.targetPedHandle);
            if (!target) {
                p.targetPedHandle = -1;
                p.state = PigeonState::AllyOrbit;
            } else {
                CVector headPos = target->pos + CVector{0.0f, 0.0f, 0.65f};
                float dist = (headPos - p.pos).Length();
                if (p.attackCooldown <= 0.0f) {
                    // Fast falcon-like dive straight into enemy head!
                    SteerToward(p, headPos, 15.5f, 26.0f, dt);
                    if (dist < 1.35f) {
                        int dmg = m_cfg.allyAttackDamage;
                        if (p.plumage == Plumage::King) dmg = (dmg * 13) / 10;
                        if (world.damagePed) world.damagePed(target->handle, dmg, 9);
                        if (world.pedReactSpeech) world.pedReactSpeech(target->handle, kSpeechPedPain);
                        EmitFeathers(p.pos, p.plumage, 5, 0.9f);
                        if (m_lastSwooshMs == 0 || in.nowMs - m_lastSwooshMs >= 320) {
                            m_lastSwooshMs = in.nowMs;
                            PlaySfx(world, PigeonSound::DiveSwoosh, p.pos, 0.88f);
                            PlaySfx(world, PigeonSound::AngrySquawk, p.pos, 0.72f);
                        }
                        p.attackCooldown = (m_allyMode == AllyMode::Aggressive) ? RandRange(1.2f, 2.0f) : RandRange(1.8f, 2.8f);
                        p.vel = (p.pos - headPos).Normalized() * 6.0f + CVector{0.0f, 0.0f, 5.2f};
                    }
                } else {
                    // Climb & circle above enemy while preparing next swoop (and maybe drop a splat!).
                    p.orbitAngle += 2.2f * dt;
                    CVector hover = target->pos + CVector{std::cos(p.orbitAngle) * 3.0f,
                                                          std::sin(p.orbitAngle) * 3.0f, 4.2f};
                    SteerToward(p, hover, 9.5f, 14.0f, dt);

                    if (m_cfg.enableDroppings && p.droppingCooldown <= 0.0f &&
                        (p.pos - target->pos).Length2D() < 2.4f && p.pos.z > target->pos.z + 2.0f) {
                        DroppingProjectile drop;
                        drop.pos = p.pos - CVector{0.0f, 0.0f, 0.15f};
                        drop.vel = {p.vel.x * 0.25f, p.vel.y * 0.25f, -3.5f};
                        drop.fromAlly = true;
                        drop.targetPedHandle = target->handle;
                        m_droppings.push_back(drop);
                        p.droppingCooldown = RandRange(4.0f, 7.0f);
                    }
                }
            }
        } else if (m_allyMode == AllyMode::Roost && (p.pos - in.playerPos).Length2D() < 11.0f) {
            CVector perch = in.playerPos + CVector{std::cos(p.orbitAngle) * 3.2f,
                                                   std::sin(p.orbitAngle) * 3.2f, 0.0f};
            perch.z = p.groundZ + 0.04f;
            float d2 = (perch - p.pos).Length2D();
            if (p.pos.z > p.groundZ + 0.35f || d2 > 2.2f) {
                SteerToward(p, perch, 6.0f, 10.0f, dt);
                p.state = PigeonState::AllyOrbit;
            } else {
                p.state = PigeonState::GroundPeck;
                p.pos.z = p.groundZ + 0.04f;
                p.vel = {0.0f, 0.0f, 0.0f};
            }
        } else {
            // Peaceful Ally Orbit + occasional Scavenge Gift support!
            p.orbitAngle += (1.15f + 0.15f * static_cast<float>(p.id % 3)) * dt;
            float lead = in.playerInVehicle ? 5.0f : 0.8f;
            CVector anchor = in.playerPos + in.playerVel * (in.playerInVehicle ? 0.55f : 0.15f) +
                             ForwardFromHeading(in.playerHeading) * lead;
            CVector goal = anchor + CVector{std::cos(p.orbitAngle) * p.orbitRadius,
                                            std::sin(p.orbitAngle) * p.orbitRadius,
                                            p.orbitHeight + std::sin(p.orbitAngle * 2.0f) * 0.6f};
            float speed = in.playerInVehicle ? std::clamp(in.playerVel.Length() + 6.0f, 10.0f, 34.0f) : 8.2f;
            SteerToward(p, goal, speed, 15.0f, dt);
            p.state = PigeonState::AllyOrbit;

            // Occasional scavenge/morale gift when CJ is on foot and peaceful!
            if (m_cfg.enableScavengeGifts && !in.playerInVehicle && p.scavengeCooldown <= 0.0f &&
                (p.pos - in.playerPos).Length2D() < 9.0f) {
                p.scavengeCooldown = RandRange(24.0f, 42.0f);
                if (in.playerHealth < in.playerMaxHealth - 8.0f && world.healPlayer) {
                    world.healPlayer(6.0f);
                    PlaySfx(world, PigeonSound::BondChirp, p.pos, 0.85f);
                    ShowToast("ALLY PIGEON BOOSTED MORALE (+6 HP)", 0x8BE0A4, in.nowMs);
                } else if (world.spawnCashGift) {
                    int cash = RandInt(15, 55);
                    CVector giftPos = in.playerPos + ForwardFromHeading(in.playerHeading) * 1.6f;
                    giftPos.z = in.playerPos.z;
                    world.spawnCashGift(giftPos, cash);
                    PlaySfx(world, PigeonSound::BondChirp, p.pos, 0.85f);
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), "ALLY PIGEON SCAVENGED $%d!", cash);
                    ShowToast(buf, 0x9CE89A, in.nowMs);
                }
            }
        }
    } else if (p.disposition == Disposition::Hostile) {
        float distToPlayer = (p.pos - in.playerPos).Length();
        if (!in.playerAlive || distToPlayer > m_cfg.hostileRange * 1.45f) {
            p.disposition = Disposition::Neutral;
            p.state = PigeonState::FlyCircle;
        } else {
            CVector playerHead = in.playerPos + CVector{0.0f, 0.0f, in.playerInVehicle ? 1.25f : 0.65f};
            if (p.attackCooldown <= 0.0f) {
                p.state = PigeonState::HostileDiveAttack;
                p.aggroFlash = 1.0f;
                SteerToward(p, playerHead, 15.0f, 24.0f, dt);

                if ((playerHead - p.pos).Length() < (in.playerInVehicle ? 1.8f : 1.35f)) {
                    EmitFeathers(p.pos, p.plumage, 5, 0.9f);
                    if (m_lastSwooshMs == 0 || in.nowMs - m_lastSwooshMs >= 320) {
                        m_lastSwooshMs = in.nowMs;
                        PlaySfx(world, PigeonSound::DiveSwoosh, p.pos, 0.95f);
                        PlaySfx(world, PigeonSound::AngrySquawk, p.pos, 0.85f);
                    }
                    if (!in.playerInVehicle) {
                        int dmg = m_cfg.hostileAttackDamage;
                        if (p.plumage == Plumage::King) dmg += 3;
                        if (world.damagePlayer) world.damagePlayer(dmg, 9);
                        if (world.playerSpeech && NextRand01() < 0.45f) world.playerSpeech(kSpeechPedPain);
                    } else {
                        ShowToast("PIGEON SLAMMED WINDSHIELD!", 0xF08860, in.nowMs, 1500);
                    }
                    p.attackCooldown = RandRange(2.0f, 3.6f);
                    p.state = PigeonState::HostileCircle;
                    p.vel = (p.pos - playerHead).Normalized() * 6.5f + CVector{0.0f, 0.0f, 5.2f};
                }
            } else {
                p.state = PigeonState::HostileCircle;
                p.orbitAngle += 2.3f * dt;
                CVector circlePos = in.playerPos + CVector{std::cos(p.orbitAngle) * 4.2f,
                                                           std::sin(p.orbitAngle) * 4.2f, 4.6f};
                float spd = in.playerInVehicle ? std::clamp(in.playerVel.Length() + 4.0f, 10.0f, 26.0f) : 9.8f;
                SteerToward(p, circlePos, spd, 15.0f, dt);

                // Drop angry pigeon droppings onto CJ!
                if (m_cfg.enableDroppings && p.droppingCooldown <= 0.0f &&
                    (p.pos - in.playerPos).Length2D() < 2.6f && p.pos.z > in.playerPos.z + 2.2f) {
                    DroppingProjectile drop;
                    drop.pos = p.pos - CVector{0.0f, 0.0f, 0.15f};
                    drop.vel = {p.vel.x * 0.2f, p.vel.y * 0.2f, -3.5f};
                    drop.fromAlly = false;
                    drop.targetPedHandle = -1;
                    m_droppings.push_back(drop);
                    p.droppingCooldown = RandRange(3.5f, 6.8f);
                }
            }
        }
    } else {
        // NEUTRAL ambient city pigeon behaviors.
        // First check if delicious bread crumbs are nearby!
        int nearestCrumb = -1;
        float bestCrumbDist = 22.0f;
        for (size_t i = 0; i < m_crumbs.size(); ++i) {
            if (m_crumbs[i].bitesRemaining <= 0) continue;
            float d = (m_crumbs[i].pos - p.pos).Length();
            if (d < bestCrumbDist) {
                bestCrumbDist = d;
                nearestCrumb = static_cast<int>(i);
            }
        }
        if (nearestCrumb >= 0 && p.state != PigeonState::Fleeing) {
            p.state = PigeonState::GroundEat;
        }

        switch (p.state) {
            case PigeonState::GroundIdle:
            case PigeonState::GroundPeck: {
                p.pos.z = p.groundZ + 0.04f;
                if (p.state == PigeonState::GroundPeck) {
                    // Slow little waddling steps while pecking.
                    CVector step = ForwardFromHeading(p.yaw) * 0.45f;
                    p.vel.x += (step.x - p.vel.x) * std::min(1.0f, 5.0f * dt);
                    p.vel.y += (step.y - p.vel.y) * std::min(1.0f, 5.0f * dt);
                    p.vel.z = 0.0f;
                } else {
                    p.vel = {0.0f, 0.0f, 0.0f};
                }
                if (p.stateTimer <= 0.0f) {
                    float r = NextRand01();
                    if (r < 0.45f) {
                        p.state = PigeonState::GroundPeck;
                        p.yaw = WrapAngle(p.yaw + RandRange(-1.4f, 1.4f));
                        p.stateTimer = RandRange(2.0f, 5.0f);
                    } else if (r < 0.80f) {
                        p.state = PigeonState::GroundIdle;
                        p.stateTimer = RandRange(1.5f, 4.0f);
                    } else {
                        p.state = PigeonState::Takeoff;
                        p.stateTimer = RandRange(1.2f, 2.0f);
                        p.vel = ForwardFromHeading(p.yaw) * 4.0f + CVector{0.0f, 0.0f, 4.2f};
                        if (m_lastWingFlapMs == 0 || in.nowMs - m_lastWingFlapMs >= 260) {
                            m_lastWingFlapMs = in.nowMs;
                            PlaySfx(world, PigeonSound::WingFlap, p.pos, 0.72f);
                        }
                    }
                }
                break;
            }
            case PigeonState::GroundEat: {
                if (nearestCrumb < 0) {
                    p.state = PigeonState::GroundPeck;
                    p.stateTimer = 2.5f;
                    break;
                }
                CrumbPile& pile = m_crumbs[static_cast<size_t>(nearestCrumb)];
                CVector toCrumb = pile.pos - p.pos;
                float dist2D = toCrumb.Length2D();
                float alt = p.pos.z - pile.pos.z;
                if (dist2D > 1.3f || alt > 0.35f) {
                    SteerToward(p, pile.pos + CVector{0.0f, 0.0f, dist2D > 3.5f ? 0.6f : 0.04f},
                                dist2D > 3.0f ? 6.8f : 2.0f, 11.0f, dt);
                } else {
                    p.pos.z = pile.pos.z + 0.03f;
                    p.vel = {0.0f, 0.0f, 0.0f};
                    p.yaw = HeadingFromXY(toCrumb.x, toCrumb.y);
                    p.peckPhase += 12.0f * dt;
                    if (p.stateTimer <= 0.0f) {
                        p.stateTimer = 1.4f;
                        if (pile.bitesRemaining > 0) --pile.bitesRemaining;
                        PlaySfx(world, PigeonSound::Peck, p.pos, 0.65f);
                        AdjustTrust(5);
                        if (CountDisposition(Disposition::Ally) < m_cfg.maxAllies) {
                            p.disposition = Disposition::Ally;
                            p.state = PigeonState::AllyOrbit;
                            p.vel = {0.0f, 0.0f, 3.2f};
                            int newAllies = CountDisposition(Disposition::Ally);
                            PlaySfx(world, PigeonSound::BondChirp, p.pos, 0.88f);
                            PlaySfx(world, PigeonSound::WingFlap, p.pos, 0.68f);
                            char buf[64];
                            std::snprintf(buf, sizeof(buf), "PIGEON BONDED! (%d %s)", newAllies,
                                          newAllies == 1 ? "ALLY" : "ALLIES");
                            ShowToast(buf, 0x8BE0A4, in.nowMs);
                        }
                    }
                }
                break;
            }
            case PigeonState::Takeoff: {
                CVector climb = p.pos + ForwardFromHeading(p.yaw) * 6.0f + CVector{0.0f, 0.0f, 4.5f};
                SteerToward(p, climb, 7.5f, 10.0f, dt);
                if (p.stateTimer <= 0.0f || p.pos.z > p.groundZ + 6.0f) {
                    p.state = PigeonState::FlyCircle;
                    p.homeAnchor = p.pos;
                    p.stateTimer = RandRange(6.0f, 14.0f);
                }
                break;
            }
            case PigeonState::Fleeing: {
                CVector away = (p.pos - in.playerPos);
                away.z = 0.0f;
                CVector goal = p.pos + away.Normalized() * 14.0f + CVector{0.0f, 0.0f, 5.5f};
                SteerToward(p, goal, 11.0f, 16.0f, dt);
                if (p.stateTimer <= 0.0f) {
                    p.state = PigeonState::FlyCircle;
                    p.homeAnchor = p.pos;
                    p.stateTimer = RandRange(5.0f, 10.0f);
                }
                break;
            }
            case PigeonState::FlyCruise:
            case PigeonState::FlyCircle:
            default: {
                p.orbitAngle += 0.55f * dt;
                float r = 10.0f + static_cast<float>(p.id % 5) * 2.5f;
                float targetZ = std::max(p.groundZ + 6.5f, in.playerPos.z + 8.0f + static_cast<float>(p.id % 4) * 2.0f);
                CVector goal{p.homeAnchor.x + std::cos(p.orbitAngle) * r,
                             p.homeAnchor.y + std::sin(p.orbitAngle) * r, targetZ};
                SteerToward(p, goal, 7.2f, 8.0f, dt);
                if (p.stateTimer <= 0.0f) {
                    // Occasionally descend to land on a nearby sidewalk!
                    if ((p.pos - in.playerPos).Length2D() < 28.0f && NextRand01() < 0.4f) {
                        p.state = PigeonState::GroundPeck;
                        p.pos.z = p.groundZ + 0.04f;
                        p.vel = {0.0f, 0.0f, 0.0f};
                        p.stateTimer = RandRange(4.0f, 9.0f);
                    } else {
                        p.homeAnchor = in.playerPos + CVector{RandRange(-16.0f, 16.0f), RandRange(-16.0f, 16.0f), 0.0f};
                        p.stateTimer = RandRange(6.0f, 12.0f);
                    }
                }
                break;
            }
        }
    }

    // Apply flock separation while airborne so pigeons never stack into a single point.
    bool grounded = (p.state == PigeonState::GroundIdle || p.state == PigeonState::GroundPeck ||
                     (p.state == PigeonState::GroundEat && p.pos.z <= p.groundZ + 0.12f && p.vel.Length2D() < 0.6f));
    if (!grounded) {
        ApplyFlockSeparation(p, dt);
    }

    // Integrate position & clamp above ground.
    p.pos += p.vel * dt;
    if (p.pos.z < p.groundZ + 0.04f) {
        p.pos.z = p.groundZ + 0.04f;
        if (p.vel.z < 0.0f) p.vel.z = 0.0f;
    }

    // Update orientation (yaw, pitch, roll) and wing/peck animation kinematics.
    float horizSpd = p.vel.Length2D();
    if (horizSpd > 0.25f) {
        float targetYaw = HeadingFromXY(p.vel.x, p.vel.y);
        float yawDiff = WrapAngle(targetYaw - p.yaw);
        p.yaw = WrapAngle(p.yaw + yawDiff * std::min(1.0f, 10.0f * dt));
        float targetRoll = std::clamp(-yawDiff * 1.4f, -0.75f, 0.75f);
        p.roll += (targetRoll - p.roll) * std::min(1.0f, 8.0f * dt);
        float targetPitch = std::clamp(std::atan2(p.vel.z, horizSpd), -0.65f, 0.65f);
        p.pitch += (targetPitch - p.pitch) * std::min(1.0f, 8.0f * dt);
    } else {
        p.roll += (0.0f - p.roll) * std::min(1.0f, 8.0f * dt);
        p.pitch += (0.0f - p.pitch) * std::min(1.0f, 8.0f * dt);
    }

    float targetFold = grounded ? 1.0f : 0.0f;
    p.wingFold += (targetFold - p.wingFold) * std::min(1.0f, 9.0f * dt);

    if (grounded) {
        p.peckPhase += ((p.state == PigeonState::GroundPeck || p.state == PigeonState::GroundEat) ? 7.5f : 2.5f) * dt;
        if (p.peckPhase > kTwoPi) p.peckPhase -= kTwoPi;
    } else {
        bool diving = (p.state == PigeonState::AllyDiveAttack || p.state == PigeonState::HostileDiveAttack) &&
                      p.attackCooldown <= 0.0f;
        float flapRate = diving ? 22.0f : ((p.vel.z > 0.8f) ? 19.0f : 13.5f);
        p.wingPhase += flapRate * dt;
        if (p.wingPhase > kTwoPi) p.wingPhase -= kTwoPi;
    }
}

void FlockSimulation::UpdateCrumbs(float dt) {
    for (CrumbPile& c : m_crumbs) {
        c.lifetime -= dt;
    }
    m_crumbs.erase(
        std::remove_if(m_crumbs.begin(), m_crumbs.end(),
                       [](const CrumbPile& c) { return c.lifetime <= 0.0f || c.bitesRemaining <= 0; }),
        m_crumbs.end());
}

void FlockSimulation::UpdateFeathers(float dt) {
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
}

void FlockSimulation::UpdateDroppings(const FrameInput& in, const WorldBridge& world) {
    const float dt = in.dt;
    for (DroppingProjectile& d : m_droppings) {
        if (!d.active) continue;
        d.age += dt;
        d.vel.z -= 11.5f * dt;
        d.pos += d.vel * dt;

        if (d.age > 3.5f) {
            d.active = false;
            continue;
        }

        if (d.fromAlly) {
            if (const NearbyPed* target = FindNearbyPed(in, d.targetPedHandle)) {
                if ((d.pos - (target->pos + CVector{0.0f, 0.0f, 0.4f})).Length() < 1.15f) {
                    if (m_cfg.droppingDamage > 0 && world.damagePed) {
                        world.damagePed(target->handle, m_cfg.droppingDamage, 9);
                    }
                    if (world.pedReactSpeech) world.pedReactSpeech(target->handle, kSpeechPedPanic);
                    PlaySfx(world, PigeonSound::Splat, d.pos, 0.80f);
                    d.active = false;
                    continue;
                }
            }
        } else {
            if (in.playerAlive && (d.pos - (in.playerPos + CVector{0.0f, 0.0f, 0.5f})).Length() < 1.25f) {
                if (!in.playerInVehicle && m_cfg.droppingDamage > 0 && world.damagePlayer) {
                    world.damagePlayer(m_cfg.droppingDamage, 9);
                }
                PlaySfx(world, PigeonSound::Splat, d.pos, 0.90f);
                ShowToast("PIGEON SPLAT!", 0xF5EFE0, in.nowMs, 1700);
                d.active = false;
                continue;
            }
        }

        bool found = false;
        float gz = SafeGroundZ(world, d.pos.x, d.pos.y, d.pos.z + 1.0f, &found);
        if (found && d.pos.z <= gz + 0.05f) {
            if ((d.pos - in.playerPos).Length() < 18.0f) {
                PlaySfx(world, PigeonSound::Splat, d.pos, 0.50f);
            }
            d.active = false;
        }
    }

    m_droppings.erase(
        std::remove_if(m_droppings.begin(), m_droppings.end(), [](const DroppingProjectile& d) { return !d.active; }),
        m_droppings.end());
}

void FlockSimulation::ApplyRemoteAction(uint8_t actionKind, uint32_t targetPigeonId, const CVector& pos,
                                        const CVector& dir, uint32_t nowMs, const WorldBridge& world) {
    if (!m_cfg.enabled) return;
    m_activeWorld = &world;

    switch (actionKind) {
        case 1: {  // Feed: drop bread crumbs at the remote player's drop spot!
            bool found = false;
            float gz = SafeGroundZ(world, pos.x, pos.y, pos.z + 2.0f, &found);
            CVector dropPos = pos;
            if (found) dropPos.z = gz + 0.04f;

            if (m_crumbs.size() >= 6) m_crumbs.erase(m_crumbs.begin());
            m_crumbs.push_back(CrumbPile{dropPos, 9, 28.0f});

            int attracted = 0;
            for (Pigeon& p : m_pigeons) {
                if (p.state == PigeonState::Falling) continue;
                if ((p.pos - dropPos).Length() > 30.0f) continue;
                if (p.disposition == Disposition::Hostile) {
                    p.disposition = Disposition::Neutral;
                    p.state = PigeonState::GroundEat;
                    p.stateTimer = 4.5f;
                    ++attracted;
                } else if (p.disposition == Disposition::Neutral) {
                    p.state = PigeonState::GroundEat;
                    p.stateTimer = 5.0f;
                    ++attracted;
                }
            }
            if (attracted == 0 && static_cast<int>(m_pigeons.size()) < m_cfg.maxPigeons) {
                int toSpawn = std::min(3, m_cfg.maxPigeons - static_cast<int>(m_pigeons.size()));
                for (int i = 0; i < toSpawn; ++i) {
                    float ang = RandRange(0.0f, kTwoPi);
                    float r = RandRange(8.0f, 15.0f);
                    CVector sp = dropPos + CVector{std::cos(ang) * r, std::sin(ang) * r, RandRange(4.0f, 8.0f)};
                    SpawnPigeonAt(sp, Disposition::Neutral, (NextRand01() < 0.2f) ? Plumage::White : Plumage::Rock, true);
                    m_pigeons.back().state = PigeonState::GroundEat;
                    m_pigeons.back().stateTimer = 6.0f;
                    ++attracted;
                }
            }
            if (attracted > 0) AdjustTrust(6);
            PlaySfx(world, PigeonSound::FeedToss, dropPos, 0.85f);
            if (attracted > 0) PlaySfx(world, PigeonSound::WingFlap, dropPos, 0.72f);
            ShowToast("PARTNER FED PIGEONS!", 0xEED484, nowMs, 2200);
            break;
        }
        case 2: {  // Command / Whistle from remote player
            int allyCount = CountDisposition(Disposition::Ally);
            if (allyCount == 0 && m_trust >= 12) {
                int recruited = 0;
                for (Pigeon& p : m_pigeons) {
                    if (recruited >= 2 || CountDisposition(Disposition::Ally) >= m_cfg.maxAllies) break;
                    if (p.disposition == Disposition::Neutral && p.state != PigeonState::Falling &&
                        (p.pos - pos).Length() <= 32.0f) {
                        p.disposition = Disposition::Ally;
                        p.state = PigeonState::AllyOrbit;
                        p.stateTimer = 4.0f;
                        ++recruited;
                    }
                }
                PlaySfx(world, PigeonSound::Whistle, pos, 0.85f);
                if (recruited > 0) PlaySfx(world, PigeonSound::BondChirp, pos, 0.80f);
            } else if (allyCount > 0) {
                switch (m_allyMode) {
                    case AllyMode::Support: m_allyMode = AllyMode::Aggressive; break;
                    case AllyMode::Aggressive: m_allyMode = AllyMode::Roost; m_commandTargetHandle = -1; break;
                    case AllyMode::Roost: default: m_allyMode = AllyMode::Support; break;
                }
                PlaySfx(world, PigeonSound::Whistle, pos, 0.85f);
            } else {
                PlaySfx(world, PigeonSound::Whistle, pos, 0.75f);
            }
            break;
        }
        case 3: {  // Provoke from remote player
            AdjustTrust(-18);
            ProvokeNearbyPigeons(pos, 38.0f, 6, nowMs, world, "PARTNER PROVOKED PIGEONS!");
            if (CountDisposition(Disposition::Hostile) < 4 && m_cfg.enableHostileRetaliation) {
                int toSpawn = std::min(4 - CountDisposition(Disposition::Hostile),
                                       std::max(0, m_cfg.maxPigeons - static_cast<int>(m_pigeons.size())));
                for (int i = 0; i < toSpawn; ++i) {
                    float ang = RandRange(0.0f, kTwoPi);
                    float r = RandRange(12.0f, 20.0f);
                    CVector sp = pos + CVector{std::cos(ang) * r, std::sin(ang) * r, RandRange(6.0f, 11.0f)};
                    SpawnPigeonAt(sp, Disposition::Hostile, (i == 0) ? Plumage::King : Plumage::Rock, true);
                    m_pigeons.back().attackCooldown = RandRange(0.6f, 2.0f);
                }
            }
            PlaySfx(world, PigeonSound::AngrySquawk, pos, 0.92f);
            PlaySfx(world, PigeonSound::WingFlap, pos, 0.85f);
            break;
        }
        case 4: {  // HitPigeon from remote player's gun/melee
            for (Pigeon& p : m_pigeons) {
                if (p.id != targetPigeonId || p.state == PigeonState::Falling) continue;
                p.hp -= 25.0f;
                EmitFeathers(p.pos, p.plumage, 14, 1.35f);
                PlaySfx(world, PigeonSound::Hurt, p.pos, 0.95f);
                if (p.hp <= 0.0f) {
                    bool wasAlly = (p.disposition == Disposition::Ally);
                    p.state = PigeonState::Falling;
                    CVector d = dir.LengthSq() > 0.01f ? dir.Normalized() : CVector{0.0f, 1.0f, 0.0f};
                    p.vel = d * 4.5f + CVector{0.0f, 0.0f, 1.8f};
                    AdjustTrust(wasAlly ? -30 : -20);
                    ProvokeNearbyPigeons(p.pos, 32.0f, 6, nowMs, world, "PIGEON DOWN! FLOCK RETALIATING!");
                }
                break;
            }
            break;
        }
        case 5: {  // StartleNear from remote player sprinting/shooting nearby
            bool any = false;
            CVector firstPos = pos;
            for (Pigeon& p : m_pigeons) {
                if (p.disposition == Disposition::Neutral &&
                    (p.state == PigeonState::GroundIdle || p.state == PigeonState::GroundPeck) &&
                    (p.pos - pos).Length() < 12.0f) {
                    p.state = PigeonState::Fleeing;
                    p.stateTimer = RandRange(2.4f, 4.2f);
                    p.vel = (p.pos - pos).Normalized() * 5.0f + CVector{0.0f, 0.0f, 3.8f};
                    EmitFeathers(p.pos, p.plumage, 2, 0.6f);
                    if (!any) { any = true; firstPos = p.pos; }
                }
            }
            if (any && (m_lastWingFlapMs == 0 || nowMs - m_lastWingFlapMs >= 260)) {
                m_lastWingFlapMs = nowMs;
                PlaySfx(world, PigeonSound::WingFlap, firstPos, 0.80f);
            }
            break;
        }
        default:
            break;
    }

    m_activeWorld = nullptr;
}

void FlockSimulation::Tick(const FrameInput& in, const WorldBridge& world) {
    if (!m_cfg.enabled || !in.playerValid) {
        m_hudAlpha = 0.0f;
        return;
    }
    m_activeWorld = &world;

    // Pause outdoor flock cleanly when CJ steps into an interior.
    if (in.playerArea != 0) {
        m_hudAlpha = std::max(0.0f, m_hudAlpha - in.dt * 4.0f);
        m_crumbs.clear();
        m_droppings.clear();
        m_activeWorld = nullptr;
        return;
    }

    // Track player health drops so allied pigeons auto-defend CJ!
    if (in.playerAlive) {
        if (m_hasPrevHealth && in.playerHealth < m_lastPlayerHealth - 1.5f) {
            m_lastPlayerHurtMs = in.nowMs;
        }
        m_lastPlayerHealth = in.playerHealth;
        m_hasPrevHealth = true;
    } else {
        m_hasPrevHealth = false;
        // On player death, calm hostile swarm so CJ doesn't get spawn-camped at the hospital.
        for (Pigeon& p : m_pigeons) {
            if (p.disposition == Disposition::Hostile) {
                p.disposition = Disposition::Neutral;
                p.state = PigeonState::FlyCircle;
            }
        }
    }

    m_lastAimingTarget = (in.aimedPedHandle >= 0 && FindNearbyPed(in, in.aimedPedHandle) != nullptr);

    HandleFeedAction(in, world);
    HandleCommandAction(in, world);
    HandleProvokeAction(in, world);
    HandlePlayerAttackChecks(in, world);

    MaintainFlockPopulation(in, world);

    for (Pigeon& p : m_pigeons) {
        UpdatePigeon(p, in, world);
    }
    UpdateCrumbs(in.dt);
    UpdateFeathers(in.dt);
    UpdateDroppings(in, world);

    // Smoothly fade HUD card in when flock is active/relevant.
    int allies = CountDisposition(Disposition::Ally);
    int hostiles = CountDisposition(Disposition::Hostile);
    bool nearPigeon = false;
    for (const Pigeon& p : m_pigeons) {
        if (p.state != PigeonState::Falling && (p.pos - in.playerPos).Length() < 16.0f) {
            nearPigeon = true;
            break;
        }
    }
    bool recentActivity = (m_lastHudActivityMs > 0) && (in.nowMs - m_lastHudActivityMs < 7500);
    bool wantHud = m_cfg.showHud &&
                   (m_cfg.alwaysShowHud || allies > 0 || hostiles > 0 || !m_crumbs.empty() ||
                    recentActivity || nearPigeon);
    float targetAlpha = wantHud ? 1.0f : 0.0f;
    m_hudAlpha += (targetAlpha - m_hudAlpha) * std::min(1.0f, (wantHud ? 7.0f : 3.5f) * in.dt);
    if (m_hudAlpha < 0.005f) m_hudAlpha = 0.0f;
    m_activeWorld = nullptr;
}

HudModel FlockSimulation::BuildHudModel(uint32_t nowMs) const {
    HudModel h;
    h.allyCount = CountDisposition(Disposition::Ally);
    h.hostileCount = CountDisposition(Disposition::Hostile);
    h.totalCount = static_cast<int>(m_pigeons.size());
    h.trust = m_trust;
    h.alpha = m_hudAlpha;
    h.visible = m_cfg.showHud && m_hudAlpha > 0.01f;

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

    h.feedKey = KeyLabel(m_cfg.feedKey);
    h.commandKey = KeyLabel(m_cfg.commandKey);
    h.provokeKey = KeyLabel(m_cfg.provokeKey);
    h.aimingTarget = m_lastAimingTarget && h.allyCount > 0;
    if (h.aimingTarget) {
        h.commandAction = "Sick on Target";
    } else if (h.allyCount > 0) {
        h.commandAction = "Mode: " + h.modeLabel;
    } else {
        h.commandAction = "Whistle Flock";
    }

    if (!m_toastText.empty() && nowMs < m_toastUntilMs) {
        uint32_t remain = m_toastUntilMs - nowMs;
        h.toastText = m_toastText;
        h.toastColor = m_toastColor;
        h.toastAlpha = (remain < 450) ? (static_cast<float>(remain) / 450.0f) : 1.0f;
    }
    return h;
}

}  // namespace pigeons
