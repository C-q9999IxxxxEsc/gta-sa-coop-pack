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

namespace pedrob {

namespace {

std::string Trim(std::string s) {
    auto isSpace = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.back()))) s.pop_back();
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

int ParseInt(const std::string& val, int fallback, int lo, int hi) {
    std::string t = Trim(val);
    if (t.empty()) return fallback;
    char* end = nullptr;
    long v = std::strtol(t.c_str(), &end, 0);
    if (!end || *end != '\0') return fallback;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return static_cast<int>(v);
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
    if (u.size() == 1) {
        char c = u[0];
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return static_cast<int>(c);
    }
    if (u == "SPACE") return VK_SPACE;
    if (u == "TAB") return VK_TAB;
    if (u == "ENTER" || u == "RETURN") return VK_RETURN;
    if (u == "SHIFT") return VK_SHIFT;
    if (u == "CTRL" || u == "CONTROL") return VK_CONTROL;
    if (u == "ALT") return VK_MENU;
    if (u == "BACKSPACE") return VK_BACK;
    if (u.size() >= 2 && u[0] == 'F') {
        int n = ParseInt(u.substr(1), -1, 1, 12);
        if (n >= 1 && n <= 12) return VK_F1 + (n - 1);
    }
    if (u.size() > 2 && u[0] == '0' && u[1] == 'X') {
        int v = ParseInt(u, -1, 1, 0xFE);
        if (v > 0) return v;
    }
    return fallback;
}

std::string KeyLabel(int vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        return std::string(1, static_cast<char>(vk));
    }
    if (vk >= VK_F1 && vk <= VK_F12) {
        return "F" + std::to_string(vk - VK_F1 + 1);
    }
    switch (vk) {
        case VK_SPACE: return "SPC";
        case VK_TAB: return "TAB";
        case VK_RETURN: return "ENT";
        case VK_SHIFT: return "SHF";
        case VK_CONTROL: return "CTL";
        case VK_MENU: return "ALT";
        case VK_BACK: return "BSP";
        default: break;
    }
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02X", vk & 0xFF);
    return buf;
}

Config ParseConfigText(const std::string& text) {
    Config cfg;
    std::istringstream in(text);
    std::string line;
    std::string section;

    while (std::getline(in, line)) {
        size_t semi = line.find(';');
        size_t hash = line.find('#');
        size_t cut = std::min(semi, hash);
        if (cut != std::string::npos) line.resize(cut);
        line = Trim(line);
        if (line.empty()) continue;

        if (line.front() == '[' && line.back() == ']') {
            section = Upper(Trim(line.substr(1, line.size() - 2)));
            continue;
        }

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Upper(Trim(line.substr(0, eq)));
        std::string val = Trim(line.substr(eq + 1));

        if (section.empty() || section == "GENERAL") {
            if (key == "ENABLED") cfg.enabled = ParseBool(val, cfg.enabled);
            else if (key == "ARMEDRANGE") cfg.armedRange = ParseFloat(val, cfg.armedRange, 3.0f, 25.0f);
            else if (key == "MELEERANGE") cfg.meleeRange = ParseFloat(val, cfg.meleeRange, 2.0f, 15.0f);
            else if (key == "TALKRANGE") cfg.talkRange = ParseFloat(val, cfg.talkRange, 2.0f, 20.0f);
            else if (key == "INCARTALKRANGE") cfg.inCarTalkRange = ParseFloat(val, cfg.inCarTalkRange, 0.0f, 20.0f);
            else if (key == "INCARMAXSPEED") cfg.inCarMaxSpeed = ParseFloat(val, cfg.inCarMaxSpeed, 0.5f, 25.0f);
            else if (key == "WITNESSRANGE") cfg.witnessRange = ParseFloat(val, cfg.witnessRange, 0.0f, 40.0f);
            else if (key == "COPSIGHTRANGE") cfg.copSightRange = ParseFloat(val, cfg.copSightRange, 0.0f, 50.0f);
            else if (key == "WITNESSWANTEDCHANCE") cfg.witnessWantedChance = ParseInt(val, cfg.witnessWantedChance, 0, 100);
            else if (key == "ENABLESPEECH") cfg.enableSpeech = ParseBool(val, cfg.enableSpeech);
            else if (key == "ENABLESUBTITLES") cfg.enableSubtitles = ParseBool(val, cfg.enableSubtitles);
            else if (key == "ENABLEWANTED") cfg.enableWanted = ParseBool(val, cfg.enableWanted);
        } else if (section == "KEYS") {
            if (key == "ROBKEY") cfg.robKey = ParseKeyCode(val, cfg.robKey);
            else if (key == "GREETKEY") cfg.greetKey = ParseKeyCode(val, cfg.greetKey);
            else if (key == "ANTAGONIZEKEY") cfg.antagonizeKey = ParseKeyCode(val, cfg.antagonizeKey);
            else if (key == "DEFUSEKEY") cfg.defuseKey = ParseKeyCode(val, cfg.defuseKey);
        } else if (section == "SPEECH") {
            if (key == "GREET") cfg.speechGreet = static_cast<uint16_t>(ParseInt(val, cfg.speechGreet, 0, 359));
            else if (key == "ANTAGONIZE") cfg.speechAntagonize = static_cast<uint16_t>(ParseInt(val, cfg.speechAntagonize, 0, 359));
            else if (key == "ROB") cfg.speechRob = static_cast<uint16_t>(ParseInt(val, cfg.speechRob, 0, 359));
            else if (key == "ROBALT") cfg.speechRobAlt = static_cast<uint16_t>(ParseInt(val, cfg.speechRobAlt, 0, 359));
            else if (key == "ROBBED") cfg.speechRobbed = static_cast<uint16_t>(ParseInt(val, cfg.speechRobbed, 0, 359));
            else if (key == "PANIC") cfg.speechPanic = static_cast<uint16_t>(ParseInt(val, cfg.speechPanic, 0, 359));
            else if (key == "DEFUSE") cfg.speechDefuse = static_cast<uint16_t>(ParseInt(val, cfg.speechDefuse, 0, 359));
        }
    }
    return cfg;
}

Config LoadConfigFromDir(const wchar_t* dirPath) {
    if (!dirPath || !dirPath[0]) return Config{};
    std::wstring iniPath(dirPath);
    if (iniPath.back() != L'\\' && iniPath.back() != L'/') iniPath.push_back(L'\\');
    iniPath += L"PedRobbery.ini";

    FILE* f = _wfopen(iniPath.c_str(), L"rb");
    if (!f) return Config{};

    std::string content;
    char buf[1024];
    while (size_t got = std::fread(buf, 1, sizeof(buf), f)) {
        content.append(buf, got);
    }
    std::fclose(f);
    return ParseConfigText(content);
}

Config LoadConfigNearModule(void* hModule) {
    wchar_t path[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(static_cast<HMODULE>(hModule), path, MAX_PATH);
    if (!n || n >= MAX_PATH) return Config{};

    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash) return Config{};
    std::wstring dir(path, static_cast<size_t>(slash - path + 1));
    return LoadConfigFromDir(dir.c_str());
}

}  // namespace pedrob
