#pragma once
// Configuration for AskForRide.asi (loaded from scripts/AskForRide.ini).
#include "planner_settings.h"
#include <string>

namespace askride {

constexpr int kUseHostKey = 0;

struct Config {
    bool enabled = true;

    float normalCruiseSpeed = 18.0f;
    float hurryCruiseSpeed = 38.0f;
    int normalDrivingStyle = 0;
    int hurryDrivingStyle = 2;

    float arrivalRadius = 18.0f;
    float waypointAutoClearGraceRadius = 45.0f;
    float boardingTimeoutSeconds = 14.0f;

    bool allowCops = false;
    bool allowRivalGangs = false;

    PlannerSettings planner;
    bool debugLogging = false;
    int maxLogMiB = 256;
    int debugLoggingKey = 0x75;  // F6, zero disables the shortcut
    int autoDriveKey = 'I';      // zero disables driver-seat AI

    // Win32 VK codes, or kUseHostKey (0) to inherit PedRobbery's configured keys.
    int askRideKey = kUseHostKey;   // HOST -> PedRobbery DefuseKey (default X)
    int hurryKey = kUseHostKey;     // HOST -> PedRobbery GreetKey (default Y)
    int pullOverKey = kUseHostKey;  // HOST -> PedRobbery AntagonizeKey (default N)
    int exitKey = kUseHostKey;      // HOST -> PedRobbery DefuseKey (default X)
};

// Parses "HOST"/"DEFAULT" to kUseHostKey (0), or a key string ("G", "0x47", "SPACE", "F5") to a Win32 VK code.
int ParseKeyOrHost(const std::string& text, int fallback);

// Formats a Win32 VK code into a short HUD keycap label (e.g. "G", "SPC", "F5").
std::string KeyLabel(int vk);

// Pure INI text parser (testable without Win32 APIs).
Config ParseConfigText(const std::string& text);

// Loads AskForRide.ini from a directory path; falls back to defaults.
Config LoadConfigFromDir(const wchar_t* dirPath);

// Loads scripts/AskForRide.ini next to the ASI module; falls back to defaults.
Config LoadConfigNearModule(void* hModule);

}  // namespace askride
