#pragma once
// INI text helpers shared by SelfDriving.asi and AskForRide.asi.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>

namespace ini {

inline std::string Trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

inline std::string Upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

inline bool ParseBool(const std::string& val, bool fallback) {
    std::string u = Upper(Trim(val));
    if (u == "1" || u == "TRUE" || u == "YES" || u == "ON") return true;
    if (u == "0" || u == "FALSE" || u == "NO" || u == "OFF") return false;
    return fallback;
}

inline float ParseFloat(const std::string& val, float fallback, float lo, float hi) {
    std::string t = Trim(val);
    if (t.empty()) return fallback;
    char* end = nullptr;
    float v = std::strtof(t.c_str(), &end);
    if (!end || *end != '\0') return fallback;
    return std::clamp(v, lo, hi);
}

inline int ParseInt(const std::string& val, int fallback, int lo, int hi) {
    std::string t = Trim(val);
    if (t.empty()) return fallback;
    char* end = nullptr;
    long v = std::strtol(t.c_str(), &end, 0);
    if (!end || *end != '\0') return fallback;
    return std::clamp(static_cast<int>(v), lo, hi);
}

// zeroWord names the value stored as 0, for example OFF.
inline int ParseKey(const std::string& text, int fallback, const char* zeroWord) {
    std::string u = Upper(Trim(text));
    if (u.empty()) return fallback;
    if (u == zeroWord) return 0;

    if (u.size() == 1) {
        char c = u[0];
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return static_cast<int>(c);
    }

    if (u.size() > 2 && u[0] == '0' && u[1] == 'X') {
        char* end = nullptr;
        unsigned long v = std::strtoul(u.c_str(), &end, 16);
        if (end && *end == '\0' && v > 0 && v < 255) return static_cast<int>(v);
        return fallback;
    }

    if (u == "SPACE") return 0x20;
    if (u == "TAB") return 0x09;
    if (u == "ENTER" || u == "RETURN") return 0x0D;
    if (u == "SHIFT") return 0x10;
    if (u == "CTRL" || u == "CONTROL") return 0x11;
    if (u == "ALT" || u == "MENU") return 0x12;

    if (u.size() >= 2 && u[0] == 'F') {
        char* end = nullptr;
        long fn = std::strtol(u.c_str() + 1, &end, 10);
        if (end && *end == '\0' && fn >= 1 && fn <= 12) return 0x70 + static_cast<int>(fn - 1);
    }

    return fallback;
}

// Short keycap label, for example G, SPC or F5.
inline std::string KeyLabel(int vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        return std::string(1, static_cast<char>(vk));
    }
    if (vk >= 0x70 && vk <= 0x7B) {
        return "F" + std::to_string(vk - 0x70 + 1);
    }
    switch (vk) {
        case 0x20: return "SPC";
        case 0x09: return "TAB";
        case 0x0D: return "ENT";
        case 0x10: return "SHF";
        case 0x11: return "CTL";
        case 0x12: return "ALT";
        default: {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "0x%02X", vk & 0xFF);
            return buf;
        }
    }
}

struct Line {
    std::string section;  // upper case, set on header lines
    std::string key;      // upper case, empty without a setting
    std::string value;
};

inline Line ParseLine(std::string text) {
    text = Trim(text.substr(0, text.find_first_of(";#")));
    if (text.size() > 1 && text.front() == '[' && text.back() == ']')
        return {Upper(Trim(text.substr(1, text.size() - 2))), {}, {}};
    const size_t eq = text.find('=');
    if (eq == std::string::npos) return {};
    return {{}, Upper(Trim(text.substr(0, eq))), Trim(text.substr(eq + 1))};
}

// Calls apply(section, key, value) for each setting. Section and key are upper case.
template <class F>
void ForEachSetting(const std::string& text, F&& apply) {
    std::istringstream in(text);
    std::string section, raw;
    while (std::getline(in, raw)) {
        const Line line = ParseLine(raw);
        if (!line.section.empty()) section = line.section;
        else if (!line.key.empty()) apply(section, line.key, line.value);
    }
}

inline std::string ReadFile(const std::wstring& path) {
    FILE* file = _wfopen(path.c_str(), L"rb");
    if (!file) return {};
    std::string text;
    char buffer[4096];
    while (const size_t n = std::fread(buffer, 1, sizeof(buffer), file)) text.append(buffer, n);
    std::fclose(file);
    return text;
}

}  // namespace ini
