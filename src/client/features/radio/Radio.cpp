// The radio of a car two players ride in (the user's request of 03.11, built on PR #49). Each game plays its own radio
// (CAERadioTrackManager, one per game), and the remote driver's car is not its player's for this game's vehicle sound
// (see HookVehicleAudioService in Players.cpp), so a passenger heard the car's own station picked at random here, at a
// random point of a random track, and could retune it. The driver's game sends its radio while players ride with it:
// the station, the tracks queued on it and where the playing one is. The passenger's game tunes in to the same station,
// puts the same tracks in the queue and starts the playing one at the driver's point. Only the driver retunes (the
// user's choice): a passenger's radio buttons do nothing while the driver is a remote player. User Track Player audio
// (and exterior proximity radio for any station) streams live compressed PCM from the driver's CAEStreamingChannel
// (RadioStream.cpp), falling back to each player's own User Tracks when streaming is disabled or unsupported.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "features/radio/LocalRadioDecoder.h"
#include "features/radio/Radio.h"
#include "features/radio/RadioCatalog.h"
#include "features/radio/RadioHud.h"
#include "features/radio/RadioStream.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"
#include "shared/ui/chat/Chat.h"
#include "shared/ui/input/Input.h"

namespace coop {

namespace {
using namespace game;

constexpr uintptr_t kRadio = 0x8CB6F8;        // AERadioTrackManager (CAERadioTrackManager, 0x370)
constexpr uintptr_t kAudioEngine = 0xB6BC90;  // AudioEngine
// the settings of the car this game's player rides in (tVehicleAudioSettings*): set by
// CAEVehicleAudioEntity::TurnOnRadioForVehicle (0x4F5B20) for the driver and the passengers alike, cleared as they get out
constexpr uintptr_t kRadioCarSettings = 0xB6B99C;
constexpr uintptr_t kUserTracksCount = 0xB6B970 + 0x06;  // AEUserRadioTrackManager.m_nUserTracksCount

// CAERadioTrackManager
constexpr int kMode = 0x68;             // m_nMode (eRadioTrackMode)
constexpr int kStationsListed = 0x6C;   // m_nStationsListed: retune presses not acted on yet
constexpr int kStationsListDown = 0x70;
constexpr int kMenuRequest = 0x78;      // m_iRadioStationMenuRequest: the menu's audio page
constexpr int kScriptRequest = 0x7C;    // m_iRadioStationScriptRequest: RetuneRadio
constexpr int kRequested = 0x88;        // m_RequestedSettings (tRadioSettings, 0x3C): what Service plays next
constexpr int kActive = 0xC4;           // m_ActiveSettings: what plays now
// tRadioSettings
constexpr int kQueue = 0x00;            // TrackQueue[5]: the playing track first
constexpr int kPlayingTrack = 0x14;     // CurrTrackID: AEAudioHardware.GetPlayingTrackID, every Service
constexpr int kPlayTime = 0x1C;         // PlayTime: requested: where the first track starts; active: where it is
constexpr int kTrackLength = 0x20;      // TrackLengthMs
constexpr int kFlags = 0x24;            // TrackFlags (for AEAudioHardware.PlayTrack)
constexpr int kStation = 0x25;          // StationID
constexpr int kBass = 0x26;             // BassSetting
constexpr int kBassGain = 0x28;         // BassGain
constexpr int kTypes = 0x2C;            // TrackTypes[5]
constexpr int kIndices = 0x33;          // TrackIndices[5]
constexpr int kQueueLength = 5;

enum : int8_t { RADIO_USER_TRACKS = 12, RADIO_OFF = 13 };
enum : int32_t { MODE_PLAYING = 2 };
enum : uint8_t { RADIO_TYPE_CIVILIAN = 0 };
enum : int { AE_FRONTEND_RADIO_RETUNE_STOP = 0x23, AE_FRONTEND_RADIO_CLICK_ON = 0x25, AE_FRONTEND_RADIO_CLICK_OFF = 0x26 };

constexpr uint64_t kResendMs = 3000;    // the driver's correction for the passengers
constexpr uint64_t kStaleMs = 10000;    // the driver's radio is not known any more
constexpr int32_t kToleranceMs = 1000;  // a passenger this far from the driver's point starts the track again
constexpr uint64_t kSettleMs = 5000;    // a retune of ours gets this long to start playing

uint8_t* Radio() { return (uint8_t*)kRadio; }
template <typename T> T& Requested(int off) { return Field<T>(Radio(), kRequested + off); }
template <typename T> T& Active(int off) { return Field<T>(Radio(), kActive + off); }

// a civilian radio plays in the car this game's player rides in (an emergency one plays the police scanner)
bool CarRadio() {
    auto* settings = Ref<uint8_t*>(kRadioCarSettings);
    return settings && settings[0x1B] == RADIO_TYPE_CIVILIAN;  // tVehicleAudioSettings::RadioType
}

void FrontendSound(int event) {
    CallMethod<0x506EA0>((void*)kAudioEngine, event, 0.0f, 1.0f);  // CAudioEngine::ReportFrontendAudioEvent
}

bool PlayerDown() {
    auto state = PlayerInfos()[0].playerState;
    return state == 1 || state == 2;  // wasted or busted
}

void CancelStationScroll() {
    Field<int32_t>(Radio(), kStationsListed) = Field<int32_t>(Radio(), kStationsListDown) = 0;
    Field<uint8_t>(Radio(), 0x06) = 0;  // m_bRetuneJustStarted
    // The static loop is a frontend sound, independent of the cabin stream and its volume.
    FrontendSound(AE_FRONTEND_RADIO_RETUNE_STOP);
}

// what a driver's radio plays
struct RadioState {
    uint16_t veh = 0;
    int8_t station = RADIO_OFF;
    int n = 0;  // tracks known (none for the radio off or the User Track Player)
    int32_t tracks[kQueueLength] = {};
    int8_t types[kQueueLength] = {}, indices[kQueueLength] = {};
    uint8_t flags = 0;
    int32_t pos = -1, length = 0;  // ms into the first track, its length
    uint64_t recvMs = 0;
    bool fresh = false;  // not compared with this game's radio yet
};

// ---------------------------------------------------------------- the driver

// this game's radio as the driver's message has it; false while it retunes
bool ReadLocal(RadioState& s) {
    s.station = Requested<int8_t>(kStation);  // the station it goes to, set at once by StartRadio
    s.n = 0;
    s.pos = -1;
    if (s.station == RADIO_OFF || s.station == RADIO_USER_TRACKS) return true;
    if (Field<int32_t>(Radio(), kMode) != MODE_PLAYING || Active<int8_t>(kStation) != s.station) return false;
    // PlayTime is the stream's position (CAERadioTrackManager::Service's argument, AEAudioHardware.GetTrackPlayTime) in
    // the playing track, or a negative state while it loads; the queue moves on a little after the stream does
    // (CheckForTrackConcatenation)
    s.pos = Active<int32_t>(kPlayTime);
    if (s.pos < 0 || Active<int32_t>(kPlayingTrack) != Active<int32_t>(kQueue)) return false;
    for (; s.n < kQueueLength && Active<int32_t>(kQueue + s.n * 4) >= 0; ++s.n) {
        s.tracks[s.n] = Active<int32_t>(kQueue + s.n * 4);
        s.types[s.n] = Active<int8_t>(kTypes + s.n);
        s.indices[s.n] = Active<int8_t>(kIndices + s.n);
    }
    s.flags = Active<uint8_t>(kFlags);
    s.length = Active<int32_t>(kTrackLength);
    return s.n > 0;
}

RadioState g_sent;
std::vector<uint8_t> g_sentTo;  // the players who rode with us when we last sent
uint64_t g_sentMs = 0;

// ---- Local car entry/exit tracking (parked car lingering radio, NPC car radio takeover, User Track titles)

CVehicle* g_drivenVeh = nullptr;
int g_drivenHandle = -1;
uint16_t g_drivenNetId = 0;
int8_t g_drivenStation = RADIO_OFF;
int32_t g_drivenTrack = -1;
int32_t g_drivenPlayTime = 0;
uint64_t g_drivenRadioOffMs = 0;  // when GTA stopped car radio at start of exit animation
bool g_drivenParkedStarted = false;  // parked emitter already handed off at start of exit animation
int32_t g_cachedUserTrackId = -1;
std::string g_cachedUserTrackPath;
std::string g_cachedUserTrackTitle;
uint16_t g_sentUserTitleVeh = 0;
std::string g_sentUserTitle;

struct PendingAdopt {
    CVehicle* veh = nullptr;
    int8_t station = RADIO_OFF;
    int32_t trackId = -1;
    int32_t offsetMs = 0;
    int32_t durationMs = 0;
    uint64_t enteredMs = 0;
    bool applied = false;
};
PendingAdopt g_adopt;
bool g_pendingLocal = false;  // true when g_pendingSync is adopting a local NPC/parked car (no RTT offset)

// Smooth car-entry crossfade into GTA's native cabin radio (prevents an abrupt volume jump on entry).
int g_lastCarHandle = -1;
CVehicle* g_handoffVeh = nullptr;
uint16_t g_handoffNetId = 0;
bool g_entryFadeArmed = false;
bool g_entryFadeActive = false;
uint64_t g_entryFadeStartMs = 0;
float g_entryFadeStartDb = -10.0f;
uint64_t g_entryFadeDurMs = 600;

void ArmEntryFade(float startDb, uint64_t durMs) {
    g_entryFadeArmed = true;
    g_entryFadeActive = false;
    g_entryFadeStartMs = 0;
    g_entryFadeStartDb = startDb;
    g_entryFadeDurMs = durMs;
}

void CancelEntryFade() {
    g_entryFadeArmed = false;
    g_entryFadeActive = false;
}

// ---- Radio popup HUD & car stereo volume state

int8_t g_hudStation = -1;
int32_t g_hudTrack = -1;
std::string g_hudSubtitle;
bool g_hudInCar = false;
bool g_hudScrolling = false;

uint16_t g_sentVolVeh = 0;
int g_sentVolPct = -1;
int8_t g_pendingWheelStation = -1;  // queued by TAB Radio Wheel in OnRender, applied safely on game thread
int g_pendingVolDelta = 0;

int ActiveCarVolumePct() {
    return radio_stream::CarVolumePct(g_lastCarHandle);
}

int8_t WrapStation(int raw) {
    while (raw <= 0) raw += 13;
    while (raw > 13) raw -= 13;
    return (int8_t)raw;
}

std::wstring UserTrackPathToWide(const std::string& path) {
    if (path.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), (int)path.size(), nullptr, 0);
    if (n > 0) {
        std::wstring out(n, L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), (int)path.size(), out.data(), n);
        return out;
    }
    n = MultiByteToWideChar(CP_ACP, 0, path.data(), (int)path.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_ACP, 0, path.data(), (int)path.size(), out.data(), n);
    return out;
}

