// Collects live GTA SA + SA:COOP state and pushes Rich Presence snapshots to DiscordIpcClient.
#include "features/discord/DiscordPresence.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <string>

#include "common/config/version/Version.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/session/Flow.h"
#include "features/discord/DiscordIpc.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"
#include "shared/ui/chat/Chat.h"

namespace coop {
namespace {

using discord::DiscordIpcClient;
using discord::IsValidHttpUrl;
using discord::PresenceSnapshot;
using discord::Utf8Truncate;
using discord::WorkerState;

std::string CleanGxtString(const char* raw) {
    if (!raw) return {};
    std::string out;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(raw); *p; ++p) {
        // Strip GTA GXT inline formatting tags like ~w~, ~y~, ~n~.
        if (*p == '~') {
            const unsigned char* end = p + 1;
            while (*end && *end != '~' && (end - p) < 8) ++end;
            if (*end == '~') {
                p = end;
                continue;
            }
        }
        // Reject localized builds that map Cyrillic/custom glyphs onto non-ASCII bytes.
        if (*p < 32 || *p > 126) return {};
        out += static_cast<char>(*p);
    }
    return Trim(out);
}

// Reads the player's current navigation zone from GTA SA 1.0 US NavigationZoneArray (0xBA3798).
// Verified against gta_sa.exe 1.0 US (0x572270 PointLiesWithinZone, 0x572360 FindSmallestZoneForPosition):
//   0xBA3794: int16 TotalNumberOfNavigationZones
//   0xBA3798: CZone NavigationZoneArray[380], stride 0x20:
//     +0x08: char m_szTextKey[8]
//     +0x10..+0x1A: int16 x1, y1, z1, x2, y2, z2
//     +0x1F: uint8 m_nLevel (0 = countryside/state, 1 = Los Santos, 2 = San Fierro, 3 = Las Venturas)
std::string CurrentOutdoorZoneName() {
    using namespace game;
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || me->AreaCode() != 0) return {};
    CVector pos = me->GetPosition();

    int count = std::clamp<int>(Ref<int16_t>(0xBA3794), 0, 380);
    if (count <= 0) return {};

    uintptr_t bestZone = 0;
    int32_t bestSpan = INT32_MAX;
    for (int i = 0; i < count; ++i) {
        uintptr_t z = 0xBA3798 + static_cast<uintptr_t>(i) * 0x20;
        int16_t x1 = Ref<int16_t>(z + 0x10);
        int16_t y1 = Ref<int16_t>(z + 0x12);
        int16_t z1 = Ref<int16_t>(z + 0x14);
        int16_t x2 = Ref<int16_t>(z + 0x16);
        int16_t y2 = Ref<int16_t>(z + 0x18);
        int16_t z2 = Ref<int16_t>(z + 0x1A);
        if (pos.x < x1 || pos.x > x2 || pos.y < y1 || pos.y > y2 || pos.z < z1 || pos.z > z2) continue;
        int32_t span = (static_cast<int32_t>(x2) - x1) + (static_cast<int32_t>(y2) - y1);
        if (span < bestSpan) {
            bestSpan = span;
            bestZone = z;
        }
    }
    if (!bestZone) return {};

    char key[9] = {};
    memcpy(key, reinterpret_cast<const char*>(bestZone + 0x08), 8);
    if (!key[0]) return {};

    const char* raw = CallMethod<0x6A0050, const char*>(reinterpret_cast<void*>(0xC1B340), key);  // CText::Get
    std::string zone = CleanGxtString(raw);
    if (zone.empty()) return {};

    uint8_t level = Ref<uint8_t>(bestZone + 0x1F);
    const char* city = nullptr;
    switch (level) {
        case 1: city = "Los Santos"; break;
        case 2: city = "San Fierro"; break;
        case 3: city = "Las Venturas"; break;
        default: break;
    }
    if (city && _stricmp(zone.c_str(), city) != 0 && zone.find(city) == std::string::npos) {
        zone += ", ";
        zone += city;
    }
    return zone;
}

DiscordIpcClient g_worker;
int64_t g_sessionStartEpoch = 0;
uint64_t g_lastPollMs = 0;
bool g_dirty = true;
std::string g_lastOutdoorZone;

std::string ResolveAppId() {
    std::string id = Trim(Cfg().discordAppId);
    if (!id.empty()) return id;
    return discord::kDefaultAppId;
}

std::string ResolveLargeImage() {
    std::string key = Trim(Cfg().discordLargeImage);
    if (key.empty()) return discord::kDefaultLargeImage;
    std::string lower = ToLower(key);
    if (lower == "none" || lower == "off") return {};
    return key;
}

