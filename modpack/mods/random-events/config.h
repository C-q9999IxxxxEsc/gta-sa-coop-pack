#pragma once
// Configuration of RandomEvents.asi (scripts/RandomEvents.ini). Parsing is pure and covered by test_random_events.cpp.
#include <cstdint>
#include <string>

#include "catalog.h"

namespace revents {

enum class Language : uint8_t { English = 0, Polish = 1 };

struct Config {
    bool enabled = true;
    bool debug = false;
    Language language = Language::English;
    int acceptKey = 'Y';   // GTA's own conversation "yes" key
    int declineKey = 'N';  // and its "no"
    uint32_t firstDelaySec = 60;    // after a load or a mission before the first event
    uint32_t minIntervalSec = 90;   // between the end of one event and the next
    uint32_t maxIntervalSec = 240;
    uint32_t typeCooldownSec = 600; // before the same kind of event again
    float rewardMultiplier = 1.0f;
    bool questionBlip = true;       // the "?" on the radar where an event waits
    bool shareRewards = true;       // co-op: a partner near the end of an event gets half the reward
    uint32_t enabledMask = kAllEvents;  // [Events] Name=0/1
};

int ParseKeyCode(const std::string& text, int fallback);
std::string KeyLabel(int vk);
Config ParseConfigText(const std::string& text);
Config LoadConfigFromFile(const std::wstring& path);

}  // namespace revents
