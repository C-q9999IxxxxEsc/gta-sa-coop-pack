#pragma once
// Settings for SelfDriving.asi, loaded from scripts/SelfDriving.ini.
#include "driving/planner.h"
#include <string>

namespace selfdrive {

struct Config {
    bool enabled = true;
    bool drawGps = true;
    bool autoClearWaypoint = true;

    // Shared with passenger rides through the API.
    float arrivalRadius = 18.0f;
    float waypointAutoClearGraceRadius = 45.0f;

    PlannerSettings planner;

    // What to draw on the road while the AI drives: 0 nothing, 1 the way ahead, 2 other options, 3 everything it sees.
    int overlay = 1;

    // Win32 key codes. Zero disables the shortcut.
    int autoDriveKey = 'I';
    int hurryKey = 'Y';
    int overlayKey = 0x75;  // F6
};

Config ParseConfigText(const std::string& text);

// ConfigVersion in the shipped INI. When a shipped default changes, raise it and list the old value
// in config.cpp: older files still holding that value get the new one, edited values stay.
constexpr int kConfigVersion = 3;
std::string UpgradeConfigText(const std::string& text);

// Before the split these settings lived in AskForRide.ini. Moves edited ones to SelfDriving.ini and
// removes them from the old file. Returns false when there is nothing to move.
bool MoveLegacySettings(std::string& rideText, std::string& driveText);

// Both load SelfDriving.ini, upgrading the files on disk first. A missing file means defaults.
Config LoadConfigFromDir(const wchar_t* dirPath);
Config LoadConfigNearModule(void* hModule);

}  // namespace selfdrive
