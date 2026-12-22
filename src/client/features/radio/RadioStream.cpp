// Live car radio audio streaming, 3D proximity playback, NPC car radios, and lingering parked car radios.
//
// 1. Live driver capture (G_RADIO_AUDIO):
//    Mirrors CAEStreamingChannel's 0xC0000 DirectSound circular buffer (FillBuffer 0x4F1E20 / Service 0x4F2550)
//    and reads GetCurrentPosition on CAEStreamThread to capture clean stereo PCM at the exact playback cursor.
//    Encoded with QOA: 24 kHz stereo (~21 KB/s) for passengers on User Track Player, 16 kHz mono (~8 KB/s)
//    for exterior proximity listeners.
//
// 2. Local world vehicle emitters (NPC cars & lingering parked cars, synced via G_RADIO_WORLD):
//    Decodes GTA SA's audio\STREAMS\* Ogg Vorbis archives directly via LocalRadioDecoder (vorbisFile.dll)
//    for up to 3 nearest vehicles simultaneously—zero audio network bandwidth for standard stations!
//    NPC cars are deterministically chosen from their shared netId (and synced by owner via G_RADIO_WORLD)
//    so all co-op players hear the same NPC cars playing the same songs. Exiting a car keeps its radio
//    playing for radioParkedSeconds (including local .ogg/.wav or shadow-tail fallback for User Track Player).
#include "features/radio/RadioStream.h"

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "features/radio/LocalRadioDecoder.h"
#include "features/radio/Qoa.h"
#include "features/radio/RadioCatalog.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/audio/AudioProbe.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop::radio_stream {

