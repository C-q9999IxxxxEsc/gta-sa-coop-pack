// Live car radio audio streaming and 3D proximity playback (G_RADIO_AUDIO).
//
// Capture (driver):
//   CAEStreamingChannel holds a 0xC0000-byte circular DirectSound buffer (two 0x60000 halves, 16-bit stereo PCM,
//   sample rate at +0x40). PrepareStream (0x4F23D0) fills the entire buffer via FillBuffer (0x4F1E20); Service
//   (0x4F2550, called every ~5 ms on CAEStreamThread) refills the half behind the play cursor. Mirroring FillBuffer
//   into a 0xC0000 shadow ring buffer and reading IDirectSoundBuffer::GetCurrentPosition on CAEStreamThread lets us
//   capture the exact PCM being heard right now—with zero engine/SFX bleed, no 3-second prefill bursts, and support
//   for every format GTA plays (MP3, OGG, WAV, WMA, .lnk User Tracks, plus standard stations for proximity).
//
// Playback (passengers & nearby players):
//   Frames are compressed with QOA (Qoa.h): 24 kHz stereo (~21 KB/s) when a passenger listens to the driver's
//   User Track Player, or 16 kHz mono (~8 KB/s) when only exterior proximity listeners are in range. A single
//   24 kHz stereo WinMM waveOut mixer thread decodes, mixes, low-pass filters, pans, and volume-ramps up to 3
//   remote car streams while honoring GTA's Radio Volume slider and dialogue/cutscene fader.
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
#include <mutex>
#include <thread>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "features/radio/Qoa.h"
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
constexpr int kMusicMasterScale = 0x410;        // float 0..1 (Audio menu Radio slider)
constexpr int kMusicFaderScale = 0x418;         // float 0..1 (dialogue/mission/cutscene fader)
constexpr uintptr_t kCutsceneRunning = 0xB5F851;

constexpr int kOutRate = 24000;
constexpr int kOutFrameSamples = 480;   // 20 ms at 24 kHz
constexpr int kMonoRate = 16000;
constexpr int kMonoFrameSamples = 320;  // 20 ms at 16 kHz
constexpr int kOutBuffers = 8;
constexpr int kTargetInFlight = 4;      // 80 ms hardware buffer depth
constexpr size_t kStartQueue = 4;       // 80 ms jitter prebuffer per stream
constexpr size_t kMaxQueue = 14;        // 280 ms cap per stream
constexpr uint64_t kStreamAliveMs = 1500;
constexpr uint64_t kIdleCloseMs = 2500;

using StereoFrame = std::array<int16_t, kOutFrameSamples * 2>;

// ---- Driver capture state (touched on CAEStreamThread; queue shared with game thread)

std::array<uint8_t, kDsBufBytes> g_shadow{};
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
    std::vector<int16_t> pcm;
};

std::mutex g_capMx;
std::deque<CapFrame> g_capQueue;

std::atomic<int> g_capMode{CAPTURE_OFF};
uint8_t g_txMask = 0;
uint16_t g_txVeh = 0;
int8_t g_txStation = 13;
uint16_t g_txSeq = 0;
int g_txEncMode = CAPTURE_OFF;
qoa::EncoderState g_txEnc;

// Read stereo int16 sample at sample-frame index (wrapped around kDsBufBytes / 4) from g_shadow.
void ReadShadowSample(uint32_t frameIdx, int16_t& l, int16_t& r) {
    uint32_t off = (frameIdx % (kDsBufBytes / 4)) * 4;
    memcpy(&l, g_shadow.data() + off, 2);
    memcpy(&r, g_shadow.data() + off + 2, 2);
}