void RefreshUserTrackCache(int32_t trackId) {
    if (trackId < 0) {
        g_cachedUserTrackId = -1;
        g_cachedUserTrackPath.clear();
        g_cachedUserTrackTitle.clear();
        return;
    }
    if (trackId == g_cachedUserTrackId) return;
    g_cachedUserTrackId = trackId;
    g_cachedUserTrackPath = radio_decoder::ReadUserTrackPath(trackId, core::UserFilesDir());
    g_cachedUserTrackTitle =
        g_cachedUserTrackPath.empty() ? std::string() : radio_catalog::CleanTrackFilename(g_cachedUserTrackPath);
}

void Tune(int8_t station, const RadioState* s, bool localAdopt = false);
RemotePlayer* RemoteDriver();

void ApplyAdoption(const PendingAdopt& ad) {
    if (ad.station == RADIO_USER_TRACKS) {
        if (Ref<uint16_t>(kUserTracksCount) > 0 && ad.trackId >= 0) {
            RadioState adopted{};
            adopted.station = RADIO_USER_TRACKS;
            adopted.n = 1;
            adopted.tracks[0] = ad.trackId;
            adopted.types[0] = 7;  // TYPE_USER_TRACK
            adopted.indices[0] = (int8_t)ad.trackId;
            adopted.pos = std::max(ad.offsetMs + (int32_t)(NowMs() - ad.enteredMs), 0);
            adopted.length = 600000;
            adopted.recvMs = NowMs();
            Tune(RADIO_USER_TRACKS, &adopted, true);
        } else {
            Tune(RADIO_USER_TRACKS, nullptr, true);
        }
        return;
    }
    if (ad.trackId >= 0) {
        int8_t songIdx = -1;
        size_t songCount = 0;
        if (const auto* songs = radio_catalog::StationSongs(ad.station, songCount)) {
            for (size_t i = 0; i < songCount; ++i) {
                if (songs[i].trackId == ad.trackId) {
                    songIdx = (int8_t)i;
                    break;
                }
            }
        }
        RadioState adopted{};
        adopted.station = ad.station;
        adopted.n = 1;
        adopted.tracks[0] = ad.trackId;
        adopted.types[0] = 4;  // TYPE_SONG
        adopted.indices[0] = songIdx;
        adopted.pos = std::max(ad.offsetMs + (int32_t)(NowMs() - ad.enteredMs), 0);
        adopted.length = ad.durationMs > 5000 ? ad.durationMs : 300000;
        adopted.recvMs = NowMs();
        Tune(ad.station, &adopted, true);
    } else {
        Tune(ad.station, nullptr, true);
    }
}