namespace {
using namespace game;

constexpr uint32_t kDsBufBytes = 0xC0000;
constexpr uint32_t kDsSlotBytes = 0x60000;
constexpr int8_t kStationUserTracks = 12;

constexpr uintptr_t kAudioHardware = 0xB5F8B8;  // AEAudioHardware
constexpr uintptr_t kRadioCarSettings = 0xB6B99C;  // non-null while GTA's car radio is active
constexpr int kMusicMasterScale = 0x410;        // float 0..1 (Audio menu Radio slider)
constexpr int kMusicFaderScale = 0x418;         // float 0..1 (dialogue/mission/cutscene fader)
constexpr uintptr_t kCutsceneRunning = 0xB5F851;

constexpr int kOutRate = radio_decoder::kOutRate;                 // 24000 Hz
constexpr int kOutFrameSamples = radio_decoder::kOutFrameSamples; // 480 (20 ms)
constexpr int kMonoRate = 16000;
constexpr int kMonoFrameSamples = 320;                            // 20 ms
constexpr int kOutBuffers = 8;
constexpr int kTargetInFlight = 4;                                // 80 ms hardware buffer depth
constexpr size_t kStartQueue = 4;                                 // 80 ms jitter prebuffer
constexpr size_t kMaxQueue = 14;                                  // 280 ms cap
constexpr int kMaxWorldDecoders = 3;                              // max simultaneous NPC/parked cars decoded
constexpr uint64_t kStreamAliveMs = 1500;
constexpr uint64_t kIdleCloseMs = 2500;

using StereoFrame = radio_decoder::StereoFrame;

// ---- Driver capture state (CAEStreamThread -> game thread)

std::mutex g_shadowMx;
std::array<uint8_t, kDsBufBytes> g_shadow{};
uint32_t g_shadowRate = 32000;
bool g_shadowValid = false;
bool g_filledPrepare = false;
int g_filledServiceSlot = -1;
bool g_capHaveCursor = false;
uint32_t g_playCursor = 0;
int g_prevCapMode = CAPTURE_OFF;
double g_resamplePhase = 0.0;
int16_t g_prevInL = 0, g_prevInR = 0;
std::vector<int16_t> g_capAccum;

struct CapFrame {
    int mode = CAPTURE_OFF;
    uint16_t vehNetId = 0;
    int8_t station = 13;
    uint8_t mask = 0;
    std::vector<int16_t> pcm;
};

std::mutex g_capMx;
std::deque<CapFrame> g_capQueue;

std::atomic<int> g_capMode{CAPTURE_OFF};
std::atomic<uint8_t> g_txMask{0};
std::atomic<uint16_t> g_txVeh{0};
std::atomic<int8_t> g_txStation{13};
uint16_t g_txSeq = 0;
int g_txEncMode = CAPTURE_OFF;
qoa::EncoderState g_txEnc;

void ReadShadowSampleLocked(uint32_t frameIdx, int16_t& l, int16_t& r) {
    uint32_t off = (frameIdx % (kDsBufBytes / 4)) * 4;
    memcpy(&l, g_shadow.data() + off, 2);
    memcpy(&r, g_shadow.data() + off + 2, 2);
}

void CaptureSliceLocked(uint32_t startByte, uint32_t deltaBytes, uint32_t srcRate, int mode) {
    uint32_t startFrame = startByte / 4;
    uint32_t inFrames = deltaBytes / 4;
    if (inFrames == 0) return;

    int dstRate = (mode == CAPTURE_STEREO_24K) ? kOutRate : kMonoRate;
    int dstCh = (mode == CAPTURE_STEREO_24K) ? 2 : 1;
    int frameNeed = (mode == CAPTURE_STEREO_24K) ? (kOutFrameSamples * 2) : kMonoFrameSamples;
    double step = (double)srcRate / (double)dstRate;

    double pos = std::max(g_resamplePhase, -1.0);
    while (pos < (double)inFrames - 1.0) {
        int idx0 = (int)std::floor(pos);
        double frac = pos - (double)idx0;
        int16_t l0, r0, l1, r1;
        if (idx0 < 0) {
            l0 = g_prevInL;
            r0 = g_prevInR;
        } else {
            ReadShadowSampleLocked(startFrame + (uint32_t)idx0, l0, r0);
        }
        ReadShadowSampleLocked(startFrame + (uint32_t)(idx0 + 1), l1, r1);
        double lf = l0 + (l1 - l0) * frac;
        double rf = r0 + (r1 - r0) * frac;
        if (dstCh == 2) {
            g_capAccum.push_back((int16_t)std::clamp((int)std::lrint(lf), -32768, 32767));
            g_capAccum.push_back((int16_t)std::clamp((int)std::lrint(rf), -32768, 32767));
        } else {
            double mf = 0.5 * (lf + rf);
            g_capAccum.push_back((int16_t)std::clamp((int)std::lrint(mf), -32768, 32767));
        }
        if ((int)g_capAccum.size() >= frameNeed) {
            CapFrame cf;
            cf.mode = mode;
            cf.vehNetId = g_txVeh.load(std::memory_order_relaxed);
            cf.station = g_txStation.load(std::memory_order_relaxed);
            cf.mask = g_txMask.load(std::memory_order_relaxed);
            cf.pcm.assign(g_capAccum.begin(), g_capAccum.begin() + frameNeed);
            g_capAccum.erase(g_capAccum.begin(), g_capAccum.begin() + frameNeed);
            std::lock_guard<std::mutex> lock(g_capMx);
            g_capQueue.push_back(std::move(cf));
            while (g_capQueue.size() > 12) g_capQueue.pop_front();
        }
        pos += step;
    }
    ReadShadowSampleLocked(startFrame + inFrames - 1, g_prevInL, g_prevInR);
    g_resamplePhase = pos - (double)inFrames;
}

// Extracts the already-decoded future PCM ahead of the play cursor in g_shadow (typically ~3-4 s)
// resampled to 24 kHz stereo with a smooth fade-out—fallback for parked MP3/WMA User Tracks.
std::vector<int16_t> SnapshotShadowTail24k() {
    std::lock_guard<std::mutex> lock(g_shadowMx);
    if (!g_shadowValid || g_shadowRate < 8000 || g_shadowRate > 96000) return {};

    // Available valid unread data ahead of play cursor: up to one full half-buffer (0x60000 bytes).
    uint32_t startByte = g_playCursor % kDsBufBytes;
    uint32_t inFrames = kDsSlotBytes / 4;
    double step = (double)g_shadowRate / (double)kOutRate;
    uint32_t outFrames = (uint32_t)((double)(inFrames - 1) / step);
    if (outFrames < (uint32_t)kOutFrameSamples) return {};

    std::vector<int16_t> out((size_t)outFrames * 2);
    uint32_t startFrame = startByte / 4;
    for (uint32_t i = 0; i < outFrames; ++i) {
        double pos = (double)i * step;
        uint32_t idx = (uint32_t)pos;
        double frac = pos - (double)idx;
        int16_t l0, r0, l1, r1;
        ReadShadowSampleLocked(startFrame + idx, l0, r0);
        ReadShadowSampleLocked(startFrame + idx + 1, l1, r1);
        double fade = 1.0;
        uint32_t remain = outFrames - 1 - i;
        if (remain < (uint32_t)(kOutRate * 4 / 5)) {  // smooth 0.8 s fade-out at end of buffer
            fade = (double)remain / (double)(kOutRate * 4 / 5);
        }
        int l = (int)std::lrint((l0 + (l1 - l0) * frac) * fade);
        int r = (int)std::lrint((r0 + (r1 - r0) * frac) * fade);
        out[(size_t)i * 2] = (int16_t)std::clamp(l, -32768, 32767);
        out[(size_t)i * 2 + 1] = (int16_t)std::clamp(r, -32768, 32767);
    }
    return out;
}

// ---- CAEStreamingChannel hooks (all invoked on CAEStreamThread)

using FillBufferFn = uint32_t(__fastcall*)(void*, void*, void*, uint32_t);
FillBufferFn g_origFillBuffer = nullptr;
uint32_t __fastcall HookFillBuffer(void* channel, void* edx, void* buffer, uint32_t size) {
    uint32_t got = g_origFillBuffer(channel, edx, buffer, size);
    if (!buffer || size == 0) return got;
    std::lock_guard<std::mutex> lock(g_shadowMx);
    if (size == kDsBufBytes) {
        uint32_t n = std::min(got, kDsBufBytes);
        if (n) memcpy(g_shadow.data(), buffer, n);
        if (n < kDsBufBytes) memset(g_shadow.data() + n, 0, kDsBufBytes - n);
        g_filledPrepare = true;
    } else if (size == kDsSlotBytes) {
        uint8_t slot = Field<uint8_t>(channel, 0x66) & 1;
        uint32_t base = (uint32_t)slot * kDsSlotBytes;
        uint32_t n = std::min(got, kDsSlotBytes);
        if (n) memcpy(g_shadow.data() + base, buffer, n);
        if (n < kDsSlotBytes) memset(g_shadow.data() + base + n, 0, kDsSlotBytes - n);
        g_filledServiceSlot = (int)slot;
    }
    return got;
}

using StreamServiceFn = void(__fastcall*)(void*, void*);
StreamServiceFn g_origStreamService = nullptr;
void __fastcall HookStreamService(void* channel, void* edx) {
    uint8_t oldSlot = Field<uint8_t>(channel, 0x66);
    g_filledServiceSlot = -1;
    g_origStreamService(channel, edx);

    uint8_t newSlot = Field<uint8_t>(channel, 0x66);
    if (newSlot != oldSlot && g_filledServiceSlot != (int)(oldSlot & 1)) {
        std::lock_guard<std::mutex> lock(g_shadowMx);
        memset(g_shadow.data() + (uint32_t)(oldSlot & 1) * kDsSlotBytes, 0, kDsSlotBytes);
    }

    void* dsBuf = Field<void*>(channel, 0x08);
    uint32_t playStatus = Field<uint32_t>(channel, 0x5C);
    int32_t state = Field<int32_t>(channel, 0x60074);
    uint32_t rate = Field<uint32_t>(channel, 0x40);
    if (!dsBuf || !(playStatus & 1u) || (state != -3 && state != -4 && state != -1) || rate < 8000 || rate > 96000) {
        g_capHaveCursor = false;
        return;
    }

    using GetCurPosFn = long(__stdcall*)(void*, uint32_t*, uint32_t*);
    void** vt = *(void***)dsBuf;
    uint32_t playPos = 0;
    if (!vt || reinterpret_cast<GetCurPosFn>(vt[4])(dsBuf, &playPos, nullptr) < 0) return;
    playPos = (playPos & ~3u) % kDsBufBytes;

    std::lock_guard<std::mutex> lock(g_shadowMx);
    g_shadowRate = rate;
    int mode = g_capMode.load(std::memory_order_acquire);
    if (mode == CAPTURE_OFF || !g_shadowValid) {
        g_playCursor = playPos;  // keep playCursor fresh for SnapshotShadowTail24k()
        g_capHaveCursor = false;
        return;
    }

    if (!g_capHaveCursor || mode != g_prevCapMode) {
        g_playCursor = playPos;
        g_capHaveCursor = true;
        g_prevCapMode = mode;
        g_resamplePhase = 0.0;
        g_capAccum.clear();
        ReadShadowSampleLocked(playPos / 4, g_prevInL, g_prevInR);
        return;
    }

    uint32_t delta = (playPos + kDsBufBytes - g_playCursor) % kDsBufBytes;
    if (delta == 0) return;
    if (delta > kDsSlotBytes / 2) {
        g_playCursor = playPos;
        g_resamplePhase = 0.0;
        g_capAccum.clear();
        ReadShadowSampleLocked(playPos / 4, g_prevInL, g_prevInR);
        return;
    }

    CaptureSliceLocked(g_playCursor, delta, rate, mode);
    g_playCursor = playPos;
}

using StreamDtorFn = void(__fastcall*)(void*, void*);
StreamDtorFn g_origStreamDtor = nullptr;
void __fastcall HookStreamDtor(void* channel, void* edx) {
    {
        std::lock_guard<std::mutex> lock(g_shadowMx);
        g_shadowValid = false;
    }
    g_capHaveCursor = false;
    g_origStreamDtor(channel, edx);
}

// ---- Spatial & audio helpers

struct SpatialParams {
    float gainL = 0.0f;
    float gainR = 0.0f;
    float lpAlphaL = 1.0f;   // per-ear low-pass (distance rolloff + rear pinna + head-shadowing)
    float lpAlphaR = 1.0f;
    float stereoMix = 0.0f;  // 0 = mono exterior, 1 = full stereo cabin
    float itdSamples = 0.0f; // interaural time difference (-13..+13 samples at 24 kHz; >0 = right leads)
    float pitchScale = 1.0f; // subtle Doppler shift for moving vehicles
};

struct DspState {
    float gainL = 0.0f;
    float gainR = 0.0f;
    float lpAlphaL = 1.0f;
    float lpAlphaR = 1.0f;
    float stereoMix = 0.0f;
    float itdSamples = 0.0f;
    float pitch = 1.0f;
    float lpL = 0.0f;
    float lpR = 0.0f;
    float delayBuf[16] = {};
    int delayPos = 0;
    bool init = false;
    bool fastAttack = false;   // quick 20 ms ramp on car-exit handoff so there is no dip
    bool fastFadeOut = false;  // crisp 35 ms fade-out on cabin handoff so two copies of the same track don't echo
};

// Matches GTA SA's native car radio baseline (-4.0 dB in CAERadioTrackManager::UpdateRadioVolumes @ 0x4EA01D).
constexpr float kCabinGain = 0.631f;

CVehicle* EnteringVehicle(CPlayerPed* me) {
    if (!me || me->InVehicle()) return nullptr;
    void* task = nullptr;
    int tt = ActivePrimaryTaskType(me, &task);
    // 700/701 = TASK_COMPLEX_ENTER_CAR_AS_PASSENGER/DRIVER, 712/713 = ..._TIMED (used by G key & scripts)
    if ((tt == 700 || tt == 701 || tt == 712 || tt == 713) && task) {
        return Field<CVehicle*>(task, 0x0C);
    }
    return nullptr;
}

WAVEFORMATEX Format24kStereo() {
    WAVEFORMATEX f{};
    f.wFormatTag = WAVE_FORMAT_PCM;
    f.nChannels = 2;
    f.nSamplesPerSec = kOutRate;
    f.wBitsPerSample = 16;
    f.nBlockAlign = 4;
    f.nAvgBytesPerSec = kOutRate * 4;
    return f;
}

StereoFrame Upsample16kMonoTo24kStereo(const int16_t* in, int16_t& prevSample) {
    StereoFrame out{};
    for (int i = 0; i < kOutFrameSamples; ++i) {
        int num = (i + 1) * 2;
        int q = num / 3;
        int r = num % 3;
        int idx0 = q - 1;
        int16_t s0 = idx0 < 0 ? prevSample : in[idx0];
        int val;
        if (r == 0) {
            val = s0;
        } else {
            int16_t s1 = (idx0 + 1 < kMonoFrameSamples) ? in[idx0 + 1] : s0;
            val = (s0 * (3 - r) + s1 * r + 1) / 3;
        }
        int16_t s = (int16_t)std::clamp(val, -32768, 32767);
        out[(size_t)i * 2] = s;
        out[(size_t)i * 2 + 1] = s;
    }
    prevSample = in[kMonoFrameSamples - 1];
    return out;
}

// Downsample 480 frames (24 kHz stereo) -> 320 samples (16 kHz mono) for streaming parked User Tracks.
std::vector<int16_t> Downsample24kStereoTo16kMono(const StereoFrame& fr) {
    std::vector<int16_t> out(kMonoFrameSamples);
    for (int i = 0; i < kMonoFrameSamples; ++i) {
        // 3/2 ratio: i * 1.5
        int idx = (i * 3) / 2;
        if ((i & 1) == 0) {
            int m = ((int)fr[(size_t)idx * 2] + (int)fr[(size_t)idx * 2 + 1]) / 2;
            out[(size_t)i] = (int16_t)m;
        } else {
            int idx1 = std::min(idx + 1, kOutFrameSamples - 1);
            int m0 = ((int)fr[(size_t)idx * 2] + (int)fr[(size_t)idx * 2 + 1]) / 2;
            int m1 = ((int)fr[(size_t)idx1 * 2] + (int)fr[(size_t)idx1 * 2 + 1]) / 2;
            out[(size_t)i] = (int16_t)((m0 + m1) / 2);
        }
    }
    return out;
}

float LowPassAlpha(float cutoffHz) {
    if (cutoffHz <= 0.0f || cutoffHz >= kOutRate * 0.45f) return 1.0f;
    return 1.0f - std::exp(-6.2831853f * cutoffHz / (float)kOutRate);
}

bool IsOpenVehicle(CVehicle* v) {
    if (!v) return false;
    int sc = v->VehicleSubClass();
    return sc == VEHICLE_TYPE_BIKE || sc == VEHICLE_TYPE_BMX || sc == VEHICLE_TYPE_QUAD || sc == VEHICLE_TYPE_BOAT ||
           sc == VEHICLE_TYPE_HELI;
}

bool IsEmergencyModel(int model) {
    switch (model) {
        case 407: case 416: case 427: case 432: case 433: case 490:
        case 523: case 528: case 544: case 596: case 597: case 598:
        case 599: case 601:
            return true;
        default:
            return false;
    }
}

bool IsCivilianRadioVehicle(CVehicle* v) {
    if (!v) return false;
    int sc = v->VehicleSubClass();
    if (sc != VEHICLE_TYPE_AUTOMOBILE && sc != VEHICLE_TYPE_MTRUCK && sc != VEHICLE_TYPE_BIKE && sc != VEHICLE_TYPE_QUAD)
        return false;
    if (IsEmergencyModel(v->ModelIndex()) || v->SirenOn()) return false;
    return true;
}

// Lowriders, street racers, muscle cars, sports cars, and convertibles are much more likely to bump loud stereos.
bool IsBoomingCarModel(int model) {
    switch (model) {
        case 402: case 411: case 412: case 415: case 429: case 439: case 451: case 475: case 477: case 480:
        case 496: case 506: case 533: case 534: case 535: case 536: case 541: case 542: case 549: case 555:
        case 558: case 559: case 560: case 561: case 562: case 565: case 566: case 567: case 575: case 576:
        case 587: case 589: case 603:
            return true;
        default:
            return false;
    }
}

uint32_t HashU32(uint32_t x);

// Deterministic per-car NPC stereo loudness (0.45 .. 1.35), weighted by vehicle class.
float NpcCarVolume(int model, uint32_t seed) {
    float u = (float)(HashU32(seed ^ 0xB00B5123u) % 1000u) / 1000.0f;
    if (IsBoomingCarModel(model)) {
        return 0.75f + u * 0.60f;  // 75% .. 135% (frequent loud cruisers)
    }
    return 0.45f + u * 0.55f;      // 45% .. 100% (mostly subtle/normal everyday traffic)
}

// GTA handles survive ownership/net ID changes and distinguish reused pool slots.
std::map<int, int> g_carVolumes;
struct PendingVolume {
    int pct;
    uint64_t expiresMs;
};
std::map<uint16_t, PendingVolume> g_pendingVolumes;  // volume arrived before the mirror

float BaseMusicVolume() {
    if (!core::IsPlayerReady()) return 0.0f;
    if (Ref<uint8_t>(kCutsceneRunning) != 0) return 0.0f;
    if (Ref<uint8_t>(addr::UserPause) || Ref<uint8_t>(addr::CodePause)) return 0.0f;
    if (!IsForeground() && !Cfg().runInBackground) return 0.0f;
    float master = std::clamp(Ref<float>(kAudioHardware + kMusicMasterScale), 0.0f, 1.0f);
    float fader = std::clamp(Ref<float>(kAudioHardware + kMusicFaderScale), 0.0f, 1.0f);
    return master * fader * Cfg().radioStreamVolume * kCabinGain;
}

SpatialParams ComputeExteriorSpatial(const CVector& srcPos, int srcArea, CVehicle* srcVeh, float baseVol,
                                     float volumeMult = 1.0f, bool doorOpen = false) {
    SpatialParams sp{};
    if (baseVol <= 0.001f) return sp;
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || srcArea != me->AreaCode()) return sp;

