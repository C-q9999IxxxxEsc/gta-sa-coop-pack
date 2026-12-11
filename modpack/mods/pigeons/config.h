#pragma once
// Configuration for Pigeons.asi (loaded from scripts/Pigeons.ini).
#include <string>

namespace pigeons {

struct Config {
    bool enabled = true;
    int maxPigeons = 18;
    int maxAllies = 8;
    float spawnRadius = 42.0f;
    float despawnRadius = 82.0f;
    bool showHud = true;
    bool alwaysShowHud = false;
    bool enableSound = true;
    int soundVolume = 80;  // 0..100 master pigeon audio volume

    int feedKey = 'J';
    int commandKey = 'K';
    int provokeKey = 'L';

    int allyAttackDamage = 14;
    int hostileAttackDamage = 6;
    int droppingDamage = 3;
    float allyRange = 34.0f;
    float hostileRange = 40.0f;
    bool enableScavengeGifts = true;
    bool enableDroppings = true;
    bool enableHostileRetaliation = true;
};

// Parses a key string ("J", "K", "0x4A", "SPACE", "TAB", "F1".."F12") to a Win32 VK code.
int ParseKeyCode(const std::string& text, int fallback);

// Formats a Win32 VK code into a short HUD keycap label (e.g. "J", "K", "SPC").
std::string KeyLabel(int vk);

// Loads INI key/values from a text buffer (pure, unit-testable without Win32 INI APIs).
Config ParseConfigText(const std::string& text);

// Loads Pigeons.ini from a directory path (with or without trailing slash); falls back to defaults.
Config LoadConfigFromDir(const wchar_t* dirPath);

// Loads scripts/Pigeons.ini next to the ASI module if present; falls back to defaults.
Config LoadConfigNearModule(void* hModule);

}  // namespace pigeons