void TrackLocalCar() {
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* v = me ? me->VehicleIfIn() : nullptr;
    bool driving = v && v->Driver() == me;

    // Track entry into ANY vehicle (driver OR passenger) to adopt NPC/parked radio and arm smooth cabin handoff.
    NetVehicle* curNv = v ? Vehicles::Instance().Find(v) : nullptr;
    uint16_t curNetId = curNv ? curNv->netId : 0;

    int handle = GetVehicleRef(v);
    if (handle != g_lastCarHandle) {
        if (g_handoffVeh && g_handoffVeh != v) {
            radio_stream::FinishHandoffVehicleRadio(g_handoffVeh, g_handoffNetId);
            g_handoffVeh = nullptr;
            g_handoffNetId = 0;
        }
        g_lastCarHandle = handle;
        if (!v) {
            CancelStationScroll();
            CancelEntryFade();
            g_adopt = {};
            g_pendingWheelStation = -1;
            g_pendingVolDelta = 0;
        } else if (RemoteDriver() != nullptr) {
            // Passenger entering a remote co-op player's car: tight handoff once GTA tunes to the driver's station.
            g_adopt = {};
            ArmEntryFade(-3.5f, 160);
        } else {
            // Entering a parked, NPC, or silent car (as either driver OR passenger!): adopt its radio smoothly!
            int8_t worldStation = RADIO_OFF;
            int32_t worldTrack = -1, worldOffset = 0, worldDuration = 0;
            int worldVolPct = 100;
            bool hadWorld = radio_stream::QueryVehicleRadio(v, curNetId, worldStation, worldTrack, worldOffset,
                                                            &worldDuration, &worldVolPct);
            if (hadWorld && worldStation >= 1 && worldStation <= RADIO_USER_TRACKS) {
                radio_stream::BeginHandoffVehicleRadio(v, curNetId, driving);
                g_handoffVeh = v;
                g_handoffNetId = curNetId;
                ArmEntryFade(-3.5f, 140);
                if (radio_stream::CarVolumePct(handle, -1) < 0)
                    radio_stream::SetCarVolumePct(handle, std::clamp(((worldVolPct + 5) / 10) * 10, 10, 130));
                // Clear GTA's 60-second auto-tune memory (kSavedMs at +0x58) so StartRadio won't override this car.
                Field<uint32_t>(Radio(), 0x58) = 0;
                g_adopt = {};
                g_adopt.veh = v;
                g_adopt.station = worldStation;
                g_adopt.trackId = worldTrack;
                g_adopt.offsetMs = std::max(worldOffset, 0);
                g_adopt.durationMs = worldDuration;
                g_adopt.enteredMs = NowMs();
                g_adopt.applied = false;
                LOGI("Radio: adopting car %04X station %d (track %d, %d ms, vol %d%%)", curNetId, worldStation,
                     worldTrack, worldOffset, ActiveCarVolumePct());
            } else {
                if (driving) radio_stream::StopVehicleRadio(v, curNetId, true);
                g_handoffVeh = nullptr;
                g_handoffNetId = 0;
                g_adopt = {};
                ArmEntryFade(-8.0f, 450);
            }
        }
    } else if (v && g_handoffVeh == v) {
        g_handoffNetId = curNetId;
    }

    // Cancel entry fade immediately if the player manually scrolls stations so retuning stays crisp.
    if (v && (Field<int32_t>(Radio(), kStationsListed) != 0 || Field<int32_t>(Radio(), kStationsListDown) != 0)) {
        CancelEntryFade();
        if (g_handoffVeh) {
            radio_stream::FinishHandoffVehicleRadio(g_handoffVeh, g_handoffNetId);
            g_handoffVeh = nullptr;
            g_handoffNetId = 0;
        }
    }

    // Apply pending radio adoption for BOTH driver and passenger (e.g. entering a parked/NPC car via F or G).
    if (v && g_adopt.veh == v) {
        bool userPressed = Field<int32_t>(Radio(), kStationsListed) != 0 || Field<int32_t>(Radio(), kStationsListDown) != 0;
        uint64_t age = NowMs() - g_adopt.enteredMs;
        if (userPressed || age > 2500 || RemoteDriver() != nullptr) {
            g_adopt = {};
            if (g_handoffVeh == v) {
                radio_stream::FinishHandoffVehicleRadio(v, curNetId);
                g_handoffVeh = nullptr;
                g_handoffNetId = 0;
            }
        } else if (CarRadio()) {
            bool settled = g_adopt.applied && Field<int32_t>(Radio(), kMode) == MODE_PLAYING &&
                           Active<int8_t>(kStation) == g_adopt.station;
            if (settled) {
                g_adopt = {};
                if (g_handoffVeh == v) {
                    radio_stream::FinishHandoffVehicleRadio(v, curNetId);
                    g_handoffVeh = nullptr;
                    g_handoffNetId = 0;
                }
            } else if (!g_adopt.applied || (Requested<int8_t>(kStation) != g_adopt.station && age < 1500)) {
                Field<uint32_t>(Radio(), 0x58) = 0;
                ApplyAdoption(g_adopt);
                g_adopt.applied = true;
            }
        }
    }

    // Apply queued TAB wheel and Alt+scroll actions for the driver or an NPC's passenger.
    if (v && RemoteDriver() == nullptr) {
        if (g_pendingVolDelta != 0) {
            int currentVol = ActiveCarVolumePct();
            int nextVol = std::clamp(currentVol + g_pendingVolDelta, 0, 130);
            g_pendingVolDelta = 0;
            if (nextVol != currentVol) {
                radio_stream::SetCarVolumePct(handle, nextVol);
                CancelEntryFade();
                if (!radio_hud::WheelOpen() && CarRadio()) {
                    int8_t curSt = Requested<int8_t>(kStation);
                    if (curSt >= 1 && curSt <= RADIO_OFF) {
                        radio_hud::Show(curSt, g_hudSubtitle, false, 2400, nextVol, true);
                    }
                }
            }
        }
        if (g_pendingWheelStation >= 1 && g_pendingWheelStation <= RADIO_OFF) {
            int8_t pick = g_pendingWheelStation;
            g_pendingWheelStation = -1;
            if (CarRadio()) {
                g_adopt = {};
                CancelEntryFade();
                if (g_handoffVeh == v) {
                    radio_stream::FinishHandoffVehicleRadio(v, curNetId);
                    g_handoffVeh = nullptr;
                    g_handoffNetId = 0;
                }
                if (pick == RADIO_USER_TRACKS && Ref<uint16_t>(kUserTracksCount) == 0) {
                    ui::TheChat().AddSystem(TR("У вас нет своей музыки в User Tracks.", "You have no custom tracks in User Tracks."));
                } else {
                    Tune(pick, nullptr, false);
                }
            }
        }
    } else {
        g_pendingWheelStation = -1;
        g_pendingVolDelta = 0;
    }

    // Detect exiting our previously driven car -> start parked radio if not already handed off at door-open!
    if (g_drivenVeh && (!driving || handle != g_drivenHandle)) {
        if (g_handoffVeh && g_handoffVeh == g_drivenVeh) {
            radio_stream::FinishHandoffVehicleRadio(g_handoffVeh, g_handoffNetId);
            g_handoffVeh = nullptr;
            g_handoffNetId = 0;
        }
        CVehicle* oldVeh = GetVehicle(g_drivenHandle);
        if (!g_drivenParkedStarted && oldVeh == g_drivenVeh && g_drivenStation > 0 && g_drivenStation < RADIO_OFF &&
            oldVeh->Driver() == nullptr && oldVeh->Health() > 250.0f) {
            int32_t resumeMs = g_drivenPlayTime;
            if (g_drivenRadioOffMs) resumeMs += (int32_t)(NowMs() - g_drivenRadioOffMs);
            std::wstring userFile =
                (g_drivenStation == RADIO_USER_TRACKS && !g_cachedUserTrackPath.empty())
                    ? UserTrackPathToWide(g_cachedUserTrackPath)
                    : std::wstring();
            radio_stream::StartParkedCar(oldVeh, g_drivenNetId, g_drivenStation, g_drivenTrack, resumeMs, userFile, false,
                                         radio_stream::CarVolumePct(g_drivenHandle));
        }
        g_drivenVeh = nullptr;
        g_drivenHandle = -1;
        g_drivenNetId = 0;
        g_drivenStation = RADIO_OFF;
        g_drivenTrack = -1;
        g_drivenPlayTime = 0;
        g_drivenRadioOffMs = 0;
        g_drivenParkedStarted = false;
        g_sentUserTitleVeh = 0;
        g_sentUserTitle.clear();
        g_sentVolVeh = 0;
        g_sentVolPct = -1;
        g_pendingWheelStation = -1;
        g_pendingVolDelta = 0;
    }

    if (!driving) return;

    uint16_t netId = curNetId;
    if (v != g_drivenVeh) {
        g_sentVolVeh = 0;
        g_sentVolPct = -1;
        g_pendingWheelStation = -1;
        g_pendingVolDelta = 0;
        g_drivenVeh = v;
        g_drivenHandle = handle;
        g_drivenNetId = netId;
        g_drivenStation = RADIO_OFF;
        g_drivenTrack = -1;
        g_drivenPlayTime = 0;
        g_drivenRadioOffMs = 0;
        g_drivenParkedStarted = false;
    } else {
        g_drivenNetId = netId;
    }

    // Sync driver's car stereo volume to other players when changed or once netId is assigned.
    int volumePct = ActiveCarVolumePct();
    if (netId != 0 && (netId != g_sentVolVeh || volumePct != g_sentVolPct)) {
        g_sentVolVeh = netId;
        g_sentVolPct = volumePct;
        radio_stream::BroadcastCarVolume(netId, volumePct);
    }

    // Snapshot currently playing station/track while driving.
    // The exact frame GTA turns CarRadio() off as the exit animation begins, immediately hand off playback to a
    // parked emitter (exiting=true) so there is zero silent gap while opening the door and stepping out!
    if (CarRadio() && Field<int32_t>(Radio(), kMode) == MODE_PLAYING) {
        if (g_handoffVeh == v && g_adopt.veh != v) {
            radio_stream::FinishHandoffVehicleRadio(v, netId);
            g_handoffVeh = nullptr;
            g_handoffNetId = 0;
        }
        int8_t st = Active<int8_t>(kStation);
        if (st > 0 && st < RADIO_OFF) {
            g_drivenStation = st;
            g_drivenTrack = Active<int32_t>(kQueue);
            int32_t pt = Active<int32_t>(kPlayTime);
            if (pt >= 0) g_drivenPlayTime = pt;
            g_drivenRadioOffMs = 0;
            g_drivenParkedStarted = false;
            if (st == RADIO_USER_TRACKS) {
                RefreshUserTrackCache(g_drivenTrack);
            }
        } else {
            g_drivenStation = RADIO_OFF;
            g_drivenRadioOffMs = 0;
            g_drivenParkedStarted = false;
        }
    } else if (CarRadio() && Requested<int8_t>(kStation) == RADIO_OFF) {
        if (g_handoffVeh == v) {
            radio_stream::FinishHandoffVehicleRadio(v, netId);
            g_handoffVeh = nullptr;
            g_handoffNetId = 0;
        }
        g_drivenStation = RADIO_OFF;
        g_drivenRadioOffMs = 0;
        g_drivenParkedStarted = false;
    } else if (!CarRadio() && g_drivenStation > 0 && g_drivenStation < RADIO_OFF) {
        if (!g_drivenRadioOffMs) g_drivenRadioOffMs = NowMs();
        if (!g_drivenParkedStarted && g_adopt.veh != v && v->Health() > 250.0f && Ref<uint8_t>(0xB5F851) == 0) {
            std::wstring userFile =
                (g_drivenStation == RADIO_USER_TRACKS && !g_cachedUserTrackPath.empty())
                    ? UserTrackPathToWide(g_cachedUserTrackPath)
                    : std::wstring();
            radio_stream::StartParkedCar(v, g_drivenNetId, g_drivenStation, g_drivenTrack, g_drivenPlayTime, userFile, true,
                                         volumePct);
            g_drivenParkedStarted = true;
        }
    }
}