    CVector camPos = cam::Source();
    CVector delta = srcPos - camPos;
    float distCam = delta.Length();
    float distPed = (srcPos - me->GetPosition()).Length();
    // Blend near-field distance toward CJ so standing right at the car door reaches full near-field level
    // instead of staying artificially quiet because the 3rd-person camera hangs 4-6 m behind CJ.
    float effDist = std::min(distCam, distPed + 1.0f);
    // Louder booming stereos carry slightly further; quiet sedans stay localized right by their windows.
    float maxRange = Cfg().radioProximityRange * std::clamp(0.70f + 0.30f * volumeMult, 0.45f, 1.25f);
    if (volumeMult <= 0.001f || effDist >= maxRange) return sp;

    // Realistic steep inverse-square near-field rolloff with smooth zero-taper at maxRange:
    // the nearest car stands out sharply from background traffic across the street.
    float d = std::max(effDist - 2.5f, 0.0f);
    float norm = std::clamp(d / std::max(maxRange - 2.5f, 1.0f), 0.0f, 1.0f);
    float atten = (1.0f / (1.0f + 0.045f * d * d)) * (1.0f - norm) * (1.0f - norm);

    // As CJ opens the door and climbs into this car, smoothly open up exterior acoustics toward cabin level.
    bool entering = !doorOpen && srcVeh && srcVeh == EnteringVehicle(me) && distPed < 3.8f;
    bool openNow = doorOpen || entering;
    bool srcOpen = openNow || IsOpenVehicle(srcVeh);

    float extScale = (srcOpen ? 0.96f : 0.76f) * volumeMult;
    // Distance-dependent air/cabin low-pass: warm & clear right next to the car, darker bass thump further away.
    float cutoff = openNow   ? 10000.0f
                   : srcOpen ? std::max(5500.0f / (1.0f + 0.14f * d), 900.0f)
                             : std::max(1800.0f / (1.0f + 0.16f * d), 320.0f);
    float stereo = openNow ? 0.85f : (srcOpen ? 0.25f : 0.0f);

    CVehicle* myVeh = me->VehicleIfIn();
    if (!openNow && myVeh && myVeh != srcVeh && !IsOpenVehicle(myVeh)) {
        extScale *= 0.45f;
        cutoff = std::min(cutoff, 700.0f);
        stereo = 0.0f;
    }

    CVector front = cam::Front();
    CVector up = cam::Up();
    CVector right{front.y * up.z - front.z * up.y, front.z * up.x - front.x * up.z, front.x * up.y - front.y * up.x};
    float rightLen = right.Length();
    float frontLen = front.Length();

    float panRight = 0.0f;
    float dotFront = 1.0f;
    if (distCam > 0.5f) {
        if (rightLen > 1e-4f) {
            panRight = std::clamp((delta.x * right.x + delta.y * right.y + delta.z * right.z) / (distCam * rightLen),
                                  -1.0f, 1.0f);
        }
        if (frontLen > 1e-4f) {
            dotFront = std::clamp((delta.x * front.x + delta.y * front.y + delta.z * front.z) / (distCam * frontLen),
                                  -1.0f, 1.0f);
        }
    }

    // Front-vs-back pinna shading: turning the camera toward the car brightens and focuses it;
    // cars behind you sound naturally darker and slightly softer so you can pinpoint direction immediately.
    if (!openNow) {
        float front01 = 0.5f * (dotFront + 1.0f);  // 0 = directly behind, 1 = directly ahead
        cutoff *= (0.58f + 0.42f * front01);
        atten *= (0.76f + 0.24f * front01);
    }

    // Strong constant-power stereo panning (unity at center) + far-ear head-shadowing + ITD (up to 0.54 ms).
    float pan = panRight * (openNow ? 0.20f : 0.94f);
    float angle = (pan + 1.0f) * 0.78539816f;
    float panL = std::cos(angle) * 1.41421356f;
    float panR = std::sin(angle) * 1.41421356f;

    float cutoffL = cutoff;
    float cutoffR = cutoff;
    if (!openNow) {
        if (panRight > 0.0f) cutoffL *= (1.0f - 0.45f * panRight);
        if (panRight < 0.0f) cutoffR *= (1.0f + 0.45f * panRight);
        sp.itdSamples = panRight * 13.0f;  // ~0.54 ms max interaural delay at 24 kHz
    }

    // Subtle Doppler pitch shift on moving vehicles so passing cars sound unmistakable.
    sp.pitchScale = 1.0f;
    if (srcVeh && !openNow && distCam > 0.5f) {
        CVector relVel = (srcVeh->MoveSpeed() - me->MoveSpeed()) * 50.0f;  // GTA units/frame -> m/s
        float radialMps = (relVel.x * delta.x + relVel.y * delta.y + relVel.z * delta.z) / distCam;
        sp.pitchScale = std::clamp(343.0f / (343.0f + radialMps * 0.75f), 0.90f, 1.12f);
    }

    float g = baseVol * atten * extScale;
    sp.gainL = g * panL;
    sp.gainR = g * panR;
    sp.lpAlphaL = LowPassAlpha(cutoffL);
    sp.lpAlphaR = LowPassAlpha(cutoffR);
    sp.stereoMix = stereo;
    return sp;
}

SpatialParams ComputeRemoteSpatial(uint8_t senderId, uint16_t vehNetId, int8_t station, float baseVol) {
    SpatialParams sp{};
    if (!Cfg().radioStream || baseVol <= 0.001f) return sp;
    CPlayerPed* me = FindPlayerPed(0);
    if (!me) return sp;

    CVehicle* myVeh = me->VehicleIfIn();
    NetVehicle* myNv = myVeh ? Vehicles::Instance().Find(myVeh) : nullptr;
    bool sameCar = myNv && myNv->netId == vehNetId;

    NetVehicle* nv = Vehicles::Instance().Find(vehNetId);
    float carVol = nv ? CarVolumePct(nv->handle) / 100.0f : 1.0f;
    if (auto it = g_pendingVolumes.find(vehNetId); it != g_pendingVolumes.end())
        carVol = it->second.pct / 100.0f;
    if (carVol <= 0.001f) return sp;

    if (sameCar) {
        if (myVeh->Driver() == me) return sp;
        if (station != kStationUserTracks) {
            // Standard station as passenger: keep the exterior stream playing smoothly at open-door level
            // until GTA's native radio actually finishes loading & tuning to the driver's station, then hand off!
            bool nativeReady = Ref<uint8_t*>(kRadioCarSettings) != nullptr &&
                               Field<int32_t>((void*)0x8CB6F8, 0x68) == 2 &&
                               Field<int8_t>((void*)0x8CB6F8, 0xC4 + 0x25) == station;
            if (nativeReady) return sp;
            float g = baseVol * carVol * 0.96f;
            sp.gainL = g;
            sp.gainR = g;
            float a = LowPassAlpha(10000.0f);
            sp.lpAlphaL = a;
            sp.lpAlphaR = a;
            sp.stereoMix = 0.85f;
            return sp;
        }
        float g = baseVol * carVol;
        sp.gainL = g;
        sp.gainR = g;
        sp.lpAlphaL = 1.0f;
        sp.lpAlphaR = 1.0f;
        sp.stereoMix = 1.0f;
        return sp;
    }

    if (!Cfg().radioProximity) return sp;

    CVehicle* srcVeh = (nv && Vehicles::Alive(*nv)) ? nv->veh : nullptr;
    CVector srcPos{};
    int srcArea = 0;
    if (srcVeh) {
        srcPos = srcVeh->GetPosition();
        srcArea = srcVeh->AreaCode();
    } else if (RemotePlayer* rp = Players::Instance().Get(senderId); rp && rp->hasState) {
        srcPos = rp->state.pos;
        srcArea = rp->state.area;
    } else {
        return sp;
    }
    return ComputeExteriorSpatial(srcPos, srcArea, srcVeh, baseVol, carVol);
}

// ---- Remote player streams (G_RADIO_AUDIO)

struct RxStream {
    uint16_t vehNetId = 0;
    int8_t station = 13;
    uint16_t lastSeq = 0;
    bool hasSeq = false;
    uint64_t lastRecvMs = 0;
    int16_t upPrev = 0;

    std::deque<StereoFrame> queue;
    SpatialParams target;
    bool gone = false;

    bool playing = false;
    DspState dsp;
};

// ---- Local world vehicle emitters (NPC cars + lingering parked cars)

struct WorldEmitter {
    uint32_t key = 0;         // netId if networked, else 0x80000000 | vehHandle
    uint16_t vehNetId = 0;
    int vehHandle = -1;
    bool parked = false;
    bool exiting = false;         // local driver is mid-exit animation (GTA already stopped car radio)
    bool handingOff = false;      // local driver just entered; keep exterior playing until GTA radio starts
    bool fadingOut = false;       // smoothly fading out to 0 before retirement (crossfade into cabin radio)
    bool localUserTrack = false;  // parked User Track Player car we also stream to nearby partners
    int8_t station = 13;
    int32_t trackId = -1;
    int32_t startOffsetMs = 0;
    uint64_t startedMs = 0;
    int32_t lastDecodedMs = -1;
    uint64_t lastDecodedAtMs = 0;
    int32_t durationMs = 0;
    float carVolume = 1.0f;       // per-car stereo loudness (0.0 .. 1.35)
    uint64_t expiresMs = 0;       // 0 = indefinite (NPC car until out of range)
    uint8_t streamMask = 0;       // nearby peers to forward parked User Track mono frames to

