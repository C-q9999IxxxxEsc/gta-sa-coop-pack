#include "config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace askride {

namespace {

std::string Trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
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

float ParseFloat(const std::string& val, float fallback, float lo, float hi) {
    std::string t = Trim(val);
    if (t.empty()) return fallback;
    char* end = nullptr;
    float v = std::strtof(t.c_str(), &end);
    if (!end || *end != '\0') return fallback;
    return std::clamp(v, lo, hi);
}

int ParseInt(const std::string& val, int fallback, int lo, int hi) {
    std::string t = Trim(val);
    if (t.empty()) return fallback;
    char* end = nullptr;
    long v = std::strtol(t.c_str(), &end, 0);
    if (!end || *end != '\0') return fallback;
    return std::clamp(static_cast<int>(v), lo, hi);
}

}  // namespace

int ParseKeyOrHost(const std::string& text, int fallback) {
    std::string u = Upper(Trim(text));
    if (u.empty()) return fallback;
    if (u == "HOST" || u == "DEFAULT" || u == "AUTO") return kUseHostKey;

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

std::string KeyLabel(int vk) {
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

Config ParseConfigText(const std::string& text) {
    Config cfg;
    std::string section;
    std::istringstream in(text);
    std::string line;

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
            else if (key == "NORMALCRUISESPEED") cfg.normalCruiseSpeed = ParseFloat(val, cfg.normalCruiseSpeed, 4.0f, 60.0f);
            else if (key == "HURRYCRUISESPEED") cfg.hurryCruiseSpeed = ParseFloat(val, cfg.hurryCruiseSpeed, 6.0f, 80.0f);
            else if (key == "NORMALDRIVINGSTYLE") cfg.normalDrivingStyle = ParseInt(val, cfg.normalDrivingStyle, 0, 3);
            else if (key == "HURRYDRIVINGSTYLE") cfg.hurryDrivingStyle = ParseInt(val, cfg.hurryDrivingStyle, 0, 3);
            else if (key == "ARRIVALRADIUS") cfg.arrivalRadius = ParseFloat(val, cfg.arrivalRadius, 5.0f, 60.0f);
            else if (key == "WAYPOINTAUTOCLEARGRACERADIUS") {
                cfg.waypointAutoClearGraceRadius = ParseFloat(val, cfg.waypointAutoClearGraceRadius, 0.0f, 120.0f);
            } else if (key == "STUCKTIMEOUTSECONDS") {
                cfg.stuckTimeoutSeconds = ParseFloat(val, cfg.stuckTimeoutSeconds, 0.0f, 60.0f);
            } else if (key == "BOARDINGTIMEOUTSECONDS") {
                cfg.boardingTimeoutSeconds = ParseFloat(val, cfg.boardingTimeoutSeconds, 4.0f, 60.0f);
            } else if (key == "ALLOWCOPS") cfg.allowCops = ParseBool(val, cfg.allowCops);
            else if (key == "ALLOWRIVALGANGS") cfg.allowRivalGangs = ParseBool(val, cfg.allowRivalGangs);
        } else if (section == "DRIVERAI") {
            if (key == "LANEOFFSETMETERS") cfg.laneOffsetMeters = ParseFloat(val, cfg.laneOffsetMeters, -4.0f, 4.0f);
            else if (key == "MINLOOKAHEADMETERS") cfg.minLookaheadMeters = ParseFloat(val, cfg.minLookaheadMeters, 3.0f, 18.0f);
            else if (key == "MAXLOOKAHEADMETERS") cfg.maxLookaheadMeters = ParseFloat(val, cfg.maxLookaheadMeters, 8.0f, 45.0f);
            else if (key == "NORMALMAXLATACCEL") cfg.normalMaxLatAccel = ParseFloat(val, cfg.normalMaxLatAccel, 2.0f, 12.0f);
            else if (key == "HURRYMAXLATACCEL") cfg.hurryMaxLatAccel = ParseFloat(val, cfg.hurryMaxLatAccel, 3.0f, 16.0f);
            else if (key == "ENABLEEMERGENCYREPOSITION") {
                cfg.enableEmergencyReposition = ParseBool(val, cfg.enableEmergencyReposition);
            }
        } else if (section == "PLANNER") {
            if (key == "ENABLED") cfg.planner.enabled = ParseBool(val, cfg.planner.enabled);
            else if (key == "DEBUGLOGGING") cfg.debugLogging = ParseBool(val, cfg.debugLogging);
            else if (key == "MAXLOGMIB") cfg.maxLogMiB = ParseInt(val, cfg.maxLogMiB, 1, 1024);
            else if (key == "WHISKERGUARD") cfg.planner.whiskerGuard = ParseBool(val, cfg.planner.whiskerGuard);
            else if (key == "HARDPREDICTEDCOLLISIONS") cfg.planner.hardPredictedCollisions = ParseBool(val, cfg.planner.hardPredictedCollisions);
            else if (key == "HARDSTATICOBSTACLES") cfg.planner.hardStaticObstacles = ParseBool(val, cfg.planner.hardStaticObstacles);
            else if (key == "HARDTRACKINGCUTOFF") cfg.planner.hardTrackingCutoff = ParseBool(val, cfg.planner.hardTrackingCutoff);
            else if (key == "PREVIOUSTAILPENALTY") {
                cfg.planner.previousTailPenalty = ParseFloat(val, cfg.planner.previousTailPenalty, 0.f, 5.f);
            } else if (key == "LANECENTERINGWEIGHT") {
                cfg.planner.laneCenteringWeight = ParseFloat(val, cfg.planner.laneCenteringWeight, 0.f, 5.f);
            } else if (key == "DYNAMICRISKBUFFERMETERS") {
                cfg.planner.dynamicRiskBufferM = ParseFloat(val, cfg.planner.dynamicRiskBufferM, 0.f, 5.f);
            } else if (key == "DYNAMICRISKWEIGHT") {
                cfg.planner.dynamicRiskWeight = ParseFloat(val, cfg.planner.dynamicRiskWeight, 0.f, 30.f);
            } else if (key == "COMFORTWEIGHT") {
                cfg.planner.comfortWeight = ParseFloat(val, cfg.planner.comfortWeight, 0.f, 5.f);
            } else if (key == "SPEEDWEIGHT") {
                cfg.planner.speedWeight = ParseFloat(val, cfg.planner.speedWeight, 0.f, 10.f);
            } else if (key == "PROGRESSWEIGHT") {
                cfg.planner.progressWeight = ParseFloat(val, cfg.planner.progressWeight, 0.f, 30.f);
            } else if (key == "STATICBUFFERWEIGHT") {
                cfg.planner.staticBufferWeight = ParseFloat(val, cfg.planner.staticBufferWeight, 0.f, 30.f);
            } else if (key == "REPLANINTERVALMS") {
                cfg.planner.replanIntervalMs = static_cast<uint32_t>(
                    ParseInt(val, static_cast<int>(cfg.planner.replanIntervalMs), 50, 1000));
            } else if (key == "HORIZONSECONDS") {
                cfg.planner.horizonSec = ParseFloat(val, cfg.planner.horizonSec, 1.5f, 5.0f);
            } else if (key == "PREDICTIONRANGEMETERS") {
                cfg.planner.predictionRangeM = ParseFloat(val, cfg.planner.predictionRangeM, 20.0f, 100.0f);
            } else if (key == "NORMALSPEEDMPS") {
                cfg.planner.normalSpeedMps = ParseFloat(val, cfg.planner.normalSpeedMps, 4.0f, 28.0f);
            } else if (key == "HURRYSPEEDMPS") {
                cfg.planner.hurrySpeedMps = ParseFloat(val, cfg.planner.hurrySpeedMps, 6.0f, 72.0f);
            } else if (key == "MAXLATERALACCELMPS2") {
                cfg.planner.maxLateralAccelMps2 = ParseFloat(val, cfg.planner.maxLateralAccelMps2, 2.0f, 12.0f);
            } else if (key == "ROADSIDESEARCHMETERS") {
                cfg.planner.roadsideSearchM = ParseFloat(val, cfg.planner.roadsideSearchM, 0.0f, 10.0f);
            } else if (key == "ROADSIDECANDIDATEOFFSETMETERS") {
                cfg.planner.roadsideCandidateOffsetM =
                    ParseFloat(val, cfg.planner.roadsideCandidateOffsetM, 0.0f, 5.0f);
            } else if (key == "HARDVEHICLEMARGINMETERS") {
                cfg.planner.hardVehicleMarginM = ParseFloat(val, cfg.planner.hardVehicleMarginM, 0.1f, 3.0f);
            } else if (key == "HARDPEDMARGINMETERS") {
                cfg.planner.hardPedMarginM = ParseFloat(val, cfg.planner.hardPedMarginM, 0.1f, 3.0f);
            } else if (key == "CLEARANCERECOVERYMETERS") {
                cfg.planner.clearanceRecoveryM = ParseFloat(val, cfg.planner.clearanceRecoveryM, 0.f, 6.f);
            } else if (key == "FOLLOWCROSSTRACKGAIN") {
                cfg.planner.followCrossTrackGain = ParseFloat(val, cfg.planner.followCrossTrackGain, 0.0f, 2.0f);
            } else if (key == "FOLLOWHEADINGGAIN") {
                cfg.planner.followHeadingGain = ParseFloat(val, cfg.planner.followHeadingGain, 0.0f, 2.0f);
            } else if (key == "FOLLOWSPEEDKP") {
                cfg.planner.followSpeedKp = ParseFloat(val, cfg.planner.followSpeedKp, 0.5f, 5.0f);
            }
        } else if (section == "KEYS") {
            if (key == "ASKRIDEKEY") cfg.askRideKey = ParseKeyOrHost(val, cfg.askRideKey);
            else if (key == "HURRYKEY") cfg.hurryKey = ParseKeyOrHost(val, cfg.hurryKey);
            else if (key == "PULLOVERKEY") cfg.pullOverKey = ParseKeyOrHost(val, cfg.pullOverKey);
            else if (key == "EXITKEY") cfg.exitKey = ParseKeyOrHost(val, cfg.exitKey);
            else if (key == "DEBUGLOGGINGKEY")
                cfg.debugLoggingKey = Upper(val) == "OFF" ? 0 : ParseKeyOrHost(val, cfg.debugLoggingKey);
        }
    }

    if (cfg.hurryCruiseSpeed < cfg.normalCruiseSpeed) {
        cfg.hurryCruiseSpeed = cfg.normalCruiseSpeed;
    }
    if (cfg.waypointAutoClearGraceRadius > 0.0f && cfg.waypointAutoClearGraceRadius < cfg.arrivalRadius) {
        cfg.waypointAutoClearGraceRadius = cfg.arrivalRadius;
    }
    if (cfg.maxLookaheadMeters < cfg.minLookaheadMeters) {
        cfg.maxLookaheadMeters = cfg.minLookaheadMeters;
    }
    if (cfg.hurryMaxLatAccel < cfg.normalMaxLatAccel) {
        cfg.hurryMaxLatAccel = cfg.normalMaxLatAccel;
    }
    if (cfg.planner.hurrySpeedMps < cfg.planner.normalSpeedMps) {
        cfg.planner.hurrySpeedMps = cfg.planner.normalSpeedMps;
    }

    return cfg;
}

Config LoadConfigFromDir(const wchar_t* dirPath) {
    if (!dirPath || !*dirPath) return Config{};
    std::wstring iniPath(dirPath);
    if (iniPath.back() != L'\\' && iniPath.back() != L'/') iniPath.push_back(L'\\');
    iniPath += L"AskForRide.ini";

    FILE* fp = _wfopen(iniPath.c_str(), L"rb");
    if (!fp) return Config{};

    std::string content;
    char buf[1024];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), fp)) > 0) {
        content.append(buf, n);
    }
    std::fclose(fp);

    return ParseConfigText(content);
}

Config LoadConfigNearModule(void* hModule) {
    wchar_t modPath[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(static_cast<HMODULE>(hModule), modPath, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return Config{};

    std::wstring path(modPath, len);
    size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return Config{};

    std::wstring dir = path.substr(0, slash + 1);
    return LoadConfigFromDir(dir.c_str());
}

}  // namespace askride