void DriverUpdate() {
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* v = me ? me->VehicleIfIn() : nullptr;
    NetVehicle* nv = v && v->Driver() == me && CarRadio() ? Vehicles::Instance().Find(v) : nullptr;
    std::vector<uint8_t> riders;
    uint8_t nearbyMask = 0;
    if (nv) {
        CVector myPos = v->GetPosition();
        int myArea = me->AreaCode();
        float proxCutoff = Cfg().radioProximityRange + 5.0f;  // hysteresis so the stream warms up before entering range
        for (auto& [id, rp] : Players::Instance().All()) {
            if (rp.ped && rp.ped->VehicleIfIn() == v) {
                riders.push_back(id);
            } else if (Cfg().radioProximity && rp.hasState && rp.state.area == myArea &&
                       (rp.state.pos - myPos).Length() <= proxCutoff) {
                if (id < 8) nearbyMask |= (uint8_t)(1u << id);
            }
        }
    }

    // Live audio streaming: 24 kHz stereo for passengers on User Track Player; 16 kHz mono for exterior proximity listeners.
    radio_stream::CaptureMode capMode = radio_stream::CAPTURE_OFF;
    uint8_t streamMask = 0;
    int8_t activeStation = Active<int8_t>(kStation);
    bool audioPlaying = nv && Cfg().radioStream && activeStation > 0 && activeStation < RADIO_OFF &&
                        Field<int32_t>(Radio(), kMode) == MODE_PLAYING && Ref<uint8_t>(0xB5F851) == 0;
    if (audioPlaying) {
        if (activeStation == RADIO_USER_TRACKS) {
            for (uint8_t id : riders)
                if (id < 8) streamMask |= (uint8_t)(1u << id);
            bool hasRider = streamMask != 0;
            streamMask |= nearbyMask;
            if (hasRider)
                capMode = radio_stream::CAPTURE_STEREO_24K;
            else if (streamMask)
                capMode = radio_stream::CAPTURE_MONO_16K;
        } else if (nearbyMask) {
            // Standard stations sync to passengers natively via G_RADIO; stream mono only to exterior listeners.
            streamMask = nearbyMask;
            capMode = radio_stream::CAPTURE_MONO_16K;
        }
    }
    radio_stream::SetCaptureTarget(capMode, streamMask, nv ? nv->netId : 0, activeStation);

    // Broadcast driver's User Track filename so passengers see it in their radio popup.
    if (audioPlaying && activeStation == RADIO_USER_TRACKS && !riders.empty()) {
        RefreshUserTrackCache(Active<int32_t>(kQueue));
        if (!g_cachedUserTrackTitle.empty() &&
            (nv->netId != g_sentUserTitleVeh || g_cachedUserTrackTitle != g_sentUserTitle || riders != g_sentTo)) {
            g_sentUserTitleVeh = nv->netId;
            g_sentUserTitle = g_cachedUserTrackTitle;
            radio_stream::BroadcastUserTrackTitle(nv->netId, g_cachedUserTrackTitle);
        }
    }

    if (riders.empty()) {
        g_sentTo.clear();
        return;
    }
    RadioState s;
    s.veh = nv->netId;
    if (!ReadLocal(s)) return;
    bool changed = s.veh != g_sent.veh || s.station != g_sent.station || (s.n && s.tracks[0] != g_sent.tracks[0]) ||
                   riders != g_sentTo;
    if (!changed && NowMs() - g_sentMs < kResendMs) return;
    if (changed) LOGI("Radio of our car %04X for its passengers: station %d, track %d", s.veh, s.station, s.n ? s.tracks[0] : -1);
    g_sent = s;
    g_sentTo = riders;
    g_sentMs = NowMs();
    Writer w(proto::G_RADIO);
    w.U16(s.veh);
    w.I8(s.station);
    w.U8((uint8_t)s.n);
    for (int i = 0; i < s.n; ++i) {
        w.I32(s.tracks[i]);
        w.I8(s.types[i]);
        w.I8(s.indices[i]);
    }
    w.U8(s.flags);
    w.I32(s.pos);
    w.I32(s.length);
    Net().Send(proto::CH_RELIABLE, w);
}

// ---------------------------------------------------------------- the passenger

std::map<uint8_t, RadioState> g_drivers;  // the latest radio of each player who drives with players in the car

// the remote player driving the car this game's player rides in as a passenger
RemotePlayer* RemoteDriver() {
    if (!Net().Online()) return nullptr;
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* v = me ? me->VehicleIfIn() : nullptr;
    CPed* driver = v ? v->Driver() : nullptr;
    return driver && driver != me ? Players::Instance().FindByPed(driver) : nullptr;
}

// a retune of ours that has not started playing yet
bool g_pending = false;
uint64_t g_pendingMs = 0;
int32_t g_pendingTrack = -1;
bool g_pendingSync = false;  // it starts the driver's track at the driver's point
RadioState g_pendingState;   // the driver's radio it was started for
uint64_t g_playTrackMs = 0;
int32_t g_loadMs = 250;  // from AEAudioHardware.PlayTrack to the first sound, as last measured
// a driver's track this game was put right on, how many times: a stream that does not keep the point would restart the
// track every few seconds
int32_t g_fixedTrack = -1;
int g_fixes = 0;
constexpr int kMaxFixes = 2;
bool g_unproven = false;  // a retune of ours not compared with the driver yet
int32_t g_lengthTold = -1;  // the last track the log told is of another length here

// where the driver's first track is now
int32_t DriverPos(const RadioState& s) {
    int32_t rtt = g_pendingLocal ? 0 : (int32_t)Net().Rtt();
    return s.pos + (int32_t)(NowMs() - s.recvMs) + rtt;  // its way here: about both ends' half pings
}

