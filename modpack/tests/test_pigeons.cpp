#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "config.h"
#include "coop_sync.h"
#include "flock.h"
#include "render3d.h"
#include "sound.h"

namespace {

using namespace pigeons;

struct MockWorldState {
    int pedDamageCalls = 0;
    int lastDamagedPed = -1;
    int lastPedDamage = 0;
    int playerDamageCalls = 0;
    int totalPlayerDamage = 0;
    float totalHealed = 0.0f;
    int cashGifts = 0;
    int totalCash = 0;
    int soundCalls = 0;
    int soundCounts[static_cast<size_t>(PigeonSound::Count)] = {};
};

WorldBridge MakeMockWorld(MockWorldState& st) {
    WorldBridge wb;
    wb.findGroundZ = [](float, float, float, bool* found) -> float {
        if (found) *found = true;
        return 10.0f;
    };
    wb.lineOfSightClear = [](const CVector&, const CVector&) { return true; };
    wb.damagePed = [&](int handle, int dmg, int) {
        ++st.pedDamageCalls;
        st.lastDamagedPed = handle;
        st.lastPedDamage = dmg;
        return true;
    };
    wb.damagePlayer = [&](int dmg, int) {
        ++st.playerDamageCalls;
        st.totalPlayerDamage += dmg;
        return true;
    };
    wb.healPlayer = [&](float amount) { st.totalHealed += amount; };
    wb.spawnCashGift = [&](const CVector&, int amount) {
        ++st.cashGifts;
        st.totalCash += amount;
    };
    wb.pedReactSpeech = [](int, uint16_t) {};
    wb.playerSpeech = [](uint16_t) {};
    wb.playSound = [&](PigeonSound s, const CVector&, float, bool) {
        ++st.soundCalls;
        size_t idx = static_cast<size_t>(s);
        if (idx < static_cast<size_t>(PigeonSound::Count)) ++st.soundCounts[idx];
    };
    return wb;
}

FrameInput BaseInput(uint32_t nowMs) {
    FrameInput in;
    in.nowMs = nowMs;
    in.dt = 0.05f;
    in.playerValid = true;
    in.playerAlive = true;
    in.playerInVehicle = false;
    in.playerArea = 0;
    in.playerPos = {0.0f, 0.0f, 11.0f};
    in.playerHeading = 0.0f;
    in.playerHealth = 100.0f;
    in.playerMaxHealth = 100.0f;
    in.camSource = {0.0f, -3.0f, 12.0f};
    in.camFront = {0.0f, 1.0f, 0.0f};
    return in;
}

}  // namespace