PresenceSnapshot CaptureSnapshot() {
    auto& cfg = Cfg();
    PresenceSnapshot snap;
    snap.enabled = cfg.discordEnabled;
    if (!snap.enabled) return snap;

    snap.appId = ResolveAppId();
    if (g_sessionStartEpoch == 0) g_sessionStartEpoch = static_cast<int64_t>(std::time(nullptr));
    snap.startTimestamp = g_sessionStartEpoch;

    snap.largeImage = ResolveLargeImage();
    if (!snap.largeImage.empty()) {
        snap.largeText = std::string("GTA SA Co-op Pack v") + COOP_MODPACK_VERSION;
    }

    auto addButton = [&](const std::string& rawLabel, const std::string& rawUrl) {
        std::string label = Trim(rawLabel);
        std::string url = Trim(rawUrl);
        if (!label.empty() && IsValidHttpUrl(url)) {
            snap.buttons.push_back({Utf8Truncate(label, 32), url});
        }
    };
    addButton(cfg.discordButtonLabel, cfg.discordButtonUrl);
    addButton(cfg.discordButton2Label, cfg.discordButton2Url);

    auto& net = Net();
    const bool online = net.Online();
    const bool inGame = core::IsPlayerReady();
    const auto phase = flow::GetPhase();

    if (inGame) {
        std::string zone = CurrentOutdoorZoneName();
        if (!zone.empty()) g_lastOutdoorZone = zone;
    } else {
        g_lastOutdoorZone.clear();
    }

    if (online) {
        int playerCount = 1 + static_cast<int>(net.Peers().size());
        if (net.IsHost()) {
            snap.state = "Hosting Co-op";
            snap.partySize = playerCount;
            snap.partyMax = std::max(playerCount, cfg.maxPlayers);
            snap.partyId = "sacoop-host";
        } else {
            snap.state = playerCount == 1 ? "In Co-op Session" : Format("In Co-op (%d players)", playerCount);
        }

        if (!inGame) {
            snap.details = (phase == flow::Phase::WaitingWorld || phase == flow::Phase::LoadingWorld)
                               ? "Loading Co-op World"
                               : "In Main Menu";
        } else {
            bool onMission = core::IsOnMission() || HostMissionRecent(0);
            if (onMission) {
                snap.details = g_lastOutdoorZone.empty() ? "On a Mission" : "On a Mission - " + g_lastOutdoorZone;
            } else {
                snap.details = g_lastOutdoorZone.empty() ? "Exploring San Andreas" : g_lastOutdoorZone;
            }
        }
    } else if (phase != flow::Phase::Idle) {
        snap.details = "Connecting to Co-op";
        snap.state = "Joining Session";
    } else if (!inGame) {
        snap.details = "In Main Menu";
    } else {
        snap.state = "Single Player";
        if (core::IsOnMission()) {
            snap.details = g_lastOutdoorZone.empty() ? "On a Mission" : "On a Mission - " + g_lastOutdoorZone;
        } else {
            snap.details = g_lastOutdoorZone.empty() ? "Exploring San Andreas" : g_lastOutdoorZone;
        }
    }

    return snap;
}

class DiscordPresenceModule final : public Module {
public:
    const char* Name() const override { return "DiscordPresence"; }
    void OnSessionStart() override { g_dirty = true; }
    void OnSessionEnd() override { g_dirty = true; }
    void OnPeerJoin(uint8_t) override { g_dirty = true; }
    void OnPeerLeave(uint8_t) override { g_dirty = true; }
    void OnHostChanged(uint8_t) override { g_dirty = true; }
    void OnGameStarted() override { g_dirty = true; }
    void OnGameShutdown() override {
        g_lastOutdoorZone.clear();
        g_dirty = true;
    }
    void OnGameExit() override { discord::Shutdown(); }

    bool OnCommand(const std::string& cmd, const std::vector<std::string>& args) override {
        if (cmd != "discord") return false;
        if (!args.empty()) {
            std::string sub = ToLower(args[0]);
            if (sub == "on" || sub == "1") {
                Cfg().discordEnabled = true;
                flow::SaveConnectSettings();
                discord::NotifyConfigChanged();
                ui::TheChat().AddSystem(TR("Активность Discord включена.", "Discord Rich Presence enabled."));
                return true;
            }
            if (sub == "off" || sub == "0") {
                Cfg().discordEnabled = false;
                flow::SaveConnectSettings();
                discord::NotifyConfigChanged();
                ui::TheChat().AddSystem(TR("Активность Discord выключена.", "Discord Rich Presence disabled."));
                return true;
            }
        }
        const char* status = nullptr;
        switch (g_worker.Status()) {
            case WorkerState::Disabled: status = TR("выключена", "disabled"); break;
            case WorkerState::Unconfigured: status = TR("не задан app_id в coop.ini", "app_id not set in coop.ini"); break;
            case WorkerState::WaitingForDiscord: status = TR("ожидание Discord Desktop", "waiting for Discord Desktop"); break;
            case WorkerState::Connected: status = TR("подключена", "connected"); break;
            case WorkerState::Rejected: status = TR("app_id отклонён Discord (проверьте coop.log)", "app_id rejected by Discord (check coop.log)"); break;
        }
        ui::TheChat().AddSystem(Format(TR("Discord: %s (/discord on | off)", "Discord: %s (/discord on | off)"), status));
        return true;
    }

    static DiscordPresenceModule& Instance() {
        static DiscordPresenceModule m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&DiscordPresenceModule::Instance()); }
} g_reg;

}  // namespace

namespace discord {

void Update() {
    uint64_t now = NowMs();
    if (!g_dirty && now - g_lastPollMs < 2000) return;
    g_lastPollMs = now;
    bool force = g_dirty;
    g_dirty = false;

    PresenceSnapshot snap = CaptureSnapshot();
    // Don't spawn a background thread if disabled and never started.
    if (snap.enabled) g_worker.StartIfNeeded();
    g_worker.PushSnapshot(snap, force);
}

void NotifyConfigChanged() {
    g_dirty = true;
    Update();
}

void Shutdown() {
    g_worker.Stop();
}

}  // namespace discord
}  // namespace coop