void CaptureSlice(uint32_t startByte, uint32_t deltaBytes, uint32_t srcRate, int mode) {
    uint32_t startFrame = startByte / 4;
    uint32_t inFrames = deltaBytes / 4;
    if (inFrames == 0) return;

    int dstRate = (mode == CAPTURE_STEREO_24K) ? kOutRate : kMonoRate;
    int dstCh = (mode == CAPTURE_STEREO_24K) ? 2 : 1;
    int frameNeed = (mode == CAPTURE_STEREO_24K) ? (kOutFrameSamples * 2) : kMonoFrameSamples;
    double step = (double)srcRate / (double)dstRate;

    // Resample from [g_prevIn, in[0..inFrames-1]] using linear interpolation.
    // Phase 0.0 corresponds to in[0]; negative phase in (-1, 0) interpolates between g_prevIn and in[0].
    double pos = std::max(g_resamplePhase, -1.0);
    while (pos < (double)inFrames - 1.0) {
        int idx0 = (int)std::floor(pos);
        double frac = pos - (double)idx0;
        int16_t l0, r0, l1, r1;
        if (idx0 < 0) {
            l0 = g_prevInL;
            r0 = g_prevInR;
        } else {
            ReadShadowSample(startFrame + (uint32_t)idx0, l0, r0);
        }
        ReadShadowSample(startFrame + (uint32_t)(idx0 + 1), l1, r1);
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
            cf.pcm.assign(g_capAccum.begin(), g_capAccum.begin() + frameNeed);
            g_capAccum.erase(g_capAccum.begin(), g_capAccum.begin() + frameNeed);
            std::lock_guard<std::mutex> lock(g_capMx);
            g_capQueue.push_back(std::move(cf));
            while (g_capQueue.size() > 12) g_capQueue.pop_front();
        }
        pos += step;
    }
    ReadShadowSample(startFrame + inFrames - 1, g_prevInL, g_prevInR);
    g_resamplePhase = pos - (double)inFrames;
}

// ---- CAEStreamingChannel hooks (all invoked on CAEStreamThread)

using FillBufferFn = uint32_t(__fastcall*)(void*, void*, void*, uint32_t);
FillBufferFn g_origFillBuffer = nullptr;
uint32_t __fastcall HookFillBuffer(void* channel, void* edx, void* buffer, uint32_t size) {
    uint32_t got = g_origFillBuffer(channel, edx, buffer, size);
    if (!buffer || size == 0) return got;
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
        memset(g_shadow.data() + (uint32_t)(oldSlot & 1) * kDsSlotBytes, 0, kDsSlotBytes);
    }

    int mode = g_capMode.load(std::memory_order_acquire);
    if (mode == CAPTURE_OFF || !g_shadowValid) {
        g_capHaveCursor = false;
        return;
    }

    void* dsBuf = Field<void*>(channel, 0x08);
    uint32_t playStatus = Field<uint32_t>(channel, 0x5C);
    int32_t state = Field<int32_t>(channel, 0x60074);
    uint32_t rate = Field<uint32_t>(channel, 0x40);
    // DSBSTATUS_PLAYING (bit 0); CAEStreamingChannel states: -1 started, -3 playing, -4 finishing
    if (!dsBuf || !(playStatus & 1u) || (state != -3 && state != -4 && state != -1) || rate < 8000 || rate > 96000) {
        g_capHaveCursor = false;
        return;
    }

    // IDirectSoundBuffer::GetCurrentPosition (vtable offset 0x10)
    using GetCurPosFn = long(__stdcall*)(void*, uint32_t*, uint32_t*);
    void** vt = *(void***)dsBuf;
    uint32_t playPos = 0;
    if (!vt || reinterpret_cast<GetCurPosFn>(vt[4])(dsBuf, &playPos, nullptr) < 0) return;
    playPos = (playPos & ~3u) % kDsBufBytes;

    if (!g_capHaveCursor || mode != g_prevCapMode) {
        g_playCursor = playPos;
        g_capHaveCursor = true;
        g_prevCapMode = mode;
        g_resamplePhase = 0.0;
        g_capAccum.clear();
        ReadShadowSample(playPos / 4, g_prevInL, g_prevInR);
        return;
    }

    uint32_t delta = (playPos + kDsBufBytes - g_playCursor) % kDsBufBytes;
    if (delta == 0) return;
    if (delta > kDsSlotBytes / 2) {
        // Large jump (seek or pause resume): snap cursor without bursting stale audio.
        g_playCursor = playPos;
        g_resamplePhase = 0.0;
        g_capAccum.clear();
        ReadShadowSample(playPos / 4, g_prevInL, g_prevInR);
        return;
    }

    CaptureSlice(g_playCursor, delta, rate, mode);
    g_playCursor = playPos;
}

using StreamDtorFn = void(__fastcall*)(void*, void*);
StreamDtorFn g_origStreamDtor = nullptr;
void __fastcall HookStreamDtor(void* channel, void* edx) {
    g_shadowValid = false;
    g_capHaveCursor = false;
    g_origStreamDtor(channel, edx);
}

// ---- Playback & 3D proximity mixer (shared between game thread and audio thread)

struct SpatialParams {
    float gainL = 0.0f;
    float gainR = 0.0f;
    float lpAlpha = 1.0f;  // 1.0 = bypass low-pass filter (inside car)
    bool monoMix = false;  // true when exterior (collapse to mono before 3D panning + muffling)
};

