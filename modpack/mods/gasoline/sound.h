#pragma once
#include <vector>

#include "config.h"
#include "fuel_sim.h"

namespace gasoline {

constexpr int kAudioSampleRate = 22050;

enum class FuelSound {
    WarningBeep,
    RefuelLoop,
    CanisterPickup,
    CanisterPour,
};

// Pure procedural PCM synthesizer (unit-testable without audio hardware).
std::vector<float> SynthesizeFuelClip(FuelSound kind);

void InitFuelAudio();
void ShutdownFuelAudio();
void ApplyFuelAudio(const Config& cfg, const SoundCommands& cmds, bool muted);

}  // namespace gasoline
