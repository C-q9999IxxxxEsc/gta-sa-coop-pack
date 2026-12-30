#include "config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "../self-driving/src/ini_text.h"

namespace askride {

Config ParseConfigText(const std::string& text) {
    Config cfg;
    ini::ForEachSetting(text, [&](const std::string& section, const std::string& key, const std::string& val) {
        if (section.empty() || section == "GENERAL") {
            if (key == "ENABLED") cfg.enabled = ini::ParseBool(val, cfg.enabled);
            else if (key == "BOARDINGTIMEOUTSECONDS") {
                cfg.boardingTimeoutSeconds = ini::ParseFloat(val, cfg.boardingTimeoutSeconds, 4.0f, 60.0f);
            } else if (key == "ALLOWCOPS") cfg.allowCops = ini::ParseBool(val, cfg.allowCops);
            else if (key == "ALLOWRIVALGANGS") cfg.allowRivalGangs = ini::ParseBool(val, cfg.allowRivalGangs);
        } else if (section == "KEYS") {
            if (key == "ASKRIDEKEY") cfg.askRideKey = ini::ParseKey(val, cfg.askRideKey, "HOST");
            else if (key == "HURRYKEY") cfg.hurryKey = ini::ParseKey(val, cfg.hurryKey, "HOST");
            else if (key == "PULLOVERKEY") cfg.pullOverKey = ini::ParseKey(val, cfg.pullOverKey, "HOST");
            else if (key == "EXITKEY") cfg.exitKey = ini::ParseKey(val, cfg.exitKey, "HOST");
        }
    });
    return cfg;
}

Config LoadConfigFromDir(const wchar_t* dirPath) {
    if (!dirPath || !*dirPath) return Config{};
    std::wstring path(dirPath);
    if (path.back() != L'\\' && path.back() != L'/') path.push_back(L'\\');
    return ParseConfigText(ini::ReadFile(path + L"AskForRide.ini"));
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