    SpatialParams target;
    bool active = false;          // currently selected among top kMaxWorldDecoders
    bool gone = false;
    uint32_t nextTrackSeed = 1;

    // Audio thread private decoder & DSP state:
    std::unique_ptr<radio_decoder::StreamPlayer> player;
    bool pendingOpen = false;
    std::wstring pendingLocalFile;
    std::vector<int16_t> pendingPcmBuf;
    DspState dsp;
};

// Synced remote metadata for NPC / parked vehicles received via G_RADIO_WORLD.
struct SyncedWorldRadio {
    bool parked = false;
    int8_t station = 13;
    int32_t trackId = -1;
    int32_t offsetMs = 0;
    float carVolume = 1.0f;
    uint64_t recvMs = 0;
    uint64_t expiresMs = 0;
};

struct RemoteTitle {
    uint16_t vehNetId = 0;
    std::string title;
    uint64_t recvMs = 0;
};

std::mutex g_mixMx;
std::map<uint8_t, RxStream> g_rx;
std::map<uint32_t, WorldEmitter> g_world;

// Game-thread only world tracking:
std::map<uint16_t, SyncedWorldRadio> g_syncedWorld;
std::set<uint16_t> g_announcedNpc;
std::map<uint8_t, RemoteTitle> g_remoteTitles;

std::atomic<bool> g_threadStarted{false};
std::atomic<int> g_audioOk{0};

uint32_t HashU32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

uint32_t VehicleKey(CVehicle* v, uint16_t netId) {
    if (netId != 0) return (uint32_t)netId;
    return 0x80000000u | (uint32_t)GetVehicleRef(v);
}

void SendWorldRadio(uint8_t op, uint16_t vehNetId, int8_t station = 13, int32_t trackId = -1, int32_t offsetMs = 0,
                    uint16_t ttlSec = 0, int volPct = 100) {
    if (!Net().Online() || vehNetId == 0) return;
    Writer w(proto::G_RADIO_WORLD);
    w.U8(op);
    w.U16(vehNetId);
    if (op == 1 || op == 2) {
        w.I8(station);
        w.I32(trackId);
        w.I32(offsetMs);
        w.U16(ttlSec);
        w.U8((uint8_t)std::clamp(volPct, 0, 135));
    }
    Net().Send(proto::CH_RELIABLE, w);
}

void ApplyDspAndMix(const StereoFrame& fr, const SpatialParams& target, DspState& dsp, float* mixL, float* mixR) {
    if (!dsp.init) {
        dsp.lpAlphaL = target.lpAlphaL;
        dsp.lpAlphaR = target.lpAlphaR;
        dsp.stereoMix = target.stereoMix;
        dsp.itdSamples = target.itdSamples;
        dsp.init = true;
    }

    // Per-sample exponential smoothing at 24 kHz:
    //   gain up:   tau ~ 120 ms (smooth door opening / entry bloom; fast 20 ms ramp on car-exit handoff)
    //   gain down: tau ~ 150 ms (butter-smooth fade; crisp 35 ms fade-out on cabin handoff)
    //   LP / stereo / ITD: tau ~ 110 ms (responsive 3D localization as you turn the camera)
    constexpr float kGainUp = 0.000347f;
    constexpr float kGainFast = 0.0045f;      // ~10 ms tau -> reaches 90% in 20 ms, zero click on exit handoff
    constexpr float kGainDown = 0.000278f;
    constexpr float kGainFastOut = 0.0035f;   // ~12 ms tau -> fades below 5% in 35 ms (no double-track echo)
    constexpr float kParamSlew = 0.000380f;

    float gL = dsp.gainL, gR = dsp.gainR;
    float aL = dsp.lpAlphaL, aR = dsp.lpAlphaR, sm = dsp.stereoMix, itd = dsp.itdSamples;
    float lpL = dsp.lpL, lpR = dsp.lpR;
    float tgL = target.gainL, tgR = target.gainR;
    float taL = target.lpAlphaL, taR = target.lpAlphaR, tsm = target.stereoMix, titd = target.itdSamples;
    float cL = (tgL > gL) ? (dsp.fastAttack ? kGainFast : kGainUp) : (dsp.fastFadeOut ? kGainFastOut : kGainDown);
    float cR = (tgR > gR) ? (dsp.fastAttack ? kGainFast : kGainUp) : (dsp.fastFadeOut ? kGainFastOut : kGainDown);
    int dPos = dsp.delayPos;

    auto readDelay = [&](float lag) -> float {
        lag = std::clamp(lag, 0.0f, 14.0f);
        int i0 = (int)lag;
        float frac = lag - (float)i0;
        float s0 = dsp.delayBuf[(dPos - i0) & 15];
        float s1 = dsp.delayBuf[(dPos - i0 - 1) & 15];
        return s0 + (s1 - s0) * frac;
    };

    for (int i = 0; i < kOutFrameSamples; ++i) {
        gL += (tgL - gL) * cL;
        gR += (tgR - gR) * cR;
        aL += (taL - aL) * kParamSlew;
        aR += (taR - aR) * kParamSlew;
        sm += (tsm - sm) * kParamSlew;
        itd += (titd - itd) * kParamSlew;

        float sL = (float)fr[(size_t)i * 2];
        float sR = (float)fr[(size_t)i * 2 + 1];
        float m = 0.5f * (sL + sR);
        dPos = (dPos + 1) & 15;
        dsp.delayBuf[dPos] = m;

        // Interaural time difference on the exterior mono component (vanishes smoothly as stereoMix -> 1).
        float effItd = itd * (1.0f - sm);
        float mL = (effItd > 0.01f) ? readDelay(effItd) : m;
        float mR = (effItd < -0.01f) ? readDelay(-effItd) : m;

        float inL = mL + (sL - mL) * sm;
        float inR = mR + (sR - mR) * sm;

        lpL += aL * (inL - lpL);
        lpR += aR * (inR - lpR);
        mixL[i] += lpL * gL;
        mixR[i] += lpR * gR;
    }

    dsp.gainL = gL;
    dsp.gainR = gR;
    dsp.lpAlphaL = aL;
    dsp.lpAlphaR = aR;
    dsp.stereoMix = sm;
    dsp.itdSamples = itd;
    dsp.lpL = lpL;
    dsp.lpR = lpR;
    dsp.delayPos = dPos;
    if (dsp.fastAttack && gL >= tgL * 0.90f && gR >= tgR * 0.90f) {
        dsp.fastAttack = false;
    }
}