// the driver's station on this game's radio, the driver's tracks queued from its point (none: the game's choice)
void Tune(int8_t station, const RadioState* s, bool localAdopt) {
    int8_t was = Active<int8_t>(kStation);
    // CAERadioTrackManager::StartRadio(id, bass, bassGain, skipTrack) as CheckForStationRetune calls it: the tracks go
    // into m_RequestedSettings, and Service stops the playing one and starts them
    CallMethod<0x4EB3C0>(Radio(), station, Active<int8_t>(kBass), Active<float>(kBassGain), (uint8_t)0);
    if (Requested<int8_t>(kStation) != station) return;  // a mission's ambience track holds the radio
    if (station != was && !localAdopt) {
        // Direct selections skip GTA's scrolling phase. Don't start a loop that expects a later retune.
        CancelStationScroll();
        if (station == RADIO_OFF) FrontendSound(AE_FRONTEND_RADIO_CLICK_OFF);
        else if (was == RADIO_OFF) FrontendSound(AE_FRONTEND_RADIO_CLICK_ON);
        Field<uint8_t>(Radio(), 0x01) = 1;  // m_bDisplayStationName
    }
    g_pending = true;
    g_pendingMs = NowMs();
    g_pendingSync = s != nullptr;
    g_pendingLocal = localAdopt;
    g_pendingTrack = -1;
    if (!s) return;
    g_pendingState = *s;
    int first = 0;  // the driver's track is over by now: the next one
    if (s->n > 1 && DriverPos(*s) > s->length - 1000) first = 1;
    if (localAdopt) {
        // Adopting a car's current song: only replace slot 0 and KEEP slots 1..4 that StartRadio just populated
        // so the radio naturally continues with DJ banter, commercials, and subsequent songs forever!
        Requested<int32_t>(kQueue) = s->tracks[0];
        Requested<int8_t>(kTypes) = s->types[0];
        Requested<int8_t>(kIndices) = s->indices[0];
        if (Requested<int32_t>(kQueue + 4) == s->tracks[0]) {
            // Avoid playing the exact same song twice in a row if StartRadio happened to queue it in slot 1.
            for (int i = 1; i + 1 < kQueueLength; ++i) {
                Requested<int32_t>(kQueue + i * 4) = Requested<int32_t>(kQueue + (i + 1) * 4);
                Requested<int8_t>(kTypes + i) = Requested<int8_t>(kTypes + i + 1);
                Requested<int8_t>(kIndices + i) = Requested<int8_t>(kIndices + i + 1);
            }
            Requested<int32_t>(kQueue + (kQueueLength - 1) * 4) = -1;
            Requested<int8_t>(kTypes + kQueueLength - 1) = 6;
            Requested<int8_t>(kIndices + kQueueLength - 1) = -1;
        }
    } else {
        for (int i = 0; i < kQueueLength; ++i) {
            bool known = first + i < s->n;
            Requested<int32_t>(kQueue + i * 4) = known ? s->tracks[first + i] : -1;
            Requested<int8_t>(kTypes + i) = known ? s->types[first + i] : 6;  // TYPE_NONE
            Requested<int8_t>(kIndices + i) = known ? s->indices[first + i] : -1;
        }
        Requested<uint8_t>(kFlags) = s->flags;
    }
    Requested<int32_t>(kPlayTime) = 0;  // set again as the track starts (HookPlayTrack)
    g_pendingTrack = s->tracks[first];
    g_unproven = true;
}

bool g_toldUserTracks = false;     // the chat said the driver's User Track Player is not heard here
bool g_toldButtons = false;        // the chat said only the driver retunes
bool g_streamingUserTracks = false;  // passenger is hearing the driver's streamed User Track Player
bool g_shownStreamHud = false;
uint64_t g_userTracksStartMs = 0;  // grace window before falling back to local User Tracks (older driver / streaming off)

// The game remembers the station of the car its player gets out of (CAERadioTrackManager::StopRadio: the station, the time
// and the game's clock) and tunes the next car it gets into within a minute to it (StartRadio, the menu's radio auto-tune).
// After a ride with the other player the driver's station came on in our own car (03.11: the host's car played the
// partner's SF-UR). Once out of the car of the ride the game keeps what it remembered before the ride.
constexpr int kSavedStation = 0x74, kSavedMs = 0x58, kSavedDays = 0x16, kSavedHours = 0x17;
struct Remembered {
    int32_t station;
    uint32_t ms;
    uint8_t days, hours;
};
Remembered Remember() {
    return {Field<int32_t>(Radio(), kSavedStation), Field<uint32_t>(Radio(), kSavedMs), Field<uint8_t>(Radio(), kSavedDays),
            Field<uint8_t>(Radio(), kSavedHours)};
}
CVehicle* g_rideCar = nullptr;  // the car we ride in with a remote driver (compared only, never read)
Remembered g_beforeRide{};
uint64_t g_rideLeftMs = 0;  // we got out: the game's own save of the station comes with its audio a frame later

void TrackRide(RemotePlayer* driver) {
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* in = me ? me->VehicleIfIn() : nullptr;
    if (!g_rideCar) {
        if (driver && in) g_rideCar = in, g_beforeRide = Remember(), g_rideLeftMs = 0, g_fixedTrack = -1;
        return;
    }
    if (in == g_rideCar) {
        g_rideLeftMs = 0;
        if (in->Driver() == me) g_rideCar = nullptr;  // we took the wheel: the station is ours now
        return;
    }
    if (!g_rideLeftMs) g_rideLeftMs = NowMs();
    // StopRadio writes the time it saved at: once it has, or a while on if it saved nothing
    if (Field<uint32_t>(Radio(), kSavedMs) == g_beforeRide.ms && NowMs() - g_rideLeftMs < 1000) return;
    if (Field<int32_t>(Radio(), kSavedStation) != g_beforeRide.station)
        LOGI("Radio: out of the other player's car, the game remembers station %d again (not %d)", g_beforeRide.station,
             Field<int32_t>(Radio(), kSavedStation));
    Field<int32_t>(Radio(), kSavedStation) = g_beforeRide.station;
    Field<uint32_t>(Radio(), kSavedMs) = g_beforeRide.ms;
    Field<uint8_t>(Radio(), kSavedDays) = g_beforeRide.days;
    Field<uint8_t>(Radio(), kSavedHours) = g_beforeRide.hours;
    g_rideCar = nullptr;
}

void SettlePending() {
    if (g_pending && (Field<int32_t>(Radio(), kMode) == MODE_PLAYING || NowMs() - g_pendingMs > kSettleMs)) {
        if (g_playTrackMs && Field<int32_t>(Radio(), kMode) == MODE_PLAYING)
            g_loadMs = std::clamp((int32_t)(NowMs() - g_playTrackMs), 0, 1500);
        g_pending = g_pendingSync = g_pendingLocal = false;
        g_playTrackMs = 0;
    }
}

