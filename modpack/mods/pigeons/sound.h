#pragma once
// Self-contained procedural 3D stereo audio engine for Pigeons.asi.
// Synthesizes authentic city pigeon coos, wing flutters, pecking, whistles,
// angry squawks, dive swooshes, and splats into memory and mixes up to 10
// polyphonic 3D-panned voices via Win32 waveOut (no external WAV files needed).
#include <cstdint>
#include <vector>

#include "game_sa.h"

namespace pigeons {

enum class PigeonSound : uint8_t {
    Coo = 0,          // classic rolling "coo-roo-c'too-coo"
    WingFlap = 1,     // rapid fluttering air bursts on takeoff / flee / swoop
    Peck = 2,         // light crisp beak tap while pecking crumbs
    FeedToss = 3,     // rustling bread crumbs tossed onto ground
    BondChirp = 4,    // warm rising double-coo when bonding / bringing gifts
    Whistle = 5,      // crisp two-tone call whistle to rally/command flock
    AngrySquawk = 6,  // agitated harsh alarm coo/screech when provoked
    DiveSwoosh = 7,   // fast descending air whoosh on dive-bomb attack
    Splat = 8,        // quick wet dropping splat
    Hurt = 9,         // startled high distress chirp + wing flutter
    Count = 10,
};

constexpr int kAudioSampleRate = 22050;

// Pure procedural PCM synthesizer (mono float in [-1, 1] at kAudioSampleRate).
// Unit-testable without initializing Win32 audio hardware.
std::vector<float> GeneratePigeonClip(PigeonSound sound, int variant);

// Pure 3D distance attenuation & equal-power stereo panning helper.
// Computes left/right channel gains in [0, 1] given listener camera pose and source world pos.
void ComputeSpatialGainPan(const sa::CVector& listenerPos, const sa::CVector& listenerFwd,
                           const sa::CVector& listenerUp, const sa::CVector& sourcePos,
                           float maxDist, float& outLeft, float& outRight);

// Lifecycle & playback API (safe to call from the game thread; never called from DllMain).
void InitPigeonAudio();
void ShutdownPigeonAudio();
void UpdatePigeonAudioListener(const sa::CVector& pos, const sa::CVector& fwd, const sa::CVector& up,
                               bool muted, float masterVolume01);
void PlayPigeonSound(PigeonSound sound, const sa::CVector& worldPos, float gain = 1.0f, bool is2D = false);

}  // namespace pigeons