void MixerLoop() {
    g_audioOk = audio::ProbeWinMM() ? 1 : -1;
    if (g_audioOk <= 0) return;

    HWAVEOUT out = nullptr;
    WAVEHDR hdr[kOutBuffers] = {};
    int16_t buf[kOutBuffers][kOutFrameSamples * 2] = {};
    uint64_t idleSinceMs = 0;

    auto closeOut = [&] {
        if (!out) return;
        waveOutReset(out);
        for (WAVEHDR& h : hdr)
            if (h.dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(out, &h, sizeof(h));
        waveOutClose(out);
        out = nullptr;
    };

    while (true) {
        Sleep(5);

        int inFlight = 0;
        if (out) {
            for (WAVEHDR& h : hdr)
                if (!(h.dwFlags & WHDR_DONE)) ++inFlight;
        }

        int toWrite = out ? std::max(0, kTargetInFlight - inFlight) : kTargetInFlight;
        std::vector<StereoFrame> mixed;

        {
            std::lock_guard<std::mutex> lock(g_mixMx);

            // Cleanup finished streams & emitters.
            for (auto it = g_rx.begin(); it != g_rx.end();) {
                if (it->second.gone && it->second.queue.empty())
                    it = g_rx.erase(it);
                else
                    ++it;
            }
            for (auto it = g_world.begin(); it != g_world.end();) {
                if (it->second.gone) {
                    if (it->second.player) it->second.player->Close();
                    it = g_world.erase(it);
                } else {
                    ++it;
                }
            }

            // Open or close local decoders for world emitters as they enter/leave active set.
            bool anyReady = false;
            for (auto& [id, st] : g_rx) {
                if (!st.playing && st.queue.size() >= kStartQueue) st.playing = true;
                if (st.playing && !st.queue.empty()) anyReady = true;
            }
            for (auto& [key, we] : g_world) {
                if (!we.active) {
                    if (we.player && we.player->IsOpen()) {
                        we.player->Close();
                        we.dsp = {};
                    }
                    continue;
                }
                if (we.pendingOpen) {
                    we.pendingOpen = false;
                    if (!we.player) we.player = std::make_unique<radio_decoder::StreamPlayer>();
                    bool ok = false;
                    if (!we.pendingLocalFile.empty()) {
                        ok = we.player->OpenLocalFile(we.pendingLocalFile, we.startOffsetMs);
                        we.pendingLocalFile.clear();
                        if (!ok && !we.pendingPcmBuf.empty()) {
                            ok = we.player->OpenPcmBuffer(std::move(we.pendingPcmBuf));
                        }
                        we.pendingPcmBuf.clear();
                    } else if (!we.pendingPcmBuf.empty()) {
                        ok = we.player->OpenPcmBuffer(std::move(we.pendingPcmBuf));
                        we.pendingPcmBuf.clear();
                    } else if (we.trackId >= 0) {
                        int32_t curOff = we.startOffsetMs + (int32_t)(NowMs() - we.startedMs);
                        ok = we.player->OpenGameTrack(we.trackId, curOff);
                    }
                    if (!ok) {
                        we.gone = true;
                        continue;
                    }
                }
                if (we.player && we.player->IsOpen()) anyReady = true;
            }

            if (anyReady && toWrite > 0) {
                for (int w = 0; w < toWrite; ++w) {
                    bool wroteAny = false;
                    float mixL[kOutFrameSamples] = {};
                    float mixR[kOutFrameSamples] = {};

                    // 1. Remote player streams (G_RADIO_AUDIO)
                    for (auto& [id, st] : g_rx) {
                        if (!st.playing) continue;
                        if (st.queue.empty()) {
                            st.playing = false;
                            st.dsp = {};
                            continue;
                        }
                        StereoFrame fr = st.queue.front();
                        st.queue.pop_front();
                        wroteAny = true;
                        ApplyDspAndMix(fr, st.target, st.dsp, mixL, mixR);
                    }

                    // 2. Local world vehicle emitters (NPC cars + lingering parked cars)
                    for (auto& [key, we] : g_world) {
                        if (!we.active || !we.player || !we.player->IsOpen()) continue;
                        we.dsp.pitch += (we.target.pitchScale - we.dsp.pitch) * 0.18f;
                        StereoFrame fr{};
                        if (!we.player->ReadFrame(fr, we.dsp.pitch)) {
                            // If a standard station track ended, seamlessly advance to another song on that station.
                            if (!we.localUserTrack && !we.fadingOut && we.station >= 1 && we.station <= 10) {
                                int32_t nextTrack =
                                    radio_catalog::PickStationSongTrackId(we.station, HashU32(we.key + we.nextTrackSeed++));
                                if (nextTrack >= 0 && we.player->OpenGameTrack(nextTrack, 0) &&
                                    we.player->ReadFrame(fr, we.dsp.pitch)) {
                                    we.trackId = nextTrack;
                                    we.startOffsetMs = 0;
                                    we.startedMs = NowMs();
                                } else {
                                    we.player->Close();
                                    if (we.parked) we.gone = true;
                                    continue;
                                }
                            } else {
                                we.player->Close();
                                if (we.parked) we.gone = true;
                                continue;
                            }
                        }
                        wroteAny = true;
                        we.lastDecodedMs = we.player->PositionMs();
                        we.lastDecodedAtMs = NowMs();
                        we.durationMs = we.player->DurationMs();
                        ApplyDspAndMix(fr, we.target, we.dsp, mixL, mixR);
                        if (we.fadingOut && we.dsp.gainL < 0.002f && we.dsp.gainR < 0.002f) {
                            we.active = false;
                            we.gone = true;
                        }

                        // If this is our parked User Track Player car and nearby co-op players are in range,
                        // queue a 16 kHz mono frame for G_RADIO_AUDIO transmission so they hear it too.
                        // Skip while live driver capture is active so two cars never interleave on one stream.
                        if (we.localUserTrack && we.streamMask && we.vehNetId &&
                            g_capMode.load(std::memory_order_relaxed) == CAPTURE_OFF) {
                            CapFrame cf;
                            cf.mode = CAPTURE_MONO_16K;
                            cf.vehNetId = we.vehNetId;
                            cf.station = kStationUserTracks;
                            cf.mask = we.streamMask;
                            cf.pcm = Downsample24kStereoTo16kMono(fr);
                            std::lock_guard<std::mutex> cLock(g_capMx);
                            g_capQueue.push_back(std::move(cf));
                            while (g_capQueue.size() > 12) g_capQueue.pop_front();
                        }
                    }

                    if (!wroteAny) break;
                    StereoFrame outFr{};
                    for (int i = 0; i < kOutFrameSamples; ++i) {
                        outFr[(size_t)i * 2] = (int16_t)std::clamp((int)std::lrint(mixL[i]), -32768, 32767);
                        outFr[(size_t)i * 2 + 1] = (int16_t)std::clamp((int)std::lrint(mixR[i]), -32768, 32767);
                    }
                    mixed.push_back(outFr);
                }
            }
        }

        if (mixed.empty()) {
            if (out && inFlight == 0) {
                uint64_t now = NowMs();
                if (!idleSinceMs)
                    idleSinceMs = now;
                else if (now - idleSinceMs > kIdleCloseMs) {
                    closeOut();
                    idleSinceMs = 0;
                }
            }
            continue;
        }
        idleSinceMs = 0;

        if (!out) {
            WAVEFORMATEX f = Format24kStereo();
            UINT dev = Cfg().speakerDevice < 0 ? WAVE_MAPPER : (UINT)Cfg().speakerDevice;
            if (waveOutOpen(&out, dev, &f, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
                out = nullptr;
                continue;
            }
            for (WAVEHDR& h : hdr) h.dwFlags = WHDR_DONE;
        }

        bool lost = false;
        size_t next = 0;
        for (int i = 0; i < kOutBuffers && next < mixed.size() && !lost; ++i) {
            WAVEHDR& h = hdr[i];
            if (!(h.dwFlags & WHDR_DONE)) continue;
            if (h.dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(out, &h, sizeof(h));
            memcpy(buf[i], mixed[next++].data(), sizeof(buf[i]));
            h = {};
            h.lpData = (LPSTR)buf[i];
            h.dwBufferLength = sizeof(buf[i]);
            waveOutPrepareHeader(out, &h, sizeof(h));
            lost = waveOutWrite(out, &h, sizeof(h)) != MMSYSERR_NOERROR;
        }
        if (lost) {
            LOGW("RadioStream: audio output stopped (device lost?): closing");
            closeOut();
        }
    }
}

void EnsureMixerThread() {
    bool expected = false;
    if (g_threadStarted.compare_exchange_strong(expected, true)) {
        std::thread(MixerLoop).detach();
    }
}

// Updates NPC and parked car emitters each frame on the game thread.
void UpdateWorldEmitters(float baseVol) {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || !core::IsPlayerReady()) return;

    if (!radio_decoder::Ready()) {
        radio_decoder::Init(Cfg().gameDir);
    }

    uint64_t now = NowMs();
    CVector camPos = cam::Source();
    int myArea = me->AreaCode();
    CVehicle* myVeh = me->VehicleIfIn();
    float maxRange = Cfg().radioProximityRange;

    // Expire stale synced records.
    for (auto it = g_syncedWorld.begin(); it != g_syncedWorld.end();) {
        if (it->second.expiresMs && now >= it->second.expiresMs)
            it = g_syncedWorld.erase(it);
        else
            ++it;
    }

    struct Candidate {
        uint32_t key;
        float dist;
        bool isNpc;
        SpatialParams spatial;
    };
    std::vector<Candidate> candidates;
    std::set<uint32_t> seenNpcKeys;

    CVehicle* enteringVeh = EnteringVehicle(me);

    // 1. Scan nearby vehicles for NPC cars playing radio (when enabled & decoder ready).
    if (Cfg().radioNpc && Cfg().radioProximity && radio_decoder::Ready()) {
        CPoolHeader* pool = VehiclePool();
        if (pool && pool->objects && pool->byteMap) {
            for (int i = 0; i < pool->size; ++i) {
                if (pool->byteMap[i] & 0x80) continue;
                CVehicle* v = reinterpret_cast<CVehicle*>(pool->objects + (size_t)i * kVehiclePoolElemSize);
                if (!v || v == myVeh || v->Health() <= 250.0f) continue;
                if (v->AreaCode() != myArea || !IsCivilianRadioVehicle(v)) continue;

                CPed* drv = v->Driver();
                if (!drv || drv == me || drv->IsPlayer() || drv->Health() <= 0.0f) continue;
                if (Players::Instance().FindByPed(drv) != nullptr) continue;

                CVector pos = v->GetPosition();
                float dist = (pos - camPos).Length();
                if (dist > maxRange + 4.0f) continue;

                NetVehicle* nv = Vehicles::Instance().Find(v);
                uint16_t netId = nv ? nv->netId : 0;
                int vehHandle = GetVehicleRef(v);
                uint32_t netKey = netId ? (uint32_t)netId : 0;
                uint32_t localKey = 0x80000000u | (uint32_t)vehHandle;

                // Preserve any existing live emitter for this vehicle (even if it just got a new netId or its engine
                // shut off as a carjack animation started!), so we never re-roll or drop an active NPC car radio.
                uint32_t existingKey = 0;
                bool existingParked = false;
                float existingVol = 1.0f;
                {
                    std::lock_guard<std::mutex> lock(g_mixMx);
                    for (auto& [k, we] : g_world) {
                        if (we.gone || we.fadingOut) continue;
                        if (k == netKey || k == localKey || (vehHandle >= 0 && we.vehHandle == vehHandle)) {
                            existingKey = k;
                            existingParked = we.parked;
                            existingVol = we.carVolume;
                            we.vehHandle = vehHandle;
                            if (netId) we.vehNetId = netId;
                            break;
                        }
                    }
                }
                if (existingKey != 0) {
                    if (!existingParked) {
                        seenNpcKeys.insert(existingKey);
                        SpatialParams sp = ComputeExteriorSpatial(pos, myArea, v, baseVol, existingVol);
                        candidates.push_back({existingKey, dist, true, sp});
                    }
                    continue;
                }

                // Only start a brand-new NPC car radio while the car's engine is running.
                if (!v->EngineOn()) continue;

                uint32_t key = VehicleKey(v, netId);

                // Check if owner already synced a radio state for this vehicle, else pick deterministically.
                int8_t station = 13;
                int32_t trackId = -1;
                int32_t offsetMs = 0;
                float carVol = 1.0f;
                bool chosen = false;

                if (netId) {
                    if (auto sit = g_syncedWorld.find(netId); sit != g_syncedWorld.end() && !sit->second.parked) {
                        station = sit->second.station;
                        trackId = sit->second.trackId;
                        offsetMs = sit->second.offsetMs + (int32_t)(now - sit->second.recvMs);
                        carVol = sit->second.carVolume;
                        chosen = (station >= 1 && station <= 10 && trackId >= 0);
                    }
                }
                if (!chosen) {
                    uint32_t h = HashU32(key ^ 0x5A17C0DEu);
                    if ((h % 1000u) >= (uint32_t)(Cfg().radioNpcChance * 1000.0f)) continue;
                    station = (int8_t)(1 + ((h >> 10) % 10));
                    trackId = radio_catalog::PickStationSongTrackId(station, h >> 16);
                    if (trackId < 0) continue;
                    offsetMs = (int32_t)((((h >> 20) * 173u) + (now / 1000u) * 1000u) % 150000u);
                    carVol = NpcCarVolume(v->ModelIndex(), key);
                    chosen = true;

                    // If we own this networked NPC vehicle, announce its station/track/offset/volume so other players match.
                    if (nv && nv->owner == Net().MyId() && Net().Online() && g_announcedNpc.insert(netId).second) {
                        SendWorldRadio(1, netId, station, trackId, offsetMs, 0, (int)std::lrint(carVol * 100.0f));
                    }
                }

                if (auto it = g_carVolumes.find(vehHandle); it != g_carVolumes.end())
                    carVol = it->second / 100.0f;
                seenNpcKeys.insert(key);
                SpatialParams sp = ComputeExteriorSpatial(pos, myArea, v, baseVol, carVol);
                candidates.push_back({key, dist, true, sp});

                std::lock_guard<std::mutex> lock(g_mixMx);
                WorldEmitter& we = g_world[key];
                we.key = key;
                we.vehNetId = netId;
                we.vehHandle = vehHandle;
                we.parked = false;
                we.exiting = false;
                we.handingOff = false;
                we.fadingOut = false;
                we.localUserTrack = false;
                we.station = station;
                we.trackId = trackId;
                we.startOffsetMs = offsetMs;
                we.startedMs = now;
                we.lastDecodedMs = -1;
                we.lastDecodedAtMs = 0;
                we.durationMs = 0;
                we.carVolume = carVol;
                we.expiresMs = 0;
                we.gone = false;
                we.pendingOpen = true;
                we.dsp = {};
            }
        }
    }

    // 2. Also ensure remote synced parked cars spawn local emitters when in range.
    if (Cfg().radioProximity && radio_decoder::Ready()) {
        for (const auto& [netId, sw] : g_syncedWorld) {
            if (!sw.parked || sw.station < 1 || sw.station > 11 || sw.trackId < 0) continue;
            NetVehicle* nv = Vehicles::Instance().Find(netId);
            if (!nv || !Vehicles::Alive(*nv)) continue;
            CVehicle* v = nv->veh;
            if (v == myVeh || (v->Driver() && v->Driver()->Health() > 0.0f) || v->Health() <= 250.0f) continue;

            std::lock_guard<std::mutex> lock(g_mixMx);
            uint32_t key = (uint32_t)netId;
            if (g_world.find(key) == g_world.end()) {
                WorldEmitter& we = g_world[key];
                we.key = key;
                we.vehNetId = netId;
                we.vehHandle = nv->handle;
                we.parked = true;
                we.localUserTrack = false;
                we.station = sw.station;
                we.trackId = sw.trackId;
                we.startOffsetMs = sw.offsetMs + (int32_t)(now - sw.recvMs);
                we.startedMs = now;
                we.carVolume = sw.carVolume;
                we.expiresMs = sw.expiresMs;
                we.gone = false;
                we.pendingOpen = true;
            }
        }
    }

    // 3. Validate existing parked & NPC emitters and add parked cars to candidate list.
    {
        std::lock_guard<std::mutex> lock(g_mixMx);
        for (auto& [key, we] : g_world) {
            if (we.gone) continue;
            if (!we.parked) {
                if (!seenNpcKeys.count(key)) {
                    // Keep the radio running when the NPC driver leaves, dies, or is mid-carjack (including the
                    // frames where CJ's InVehicle() is already true before v->Driver() switches to CJ!).
                    CVehicle* v = GetVehicle(we.vehHandle);
                    if (!v && we.vehNetId) {
                        if (NetVehicle* nv = Vehicles::Instance().Find(we.vehNetId); nv && Vehicles::Alive(*nv)) {
                            v = nv->veh;
                            we.vehHandle = nv->handle;
                        }
                    }
                    CPed* curDrv = v ? v->Driver() : nullptr;
                    bool noAliveDriver = !curDrv || curDrv->Health() <= 0.0f;
                    bool jackingNow = v && (v == myVeh || v == enteringVeh);
                    bool otherPlayerDriving =
                        curDrv && curDrv != me && (curDrv->IsPlayer() || Players::Instance().FindByPed(curDrv) != nullptr);
                    if (v && !otherPlayerDriving && (noAliveDriver || jackingNow) && v->Health() > 250.0f &&
                        (v->GetPosition() - camPos).Length() <= maxRange + 4.0f) {
                        int keepSec = Cfg().radioParkedSeconds > 0 ? Cfg().radioParkedSeconds : 15;
                        we.parked = true;
                        we.expiresMs = now + (uint64_t)keepSec * 1000u;
                    } else {
                        we.active = false;
                        we.gone = true;
                        continue;
                    }
                } else {
                    continue;
                }
            }

            // Parked / handing-off car checks: fade-out completion, expiry, destroyed/deleted, or someone took the wheel.
            if (we.fadingOut) {
                SpatialParams zero{};
                zero.lpAlphaL = we.target.lpAlphaL;
                zero.lpAlphaR = we.target.lpAlphaR;
                zero.stereoMix = we.target.stereoMix;
                zero.itdSamples = we.target.itdSamples;
                candidates.push_back({key, 0.0f, false, zero});
                continue;
            }

            CVehicle* v = GetVehicle(we.vehHandle);
            if (!v && we.vehNetId) {
                if (NetVehicle* nv = Vehicles::Instance().Find(we.vehNetId); nv && Vehicles::Alive(*nv)) {
                    v = nv->veh;
                    we.vehHandle = nv->handle;
                }
            }
            bool driverBlocks = false;
            if (v) {
                CPed* drv = v->Driver();
                bool aliveDrv = drv && drv->Health() > 0.0f;
                if (we.handingOff) {
                    bool otherPlayer =
                        aliveDrv && drv != me && (drv->IsPlayer() || Players::Instance().FindByPed(drv) != nullptr);
                    driverBlocks = (v != myVeh) || otherPlayer;
                } else if (we.exiting) {
                    if (!aliveDrv) {
                        we.exiting = false;  // exited or died in seat -> normal parked car now
                    } else if (drv == me) {
                        // Still mid-exit: stop only if GTA's own car radio turned back on (cancelled exit).
                        driverBlocks = Ref<uint8_t*>(kRadioCarSettings) != nullptr;
                    } else {
                        driverBlocks = true;
                    }
                } else {
                    // During a carjack animation, the NPC may briefly still be Driver() while CJ is pulling them
                    // out or climbing in (v == myVeh || v == enteringVeh): don't kill the radio mid-jack!
                    bool midCarjack =
                        aliveDrv && drv != me && !drv->IsPlayer() && Players::Instance().FindByPed(drv) == nullptr &&
                        (v == myVeh || v == enteringVeh || !v->EngineOn());
                    driverBlocks = aliveDrv && !midCarjack;
                }
            }
            bool stop = !v || v->Health() <= 250.0f || driverBlocks || (we.expiresMs && now >= we.expiresMs);
            if (stop) {
                if (we.handingOff && v && v->Health() > 250.0f && !driverBlocks) {
                    // Handoff safety timeout: fade out smoothly instead of cutting abruptly.
                    we.fadingOut = true;
                    SpatialParams zero{};
                    zero.lpAlphaL = we.target.lpAlphaL;
                    zero.lpAlphaR = we.target.lpAlphaR;
                    zero.stereoMix = we.target.stereoMix;
                    zero.itdSamples = we.target.itdSamples;
                    candidates.push_back({key, 0.0f, false, zero});
                    continue;
                }
                if (we.vehNetId && Net().Online() && !g_syncedWorld.count(we.vehNetId)) {
                    SendWorldRadio(3, we.vehNetId);
                }
                g_syncedWorld.erase(we.vehNetId);
                we.active = false;
                we.gone = true;
                continue;
            }

            // Update nearby peer bitmask for parked User Track Player cars so friends hear them too.
            we.streamMask = 0;
            if (we.localUserTrack && !we.handingOff && Cfg().radioStream && Cfg().radioProximity && we.vehNetId) {
                CVector vPos = v->GetPosition();
                int vArea = v->AreaCode();
                float proxCutoff = maxRange + 5.0f;
                for (auto& [id, rp] : Players::Instance().All()) {
                    if (id < 8 && rp.hasState && rp.state.area == vArea && (rp.state.pos - vPos).Length() <= proxCutoff)
                        we.streamMask |= (uint8_t)(1u << id);
                }
            }

            float dist = (v->GetPosition() - camPos).Length();
            bool openNow = we.exiting || we.handingOff || (v == myVeh);
            bool servingPeers = we.localUserTrack && we.streamMask != 0;
            if (we.handingOff || v == myVeh || dist <= maxRange + 8.0f) {
                SpatialParams sp =
                    ComputeExteriorSpatial(v->GetPosition(), v->AreaCode(), v, baseVol, we.carVolume, openNow);
                candidates.push_back({key, (we.handingOff || v == myVeh || servingPeers) ? 0.0f : dist, false, sp});
            } else if (servingPeers) {
                candidates.push_back({key, 0.0f, false, SpatialParams{}});
            } else {
                we.target = {};
                we.active = false;
            }
        }
    }

    // 4. Keep at most 2 simultaneous NPC cars (avoiding muddy 3-song street clutter) and kMaxWorldDecoders total,
    // prioritizing closest vehicles and parked/handoff cars.
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        return a.dist < b.dist;
    });
    std::vector<Candidate> selected;
    selected.reserve(kMaxWorldDecoders);
    int npcCount = 0;
    for (const Candidate& c : candidates) {
        if ((int)selected.size() >= kMaxWorldDecoders) break;
        if (c.isNpc && npcCount >= 2) continue;
        if (c.isNpc) ++npcCount;
        selected.push_back(c);
    }
    candidates.swap(selected);

    bool anyActive = !candidates.empty();
    if (anyActive) EnsureMixerThread();

    std::lock_guard<std::mutex> lock(g_mixMx);
    for (auto& [key, we] : g_world) {
        if (we.gone) continue;
        bool matched = false;
        for (const Candidate& c : candidates) {
            if (c.key == key) {
                we.target = c.spatial;
                if (!we.active) {
                    we.active = true;
                    if (!we.player || !we.player->IsOpen()) we.pendingOpen = true;
                }
                matched = true;
                break;
            }
        }
        if (!matched) {
            we.target = {};
            we.active = false;
        }
    }
}

}  // namespace

