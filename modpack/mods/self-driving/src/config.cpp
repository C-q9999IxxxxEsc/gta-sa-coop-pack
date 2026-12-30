#include "config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <vector>

#include "ini_text.h"

namespace selfdrive {

namespace {

struct RetiredDefault {
    int version;  // first ConfigVersion that ships `current`
    const char* key;
    const char* shipped;
    const char* current;
};
constexpr RetiredDefault kRetiredDefaults[] = {
    {1, "LANECENTERINGWEIGHT", "0.04", "0.25"},
    {2, "PREVIOUSTAILPENALTY", "0.15", "0.03"},
    {2, "LANECENTERINGWEIGHT", "1.10", "0.25"},
    {2, "DYNAMICRISKWEIGHT", "2.50", "4.50"},
    {2, "COMFORTWEIGHT", "0.04", "0.025"},
    {2, "SPEEDWEIGHT", "2.50", "4.00"},
    {2, "PROGRESSWEIGHT", "6.50", "12.00"},
    {2, "HORIZONSECONDS", "2.5", "1.85"},
    {3, "NORMALSPEEDMPS", "18.0", "25.0"},
};

bool SameValue(const std::string& a, const std::string& b) {
    char *endA{}, *endB{};
    const double x = std::strtod(a.c_str(), &endA), y = std::strtod(b.c_str(), &endB);
    if (!a.empty() && !b.empty() && !*endA && !*endB) return x == y;
    return ini::Upper(a) == ini::Upper(b);
}

// Lines keep their line endings, so joining them restores the text.
std::vector<std::string> SplitLines(const std::string& text) {
    std::vector<std::string> lines;
    for (size_t start = 0; start < text.size();) {
        const size_t end = std::min(text.find('\n', start), text.size() - 1) + 1;
        lines.push_back(text.substr(start, end - start));
        start = end;
    }
    return lines;
}

std::string JoinLines(const std::vector<std::string>& lines) {
    std::string text;
    for (const auto& line : lines) text += line;
    return text;
}

const std::string* FindSetting(const std::vector<std::string>& lines, const std::string& key) {
    for (const auto& line : lines)
        if (ini::ParseLine(line).key == key) return &line;
    return nullptr;
}

void SetValue(std::string& line, const std::string& value) {
    // Replace just the value. Preserve spaces and inline notes during upgrades.
    size_t begin = line.find('=') + 1;
    size_t end = std::min(line.find_first_of(";#\r\n", begin), line.size());
    while (begin < end && (line[begin] == ' ' || line[begin] == '\t')) ++begin;
    while (end > begin && (line[end-1] == ' ' || line[end-1] == '\t')) --end;
    line.replace(begin, end - begin, value);
}

bool WriteFileText(const std::wstring& path, const std::string& text) {
    const std::wstring temp = path + L".tmp";
    FILE* file = _wfopen(temp.c_str(), L"wb");
    if (!file) return false;
    const bool wrote = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    if (std::fclose(file) != 0 || !wrote || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

}  // namespace

Config ParseConfigText(const std::string& text) {
    Config cfg;
    ini::ForEachSetting(text, [&](const std::string& section, const std::string& key, const std::string& val) {
        if (section.empty() || section == "GENERAL") {
            if (key == "ENABLED") cfg.enabled = ini::ParseBool(val, cfg.enabled);
            else if (key == "DRAWGPS") cfg.drawGps = ini::ParseBool(val, cfg.drawGps);
            else if (key == "AUTOCLEARWAYPOINT") cfg.autoClearWaypoint = ini::ParseBool(val, cfg.autoClearWaypoint);
            else if (key == "OVERLAY") cfg.overlay = ini::ParseInt(val, cfg.overlay, 0, 3);
            else if (key == "ARRIVALRADIUS") cfg.arrivalRadius = ini::ParseFloat(val, cfg.arrivalRadius, 5.0f, 60.0f);
            else if (key == "WAYPOINTAUTOCLEARGRACERADIUS") {
                cfg.waypointAutoClearGraceRadius = ini::ParseFloat(val, cfg.waypointAutoClearGraceRadius, 0.0f, 120.0f);
            }
        } else if (section == "PLANNER") {
            if (key == "HARDPREDICTEDCOLLISIONS") cfg.planner.hardPredictedCollisions = ini::ParseBool(val, cfg.planner.hardPredictedCollisions);
            else if (key == "HARDSTATICOBSTACLES") cfg.planner.hardStaticObstacles = ini::ParseBool(val, cfg.planner.hardStaticObstacles);
            else if (key == "HARDTRACKINGCUTOFF") cfg.planner.hardTrackingCutoff = ini::ParseBool(val, cfg.planner.hardTrackingCutoff);
            else if (key == "PREVIOUSTAILPENALTY") {
                cfg.planner.previousTailPenalty = ini::ParseFloat(val, cfg.planner.previousTailPenalty, 0.f, 5.f);
            } else if (key == "LANECENTERINGWEIGHT") {
                cfg.planner.laneCenteringWeight = ini::ParseFloat(val, cfg.planner.laneCenteringWeight, 0.f, 5.f);
            } else if (key == "OPPOSINGLANEWEIGHT") {
                cfg.planner.opposingLaneWeight = ini::ParseFloat(val, cfg.planner.opposingLaneWeight, 0.f, 10.f);
            } else if (key == "DYNAMICRISKBUFFERMETERS") {
                cfg.planner.dynamicRiskBufferM = ini::ParseFloat(val, cfg.planner.dynamicRiskBufferM, 0.f, 5.f);
            } else if (key == "DYNAMICRISKWEIGHT") {
                cfg.planner.dynamicRiskWeight = ini::ParseFloat(val, cfg.planner.dynamicRiskWeight, 0.f, 30.f);
            } else if (key == "COMFORTWEIGHT") {
                cfg.planner.comfortWeight = ini::ParseFloat(val, cfg.planner.comfortWeight, 0.f, 5.f);
            } else if (key == "SPEEDWEIGHT") {
                cfg.planner.speedWeight = ini::ParseFloat(val, cfg.planner.speedWeight, 0.f, 10.f);
            } else if (key == "PROGRESSWEIGHT") {
                cfg.planner.progressWeight = ini::ParseFloat(val, cfg.planner.progressWeight, 0.f, 30.f);
            } else if (key == "STATICBUFFERWEIGHT") {
                cfg.planner.staticBufferWeight = ini::ParseFloat(val, cfg.planner.staticBufferWeight, 0.f, 30.f);
            } else if (key == "REPLANINTERVALMS") {
                cfg.planner.replanIntervalMs = static_cast<uint32_t>(
                    ini::ParseInt(val, static_cast<int>(cfg.planner.replanIntervalMs), 50, 1000));
            } else if (key == "HORIZONSECONDS") {
                cfg.planner.horizonSec = ini::ParseFloat(val, cfg.planner.horizonSec, 1.5f, 5.0f);
            } else if (key == "PREDICTIONRANGEMETERS") {
                cfg.planner.predictionRangeM = ini::ParseFloat(val, cfg.planner.predictionRangeM, 20.0f, 100.0f);
            } else if (key == "NORMALSPEEDMPS") {
                cfg.planner.normalSpeedMps = ini::ParseFloat(val, cfg.planner.normalSpeedMps, 4.0f, 28.0f);
            } else if (key == "HURRYSPEEDMPS") {
                cfg.planner.hurrySpeedMps = ini::ParseFloat(val, cfg.planner.hurrySpeedMps, 6.0f, 72.0f);
            } else if (key == "CORNERINGGRIP") {
                cfg.planner.corneringGrip = ini::ParseFloat(val, cfg.planner.corneringGrip, 0.1f, 1.0f);
            } else if (key == "MAXACCELERATIONMPS2") {
                cfg.planner.maxAccelerationMps2 = ini::ParseFloat(val, cfg.planner.maxAccelerationMps2, 1.0f, 15.0f);
            } else if (key == "ROADSIDESEARCHMETERS") {
                cfg.planner.roadsideSearchM = ini::ParseFloat(val, cfg.planner.roadsideSearchM, 0.0f, 10.0f);
            } else if (key == "ROADSIDECANDIDATEOFFSETMETERS") {
                cfg.planner.roadsideCandidateOffsetM =
                    ini::ParseFloat(val, cfg.planner.roadsideCandidateOffsetM, 0.0f, 5.0f);
            } else if (key == "HARDVEHICLEMARGINMETERS") {
                cfg.planner.hardVehicleMarginM = ini::ParseFloat(val, cfg.planner.hardVehicleMarginM, 0.1f, 3.0f);
            } else if (key == "HARDPEDMARGINMETERS") {
                cfg.planner.hardPedMarginM = ini::ParseFloat(val, cfg.planner.hardPedMarginM, 0.1f, 3.0f);
            } else if (key == "FOLLOWCROSSTRACKGAIN") {
                cfg.planner.followCrossTrackGain = ini::ParseFloat(val, cfg.planner.followCrossTrackGain, 0.0f, 2.0f);
            } else if (key == "FOLLOWHEADINGGAIN") {
                cfg.planner.followHeadingGain = ini::ParseFloat(val, cfg.planner.followHeadingGain, 0.0f, 2.0f);
            } else if (key == "FOLLOWSPEEDKP") {
                cfg.planner.followSpeedKp = ini::ParseFloat(val, cfg.planner.followSpeedKp, 0.5f, 5.0f);
            }
        } else if (section == "KEYS") {
            if (key == "AUTODRIVEKEY") cfg.autoDriveKey = ini::ParseKey(val, cfg.autoDriveKey, "OFF");
            else if (key == "HURRYKEY") cfg.hurryKey = ini::ParseKey(val, cfg.hurryKey, "OFF");
            else if (key == "OVERLAYKEY") cfg.overlayKey = ini::ParseKey(val, cfg.overlayKey, "OFF");
        }
    });

    if (cfg.waypointAutoClearGraceRadius > 0.0f)
        cfg.waypointAutoClearGraceRadius = std::max(cfg.waypointAutoClearGraceRadius, cfg.arrivalRadius);
    cfg.planner.hurrySpeedMps = std::max(cfg.planner.hurrySpeedMps, cfg.planner.normalSpeedMps);
    return cfg;
}

std::string UpgradeConfigText(const std::string& text) {
    if (text.empty()) return text;
    auto lines = SplitLines(text);
    const std::string* stamp = FindSetting(lines, "CONFIGVERSION");
    const int version = stamp ? ini::ParseInt(ini::ParseLine(*stamp).value, 0, 0, 1000000) : 0;
    if (version >= kConfigVersion) return text;

    for (auto& line : lines) {
        const auto setting = ini::ParseLine(line);
        if (setting.key == "CONFIGVERSION") SetValue(line, std::to_string(kConfigVersion));
        for (const auto& old : kRetiredDefaults)
            if (version < old.version && setting.key == old.key && SameValue(setting.value, old.shipped))
                SetValue(line, old.current);
    }
    if (!stamp) lines.insert(lines.begin(), "ConfigVersion=" + std::to_string(kConfigVersion) + "\r\n");
    return JoinLines(lines);
}

bool MoveLegacySettings(std::string& rideText, std::string& driveText) {
    auto drive = SplitLines(driveText);
    std::vector<std::string> kept, comments;
    std::string section, hurryKey;
    bool moved = false;

    const auto adopt = [&](const std::string& key, const std::string& value) {
        for (const auto& old : kRetiredDefaults)
            if (key == old.key && SameValue(value, old.shipped)) return;
        for (auto& line : drive) {
            const auto current = ini::ParseLine(line);
            if (current.key == key && !SameValue(current.value, value)) SetValue(line, value);
        }
    };

    for (const auto& raw : SplitLines(rideText)) {
        const auto line = ini::ParseLine(raw);
        if (!line.section.empty()) section = line.section;
        if (line.section.empty() && line.key.empty()) {
            comments.push_back(raw);  // goes with the line below it
            continue;
        }
        bool drop = section == "PLANNER" || section == "DRIVERAI";
        if (line.key == "HURRYKEY") hurryKey = line.value;  // both mods have one
        else if (!line.key.empty() && line.key != "ENABLED" && FindSetting(drive, line.key)) {
            adopt(line.key, line.value);
            drop = true;
        }
        if (drop) {
            moved = true;
        } else {
            kept.insert(kept.end(), comments.begin(), comments.end());
            kept.push_back(raw);
        }
        comments.clear();
    }
    if (!moved) return false;
    if (!hurryKey.empty() && ini::ParseKey(hurryKey, 0, "HOST")) adopt("HURRYKEY", hurryKey);
    kept.insert(kept.end(), comments.begin(), comments.end());
    rideText = JoinLines(kept);
    driveText = JoinLines(drive);
    return true;
}

Config LoadConfigFromDir(const wchar_t* dirPath) {
    if (!dirPath || !*dirPath) return Config{};
    std::wstring dir(dirPath);
    if (dir.back() != L'\\' && dir.back() != L'/') dir.push_back(L'\\');

    const std::string shipped = ini::ReadFile(dir + L"SelfDriving.ini");
    if (shipped.empty()) return Config{};
    std::string text = UpgradeConfigText(shipped);
    // Do not touch another mod's INI in a standalone installation.
    std::string ride;
    if (GetModuleHandleW(L"coop.asi") || GetModuleHandleW(L"coop.dll"))
        ride = ini::ReadFile(dir + L"AskForRide.ini");
    const bool moved = !ride.empty() && MoveLegacySettings(ride, text);
    // Keep the old file until the new one is safely on disk.
    const bool saved = text == shipped || WriteFileText(dir + L"SelfDriving.ini", text);
    if (moved && saved) WriteFileText(dir + L"AskForRide.ini", ride);
    return ParseConfigText(text);
}

Config LoadConfigNearModule(void* hModule) {
    wchar_t path[MAX_PATH] = {};
    const DWORD len = GetModuleFileNameW(static_cast<HMODULE>(hModule), path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return Config{};
    const std::wstring file(path, len);
    const size_t slash = file.find_last_of(L"\\/");
    return slash == std::wstring::npos ? Config{} : LoadConfigFromDir(file.substr(0, slash + 1).c_str());
}

}  // namespace selfdrive
