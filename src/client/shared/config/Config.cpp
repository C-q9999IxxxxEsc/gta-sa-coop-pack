#include "shared/config/Config.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>

#include "common/api/protocol/Protocol.h"
#include "common/config/version/Version.h"
#include "common/lib/ini/Ini.h"
#include "common/lib/util/Util.h"

namespace coop {

ClientConfig& Cfg() {
    static ClientConfig cfg;
    return cfg;
}

bool ClientConfig::Load(const std::wstring& coopDirectory) {
    coopDir = coopDirectory;
    gameDir = ModuleDir(nullptr);
    iniPath = coopDir + L"coop.ini";
    // SACOOP_CONFIG=<file> (environment) selects another config: several game copies on one PC,
    // test setups. The command line is avoided because modloader chokes on unknown arguments.
    wchar_t env[MAX_PATH];
    DWORD envLen = GetEnvironmentVariableW(L"SACOOP_CONFIG", env, MAX_PATH);
    bool absolute = envLen > 1 && (env[1] == L':' || (env[0] == L'\\' && env[1] == L'\\'));  // tests keep theirs aside
    if (envLen > 0 && envLen < MAX_PATH) iniPath = absolute ? std::wstring(env) : coopDir + env;
    int argc = 0;
    if (wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i + 1 < argc; ++i)
            if (_wcsicmp(argv[i], L"-coopcfg") == 0) iniPath = coopDir + argv[i + 1];
        LocalFree(argv);
    }
    Ini ini;
    if (!ini.Load(iniPath)) return false;

    nickname = SanitizeNickname(ini.Get("player", "name", nickname));
    if (nickname.size() < 2) nickname = "Player";
    std::string lang = ini.Get("player", "language", "");
    if (!lang.empty()) i18n::Use(i18n::FromCode(lang));
    else if (ini.Get("player", "name", "").empty()) i18n::Use(i18n::OfSystem(GetUserDefaultUILanguage()));
    else i18n::Use(i18n::Lang::Ru);  // configs made before the switch were Russian
    skin = ini.Get("player", "skin", skin);

    autoConnect = ini.GetBool("connect", "auto_connect", autoConnect);
    host = ini.Get("connect", "host", host);
    port = ini.GetInt("connect", "port", kDefaultPort);
    password = ini.Get("connect", "password", "");
    wantsHost = ToLower(ini.Get("connect", "mode", "join")) == "host";
    loadSlot = ini.GetInt("connect", "load_slot", 0);
    friendlyFire = ini.GetBool("connect", "friendly_fire", friendlyFire);
    partnerTeleport = ini.GetBool("connect", "partner_teleport", partnerTeleport);
    sharedLife = ini.GetBool("connect", "shared_life", sharedLife);
    partnerCheats = ini.GetBool("connect", "partner_cheats", partnerCheats);
    maxPlayers = std::clamp(ini.GetInt("connect", "max_players", maxPlayers), 2, proto::kMaxPlayers);
    lastHost = ini.Get("connect", "last_host", "");
    lastJoin = ini.Get("connect", "last_join", "");
    lastPassword = ini.Get("connect", "last_password", "");
    lastPort = ini.GetInt("connect", "last_port", kDefaultPort);
    listedCode = ini.Get("connect", "listed", "");
    lobbyPublic = ini.GetBool("lobby", "public", lobbyPublic);
    lobbyLanguage = ini.Get("lobby", "language", "");

    windowed = ini.GetBool("game", "windowed", windowed);
    windowedStrict = ini.GetBool("game", "windowed_strict", windowedStrict);
    windowX = ini.GetInt("game", "window_x", windowX);
    windowY = ini.GetInt("game", "window_y", windowY);
    width = ini.GetInt("game", "width", 0);
    height = ini.GetInt("game", "height", 0);
    borderless = ini.GetBool("game", "borderless", borderless);
    windowTitle = ini.Get("game", "window_title", "");
    multiInstance = ini.GetBool("game", "multi_instance", multiInstance);
    runInBackground = ini.GetBool("game", "run_in_background", runInBackground);
    streamCache = ini.GetBool("game", "stream_cache", streamCache);
    noPauseMenu = ini.GetBool("game", "no_pause_menu", noPauseMenu);
    userDir = ini.Get("game", "user_dir", "");
    skipIntro = ini.GetBool("game", "skip_intro", skipIntro);
    partnerBlip = ini.GetBool("game", "partner_blip", partnerBlip);
    markColour = ini.Get("game", "mark_colour", "");
    partnerArrow = ini.GetBool("game", "partner_arrow", partnerArrow);
    nameTags = ini.Get("game", "name_tags", "") == "2" ? TAGS_HEALTH : ini.GetBool("game", "name_tags", true) ? TAGS_ALL : TAGS_NONE;
    gps = ini.GetBool("game", "gps", gps);