void InstallHooks() {
    mem::HookFn(0x4F1E20, &HookFillBuffer, &g_origFillBuffer, "CAEStreamingChannel::FillBuffer");
    mem::HookFn(0x4F2550, &HookStreamService, &g_origStreamService, "CAEStreamingChannel::Service");
    mem::HookFn(0x4F2200, &HookStreamDtor, &g_origStreamDtor, "CAEStreamingChannel::~CAEStreamingChannel");
    Net().SetHandler(proto::G_RADIO_AUDIO, [](uint8_t from, Reader& r) { HandleAudio(from, r); });
    Net().SetHandler(proto::G_RADIO_WORLD, [](uint8_t from, Reader& r) { HandleWorld(from, r); });
}

void OnPrepareStreamAfter(void* channel, int result) {
    std::lock_guard<std::mutex> lock(g_shadowMx);
    g_shadowValid = (result == 0 && g_filledPrepare);
    if (channel) g_shadowRate = Field<uint32_t>(channel, 0x40);
    g_filledPrepare = false;
    g_capHaveCursor = false;
    g_playCursor = 0;
    g_resamplePhase = 0.0;
    g_capAccum.clear();
}

void SetCaptureTarget(CaptureMode mode, uint8_t recipientMask, uint16_t vehNetId, int8_t station) {
    if (!Cfg().radioStream || recipientMask == 0 || vehNetId == 0) mode = CAPTURE_OFF;
    g_txMask.store(recipientMask, std::memory_order_relaxed);
    g_txVeh.store(vehNetId, std::memory_order_relaxed);
    g_txStation.store(station, std::memory_order_relaxed);
    g_capMode.store((int)mode, std::memory_order_release);
}