void PassengerUpdate() {
    RemotePlayer* rp = RemoteDriver();
    TrackRide(rp);
    auto it = rp && CarRadio() ? g_drivers.find(rp->id) : g_drivers.end();
    NetVehicle* nv = rp ? Vehicles::Instance().Find(rp->ped->VehicleIfIn()) : nullptr;
    if (it == g_drivers.end() || !nv || it->second.veh != nv->netId || NowMs() - it->second.recvMs > kStaleMs) {
        g_toldUserTracks = false;
        g_streamingUserTracks = false;
        g_shownStreamHud = false;
        g_userTracksStartMs = 0;
        return;
    }
    RadioState& s = it->second;
    if (s.station != RADIO_USER_TRACKS) {
        g_toldUserTracks = false;
        g_streamingUserTracks = false;
        g_shownStreamHud = false;
        g_userTracksStartMs = 0;
    } else {
        if (!g_userTracksStartMs) g_userTracksStartMs = NowMs();
        bool liveStream = Cfg().radioStream && radio_stream::IsReceivingFrom(rp->id, nv->netId, RADIO_USER_TRACKS);
        bool grace = Cfg().radioStream && (NowMs() - g_userTracksStartMs < 700);
        if (liveStream || grace) {
            g_streamingUserTracks = true;
            int8_t mine = Requested<int8_t>(kStation);
            if (!g_shownStreamHud) {
                g_shownStreamHud = true;
                CancelStationScroll();
                Field<uint32_t>(Radio(), 0x54) = TimeMs() + 2500;  // show "USER TRACK PLAYER" on HUD
            }
            if (mine != RADIO_OFF && !(g_pending && mine == RADIO_OFF)) {
                LOGI("Radio: player %d's User Track Player streamed here (local radio muted)", rp->id);
                Tune(RADIO_OFF, nullptr);
            }
            return;
        }
        g_streamingUserTracks = false;
        if (!g_toldUserTracks) {
            g_toldUserTracks = true;
            ui::TheChat().AddSystem(Ref<uint16_t>(kUserTracksCount)
                                        ? TR("Водитель слушает свою музыку, поэтому у вас играет ваша.",
                                             "The driver is listening to their own music, so you hear yours.")
                                        : TR("Водитель слушает свою музыку. У вас своей музыки нет, поэтому радио "
                                             "выключено.",
                                             "The driver is listening to their own music. You have none, so the radio is "
                                             "off."));
        }
    }
    int8_t want = s.station;
    if (want == RADIO_USER_TRACKS && !Ref<uint16_t>(kUserTracksCount)) want = RADIO_OFF;  // no tracks of our own
    int8_t mine = Requested<int8_t>(kStation);
    if (g_pending && mine == want) return;
    if (want == RADIO_OFF || want == RADIO_USER_TRACKS || s.n == 0) {
        if (mine == want) return;
        LOGI("Radio: player %d's station %d", rp->id, want);
        Tune(want, nullptr);
        return;
    }
    if (mine == want) {
        if (!s.fresh) return;  // compared once per message: the driver's point moves on with its game's clock
        int32_t track = Active<int32_t>(kQueue), pos = Active<int32_t>(kPlayTime);
        // The game is starting this very track itself (a seat just taken). A stop and a start now reach the stream with the
        // track still in its channel: CAEStreamThread::Service keeps the channel as it is (SetReady) and drops our offset, and
        // the track went on from the game's random point, 135 s off the driver's (05.11). Compared once it plays.
        if (track == s.tracks[0] && Field<int32_t>(Radio(), kMode) < MODE_PLAYING) return;
        s.fresh = false;
        int32_t at = DriverPos(s);
        if (at > s.length - 3000) return;  // it is about to move on to the next track of the same queue
        // the same number, another length: the games' audio files differ (a mod), and no point of it sounds like the driver's
        if (int32_t length = Active<int32_t>(kTrackLength); track == s.tracks[0] && Active<int32_t>(kPlayingTrack) == track && pos >= 0 &&
                                                            length != s.length && g_lengthTold != track) {
            g_lengthTold = track;
            LOGW("Radio: track %d is %d ms long here, %d ms at player %d: the two games' audio differs", track, length, s.length, rp->id);
        }
        if (track == s.tracks[0] && pos >= 0 && std::abs(pos - at) < kToleranceMs) {
            if (g_unproven) LOGI("Radio: track %d in step with player %d, %d ms apart", track, rp->id, pos - at);
            g_unproven = false;
            return;
        }
        // Our radio is on one of the driver's next tracks already. A phone's message is of the track that sounds, and
        // the radio names the track its stream reads, seconds ahead of the sound: ours goes on to the next one while
        // the phone's last one still sounds. Started over then, our radio would lose a moment of sound at the end of
        // every track of a phone at the wheel (28.11, by the code of both games). It goes on by itself and is compared
        // once the driver comes to that track.
        for (int i = 1; i < s.n; ++i)
            if (track == s.tracks[i]) return;
        if (g_fixedTrack != s.tracks[0]) g_fixedTrack = s.tracks[0], g_fixes = 0;
        if (g_fixes >= kMaxFixes) {
            if (g_unproven) LOGW("Radio: track %d at %d ms kept missing player %d's track %d at %d ms, left as it is", track, pos, rp->id, s.tracks[0], at);
            g_unproven = false;
            return;
        }
        ++g_fixes;
        LOGI("Radio: track %d at %d ms, player %d's track %d at %d ms", track, pos, rp->id, s.tracks[0], at);
    } else {
        g_fixedTrack = -1;
        LOGI("Radio: player %d's station %d, track %d", rp->id, want, s.tracks[0]);
    }
    s.fresh = false;
    Tune(want, &s);
}

void UpdateHud() {
    if (!Cfg().radioPopup) return;
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* v = me ? me->VehicleIfIn() : nullptr;
    bool inCar = v != nullptr && CarRadio();
    if (!inCar) {
        g_hudInCar = false;
        g_hudStation = -1;
        g_hudTrack = -1;
        g_hudSubtitle.clear();
        g_hudScrolling = false;
        return;
    }

    int curVol = ActiveCarVolumePct();

    // Case 1: Passenger hearing a remote driver's streamed User Track Player.
    if (g_streamingUserTracks) {
        RemotePlayer* rp = RemoteDriver();
        NetVehicle* nv = rp ? Vehicles::Instance().Find(v) : nullptr;
        std::string title = (rp && nv) ? radio_stream::RemoteUserTrackTitle(rp->id, nv->netId) : std::string();
        if (title.empty()) title = TR("Музыка водителя", "Driver's Music");
        if (!g_hudInCar || g_hudStation != RADIO_USER_TRACKS) {
            g_hudInCar = true;
            g_hudStation = RADIO_USER_TRACKS;
            g_hudTrack = -1;
            g_hudSubtitle = title;
            radio_hud::Show(RADIO_USER_TRACKS, title, true, 3200, curVol);
        } else if (title != g_hudSubtitle) {
            g_hudSubtitle = title;
            radio_hud::Show(RADIO_USER_TRACKS, title, true, 3200, curVol);
        }
        return;
    }

    // Wait while pending adoption is switching away from GTA's auto-tuned station so the popup doesn't flash the wrong one.
    if (g_adopt.veh == v && !g_adopt.applied) return;

    int8_t req = Requested<int8_t>(kStation);
    int32_t listed = Field<int32_t>(Radio(), kStationsListed);
    int32_t listDown = Field<int32_t>(Radio(), kStationsListDown);
    if (req <= 0 || req > RADIO_OFF) return;

    // Case 2: Actively scrolling stations with mouse wheel / radio keys -> live preview popup.
    if (listed != 0 || listDown != 0) {
        int8_t preview = WrapStation((int)req + listed);
        const auto& meta = radio_catalog::GetStation(preview);
        std::string sub = (preview == RADIO_OFF) ? std::string() : std::string(meta.genre);
        if (!g_hudScrolling || preview != g_hudStation) {
            g_hudScrolling = true;
            g_hudInCar = true;
            g_hudStation = preview;
            g_hudTrack = -1;
            g_hudSubtitle = sub;
            radio_hud::Show(preview, sub, false, 3000, curVol);
        }
        return;
    }

    // Case 3: Settled on a station -> resolve exact song title.
    int32_t mode = Field<int32_t>(Radio(), kMode);
    int8_t actSt = Active<int8_t>(kStation);
    int32_t trackId = -1;
    std::string sub;
    bool isMusicTrack = false;

    if (req == RADIO_OFF) {
        sub.clear();
    } else if (mode == MODE_PLAYING && actSt == req) {
        trackId = Active<int32_t>(kQueue);
        int8_t ttype = Active<int8_t>(kTypes);
        int8_t tidx = Active<int8_t>(kIndices);
        if (req == RADIO_USER_TRACKS) {
            RefreshUserTrackCache(trackId);
            sub = g_cachedUserTrackTitle.empty() ? TR("Своя музыка", "Custom Music") : g_cachedUserTrackTitle;
            isMusicTrack = (trackId >= 0);
        } else {
            sub = radio_catalog::ResolveTrackLabel(req, trackId, ttype, tidx);
            isMusicTrack = (ttype == 3 || ttype == 4 || ttype == 5);
        }
    } else {
        sub = radio_catalog::GetStation(req).genre;
    }

    bool justEntered = !g_hudInCar;
    bool enteredOrSwitched = justEntered || g_hudScrolling || req != g_hudStation;
    g_hudInCar = true;
    g_hudScrolling = false;

    if (enteredOrSwitched) {
        g_hudStation = req;
        g_hudTrack = trackId;
        g_hudSubtitle = sub;
        // Show popup on station pick or car entry (skip showing "Radio Off" merely on entering a silent car).
        if (!(justEntered && req == RADIO_OFF)) {
            radio_hud::Show(req, sub, false, req == RADIO_OFF ? 2000 : 3400, curVol);
        }
    } else if (trackId >= 0 && trackId != g_hudTrack) {
        bool songChanged = isMusicTrack && !sub.empty() && sub != g_hudSubtitle;
        g_hudTrack = trackId;
        g_hudSubtitle = sub;
        if (songChanged) {
            // New song came on -> show sleek popup with the song name!
            radio_hud::Show(req, sub, false, 3400, curVol);
        } else {
            // Track finished loading right after retuning -> update the visible popup subtitle seamlessly.
            radio_hud::UpdateSubtitle(req, sub, false);
        }
    } else if (!sub.empty() && sub != g_hudSubtitle) {
        g_hudSubtitle = sub;
        radio_hud::UpdateSubtitle(req, sub, false);
    }
}