    voiceEnabled = ini.GetBool("voice", "enabled", voiceEnabled);
    voiceKey = ini.GetInt("voice", "push_to_talk_key", voiceKey);
    voiceAlwaysOn = ini.GetBool("voice", "always_on", voiceAlwaysOn);
    voiceToggle = ini.GetBool("voice", "toggle", voiceToggle);
    voiceVolume = ini.GetFloat("voice", "volume", voiceVolume);
    micGain = ini.GetFloat("voice", "mic_gain", micGain);
    // a number since #155 (2: past 60 m or in another interior nobody is heard); a word as GetBool reads it is 1 or 0
    if (!ini.Get("voice", "proximity", "").empty())
        voiceProximity = ini.GetBool("voice", "proximity", false) ? 1 : std::clamp(ini.GetInt("voice", "proximity", 0), 0, 2);
    micDevice = ini.GetInt("voice", "mic_device", micDevice);
    steamWay = ini.GetBool("steam", "enabled", steamWay);
    steamOverlay = ini.GetBool("steam", "overlay", steamOverlay);
    speakerDevice = ini.GetInt("voice", "speaker_device", speakerDevice);

    radioStream = ini.GetBool("radio", "stream", radioStream);
    radioProximity = ini.GetBool("radio", "proximity", radioProximity);
    radioStreamVolume = std::clamp(ini.GetFloat("radio", "volume", radioStreamVolume), 0.0f, 2.0f);
    radioProximityRange = std::clamp(ini.GetFloat("radio", "proximity_range", radioProximityRange), 5.0f, 80.0f);
    radioNpc = ini.GetBool("radio", "npc_radio", radioNpc);
    radioNpcChance = std::clamp(ini.GetFloat("radio", "npc_chance", radioNpcChance), 0.0f, 1.0f);
    radioParkedSeconds = std::clamp(ini.GetInt("radio", "parked_seconds", radioParkedSeconds), 0, 300);
    radioPopup = ini.GetBool("radio", "popup", radioPopup);
    trafficDensity = std::clamp(ini.GetFloat("traffic", "density", trafficDensity), 0.25f, 4.0f);
    rareCars = std::clamp(ini.GetFloat("traffic", "rare_cars", rareCars), 1.0f, 5.0f);

    chatKey = ini.GetInt("keys", "chat", chatKey);
    passengerKey = ini.GetInt("keys", "enter_as_passenger", passengerKey);
    playerListKey = ini.GetInt("keys", "player_list", playerListKey);
    skinsKey = ini.GetInt("keys", "skins", skinsKey);

    discordEnabled = ini.GetBool("discord", "enabled", discordEnabled);
    discordAppId = ini.Get("discord", "app_id", discordAppId);
    discordLargeImage = ini.Get("discord", "large_image", discordLargeImage);
    discordButtonLabel = ini.Get("discord", "button_label", discordButtonLabel);
    discordButtonUrl = ini.Get("discord", "button_url", discordButtonUrl);
    discordButton2Label = ini.Get("discord", "button2_label", discordButton2Label);
    discordButton2Url = ini.Get("discord", "button2_url", discordButton2Url);

    debugOverlay = ini.GetBool("debug", "overlay", debugOverlay);
    cleanScreen = ini.GetBool("debug", "clean_screen", cleanScreen);
    verboseLog = ini.GetBool("debug", "verbose_log", verboseLog);
    forceRelay = ini.GetBool("debug", "force_relay", forceRelay);
    firewallPrompt = ini.GetBool("debug", "firewall_prompt", firewallPrompt);
    serverData = ini.Get("debug", "server_data", serverData);
    while (!serverData.empty() && (serverData.back() == '\\' || serverData.back() == '/')) serverData.pop_back();
    if (serverData.empty()) serverData = "server-data";  // a trailing backslash would escape the quote around it
    return true;
}

}  // namespace coop
