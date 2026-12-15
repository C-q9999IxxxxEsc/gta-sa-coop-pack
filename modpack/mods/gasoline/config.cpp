#include "config.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace gasoline {
namespace {

std::string Trim(std::string s) {
    auto isSpace = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string StripComment(const std::string& line) {
    size_t pos = line.find_first_of("#;");
    return pos == std::string::npos ? line : line.substr(0, pos);
}

int ParseInt(const std::string& v, int fallback) {
    if (v.empty()) return fallback;
    char* end = nullptr;
    long val = std::strtol(v.c_str(), &end, 0);
    return end && end != v.c_str() ? static_cast<int>(val) : fallback;
}

float ParseFloat(const std::string& v, float fallback) {
    if (v.empty()) return fallback;
    char* end = nullptr;
    float val = std::strtof(v.c_str(), &end);
    return end && end != v.c_str() ? val : fallback;
}

}  // namespace

Config LoadConfigFromText(const std::string& text) {
    Config c;
    std::istringstream in(text);
    std::string line, section;
    while (std::getline(in, line)) {
        line = Trim(StripComment(line));
        if (line.empty()) continue;
        if (line.front() == '[' && line.back() == ']') {
            section = Lower(Trim(line.substr(1, line.size() - 2)));
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Lower(Trim(line.substr(0, eq)));
        std::string val = Trim(line.substr(eq + 1));

        if (section == "general") {
            if (key == "enabled") c.enabled = ParseInt(val, 1) != 0;
            else if (key == "debug") c.debug = ParseInt(val, 0) != 0;
        } else if (section == "settings") {
            if (key == "time") c.timeMs = std::clamp(ParseInt(val, 2000), 100, 60000);
            else if (key == "on mission") c.onMission = ParseInt(val, 0) != 0;
            else if (key == "sound volume") c.warningVolume = std::clamp(ParseFloat(val, 0.2f), 0.0f, 1.0f);
            else if (key == "sound volume gas station") c.refuelVolume = std::clamp(ParseFloat(val, 0.8f), 0.0f, 1.0f);
            else if (key == "oil leaking mod") c.oilLeaking = ParseInt(val, 0) != 0;
            else if (key == "allowcheats") c.allowCheats = ParseInt(val, 1) != 0;
            else if (key == "car") c.trackCar = ParseInt(val, 1) != 0;
            else if (key == "big car") c.trackBigCar = ParseInt(val, 1) != 0;
            else if (key == "quad") c.trackQuad = ParseInt(val, 1) != 0;
            else if (key == "helicopter") c.trackHeli = ParseInt(val, 1) != 0;
            else if (key == "plane") c.trackPlane = ParseInt(val, 1) != 0;
            else if (key == "boat") c.trackBoat = ParseInt(val, 1) != 0;
            else if (key == "bike") c.trackBike = ParseInt(val, 1) != 0;
        } else if (section == "visual settings") {
            if (key == "enable indicator") c.enableIndicator = ParseInt(val, 1) != 0;
            else if (key == "mode") c.mode = std::clamp(ParseInt(val, 1), 1, 2);
            else if (key == "classic style") c.classicStyle = ParseInt(val, 1) != 0;
            else if (key == "line static color") c.lineStaticColor = ParseInt(val, 0) != 0;
            else if (key == "line color") c.lineColor = std::clamp(ParseInt(val, 5), 1, 6);
            else if (key == "line position x") c.linePosX = std::clamp(ParseFloat(val, 146.0f), 0.0f, 640.0f);
            else if (key == "line position y") c.linePosY = std::clamp(ParseFloat(val, 430.0f), 0.0f, 448.0f);
            else if (key == "line size x") c.lineSizeX = std::clamp(ParseFloat(val, 70.0f), 10.0f, 320.0f);
            else if (key == "line size y") c.lineSizeY = std::clamp(ParseFloat(val, 19.0f), 4.0f, 200.0f);
            else if (key == "line alpha") c.lineAlpha = std::clamp(ParseInt(val, 255), 0, 255);
            else if (key == "line frame alpha") c.lineFrameAlpha = std::clamp(ParseInt(val, 255), 0, 255);
            else if (key == "icon") c.showIcon = ParseInt(val, 1) != 0;
            else if (key == "size icon") c.iconSize = std::clamp(ParseFloat(val, 9.7f), 4.0f, 64.0f);
            else if (key == "icon position") c.iconPosition = std::clamp(ParseInt(val, 1), 1, 3);
            else if (key == "arrow alpha") c.arrowAlpha = std::clamp(ParseInt(val, 180), 0, 255);
            else if (key == "map icon") c.mapIcon = ParseInt(val, 1) != 0;
            else if (key == "map icon r") c.mapIconR = static_cast<uint8_t>(std::clamp(ParseInt(val, 235), 0, 255));
            else if (key == "map icon g") c.mapIconG = static_cast<uint8_t>(std::clamp(ParseInt(val, 20), 0, 255));
            else if (key == "map icon b") c.mapIconB = static_cast<uint8_t>(std::clamp(ParseInt(val, 0), 0, 255));
            else if (key == "nearby gas station icon") c.nearbyStationIcon = ParseInt(val, 1) != 0;
        } else if (section == "fuel canister") {
            if (key == "enable") c.canisterEnabled = ParseInt(val, 1) != 0;
            else if (key == "price") c.canisterPrice = std::clamp(ParseInt(val, 150), 0, 100000);
            else if (key == "holdms") c.canisterHoldMs = std::clamp(ParseInt(val, 2000), 200, 10000);
            else if (key == "buykey") c.canisterBuyKey = static_cast<uint32_t>(std::clamp(ParseInt(val, 0x45), 1, 254));
            else if (key == "usekey") c.canisterUseKey = static_cast<uint32_t>(std::clamp(ParseInt(val, 0x45), 1, 254));
            else if (key == "icon position x") c.canisterIconX = std::clamp(ParseFloat(val, 105.0f), 0.0f, 640.0f);
            else if (key == "icon position y") c.canisterIconY = std::clamp(ParseFloat(val, 430.0f), 0.0f, 448.0f);
            else if (key == "icon size") c.canisterIconSize = std::clamp(ParseFloat(val, 15.0f), 4.0f, 64.0f);
        }
    }
    return c;
}

Config LoadConfigFromFile(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return Config{};
    std::string data;
    char buf[1024];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) data.append(buf, n);
    std::fclose(f);
    return LoadConfigFromText(data);
}

std::string KeyName(uint32_t vk) {
    if (vk >= '0' && vk <= '9') return std::string(1, static_cast<char>(vk));
    if (vk >= 'A' && vk <= 'Z') return std::string(1, static_cast<char>(vk));
    switch (vk) {
        case 0x09: return "TAB";
        case 0x0D: return "ENTER";
        case 0x10: return "SHIFT";
        case 0x11: return "CTRL";
        case 0x12: return "ALT";
        case 0x20: return "SPACE";
        default: {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "0x%02X", vk);
            return buf;
        }
    }
}

}  // namespace gasoline