void Handle(uint8_t from, Reader& r) {
    RadioState s;
    s.veh = r.U16();
    s.station = r.I8();
    s.n = r.U8();
    if (s.n > kQueueLength) return;
    for (int i = 0; i < s.n; ++i) {
        s.tracks[i] = r.I32();
        s.types[i] = r.I8();
        s.indices[i] = r.I8();
    }
    s.flags = r.U8();
    s.pos = r.I32();
    s.length = r.I32();
    if (!r.Ok() || from == Net().MyId() || s.station <= 0 || s.station > RADIO_OFF) return;  // the police scanner (0) is not sent
    if (s.n && (s.pos < 0 || s.tracks[0] < 0)) return;
    s.recvMs = NowMs();
    s.fresh = true;
    g_drivers[from] = s;
}

// ---------------------------------------------------------------- hooks

// GTA requests retune static (0x22) every frame while scrolling. At reduced stereo volume the
// full-volume frontend loop drowns out the music. Skip only the sound, not the station change.
using RetuneSoundFn = void(__fastcall*)(void*, void*, int, float, float);
RetuneSoundFn g_origRetuneSound = nullptr;
void __fastcall HookRetuneSound(void* engine, void* edx, int event, float volume, float speed) {
    if (ActiveCarVolumePct() >= 100) g_origRetuneSound(engine, edx, event, volume, speed);
}

// CAERadioTrackManager::Service -> CheckForStationRetune: the retune buttons (CPad::ChangeStationJustDown/UpJustDown)
// and RetuneRadio's requests (the scripts; under no_pause_menu also the menu's audio page, see Patches.cpp). A passenger
// of a remote driver keeps the driver's station.
using RetuneFn = void(__fastcall*)(void*, void*);
RetuneFn g_origRetune = nullptr;
void __fastcall HookCheckForStationRetune(void* radio, void* edx) {
    // While the TAB Radio Wheel is open, mouse wheel controls car stereo volume instead of flipping stations.
    if (radio_hud::WheelOpen() || PlayerDown()) {
        if (Field<int32_t>(radio, kStationsListed) || Field<int32_t>(radio, kStationsListDown) || Field<uint8_t>(radio, 0x06))
            CancelStationScroll();
        return;
    }
    if (!RemoteDriver()) return g_origRetune(radio, edx);
    if ((Field<int32_t>(radio, kStationsListed) || Field<int32_t>(radio, kStationsListDown)) && !g_toldButtons) {
        g_toldButtons = true;
        ui::TheChat().AddSystem(TR("Радио переключает только водитель.", "Only the driver can change the station."));
    }
    Field<int32_t>(radio, kStationsListed) = Field<int32_t>(radio, kStationsListDown) = 0;
    Field<int32_t>(radio, kScriptRequest) = Field<int32_t>(radio, kMenuRequest) = -1;
    Field<uint8_t>(radio, 0x06) = 0;  // m_bRetuneJustStarted
}

// -> CheckForStationRetuneDuringPause: the menu's choice while the game is paused
RetuneFn g_origRetunePaused = nullptr;
void __fastcall HookCheckForStationRetuneDuringPause(void* radio, void* edx) {
    if (!RemoteDriver()) return g_origRetunePaused(radio, edx);
    Field<int32_t>(radio, kMenuRequest) = -1;
}

// CAERadioTrackManager::Service (mode RADIO_STARTING) -> AEAudioHardware.PlayTrack(track, next, startOffsetMs, flags,
// userTrack, nextUserTrack): our retune starts the driver's track where the driver is by now, ahead by the time the
// stream takes to start it
using PlayTrackFn = void(__fastcall*)(void*, void*, uint32_t, int32_t, uint32_t, uint8_t, uint8_t, uint8_t);
PlayTrackFn g_origPlayTrack = nullptr;
void __fastcall HookPlayTrack(void* hw, void* edx, uint32_t track, int32_t next, uint32_t offset, uint8_t flags, uint8_t user,
                              uint8_t userNext) {
    if (g_pending && g_pendingSync && g_pendingTrack >= 0 && (int32_t)track == g_pendingTrack) {
        const RadioState& s = g_pendingState;
        int32_t at = track == (uint32_t)s.tracks[0] ? DriverPos(s) : DriverPos(s) - s.length;
        offset = (uint32_t)std::clamp(at + g_loadMs, 0, std::max(s.length - 1000, 0));
        g_playTrackMs = NowMs();
    }
    g_origPlayTrack(hw, edx, track, next, offset, flags, user, userNext);
}

// A track starts with both halves of the channel's buffer filled, and PrepareStream leaves m_lastWrittenSlot as the last track
// had it. If that was 1, UpdatePlayTime reads one half ahead (3072 ms at 32 kHz) until the buffer's first half is played.
// Compared in those 3 s a track in step looked 3 s off and was restarted for nothing, and a driver who had just got in sent a
// point 3 s ahead (05.11: 7 of 12 rides ended "kept missing" by 2.9-3.1 s).
// CAERadioTrackManager::DisplayRadioStationName (0x4E9E50): suppress GTA's plain station name text when our
// custom radio popup (RadioHud.cpp) is enabled, avoiding duplicate HUD text.
using DisplayNameFn = void(__fastcall*)(void*, void*);
DisplayNameFn g_origDisplayRadioName = nullptr;
void __fastcall HookDisplayRadioName(void* radio, void* edx) {
    if (Cfg().radioPopup) return;
    g_origDisplayRadioName(radio, edx);
}

// CAERadioTrackManager::DisplayRadioStationName -> GetRadioStationName (0x4E9EF3): while the passenger hears the
// driver's streamed User Track Player, the local radio stays RADIO_OFF so it does not overlap, yet the HUD still names
// User Track Player (fallback when radioPopup = 0).
using StationNameFn = const char*(__fastcall*)(void*, void*, int8_t);
StationNameFn g_origStationName = nullptr;
const char* __fastcall HookDisplayStationName(void* radio, void* edx, int8_t id) {
    if (g_streamingUserTracks && id == RADIO_OFF) id = RADIO_USER_TRACKS;
    return g_origStationName(radio, edx, id);
}

