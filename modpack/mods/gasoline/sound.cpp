#include "sound.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <thread>

#ifndef GASOLINE_UNIT_TEST
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#endif

namespace gasoline {
namespace {

constexpr float kTwoPi = 6.28318530f;

struct Rng {
    uint32_t s = 0x5A171234u;
    float NextSigned() {
        uint32_t x = s;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        s = x ? x : 0x5A171234u;
        return (static_cast<float>(x & 0x00FFFFFFu) / 8388608.0f) - 1.0f;
    }
};

std::vector<float> SynthWarningBeep() {
    // Classic car dashboard low-fuel chime: dual-tone gentle ping (880 Hz + 1320 Hz).
    const int n = static_cast<int>(0.22f * kAudioSampleRate);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);
    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        float atk = std::min(1.0f, t / 0.012f);
        float rel = std::exp(-t * 14.0f);
        float tone = 0.65f * std::sin(kTwoPi * 880.0f * t) + 0.35f * std::sin(kTwoPi * 1320.0f * t);
        out[static_cast<size_t>(i)] = tone * atk * rel * 0.55f;
    }
    return out;
}

std::vector<float> SynthRefuelLoop() {
    // Soft seamless fuel-pump hum + liquid flow hiss (1.0 s loop).
    const int n = kAudioSampleRate;
    std::vector<float> out(static_cast<size_t>(n), 0.0f);
    Rng rng;
    float lp = 0.0f;
    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        float noise = rng.NextSigned();
        lp += 0.14f * (noise - lp);
        float hum = 0.22f * std::sin(kTwoPi * 110.0f * t) + 0.10f * std::sin(kTwoPi * 220.0f * t);
        float mod = 0.78f + 0.22f * std::sin(kTwoPi * 4.0f * t);
        out[static_cast<size_t>(i)] = (lp * 0.65f * mod + hum) * 0.45f;
    }
    return out;
}

std::vector<float> SynthCanisterPickup() {
    // Crisp metallic latch / canister clunk.
    const int n = static_cast<int>(0.18f * kAudioSampleRate);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);
    Rng rng;
    float lp = 0.0f;
    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        lp += 0.25f * (rng.NextSigned() - lp);
        float click1 = std::exp(-t * 48.0f) * (std::sin(kTwoPi * 520.0f * t) * 0.6f + lp * 0.4f);
        float click2 = (t > 0.055f) ? std::exp(-(t - 0.055f) * 35.0f) * std::sin(kTwoPi * 740.0f * (t - 0.055f)) * 0.5f
                                    : 0.0f;
        out[static_cast<size_t>(i)] = (click1 + click2) * 0.6f;
    }
    return out;
}

std::vector<float> SynthCanisterPour() {
    // Short glug-glug liquid pour completion.
    const int n = static_cast<int>(0.45f * kAudioSampleRate);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);
    Rng rng;
    float lp = 0.0f;
    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        lp += 0.18f * (rng.NextSigned() - lp);
        float env = std::min(1.0f, t / 0.03f) * std::max(0.0f, 1.0f - (t / 0.45f));
        float glug = 0.5f + 0.5f * std::sin(kTwoPi * 9.0f * t);
        float bubble = 0.25f * std::sin(kTwoPi * (260.0f + 120.0f * glug) * t);
        out[static_cast<size_t>(i)] = (lp * 0.7f + bubble) * glug * env * 0.6f;
    }
    return out;
}

#ifndef GASOLINE_UNIT_TEST

class FuelAudioEngine {
public:
    static constexpr int kNumBuffers = 4;
    static constexpr int kFramesPerBuf = 1024;
    static constexpr int kMaxVoices = 6;

    struct Voice {
        bool active = false;
        bool loop = false;
        const std::vector<float>* clip = nullptr;
        size_t pos = 0;
        float gain = 0.0f;
    };