int main() {
    // 1. Keycode & INI parsing + clamping.
    assert(ParseKeyCode("j", 'X') == 'J');
    assert(ParseKeyCode("0x4B", 'A') == 0x4B);
    assert(ParseKeyCode("SPACE", 'A') == 0x20);
    assert(ParseKeyCode("F6", 'A') == 0x75);
    assert(ParseKeyCode("bad-key", 'L') == 'L');
    assert(KeyLabel('J') == "J");
    assert(KeyLabel(0x20) == "SPC");

    const std::string ini =
        "; Pigeon test INI\n"
        "[General]\n"
        "Enabled=1\n"
        "MaxPigeons=12\n"
        "MaxAllies=99 ; clamped to MaxPigeons\n"
        "SpawnRadius=35.0\n"
        "DespawnRadius=20.0 ; clamped above SpawnRadius\n"
        "ShowHud=true\n"
        "SoundVolume=125 ; clamped to 100\n"
        "[Keys]\n"
        "FeedKey=G\n"
        "CommandKey=H\n"
        "ProvokeKey=SPACE\n"
        "[Combat]\n"
        "AllyAttackDamage=18\n"
        "HostileAttackDamage=9\n"
        "DroppingDamage=4\n"
        "EnableScavengeGifts=1\n"
        "EnableDroppings=1\n"
        "EnableHostileRetaliation=1\n";
    Config cfg = ParseConfigText(ini);
    assert(cfg.enabled == true);
    assert(cfg.maxPigeons == 12);
    assert(cfg.maxAllies == 12);
    assert(std::fabs(cfg.spawnRadius - 35.0f) < 0.01f);
    assert(cfg.despawnRadius >= cfg.spawnRadius + 12.0f);
    assert(cfg.feedKey == 'G');
    assert(cfg.commandKey == 'H');
    assert(cfg.provokeKey == 0x20);
    assert(cfg.allyAttackDamage == 18);
    assert(cfg.hostileAttackDamage == 9);
    assert(cfg.droppingDamage == 4);
    assert(cfg.soundVolume == 100);

    // 2. Ray-sphere shooting hit detection.
    assert(RaySphereHit({0, 0, 0}, {0, 1, 0}, {0, 10, 0}, 0.65f, 50.0f) > 9.0f);
    assert(RaySphereHit({0, 0, 0}, {0, 1, 0}, {5, 10, 0}, 0.65f, 50.0f) < 0.0f);
    assert(RaySphereHit({0, 0, 0}, {0, 1, 0}, {0, -10, 0}, 0.65f, 50.0f) < 0.0f);

    // 3. Feeding crumbs attracts neutral pigeons and bonds them into Allies.
    {
        MockWorldState st;
        WorldBridge wb = MakeMockWorld(st);
        FlockSimulation sim;
        Config c;
        c.maxPigeons = 6;
        c.maxAllies = 4;
        sim.Init(c);

        // Place a neutral pigeon near where crumbs will land (~(0, 2.1, 10)).
        sim.SpawnPigeonAt({0.5f, 2.3f, 10.04f}, Disposition::Neutral, Plumage::Rock, false);
        assert(sim.CountDisposition(Disposition::Ally) == 0);

        uint32_t t = 1000;
        FrameInput in = BaseInput(t);
        in.feedPressed = true;
        sim.Tick(in, wb);
        assert(!sim.Crumbs().empty());
        assert(sim.Trust() > 0);

        // Simulate several seconds while the pigeon eats crumbs and bonds into an Ally.
        for (int step = 0; step < 180; ++step) {
            t += 50;
            FrameInput stepIn = BaseInput(t);
            sim.Tick(stepIn, wb);
        }
        assert(sim.CountDisposition(Disposition::Ally) >= 1);
        assert(st.soundCounts[static_cast<size_t>(PigeonSound::FeedToss)] >= 1);
        assert(st.soundCounts[static_cast<size_t>(PigeonSound::BondChirp)] >= 1);
        assert(st.soundCounts[static_cast<size_t>(PigeonSound::Coo)] >= 1);
        HudModel hud = sim.BuildHudModel(t);
        assert(hud.allyCount >= 1);
        assert(hud.attitude == "ALLIED");
    }

    // 4. Allied pigeons support player: defend against attacking NPC & obey target command!
    {
        MockWorldState st;
        WorldBridge wb = MakeMockWorld(st);
        FlockSimulation sim;
        Config c;
        c.maxPigeons = 4;
        c.allyAttackDamage = 15;
        sim.Init(c);

        sim.SpawnPigeonAt({0.0f, 3.0f, 13.0f}, Disposition::Ally, Plumage::King, true);

        NearbyPed attacker;
        attacker.handle = 42;
        attacker.pos = {0.0f, 6.0f, 11.0f};
        attacker.health = 100.0f;
        attacker.targetingPlayer = true;

        uint32_t t = 5000;
        for (int step = 0; step < 80; ++step) {
            t += 50;
            FrameInput in = BaseInput(t);
            in.nearbyPeds.push_back(attacker);
            if (step == 0) {
                in.aiming = true;
                in.aimedPedHandle = 42;
                in.commandPressed = true;
            }
            sim.Tick(in, wb);
        }
        assert(sim.CommandTargetHandle() == 42);
        assert(st.pedDamageCalls >= 1);
        assert(st.lastDamagedPed == 42);
        assert(st.lastPedDamage >= 15);
    }

    // 5. Allied scavenging support heals injured player or spawns cash pickup when peaceful.
    {
        MockWorldState st;
        WorldBridge wb = MakeMockWorld(st);
        FlockSimulation sim;
        Config c;
        c.maxPigeons = 2;
        c.enableScavengeGifts = true;
        sim.Init(c);

        sim.SpawnPigeonAt({1.0f, 1.0f, 13.5f}, Disposition::Ally, Plumage::White, true);
        uint32_t t = 10000;
        for (int step = 0; step < 650; ++step) {
            t += 50;
            FrameInput in = BaseInput(t);
            in.playerHealth = 60.0f;
            in.playerMaxHealth = 100.0f;
            sim.Tick(in, wb);
        }
        assert(st.totalHealed > 0.0f);
    }

    // 6. Provoking pigeons turns flock hostile and dive-bombs the player!
    {
        MockWorldState st;
        WorldBridge wb = MakeMockWorld(st);
        FlockSimulation sim;
        Config c;
        c.maxPigeons = 8;
        c.hostileAttackDamage = 7;
        sim.Init(c);

        sim.SpawnPigeonAt({0.0f, 5.0f, 14.0f}, Disposition::Neutral, Plumage::Rock, true);

        uint32_t t = 20000;
        FrameInput prov = BaseInput(t);
        prov.provokePressed = true;
        sim.Tick(prov, wb);

        assert(sim.CountDisposition(Disposition::Hostile) >= 4);
        assert(sim.Trust() < 0);

        for (int step = 0; step < 120; ++step) {
            t += 50;
            FrameInput in = BaseInput(t);
            sim.Tick(in, wb);
        }
        assert(st.playerDamageCalls >= 1);
        assert(st.totalPlayerDamage >= 7);
        assert(st.soundCounts[static_cast<size_t>(PigeonSound::AngrySquawk)] >= 1);
        assert(st.soundCounts[static_cast<size_t>(PigeonSound::DiveSwoosh)] >= 1);
    }

    // 7. Shooting a pigeon drops feathers, downs it, and triggers flock retaliation.
    {
        MockWorldState st;
        WorldBridge wb = MakeMockWorld(st);
        FlockSimulation sim;
        Config c;
        c.maxPigeons = 6;
        sim.Init(c);

        sim.SpawnPigeonAt({0.0f, 10.0f, 12.0f}, Disposition::Neutral, Plumage::Rock, true);
        sim.SpawnPigeonAt({3.0f, 10.0f, 13.0f}, Disposition::Neutral, Plumage::Speckled, true);

        FrameInput shoot = BaseInput(30000);
        shoot.camSource = {0.0f, 0.0f, 12.12f};
        shoot.camFront = {0.0f, 1.0f, 0.0f};
        shoot.firing = true;
        shoot.activeWeapon = 22;  // 9mm pistol
        sim.Tick(shoot, wb);

        assert(!sim.Feathers().empty());
        assert(sim.Trust() <= -20);
        assert(sim.CountDisposition(Disposition::Hostile) >= 1);
        assert(st.soundCounts[static_cast<size_t>(PigeonSound::Hurt)] >= 1);
    }

    // 8. Procedural 3D mesh generator produces valid triangles and animates wing flapping.
    {
        Pigeon p;
        p.pos = {10.0f, 20.0f, 15.0f};
        p.groundZ = 10.0f;
        p.wingFold = 0.0f;
        p.wingPhase = 0.0f;

        std::vector<sa::RwIm3DVertex> vA;
        AppendPigeonTriangles(p, vA);
        assert(!vA.empty());
        assert(vA.size() % 3 == 0);
        for (const auto& v : vA) {
            assert(std::isfinite(v.pos.x) && std::isfinite(v.pos.y) && std::isfinite(v.pos.z));
        }

        p.wingPhase = 1.5708f;  // peak upstroke
        std::vector<sa::RwIm3DVertex> vB;
        AppendPigeonTriangles(p, vB);
        assert(vA.size() == vB.size());

        float maxDeltaZ = 0.0f;
        for (size_t i = 0; i < vA.size(); ++i) {
            maxDeltaZ = std::max(maxDeltaZ, std::fabs(vA[i].pos.z - vB[i].pos.z));
        }
        assert(maxDeltaZ > 0.10f);  // wingtips visibly flap!

        std::vector<sa::RwIm3DVertex> shadow;
        AppendShadowTriangles(p, shadow);
        assert(!shadow.empty() && shadow.size() % 3 == 0);
    }

    // 9. Procedural pigeon audio synthesizer & 3D stereo spatialization.
    {
        for (int s = 0; s < static_cast<int>(PigeonSound::Count); ++s) {
            std::vector<float> clip = GeneratePigeonClip(static_cast<PigeonSound>(s), 0);
            assert(!clip.empty());
            double sumSq = 0.0;
            for (float v : clip) {
                assert(std::isfinite(v) && v >= -1.0f && v <= 1.0f);
                sumSq += static_cast<double>(v) * static_cast<double>(v);
            }
            double rms = std::sqrt(sumSq / static_cast<double>(clip.size()));
            assert(rms > 0.01);
        }

        // Spatial panning: listener at origin facing +Y (North), up = +Z => +X is Right.
        float l = 0.0f, r = 0.0f;
        ComputeSpatialGainPan({0, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 5, 0}, 35.0f, l, r);
        assert(l > 0.5f && std::fabs(l - r) < 0.02f);  // dead ahead -> centered

        ComputeSpatialGainPan({0, 0, 0}, {0, 1, 0}, {0, 0, 1}, {6, 0, 0}, 35.0f, l, r);
        assert(r > 0.6f && l < 0.05f);  // right side -> right channel

        ComputeSpatialGainPan({0, 0, 0}, {0, 1, 0}, {0, 0, 1}, {-6, 0, 0}, 35.0f, l, r);
        assert(l > 0.6f && r < 0.05f);  // left side -> left channel

        ComputeSpatialGainPan({0, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 40, 0}, 35.0f, l, r);
        assert(l == 0.0f && r == 0.0f);  // beyond max distance -> silent
    }

    // 10. Co-op pigeon networking: wire codecs, mirror interpolation, and remote actions.
    {
        MockWorldState st;
        int featherCallbacks = 0;
        WorldBridge wb = MakeMockWorld(st);
        wb.onFeathers = [&](const CVector&, Plumage, int count, float) { featherCallbacks += count; };

        FlockSimulation hostSim;
        Config c;
        c.maxPigeons = 8;
        hostSim.Init(c);
        hostSim.SpawnPigeonAt({10.0f, 20.0f, 12.0f}, Disposition::Ally, Plumage::King, true);
        hostSim.SpawnPigeonAt({14.0f, 22.0f, 10.04f}, Disposition::Neutral, Plumage::White, false);
        uint32_t targetId = hostSim.Pigeons()[1].id;

        // Remote client feeds pigeons at (15, 22, 10) -> host drops crumbs & attracts pigeons.
        hostSim.ApplyRemoteAction(static_cast<uint8_t>(RemoteActionKind::Feed), 0,
                                  {15.0f, 22.0f, 10.0f}, {0, 1, 0}, 5000, wb);
        assert(!hostSim.Crumbs().empty());
        assert(hostSim.Trust() > 0);

        // Snapshot encode/decode round-trip.
        auto snapBytes = EncodeSnapshot(hostSim, {10.0f, 20.0f, 11.0f});
        FlockSnapshot decoded;
        assert(DecodeSnapshot(snapBytes.data(), snapBytes.size(), decoded));
        assert(decoded.pigeons.size() == hostSim.Pigeons().size());
        assert(decoded.crumbs.size() == hostSim.Crumbs().size());
        assert(decoded.trust == hostSim.Trust());
        assert(!DecodeSnapshot(snapBytes.data(), 4, decoded));  // truncated rejected

        // Client mirror applies snapshot, interpolates smoothly, and detects ray-sphere hits.
        CoopFlockMirror mirror;
        mirror.ApplySnapshot(decoded, 5000);
        assert(mirror.IsActiveFor({12.0f, 20.0f, 11.0f}, 5100) == true);
        assert(mirror.IsActiveFor({300.0f, 20.0f, 11.0f}, 5100) == false);  // too far -> local fallback
        assert(mirror.IsActiveFor({12.0f, 20.0f, 11.0f}, 8500) == false);   // stale snapshot -> local fallback

        mirror.Tick(0.05f, 5100, c, {12.0f, 20.0f, 11.0f}, wb.findGroundZ);
        assert(mirror.Pigeons().size() == hostSim.Pigeons().size());
        uint32_t hitId = mirror.FindHitPigeon({14.0f, 15.0f, 10.16f}, {0.0f, 1.0f, 0.0f}, 40.0f);
        assert(hitId == targetId);

        // Sound, feather, and client-action codec round-trips.
        NetSoundEvent seIn{PigeonSound::Coo, 0.75f, false, {1.0f, 2.0f, 3.0f}};
        NetSoundEvent seOut;
        auto seBytes = EncodeSoundEvent(seIn);
        assert(DecodeSoundEvent(seBytes.data(), seBytes.size(), seOut));
        assert(seOut.sound == PigeonSound::Coo && std::fabs(seOut.gain - 0.75f) < 0.02f);

        NetFeathersEvent feIn{Plumage::King, 12, 1.3f, {4.0f, 5.0f, 6.0f}};
        NetFeathersEvent feOut;
        auto feBytes = EncodeFeathersEvent(feIn);
        assert(DecodeFeathersEvent(feBytes.data(), feBytes.size(), feOut));
        assert(feOut.plumage == Plumage::King && feOut.count == 12);
        mirror.AddFeathers(feOut);
        assert(mirror.Feathers().size() == 12);

        NetClientAction actIn{RemoteActionKind::HitPigeon, targetId, {14.0f, 15.0f, 10.0f}, {0.0f, 1.0f, 0.0f}};
        NetClientAction actOut;
        auto actBytes = EncodeClientAction(actIn);
        assert(DecodeClientAction(actBytes.data(), actBytes.size(), actOut));
        assert(actOut.kind == RemoteActionKind::HitPigeon && actOut.targetPigeonId == targetId);

        // Remote client hits pigeon on host -> downs pigeon and fires onFeathers broadcast callback.
        hostSim.ApplyRemoteAction(static_cast<uint8_t>(actOut.kind), actOut.targetPigeonId,
                                  actOut.pos, actOut.dir, 5200, wb);
        assert(hostSim.Pigeons()[1].state == PigeonState::Falling);
        assert(featherCallbacks >= 14);

        // Per-player flock ID prefixes never collide, stale peer mirrors expire, and nearby remote flocks scale ambient cap.
        FlockSimulation p1, p2;
        p1.Init(c);
        p1.SetIdPrefix(0x1111);
        p2.Init(c);
        p2.SetIdPrefix(0x2222);
        p1.SpawnPigeonAt({0, 0, 10}, Disposition::Ally, Plumage::Rock, true);
        p2.SpawnPigeonAt({2, 0, 10}, Disposition::Ally, Plumage::White, true);
        assert(p1.Pigeons()[0].id != p2.Pigeons()[0].id);
        assert(mirror.IsStale(5100) == false);
        assert(mirror.IsStale(10000) == true);

        // Nearby remote flock softly caps neutral ambient spawns while keeping personal MaxAllies headroom.
        FlockSimulation crowded;
        Config cc;
        cc.maxPigeons = 18;
        cc.maxAllies = 6;
        crowded.Init(cc);
        uint32_t ct = 1000;
        for (int step = 0; step < 120; ++step) {
            ct += 200;
            FrameInput cin = BaseInput(ct);
            cin.dt = 0.2f;
            cin.remoteNearbyFlocks = 1;
            crowded.Tick(cin, wb);
        }
        assert(static_cast<int>(crowded.Pigeons().size()) <= 10);
    }

    std::puts("Pigeons C++ unit tests: OK");
    return 0;
}
