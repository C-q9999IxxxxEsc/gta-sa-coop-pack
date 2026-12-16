#include "config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace revents {
namespace {

std::string Trim(std::string s) {
    auto space = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && space(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && space(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::string Upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

bool ParseBool(const std::string& val, bool fallback) {
    std::string u = Upper(Trim(val));
    if (u == "1" || u == "TRUE" || u == "YES" || u == "ON") return true;
    if (u == "0" || u == "FALSE" || u == "NO" || u == "OFF") return false;
    return fallback;
}

long ParseLong(const std::string& val, long fallback, long lo, long hi) {
    std::string t = Trim(val);
    if (t.empty()) return fallback;
    char* end = nullptr;
    long v = std::strtol(t.c_str(), &end, 0);
    if (!end || *end != '\0') return fallback;
    return std::clamp(v, lo, hi);
}

float ParseFloat(const std::string& val, float fallback, float lo, float hi) {
    std::string t = Trim(val);
    if (t.empty()) return fallback;
    char* end = nullptr;
    float v = std::strtof(t.c_str(), &end);
    if (!end || *end != '\0') return fallback;
    return std::clamp(v, lo, hi);
}

}  // namespace

int ParseKeyCode(const std::string& text, int fallback) {
    std::string u = Upper(Trim(text));
    if (u.empty()) return fallback;
    if (u.size() == 1 && ((u[0] >= 'A' && u[0] <= 'Z') || (u[0] >= '0' && u[0] <= '9'))) return u[0];
    if (u == "SPACE") return VK_SPACE;
    if (u == "TAB") return VK_TAB;
    if (u == "ENTER" || u == "RETURN") return VK_RETURN;
    if (u == "SHIFT") return VK_SHIFT;
    if (u == "CTRL" || u == "CONTROL") return VK_CONTROL;
    if (u == "ALT") return VK_MENU;
    if (u.size() >= 2 && u[0] == 'F') {
        long n = ParseLong(u.substr(1), -1, 1, 12);
        if (n >= 1 && n <= 12 && u.substr(1) == std::to_string(n)) return VK_F1 + static_cast<int>(n - 1);
    }
    if (u.size() > 2 && u[0] == '0' && u[1] == 'X') {
        long v = ParseLong(u, -1, 1, 0xFE);
        if (v > 0) return static_cast<int>(v);
    }
    return fallback;
}

std::string KeyLabel(int vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, static_cast<char>(vk));
    if (vk >= VK_F1 && vk <= VK_F12) return "F" + std::to_string(vk - VK_F1 + 1);
    switch (vk) {
        case VK_SPACE: return "SPC";
        case VK_TAB: return "TAB";
        case VK_RETURN: return "ENT";
        case VK_SHIFT: return "SHF";
        case VK_CONTROL: return "CTL";
        case VK_MENU: return "ALT";
    }
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%02X", vk & 0xFF);
    return buf;
}

Config ParseConfigText(const std::string& text) {
    Config cfg;
    std::istringstream in(text);
    std::string line, section;
    while (std::getline(in, line)) {
        if (auto c = line.find_first_of(";#"); c != std::string::npos) line.erase(c);
        line = Trim(line);
        if (line.empty()) continue;
        if (line.front() == '[' && line.back() == ']') {
            section = Upper(Trim(line.substr(1, line.size() - 2)));
            continue;
        }
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Upper(Trim(line.substr(0, eq)));
        std::string val = Trim(line.substr(eq + 1));
        if (section == "GENERAL") {
            if (key == "ENABLED") cfg.enabled = ParseBool(val, cfg.enabled);
            else if (key == "DEBUG") cfg.debug = ParseBool(val, cfg.debug);
            else if (key == "LANGUAGE") {
                std::string u = Upper(val);
                if (u == "PL" || u == "POLISH") cfg.language = Language::Polish;
                else if (u == "EN" || u == "ENGLISH") cfg.language = Language::English;
            } else if (key == "FIRSTDELAY") cfg.firstDelaySec = static_cast<uint32_t>(ParseLong(val, cfg.firstDelaySec, 0, 3600));
            else if (key == "MININTERVAL") cfg.minIntervalSec = static_cast<uint32_t>(ParseLong(val, cfg.minIntervalSec, 10, 7200));
            else if (key == "MAXINTERVAL") cfg.maxIntervalSec = static_cast<uint32_t>(ParseLong(val, cfg.maxIntervalSec, 10, 7200));
            else if (key == "TYPECOOLDOWN") cfg.typeCooldownSec = static_cast<uint32_t>(ParseLong(val, cfg.typeCooldownSec, 0, 7200));
            else if (key == "REWARDMULTIPLIER") cfg.rewardMultiplier = ParseFloat(val, cfg.rewardMultiplier, 0.0f, 10.0f);
            else if (key == "QUESTIONBLIP") cfg.questionBlip = ParseBool(val, cfg.questionBlip);
            else if (key == "SHAREREWARDS") cfg.shareRewards = ParseBool(val, cfg.shareRewards);
        } else if (section == "KEYS") {
            if (key == "ACCEPTKEY") cfg.acceptKey = ParseKeyCode(val, cfg.acceptKey);
            else if (key == "DECLINEKEY") cfg.declineKey = ParseKeyCode(val, cfg.declineKey);
        } else if (section == "EVENTS") {
            for (int t = 1; t < static_cast<int>(EventType::Count); ++t) {
                if (key != Upper(IniName(static_cast<EventType>(t)))) continue;
                uint32_t bit = EventBit(static_cast<EventType>(t));
                cfg.enabledMask = ParseBool(val, (cfg.enabledMask & bit) != 0) ? (cfg.enabledMask | bit) : (cfg.enabledMask & ~bit);
            }
        }
    }
    if (cfg.maxIntervalSec < cfg.minIntervalSec) cfg.maxIntervalSec = cfg.minIntervalSec;
    if (cfg.acceptKey == cfg.declineKey) cfg.declineKey = cfg.acceptKey == 'N' ? 'Y' : 'N';
    return cfg;
}

Config LoadConfigFromFile(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return Config{};
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
    std::fclose(f);
    return ParseConfigText(text);
}

}  // namespace revents
