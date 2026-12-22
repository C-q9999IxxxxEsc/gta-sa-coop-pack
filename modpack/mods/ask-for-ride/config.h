#pragma once
// Configuration for AskForRide.asi (loaded from scripts/AskForRide.ini).
#include <string>

namespace askride {

constexpr int kUseHostKey = 0;

struct Config {
    bool enabled = true;

    float boardingTimeoutSeconds = 14.0f;

    bool allowCops = false;
    bool allowRivalGangs = false;

    // Win32 VK codes, or kUseHostKey (0) to inherit PedRobbery's configured keys.
    int askRideKey = kUseHostKey;   // HOST -> PedRobbery DefuseKey (default X)
    int hurryKey = kUseHostKey;     // HOST -> PedRobbery GreetKey (default Y)
    int pullOverKey = kUseHostKey;  // HOST -> PedRobbery AntagonizeKey (default N)
    int exitKey = kUseHostKey;      // HOST -> PedRobbery DefuseKey (default X)
};

// Pure INI text parser (testable without Win32 APIs).
Config ParseConfigText(const std::string& text);

// Loads AskForRide.ini from a directory path; falls back to defaults.
Config LoadConfigFromDir(const wchar_t* dirPath);

// Loads scripts/AskForRide.ini next to the ASI module; falls back to defaults.
Config LoadConfigNearModule(void* hModule);

}  // namespace askride