struct RxStream {
    // Written on game thread:
    uint16_t vehNetId = 0;
    int8_t station = 13;
    uint16_t lastSeq = 0;
    bool hasSeq = false;
    uint64_t lastRecvMs = 0;
    int16_t upPrev = 0;  // last sample for 16 kHz -> 24 kHz upsampler continuity

    // Shared under g_rxMx:
    std::deque<StereoFrame> queue;
    SpatialParams target;
    bool gone = false;

    // Audio thread private DSP state:
    bool playing = false;
    float curGainL = 0.0f, curGainR = 0.0f;
    float lpStateL = 0.0f, lpStateR = 0.0f;
};

std::mutex g_rxMx;
std::map<uint8_t, RxStream> g_rx;
std::atomic<bool> g_threadStarted{false};
std::atomic<int> g_audioOk{0};  // 0 unchecked, 1 ok, -1 driver crash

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

// Linearly upsample 320 samples (16 kHz mono) to 480 frames (24 kHz stereo, exact 2:3 ratio) seamlessly across frames.
StereoFrame Upsample16kMonoTo24kStereo(const int16_t* in, int16_t& prevSample) {
    StereoFrame out{};
    for (int i = 0; i < kOutFrameSamples; ++i) {
        // Sample positions t = (i + 1) * 2 / 3 - 1 in [-1/3 .. 319], where -1 is prevSample and 0..319 is in[].
        int num = (i + 1) * 2;  // 2 .. 960
        int q = num / 3;        // 0 .. 320
        int r = num % 3;        // 0, 1, 2
        int idx0 = q - 1;       // -1 .. 319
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

float BaseMusicVolume() {
    if (!Cfg().radioStream || !core::IsPlayerReady()) return 0.0f;
    if (Ref<uint8_t>(kCutsceneRunning) != 0) return 0.0f;
    if (Ref<uint8_t>(addr::UserPause) || Ref<uint8_t>(addr::CodePause)) return 0.0f;
    if (!IsForeground() && !Cfg().runInBackground) return 0.0f;
    float master = std::clamp(Ref<float>(kAudioHardware + kMusicMasterScale), 0.0f, 1.0f);
    float fader = std::clamp(Ref<float>(kAudioHardware + kMusicFaderScale), 0.0f, 1.0f);
    return master * fader * Cfg().radioStreamVolume;
}

SpatialParams ComputeSpatial(uint8_t senderId, uint16_t vehNetId, int8_t station, float baseVol) {
    SpatialParams sp{};
    if (baseVol <= 0.001f) return sp;

    CPlayerPed* me = FindPlayerPed(0);
    if (!me) return sp;

    CVehicle* myVeh = me->VehicleIfIn();
    NetVehicle* myNv = myVeh ? Vehicles::Instance().Find(myVeh) : nullptr;
    bool sameCar = myNv && myNv->netId == vehNetId;

    if (sameCar) {
        // Inside the driver's car: standard stations play natively via G_RADIO sync; User Track Player plays streamed.
        if (station != kStationUserTracks) return sp;
        if (myVeh->Driver() == me) return sp;  // we took the wheel
        sp.gainL = baseVol;
        sp.gainR = baseVol;
        sp.lpAlpha = 1.0f;
        sp.monoMix = false;
        return sp;
    }

    // Outside the driver's car: 3D proximity radio.
    if (!Cfg().radioProximity) return sp;

    NetVehicle* nv = Vehicles::Instance().Find(vehNetId);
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

    if (srcArea != me->AreaCode()) return sp;

    CVector camPos = cam::Source();
    CVector delta = srcPos - camPos;
    float dist = delta.Length();
    float maxRange = Cfg().radioProximityRange;
    if (dist >= maxRange) return sp;

    float t = std::clamp((dist - 3.0f) / std::max(maxRange - 3.0f, 1.0f), 0.0f, 1.0f);
    float atten = (1.0f - t) * (1.0f - t);

    bool srcOpen = IsOpenVehicle(srcVeh);
    float extScale = srcOpen ? 0.85f : 0.65f;
    float cutoff = srcOpen ? 4800.0f : 1150.0f;

    // Further muffled if the listener is sitting inside another closed car.
    if (myVeh && !IsOpenVehicle(myVeh)) {
        extScale *= 0.42f;
        cutoff = std::min(cutoff, 750.0f);
    }

    // Stereo panning from camera's right vector (Front x Up in GTA SA's Z-up space).
    CVector front = cam::Front();
    CVector up = cam::Up();
    CVector right{front.y * up.z - front.z * up.y, front.z * up.x - front.x * up.z, front.x * up.y - front.y * up.x};
    float rightLen = right.Length();
    float pan = 0.0f;
    if (dist > 0.5f && rightLen > 1e-4f) {
        float dot = (delta.x * right.x + delta.y * right.y + delta.z * right.z) / (dist * rightLen);
        pan = std::clamp(dot, -1.0f, 1.0f) * 0.80f;
    }
    float angle = (pan + 1.0f) * 0.78539816f;
    float panL = std::cos(angle) * 1.25f;
    float panR = std::sin(angle) * 1.25f;

    float g = baseVol * atten * extScale;
    sp.gainL = g * panL;
    sp.gainR = g * panR;
    sp.lpAlpha = LowPassAlpha(cutoff);
    sp.monoMix = true;
    return sp;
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

        // Pull at most (kTargetInFlight - inFlight) mixed frames per wakeup.
        int toWrite = out ? std::max(0, kTargetInFlight - inFlight) : kTargetInFlight;
        bool anyReady = false;
        std::vector<StereoFrame> mixed;

        {
            std::lock_guard<std::mutex> lock(g_rxMx);
            for (auto it = g_rx.begin(); it != g_rx.end();) {
                if (it->second.gone && it->second.queue.empty())
                    it = g_rx.erase(it);
                else
                    ++it;
            }
            for (auto& [id, st] : g_rx) {
                if (!st.playing && st.queue.size() >= kStartQueue) st.playing = true;
                if (st.playing && !st.queue.empty()) anyReady = true;
            }
            if (anyReady && toWrite > 0) {
                for (int w = 0; w < toWrite; ++w) {
                    bool wroteAny = false;
                    float mixL[kOutFrameSamples] = {};
                    float mixR[kOutFrameSamples] = {};

                    for (auto& [id, st] : g_rx) {
                        if (!st.playing) continue;
                        if (st.queue.empty()) {
                            st.playing = false;
                            st.curGainL = st.curGainR = 0.0f;
                            continue;
                        }
                        StereoFrame fr = st.queue.front();
                        st.queue.pop_front();
                        wroteAny = true;

                        float gL0 = st.curGainL, gR0 = st.curGainR;
                        float gL1 = st.target.gainL, gR1 = st.target.gainR;
                        float alpha = st.target.lpAlpha;
                        bool mono = st.target.monoMix;
                        float lpL = st.lpStateL, lpR = st.lpStateR;
                        const float invN = 1.0f / (float)kOutFrameSamples;

                        for (int i = 0; i < kOutFrameSamples; ++i) {
                            float t = (float)i * invN;
                            float gL = gL0 + (gL1 - gL0) * t;
                            float gR = gR0 + (gR1 - gR0) * t;
                            float sL = (float)fr[(size_t)i * 2];
                            float sR = (float)fr[(size_t)i * 2 + 1];
                            if (mono) {
                                float m = 0.5f * (sL + sR);
                                lpL += alpha * (m - lpL);
                                mixL[i] += lpL * gL;
                                mixR[i] += lpL * gR;
                            } else {
                                if (alpha < 0.999f) {
                                    lpL += alpha * (sL - lpL);
                                    lpR += alpha * (sR - lpR);
                                    mixL[i] += lpL * gL;
                                    mixR[i] += lpR * gR;
                                } else {
                                    lpL = sL;
                                    lpR = sR;
                                    mixL[i] += sL * gL;
                                    mixR[i] += sR * gR;
                                }
                            }
                        }
                        st.curGainL = gL1;
                        st.curGainR = gR1;
                        st.lpStateL = lpL;
                        st.lpStateR = lpR;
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
                if (!idleSinceMs) idleSinceMs = now;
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

}  // namespace

void InstallHooks() {
    mem::HookFn(0x4F1E20, &HookFillBuffer, &g_origFillBuffer, "CAEStreamingChannel::FillBuffer");
    mem::HookFn(0x4F2550, &HookStreamService, &g_origStreamService, "CAEStreamingChannel::Service");
    mem::HookFn(0x4F2200, &HookStreamDtor, &g_origStreamDtor, "CAEStreamingChannel::~CAEStreamingChannel");
    Net().SetHandler(proto::G_RADIO_AUDIO, [](uint8_t from, Reader& r) { Handle(from, r); });
}

void OnPrepareStreamAfter(void* channel, int result) {
    (void)channel;
    g_shadowValid = (result == 0 && g_filledPrepare);
    g_filledPrepare = false;
    g_capHaveCursor = false;
    g_playCursor = 0;
    g_resamplePhase = 0.0;
    g_capAccum.clear();
}

void SetCaptureTarget(CaptureMode mode, uint8_t recipientMask, uint16_t vehNetId, int8_t station) {
    if (!Cfg().radioStream || recipientMask == 0 || vehNetId == 0) mode = CAPTURE_OFF;
    g_txMask = recipientMask;
    g_txVeh = vehNetId;
    g_txStation = station;
    g_capMode.store((int)mode, std::memory_order_release);
}

void Update() {
    // 1. Encode and transmit any captured 20 ms driver radio frames.
    std::deque<CapFrame> frames;
    {
        std::lock_guard<std::mutex> lock(g_capMx);
        frames.swap(g_capQueue);
    }
    if (g_capMode.load(std::memory_order_acquire) != CAPTURE_OFF && g_txMask && g_txVeh && Net().Online()) {
        for (const CapFrame& cf : frames) {
            if (cf.mode != g_txEncMode) {
                g_txEncMode = cf.mode;
                g_txEnc.Reset();
            }
            int ch = (cf.mode == CAPTURE_STEREO_24K) ? 2 : 1;
            int nSamples = (int)cf.pcm.size() / ch;
            std::vector<uint8_t> encoded = qoa::Encode(cf.pcm.data(), nSamples, ch, g_txEnc);
            if (encoded.empty()) continue;
            Writer w(proto::G_RADIO_AUDIO);
            w.U8(g_txMask);
            w.U16(g_txVeh);
            w.I8(g_txStation);
            w.U16(g_txSeq++);
            w.U8(cf.mode == CAPTURE_STEREO_24K ? 1 : 0);
            w.Bytes(encoded.data(), encoded.size());
            Net().Send(proto::CH_VOICE, w);
        }
    }

    // 2. Refresh 3D spatial & volume parameters for every active incoming car radio stream.
    float baseVol = BaseMusicVolume();
    uint64_t now = NowMs();
    std::lock_guard<std::mutex> lock(g_rxMx);
    for (auto& [id, st] : g_rx) {
        if (now - st.lastRecvMs > kStreamAliveMs) {
            st.target = {};
            if (st.queue.empty()) st.gone = true;
            continue;
        }
        st.target = ComputeSpatial(id, st.vehNetId, st.station, baseVol);
    }
}

void Handle(uint8_t from, Reader& r) {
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
    SpatialParams sp = ComputeSpatial(from, vehNetId, station, baseVol);

    std::lock_guard<std::mutex> lock(g_rxMx);
    RxStream& st = g_rx[from];
    if (st.hasSeq && (int16_t)(seq - st.lastSeq) <= 0) return;
    st.lastSeq = seq;
    st.hasSeq = true;
    st.lastRecvMs = NowMs();
    st.vehNetId = vehNetId;
    st.station = station;
    st.gone = false;
    st.target = sp;

    // Skip queuing audio samples while completely silent (still record lastRecvMs for IsReceivingFrom).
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

void OnPeerLeave(uint8_t id) {
    std::lock_guard<std::mutex> lock(g_rxMx);
    if (auto it = g_rx.find(id); it != g_rx.end()) {
        it->second.queue.clear();
        it->second.gone = true;
    }
}

void Reset() {
    g_capMode.store(CAPTURE_OFF, std::memory_order_release);
    g_txMask = 0;
    g_txVeh = 0;
    g_txStation = 13;
    g_txEncMode = CAPTURE_OFF;
    g_txEnc.Reset();
    {
        std::lock_guard<std::mutex> lock(g_capMx);
        g_capQueue.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_rxMx);
        for (auto& [id, st] : g_rx) {
            st.queue.clear();
            st.target = {};
            st.gone = true;
        }
    }
}

bool IsReceivingFrom(uint8_t driverId, uint16_t vehNetId, int8_t station) {
    std::lock_guard<std::mutex> lock(g_rxMx);
    auto it = g_rx.find(driverId);
    if (it == g_rx.end()) return false;
    const RxStream& st = it->second;
    return st.vehNetId == vehNetId && st.station == station && NowMs() - st.lastRecvMs <= kStreamAliveMs;
}

}  // namespace coop::radio_stream