void Update() {
    for (auto it = g_pendingVolumes.begin(); it != g_pendingVolumes.end();) {
        if (NowMs() >= it->second.expiresMs) {
            it = g_pendingVolumes.erase(it);
        } else if (NetVehicle* nv = Vehicles::Instance().Find(it->first)) {
            SetCarVolumePct(nv->handle, it->second.pct);
            it = g_pendingVolumes.erase(it);
        } else {
            ++it;
        }
    }

    // 1. Encode and transmit any captured 20 ms driver (or parked User Track) radio frames.
    std::deque<CapFrame> frames;
    {
        std::lock_guard<std::mutex> lock(g_capMx);
        frames.swap(g_capQueue);
    }
    if (Net().Online()) {
        for (const CapFrame& cf : frames) {
            if (!cf.mask || !cf.vehNetId || cf.mode == CAPTURE_OFF) continue;
            if (cf.mode != g_txEncMode) {
                g_txEncMode = cf.mode;
                g_txEnc.Reset();
            }
            int ch = (cf.mode == CAPTURE_STEREO_24K) ? 2 : 1;
            int nSamples = (int)cf.pcm.size() / ch;
            std::vector<uint8_t> encoded = qoa::Encode(cf.pcm.data(), nSamples, ch, g_txEnc);
            if (encoded.empty()) continue;
            Writer w(proto::G_RADIO_AUDIO);
            w.U8(cf.mask);
            w.U16(cf.vehNetId);
            w.I8(cf.station);
            w.U16(g_txSeq++);
            w.U8(cf.mode == CAPTURE_STEREO_24K ? 1 : 0);
            w.Bytes(encoded.data(), encoded.size());
            Net().Send(proto::CH_VOICE, w);
        }
    }

    // 2. Refresh spatial parameters for incoming remote player radio streams.
    float baseVol = BaseMusicVolume();
    uint64_t now = NowMs();
    {
        std::lock_guard<std::mutex> lock(g_mixMx);
        for (auto& [id, st] : g_rx) {
            if (now - st.lastRecvMs > kStreamAliveMs) {
                st.target = {};
                if (st.queue.empty()) st.gone = true;
                continue;
            }
            st.target = ComputeRemoteSpatial(id, st.vehNetId, st.station, baseVol);
            if (st.target.gainL <= 0.0005f && st.target.gainR <= 0.0005f && st.station != kStationUserTracks) {
                CPlayerPed* me = FindPlayerPed(0);
                CVehicle* myVeh = me ? me->VehicleIfIn() : nullptr;
                NetVehicle* myNv = myVeh ? Vehicles::Instance().Find(myVeh) : nullptr;
                st.dsp.fastFadeOut = (myNv && myNv->netId == st.vehNetId);
            } else {
                st.dsp.fastFadeOut = false;
            }
        }
    }

    // 3. Update local 3D world emitters (NPC cars + lingering parked cars).
    UpdateWorldEmitters(baseVol);
}

void HandleAudio(uint8_t from, Reader& r) {
    uint8_t mask = r.U8();
    uint16_t vehNetId = r.U16();
    int8_t station = r.I8();
    uint16_t seq = r.U16();
    uint8_t fmt = r.U8();
    std::vector<uint8_t> data = r.Bytes(1024);
    if (!r.Ok() || from == Net().MyId() || !Cfg().radioStream || g_audioOk < 0) return;
    if (mask && !(mask & (1u << Net().MyId()))) return;
    if (station <= 0 || station >= 13 || fmt > 1) return;

    std::vector<int16_t> pcm;
    int ch = 0, samples = 0;
    if (!qoa::Decode(data.data(), data.size(), pcm, ch, samples)) return;
    if (fmt == 1 && (ch != 2 || samples != kOutFrameSamples)) return;
    if (fmt == 0 && (ch != 1 || samples != kMonoFrameSamples)) return;

    EnsureMixerThread();

    float baseVol = BaseMusicVolume();
    SpatialParams sp = ComputeRemoteSpatial(from, vehNetId, station, baseVol);

    std::lock_guard<std::mutex> lock(g_mixMx);
    RxStream& st = g_rx[from];
    if (st.hasSeq && (int16_t)(seq - st.lastSeq) <= 0) return;
    if (st.vehNetId != vehNetId || st.station != station) {
        st.queue.clear();
        st.playing = false;
        st.dsp = {};
        st.upPrev = 0;
    }
    st.lastSeq = seq;
    st.hasSeq = true;
    st.lastRecvMs = NowMs();
    st.vehNetId = vehNetId;
    st.station = station;
    st.gone = false;
    st.target = sp;

    if (sp.gainL <= 0.0005f && sp.gainR <= 0.0005f && !st.playing) return;

    StereoFrame fr{};
    if (fmt == 1) {
        memcpy(fr.data(), pcm.data(), sizeof(fr));
    } else {
        fr = Upsample16kMonoTo24kStereo(pcm.data(), st.upPrev);
    }
    st.queue.push_back(fr);
    while (st.queue.size() > kMaxQueue) st.queue.pop_front();
}

void HandleWorld(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    uint16_t vehNetId = r.U16();
    if (!r.Ok() || from == Net().MyId() || vehNetId == 0) return;

    if (op == 1 || op == 2) {
        int8_t station = r.I8();
        int32_t trackId = r.I32();
        int32_t offsetMs = r.I32();
        uint16_t ttlSec = r.U16();
        int volPct = (r.Remaining() >= 1) ? (int)r.U8() : 100;
        if (!r.Ok() || station <= 0 || station >= 13 || trackId < 0 || offsetMs < 0) return;
        SyncedWorldRadio sw;
        sw.parked = (op == 2);
        sw.station = station;
        sw.trackId = trackId;
        sw.offsetMs = offsetMs;
        sw.carVolume = std::clamp(volPct, 0, 135) / 100.0f;
        sw.recvMs = NowMs();
        sw.expiresMs = ttlSec ? (sw.recvMs + (uint64_t)std::min<uint16_t>(ttlSec, 300) * 1000u) : 0;
        g_syncedWorld[vehNetId] = sw;

        // If an emitter already existed for this vehicle, refresh it with the synced state.
        std::lock_guard<std::mutex> lock(g_mixMx);
        if (auto it = g_world.find((uint32_t)vehNetId); it != g_world.end()) {
            it->second.parked = sw.parked;
            it->second.exiting = false;
            it->second.handingOff = false;
            it->second.fadingOut = false;
            it->second.station = sw.station;
            it->second.trackId = sw.trackId;
            it->second.startOffsetMs = sw.offsetMs;
            it->second.startedMs = sw.recvMs;
            it->second.carVolume = sw.carVolume;
            it->second.expiresMs = sw.expiresMs;
            it->second.pendingOpen = true;
            it->second.gone = false;
        }
    } else if (op == 3) {
        g_syncedWorld.erase(vehNetId);
        std::lock_guard<std::mutex> lock(g_mixMx);
        if (auto it = g_world.find((uint32_t)vehNetId); it != g_world.end()) {
            it->second.active = false;
            it->second.gone = true;
        }
    } else if (op == 4) {
        std::string title = r.Str(64);
        if (!r.Ok()) return;
        g_remoteTitles[from] = {vehNetId, std::move(title), NowMs()};
    } else if (op == 5) {
        uint8_t volPct = r.U8();
        if (!r.Ok()) return;
        int volume = std::clamp<int>(volPct, 0, 130);
        if (NetVehicle* nv = Vehicles::Instance().Find(vehNetId)) {
            g_pendingVolumes.erase(vehNetId);
            SetCarVolumePct(nv->handle, volume);
        } else {
            g_pendingVolumes[vehNetId] = {volume, NowMs() + 15000};
        }
    }
}