// CAERadioTrackManager::UpdateRadioVolumes -> AEAudioHardware::SetChannelVolume (0x4EA258):
// Mutes any brief unwanted auto-tuned station while adopting an NPC/parked car's station, and applies a smooth
// dB fade-in on car entry so cabin radio blends gently from exterior proximity audio without a sudden volume spike.
using SetRadioVolFn = void(__fastcall*)(void*, void*, int32_t, int32_t, float, int32_t);
SetRadioVolFn g_origSetRadioVolume = nullptr;
void __fastcall HookSetRadioVolume(void* hw, void* edx, int32_t channel, int32_t offset, float volumeDb, int32_t unused) {
    bool adoptMismatch = g_adopt.veh && (!g_adopt.applied || Active<int8_t>(kStation) != g_adopt.station) &&
                         !(g_adopt.station == RADIO_USER_TRACKS && Ref<uint16_t>(kUserTracksCount) == 0);
    // Also mute any brief unwanted auto-tuned station when entering a remote player's car as passenger,
    // so GTA's random station never blips or consumes g_entryFadeArmed before PassengerUpdate tunes in.
    bool passengerMismatch = false;
    if (RemotePlayer* rp = RemoteDriver()) {
        if (g_streamingUserTracks) {
            passengerMismatch = true;
        } else if (auto it = g_drivers.find(rp->id);
                   it != g_drivers.end() && NowMs() - it->second.recvMs <= kStaleMs) {
            int8_t want = it->second.station;
            if (want >= 1 && want < RADIO_OFF && Active<int8_t>(kStation) != want) {
                passengerMismatch = true;
            }
        }
    }
    if (adoptMismatch || passengerMismatch) {
        volumeDb = -100.0f;
    } else {
        int volPct = ActiveCarVolumePct();
        if (volPct <= 0) {
            volumeDb = -100.0f;
        } else if (volPct != 100) {
            float dB = 20.0f * std::log10((float)volPct / 100.0f);
            volumeDb += std::clamp(dB, -24.0f, 3.5f);
        }
        if (g_entryFadeArmed || g_entryFadeActive) {
            if (g_entryFadeArmed) {
                g_entryFadeArmed = false;
                g_entryFadeActive = true;
                g_entryFadeStartMs = NowMs();
                if (g_handoffVeh) {
                    radio_stream::FinishHandoffVehicleRadio(g_handoffVeh, g_handoffNetId);
                    g_handoffVeh = nullptr;
                    g_handoffNetId = 0;
                }
            }
            uint64_t elapsed = NowMs() - g_entryFadeStartMs;
            if (elapsed >= g_entryFadeDurMs) {
                g_entryFadeActive = false;
            } else {
                float u = 1.0f - (float)elapsed / (float)g_entryFadeDurMs;
                volumeDb += g_entryFadeStartDb * (u * u);
            }
        }
    }
    g_origSetRadioVolume(hw, edx, channel, offset, volumeDb, unused);
}

using PrepareStreamFn = int(__fastcall*)(void*, void*, void*, int32_t, int32_t);
PrepareStreamFn g_origPrepareStream = nullptr;
int __fastcall HookPrepareStream(void* channel, void* edx, void* decoder, int32_t flags, int32_t bytes) {
    int r = g_origPrepareStream(channel, edx, decoder, flags, bytes);
    Field<uint8_t>(channel, 0x67) = Field<uint8_t>(channel, 0x66);  // m_lastWrittenSlot, the half the cursor is in
    radio_stream::OnPrepareStreamAfter(channel, r);
    return r;
}

class SharedRadio : public Module {
public:
    const char* Name() const override { return "SharedRadio"; }

    void OnInstallHooks() override {
        mem::HookFn(0x4F23D0, &HookPrepareStream, &g_origPrepareStream, "CAEStreamingChannel::PrepareStream");
        mem::HookFn(0x4E9E50, &HookDisplayRadioName, &g_origDisplayRadioName, "CAERadioTrackManager::DisplayRadioStationName");
        mem::RedirectCallFn(0x4EB9F4, &HookCheckForStationRetune, &g_origRetune);  // CAERadioTrackManager::Service
        mem::RedirectCallFn(0x4EB7F1, &HookRetuneSound, &g_origRetuneSound);
        mem::RedirectCallFn(0x4EB9FD, &HookCheckForStationRetuneDuringPause, &g_origRetunePaused);
        mem::RedirectCallFn(0x4EBB11, &HookPlayTrack, &g_origPlayTrack);
        mem::RedirectCallFn(0x4E9EF3, &HookDisplayStationName, &g_origStationName);  // DisplayRadioStationName
        mem::RedirectCallFn(0x4EA258, &HookSetRadioVolume, &g_origSetRadioVolume);   // UpdateRadioVolumes
        Net().SetHandler(proto::G_RADIO, [](uint8_t from, Reader& r) { Handle(from, r); });
        radio_stream::InstallHooks();
        radio_hud::InitIcons();
    }
    void OnSessionStart() override { Reset(); }
    void OnSessionEnd() override { Reset(); }
    void OnGameShutdown() override { Reset(); }
    void OnPeerLeave(uint8_t id) override {
        g_drivers.erase(id);
        radio_stream::OnPeerLeave(id);
    }

    void OnPostProcess() override {
        bool ready = core::IsPlayerReady();
        if (!ready || PlayerDown()) {
            if (ready && (g_lastCarHandle >= 0 || g_pending || g_hudScrolling || radio_hud::WheelOpen())) {
                CancelStationScroll();
                if (g_handoffVeh) radio_stream::FinishHandoffVehicleRadio(g_handoffVeh, g_handoffNetId);
                ResetCabin();
            }
            radio_stream::SetCaptureTarget(radio_stream::CAPTURE_OFF, 0, 0, RADIO_OFF);
            return;
        }
        SettlePending();
        TrackLocalCar();
        if (Net().Online()) {
            DriverUpdate();
            PassengerUpdate();
        } else {
            radio_stream::SetCaptureTarget(radio_stream::CAPTURE_OFF, 0, 0, RADIO_OFF);
        }
        radio_stream::Update();
        UpdateHud();
    }

    void OnRender() override {
        radio_hud::WheelContext wctx{};
        if (core::IsPlayerReady() && !PlayerDown()) {
            CPlayerPed* me = FindPlayerPed(0);
            CVehicle* v = me ? me->VehicleIfIn() : nullptr;
            if (v && CarRadio()) {
                wctx.canOpen = true;
                wctx.canControl = (RemoteDriver() == nullptr);
                wctx.activeStation = g_streamingUserTracks ? RADIO_USER_TRACKS : Requested<int8_t>(kStation);
                if (wctx.activeStation <= 0 || wctx.activeStation > RADIO_OFF) wctx.activeStation = RADIO_OFF;
                wctx.activeSong = g_hudSubtitle;
                wctx.liveStream = g_streamingUserTracks;
                wctx.volumePct = ActiveCarVolumePct();
            }
        }
        auto res = radio_hud::RenderAndUpdateWheel(wctx);
        if (res.pickStation >= 1 && res.pickStation <= RADIO_OFF) g_pendingWheelStation = res.pickStation;
        if (res.volumeDeltaPct != 0) g_pendingVolDelta += res.volumeDeltaPct;
    }

private:
    static void Reset() {
        g_drivers.clear();
        ResetCabin();
        radio_stream::Reset();
    }

    // An arrest ends this ride, but other players' stations and world emitters still belong to the session.
    static void ResetCabin() {
        g_sentTo.clear();
        g_sent = {};
        g_pending = g_pendingSync = g_unproven = false;
        g_playTrackMs = 0;
        g_fixedTrack = -1;
        g_toldUserTracks = g_toldButtons = false;
        g_streamingUserTracks = g_shownStreamHud = false;
        g_userTracksStartMs = 0;
        g_rideCar = nullptr;
        g_drivenVeh = nullptr;
        g_drivenHandle = -1;
        g_drivenNetId = 0;
        g_drivenStation = RADIO_OFF;
        g_drivenTrack = -1;
        g_drivenPlayTime = 0;
        g_drivenRadioOffMs = 0;
        g_drivenParkedStarted = false;
        g_sentUserTitleVeh = 0;
        g_sentUserTitle.clear();
        g_adopt = {};
        g_pendingLocal = false;
        g_lastCarHandle = -1;
        g_handoffVeh = nullptr;
        g_handoffNetId = 0;
        CancelEntryFade();
        g_hudStation = -1;
        g_hudTrack = -1;
        g_hudSubtitle.clear();
        g_hudInCar = g_hudScrolling = false;
        g_sentVolVeh = 0;
        g_sentVolPct = -1;
        g_pendingWheelStation = -1;
        g_pendingVolDelta = 0;
        radio_hud::CloseWheel();
        radio_hud::Hide();
    }
};

SharedRadio g_radio;
struct Reg {
    Reg() { core::RegisterModule(&g_radio); }
} g_reg;
}  // namespace

bool radio::HandleVolumeScroll(int direction) {
    if (!core::IsPlayerReady() || PlayerDown() || !IsForeground() || MenuActive() || core::InterfaceHidden() ||
        ui::In().KeyboardCaptured() || ui::TheChat().IsOpen() || radio_hud::WheelOpen() || !CarRadio() ||
        !FindPlayerPed(0)->VehicleIfIn() || RemoteDriver()) return false;
    g_pendingVolDelta += direction * 10;
    return true;
}

}  // namespace coop
