#pragma once
// Configuration for PedRobbery.asi (loaded from scripts/PedRobbery.ini).
#include <cstdint>
#include <string>

namespace pedrob {

struct Config {
    bool enabled = true;
    int robKey = 'R';
    int greetKey = 'Y';
    int antagonizeKey = 'N';
    int defuseKey = 'X';

    float armedRange = 12.0f;
    float meleeRange = 6.0f;
    float talkRange = 9.0f;
    float inCarTalkRange = 8.5f;
    float inCarMaxSpeed = 5.5f;  // m/s (~20 km/h) to allow talking from a stopped or slow-rolling vehicle
    float witnessRange = 18.0f;
    float copSightRange = 28.0f;

    int witnessWantedChance = 35;  // percent (0..100) when civilian witnesses escape
    bool enableSpeech = true;
    bool enableSubtitles = true;
    bool enableWanted = true;

    // Native GTA SA global speech contexts (configurable in [Speech]).
    uint16_t speechGreet = 37;       // positive conversation
    uint16_t speechAntagonize = 36;  // negative conversation
    uint16_t speechRob = 227;        // mugging threat
    uint16_t speechRobAlt = 214;     // jacking/threat fallback
    uint16_t speechRobbed = 226;     // victim reaction
    uint16_t speechPanic = 319;      // panic scream
    uint16_t speechDefuse = 39;      // friendly parting / calm down
};

// Parses a key string ("R", "E", "0x52", "SPACE", "TAB", "F1".."F12") to a Win32 VK code.
// Returns fallback if invalid.
int ParseKeyCode(const std::string& text, int fallback);

// Formats a Win32 VK code into a short HUD keycap label (e.g. "R", "Y", "SPC").
std::string KeyLabel(int vk);

// Loads INI key/values from a text buffer (pure, testable without Win32 INI APIs).
Config ParseConfigText(const std::string& text);

// Loads PedRobbery.ini from a directory path (with or without trailing slash); falls back to defaults.
Config LoadConfigFromDir(const wchar_t* dirPath);

// Loads scripts/PedRobbery.ini next to the ASI module if present; falls back to defaults.
Config LoadConfigNearModule(void* hModule);

}  // namespace pedrob