void StartParkedCar(CVehicle* veh, uint16_t vehNetId, int8_t station, int32_t trackId, int32_t playTimeMs,
                    const std::wstring& userTrackFile, bool exiting, int volumePct) {
    if (!veh || Cfg().radioParkedSeconds <= 0 || !Cfg().radioProximity) return;
    if (station <= 0 || station >= 13) return;
    if (veh->Health() <= 250.0f) return;
    volumePct = std::clamp(volumePct, 0, 130);
    if (volumePct <= 0) return;  // stereo was muted -> don't spawn a silent parked emitter

    if (!radio_decoder::Ready()) radio_decoder::Init(Cfg().gameDir);

    uint32_t key = VehicleKey(veh, vehNetId);
    uint64_t now = NowMs();
    uint64_t expires = now + (uint64_t)Cfg().radioParkedSeconds * 1000u;
    float carVol = (float)volumePct / 100.0f;

    if (station == kStationUserTracks) {
        // Prefer direct local file decode (.ogg / .wav); keep remaining shadow ring tail (~2-3 s) as fallback.
        std::vector<int16_t> tail = SnapshotShadowTail24k();
        bool useFile = !userTrackFile.empty() &&
                       ((userTrackFile.size() >= 4 && _wcsicmp(userTrackFile.c_str() + userTrackFile.size() - 4, L".ogg") == 0) ||
                        (userTrackFile.size() >= 4 && _wcsicmp(userTrackFile.c_str() + userTrackFile.size() - 4, L".wav") == 0));
        if (!useFile && tail.empty()) return;

        EnsureMixerThread();
        std::lock_guard<std::mutex> lock(g_mixMx);
        WorldEmitter& we = g_world[key];
        we.key = key;
        we.vehNetId = vehNetId;
        we.vehHandle = GetVehicleRef(veh);
        we.parked = true;
        we.exiting = exiting;
        we.handingOff = false;
        we.fadingOut = false;
        we.localUserTrack = true;
        we.streamMask = 0;
        we.station = kStationUserTracks;
        we.trackId = trackId;
        we.startOffsetMs = std::max(playTimeMs, 0);
        we.startedMs = now;
        we.lastDecodedMs = -1;
        we.lastDecodedAtMs = 0;
        we.durationMs = 0;
        we.carVolume = carVol;
        we.expiresMs = expires;
        we.gone = false;
        we.pendingOpen = true;
        we.pendingLocalFile = useFile ? userTrackFile : std::wstring();
        we.pendingPcmBuf = std::move(tail);
        we.dsp = {};
        we.dsp.fastAttack = exiting;
        LOGI("Radio: parked car %04X keeps User Track Player on (%ds, vol %d%%)", vehNetId, Cfg().radioParkedSeconds,
             volumePct);
        return;
    }

    if (!radio_decoder::Ready() || trackId < 0) return;

    EnsureMixerThread();
    {
        std::lock_guard<std::mutex> lock(g_mixMx);
        WorldEmitter& we = g_world[key];
        we.key = key;
        we.vehNetId = vehNetId;
        we.vehHandle = GetVehicleRef(veh);
        we.parked = true;
        we.exiting = exiting;
        we.handingOff = false;
        we.fadingOut = false;
        we.localUserTrack = false;
        we.station = station;
        we.trackId = trackId;
        we.startOffsetMs = std::max(playTimeMs, 0);
        we.startedMs = now;
        we.lastDecodedMs = -1;
        we.lastDecodedAtMs = 0;
        we.durationMs = 0;
        we.carVolume = carVol;
        we.expiresMs = expires;
        we.gone = false;
        we.pendingOpen = true;
        we.pendingLocalFile.clear();
        we.pendingPcmBuf.clear();
        we.dsp = {};
        we.dsp.fastAttack = exiting;
    }

    if (vehNetId && Net().Online()) {
        SendWorldRadio(2, vehNetId, station, trackId, std::max(playTimeMs, 0), (uint16_t)Cfg().radioParkedSeconds,
                       volumePct);
    }
    LOGI("Radio: parked car %04X keeps station %d (track %d) on for %ds (vol %d%%)", vehNetId, station, trackId,
         Cfg().radioParkedSeconds, volumePct);
}

void StopVehicleRadio(CVehicle* veh, uint16_t vehNetId, bool broadcastStop) {
    if (!veh && vehNetId == 0) return;
    int vehHandle = veh ? GetVehicleRef(veh) : -1;
    uint32_t netKey = vehNetId ? (uint32_t)vehNetId : 0;
    uint32_t localKey = vehHandle >= 0 ? (0x80000000u | (uint32_t)vehHandle) : 0;
    bool had = false;
    {
        std::lock_guard<std::mutex> lock(g_mixMx);
        for (auto& [k, we] : g_world) {
            if (k == netKey || k == localKey || (vehHandle >= 0 && we.vehHandle == vehHandle)) {
                had = had || !we.gone;
                we.active = false;
                we.gone = true;
            }
        }
    }
    if (vehNetId) g_syncedWorld.erase(vehNetId);
    if (broadcastStop && had && vehNetId && Net().Online()) {
        SendWorldRadio(3, vehNetId);
    }
}

void BeginHandoffVehicleRadio(CVehicle* veh, uint16_t vehNetId, bool broadcastStop) {
    if (!veh && vehNetId == 0) return;
    int vehHandle = veh ? GetVehicleRef(veh) : -1;
    uint32_t netKey = vehNetId ? (uint32_t)vehNetId : 0;
    uint32_t localKey = vehHandle >= 0 ? (0x80000000u | (uint32_t)vehHandle) : 0;
    uint64_t now = NowMs();
    bool had = false;
    {
        std::lock_guard<std::mutex> lock(g_mixMx);
        for (auto& [k, we] : g_world) {
            if (we.gone) continue;
            if (k == netKey || k == localKey || (vehHandle >= 0 && we.vehHandle == vehHandle)) {
                had = true;
                we.parked = true;
                we.exiting = false;
                we.handingOff = true;
                we.fadingOut = false;
                we.dsp.fastFadeOut = false;
                we.expiresMs = now + 1800;
            }
        }
    }
    if (vehNetId) g_syncedWorld.erase(vehNetId);
    if (broadcastStop && had && vehNetId && Net().Online()) {
        SendWorldRadio(3, vehNetId);
    }
}

void FinishHandoffVehicleRadio(CVehicle* veh, uint16_t vehNetId) {
    if (!veh && vehNetId == 0) return;
    int vehHandle = veh ? GetVehicleRef(veh) : -1;
    uint32_t netKey = vehNetId ? (uint32_t)vehNetId : 0;
    uint32_t localKey = vehHandle >= 0 ? (0x80000000u | (uint32_t)vehHandle) : 0;
    std::lock_guard<std::mutex> lock(g_mixMx);
    for (auto& [k, we] : g_world) {
        if (we.gone || !we.handingOff) continue;
        if (k == netKey || k == localKey || (vehHandle >= 0 && we.vehHandle == vehHandle)) {
            we.fadingOut = true;
            we.dsp.fastFadeOut = true;
            we.target.gainL = 0.0f;
            we.target.gainR = 0.0f;
        }
    }
}

bool QueryVehicleRadio(CVehicle* veh, uint16_t vehNetId, int8_t& outStation, int32_t& outTrackId, int32_t& outOffsetMs,
                       int32_t* outDurationMs, int* outVolumePct) {
    if (!veh && vehNetId == 0) return false;
    int vehHandle = veh ? GetVehicleRef(veh) : -1;
    uint32_t netKey = vehNetId ? (uint32_t)vehNetId : 0;
    uint32_t localKey = vehHandle >= 0 ? (0x80000000u | (uint32_t)vehHandle) : 0;
    uint64_t now = NowMs();
    std::lock_guard<std::mutex> lock(g_mixMx);
    for (auto& [k, we] : g_world) {
        if (we.gone || we.fadingOut) continue;
        if (k == netKey || k == localKey || (vehHandle >= 0 && we.vehHandle == vehHandle)) {
            if (we.station <= 0 || we.station >= 13) return false;
            outStation = we.station;
            outTrackId = we.trackId;
            if (we.lastDecodedMs >= 0 && we.lastDecodedAtMs > 0) {
                // Subtract WinMM in-flight output latency (~80 ms) so GTA's native stream matches what is hitting
                // the speakers right now rather than what was decoded 4 frames ahead.
                constexpr int32_t kWinmmLatencyMs = kTargetInFlight * 20;
                int32_t heard = we.lastDecodedMs - kWinmmLatencyMs + (int32_t)(now - we.lastDecodedAtMs);
                outOffsetMs = std::max(heard, 0);
            } else {
                outOffsetMs = std::max(we.startOffsetMs + (int32_t)(now - we.startedMs), 0);
            }
            if (outDurationMs) *outDurationMs = we.durationMs;
            if (outVolumePct) *outVolumePct = std::clamp((int)std::lrint(we.carVolume * 100.0f), 0, 130);
            return true;
        }
    }
    return false;
}

void BroadcastUserTrackTitle(uint16_t vehNetId, const std::string& title) {
    if (!Net().Online() || vehNetId == 0) return;
    Writer w(proto::G_RADIO_WORLD);
    w.U8(4);
    w.U16(vehNetId);
    w.Str(title, 64);
    Net().Send(proto::CH_RELIABLE, w);
}

std::string RemoteUserTrackTitle(uint8_t driverId, uint16_t vehNetId) {
    auto it = g_remoteTitles.find(driverId);
    if (it == g_remoteTitles.end() || it->second.vehNetId != vehNetId) return {};
    if (NowMs() - it->second.recvMs > 15000) return {};
    return it->second.title;
}

void BroadcastCarVolume(uint16_t vehNetId, int volumePct) {
    if (!Net().Online() || vehNetId == 0) return;
    Writer w(proto::G_RADIO_WORLD);
    w.U8(5);
    w.U16(vehNetId);
    w.U8((uint8_t)std::clamp(volumePct, 0, 130));
    Net().Send(proto::CH_RELIABLE, w);
}

int CarVolumePct(int handle, int fallback) {
    auto it = g_carVolumes.find(handle);
    return it != g_carVolumes.end() ? it->second : fallback;
}

void SetCarVolumePct(int handle, int volumePct) {
    if (handle < 0) return;
    if (g_carVolumes.find(handle) == g_carVolumes.end()) {
        for (auto it = g_carVolumes.begin(); it != g_carVolumes.end();)
            it = GetVehicle(it->first) ? std::next(it) : g_carVolumes.erase(it);
    }
    g_carVolumes[handle] = std::clamp(volumePct, 0, 130);
}

void OnPeerLeave(uint8_t id) {
    g_remoteTitles.erase(id);
    std::lock_guard<std::mutex> lock(g_mixMx);
    if (auto it = g_rx.find(id); it != g_rx.end()) {
        it->second.queue.clear();
        it->second.gone = true;
    }
}

void Reset() {
    g_capMode.store(CAPTURE_OFF, std::memory_order_release);
    g_txMask.store(0, std::memory_order_relaxed);
    g_txVeh.store(0, std::memory_order_relaxed);
    g_txStation.store(13, std::memory_order_relaxed);
    g_txEncMode = CAPTURE_OFF;
    g_txEnc.Reset();
    g_syncedWorld.clear();
    g_announcedNpc.clear();
    g_remoteTitles.clear();
    g_carVolumes.clear();
    g_pendingVolumes.clear();
    {
        std::lock_guard<std::mutex> lock(g_capMx);
        g_capQueue.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_mixMx);
        for (auto& [id, st] : g_rx) {
            st.queue.clear();
            st.target = {};
            st.gone = true;
        }
        for (auto& [key, we] : g_world) {
            we.active = false;
            we.gone = true;
        }
    }
}

bool IsReceivingFrom(uint8_t driverId, uint16_t vehNetId, int8_t station) {
    std::lock_guard<std::mutex> lock(g_mixMx);
    auto it = g_rx.find(driverId);
    if (it == g_rx.end()) return false;
    const RxStream& st = it->second;
    return st.vehNetId == vehNetId && st.station == station && NowMs() - st.lastRecvMs <= kStreamAliveMs;
}

}  // namespace coop::radio_stream