    void Init() {
        std::lock_guard<std::mutex> lock(m_initMutex);
        if (m_initialized) return;

        m_warning = SynthWarningBeep();
        m_refuel = SynthRefuelLoop();
        m_pickup = SynthCanisterPickup();
        m_pour = SynthCanisterPour();

        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_PCM;
        fmt.nChannels = 1;
        fmt.nSamplesPerSec = kAudioSampleRate;
        fmt.wBitsPerSample = 16;
        fmt.nBlockAlign = 2;
        fmt.nAvgBytesPerSec = kAudioSampleRate * 2;

        if (waveOutOpen(&m_waveOut, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
            m_waveOut = nullptr;
            return;
        }
        for (int i = 0; i < kNumBuffers; ++i) {
            m_bufs[i].assign(kFramesPerBuf, 0);
            m_headers[i] = {};
            m_headers[i].lpData = reinterpret_cast<LPSTR>(m_bufs[i].data());
            m_headers[i].dwBufferLength = kFramesPerBuf * sizeof(int16_t);
            waveOutPrepareHeader(m_waveOut, &m_headers[i], sizeof(WAVEHDR));
            waveOutWrite(m_waveOut, &m_headers[i], sizeof(WAVEHDR));
        }

        m_running.store(true);
        m_thread = std::thread(&FuelAudioEngine::Worker, this);
        m_initialized = true;
    }

    void Shutdown() {
        std::lock_guard<std::mutex> lock(m_initMutex);
        if (!m_initialized) return;
        m_running.store(false);
        if (m_thread.joinable()) m_thread.join();
        if (m_waveOut) {
            waveOutReset(m_waveOut);
            for (int i = 0; i < kNumBuffers; ++i) {
                waveOutUnprepareHeader(m_waveOut, &m_headers[i], sizeof(WAVEHDR));
            }
            waveOutClose(m_waveOut);
            m_waveOut = nullptr;
        }
        std::lock_guard<std::mutex> vlock(m_voiceMutex);
        for (auto& v : m_voices) v = {};
        m_initialized = false;
    }

    void Apply(const Config& cfg, const SoundCommands& cmds, bool muted) {
        if (!m_initialized) return;
        std::lock_guard<std::mutex> lock(m_voiceMutex);
        m_muted = muted;

        if (cmds.playWarningBeep && cfg.warningVolume > 0.001f) {
            StartOneShot(&m_warning, cfg.warningVolume);
        }
        if (cmds.playCanisterBuy && cfg.refuelVolume > 0.001f) {
            StartOneShot(&m_pickup, cfg.refuelVolume);
        }
        if (cmds.playCanisterUse && cfg.refuelVolume > 0.001f) {
            StartOneShot(&m_pour, cfg.refuelVolume);
        }

        // Slot 0 is reserved for the continuous refuel loop.
        Voice& loopVoice = m_voices[0];
        if (cmds.refuelLoopActive && cfg.refuelVolume > 0.001f) {
            if (!loopVoice.active) {
                loopVoice.active = true;
                loopVoice.loop = true;
                loopVoice.clip = &m_refuel;
                loopVoice.pos = 0;
            }
            loopVoice.gain = cfg.refuelVolume;
        } else {
            loopVoice.active = false;
        }
    }

private:
    void StartOneShot(const std::vector<float>* clip, float gain) {
        if (!clip || clip->empty()) return;
        for (int i = 1; i < kMaxVoices; ++i) {
            if (!m_voices[i].active) {
                m_voices[i] = {true, false, clip, 0, gain};
                return;
            }
        }
        m_voices[1] = {true, false, clip, 0, gain};
    }

    void Mix(int16_t* dst, int frames) {
        std::lock_guard<std::mutex> lock(m_voiceMutex);
        for (int i = 0; i < frames; ++i) {
            float sum = 0.0f;
            if (!m_muted) {
                for (auto& v : m_voices) {
                    if (!v.active || !v.clip || v.clip->empty()) continue;
                    sum += (*v.clip)[v.pos] * v.gain;
                    ++v.pos;
                    if (v.pos >= v.clip->size()) {
                        if (v.loop) v.pos = 0;
                        else v.active = false;
                    }
                }
            }
            sum = std::clamp(sum, -1.0f, 1.0f);
            dst[i] = static_cast<int16_t>(sum * 32767.0f);
        }
    }

    void Worker() {
        while (m_running.load()) {
            bool wrote = false;
            for (int i = 0; i < kNumBuffers; ++i) {
                if ((m_headers[i].dwFlags & WHDR_DONE) != 0) {
                    Mix(m_bufs[i].data(), kFramesPerBuf);
                    waveOutWrite(m_waveOut, &m_headers[i], sizeof(WAVEHDR));
                    wrote = true;
                }
            }
            if (!wrote) Sleep(15);
        }
    }

    std::mutex m_initMutex;
    std::mutex m_voiceMutex;
    bool m_initialized = false;
    bool m_muted = false;
    std::atomic<bool> m_running{false};
    HWAVEOUT m_waveOut = nullptr;
    std::thread m_thread;
    std::array<Voice, kMaxVoices> m_voices{};
    std::array<WAVEHDR, kNumBuffers> m_headers{};
    std::array<std::vector<int16_t>, kNumBuffers> m_bufs{};

    std::vector<float> m_warning, m_refuel, m_pickup, m_pour;
};

FuelAudioEngine g_audio;

#endif  // GASOLINE_UNIT_TEST

}  // namespace

std::vector<float> SynthesizeFuelClip(FuelSound kind) {
    switch (kind) {
        case FuelSound::WarningBeep: return SynthWarningBeep();
        case FuelSound::RefuelLoop: return SynthRefuelLoop();
        case FuelSound::CanisterPickup: return SynthCanisterPickup();
        case FuelSound::CanisterPour: return SynthCanisterPour();
        default: return {};
    }
}

void InitFuelAudio() {
#ifndef GASOLINE_UNIT_TEST
    g_audio.Init();
#endif
}

void ShutdownFuelAudio() {
#ifndef GASOLINE_UNIT_TEST
    g_audio.Shutdown();
#endif
}

void ApplyFuelAudio(const Config& cfg, const SoundCommands& cmds, bool muted) {
#ifndef GASOLINE_UNIT_TEST
    g_audio.Apply(cfg, cmds, muted);
#else
    (void)cfg;
    (void)cmds;
    (void)muted;
#endif
}

}  // namespace gasoline
