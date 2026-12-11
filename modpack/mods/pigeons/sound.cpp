#include "sound.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>

#ifndef PIGEONS_UNIT_TEST
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#endif

namespace pigeons {

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kTwoPi = 6.28318530f;

// Deterministic fast xorshift32 noise for reproducible procedural synthesis.
struct SynthRng {
    uint32_t state = 0x12345678u;
    explicit SynthRng(uint32_t seed) : state(seed ? seed : 0xA5A5A5A5u) {}
    float NextSigned() {
        uint32_t x = state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        state = x;
        return (static_cast<float>(x & 0x00FFFFFFu) / 8388608.0f) - 1.0f;
    }
};

float SmoothStep(float edge0, float edge1, float x) {
    if (edge1 <= edge0) return x >= edge1 ? 1.0f : 0.0f;
    float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Smooth bell syllable envelope with gentle attack and release.
float SyllableEnv(float t, float start, float dur) {
    if (t < start || t > start + dur || dur <= 0.0f) return 0.0f;
    float u = (t - start) / dur;
    float atk = SmoothStep(0.0f, 0.22f, u);
    float rel = 1.0f - SmoothStep(0.55f, 1.0f, u);
    return atk * rel;
}

// Simple 1-pole low-pass filter state.
struct LowPass {
    float y = 0.0f;
    float Process(float x, float cutoffHz) {
        float rc = 1.0f / (kTwoPi * std::max(20.0f, cutoffHz));
        float dt = 1.0f / static_cast<float>(kAudioSampleRate);
        float a = dt / (rc + dt);
        y += a * (x - y);
        return y;
    }
};

// Simple 1-pole high-pass filter state.
struct HighPass {
    float prevX = 0.0f;
    float y = 0.0f;
    float Process(float x, float cutoffHz) {
        float rc = 1.0f / (kTwoPi * std::max(20.0f, cutoffHz));
        float dt = 1.0f / static_cast<float>(kAudioSampleRate);
        float a = rc / (rc + dt);
        y = a * (y + x - prevX);
        prevX = x;
        return y;
    }
};

void NormalizePeak(std::vector<float>& buf, float targetPeak) {
    float peak = 0.0f;
    for (float s : buf) peak = std::max(peak, std::fabs(s));
    if (peak > 1e-5f) {
        float scale = targetPeak / peak;
        for (float& s : buf) s *= scale;
    }
}

std::vector<float> SynthCoo(int variant) {
    // Classic rock pigeon (Columba livia) vocalization:
    // warm 430-540 Hz throat fundamental with characteristic 26-31 Hz rolling trill.
    const float baseFreq = (variant == 0) ? 470.0f : ((variant == 1) ? 525.0f : 435.0f);
    const float trillHz = (variant == 0) ? 28.0f : ((variant == 1) ? 31.0f : 25.5f);
    const float duration = (variant == 2) ? 0.62f : 0.88f;
    const int n = static_cast<int>(duration * kAudioSampleRate);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);

    SynthRng rng(0xC00100u + static_cast<uint32_t>(variant * 97));
    LowPass breathLp;
    float phase = 0.0f;
    float phase2 = 0.0f;

    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        float env = 0.0f;
        float pitchMul = 1.0f;

        if (variant == 0) {
            // "coo-roo ... c'too-coo"
            float e1 = SyllableEnv(t, 0.02f, 0.24f);
            float e2 = SyllableEnv(t, 0.30f, 0.16f);
            float e3 = SyllableEnv(t, 0.50f, 0.32f);
            env = e1 * 0.85f + e2 * 0.95f + e3 * 1.0f;
            if (e1 > 0.01f) pitchMul = 0.95f + 0.12f * std::sin(kPi * (t - 0.02f) / 0.24f);
            else if (e2 > 0.01f) pitchMul = 1.06f + 0.08f * ((t - 0.30f) / 0.16f);
            else if (e3 > 0.01f) pitchMul = 1.04f - 0.16f * ((t - 0.50f) / 0.32f);
        } else if (variant == 1) {
            // Soft curious double "coo-rooo"
            float e1 = SyllableEnv(t, 0.03f, 0.22f);
            float e2 = SyllableEnv(t, 0.30f, 0.44f);
            env = e1 * 0.80f + e2 * 1.0f;
            if (e1 > 0.01f) pitchMul = 0.96f + 0.10f * ((t - 0.03f) / 0.22f);
            else if (e2 > 0.01f) pitchMul = 1.05f - 0.18f * ((t - 0.30f) / 0.44f);
        } else {
            // Short gentle perched "cooo-oo"
            float e1 = SyllableEnv(t, 0.03f, 0.48f);
            env = e1;
            pitchMul = 1.02f - 0.14f * (t / 0.55f);
        }

        // Rolling pigeon throat vibrato (both frequency and amplitude modulation).
        float trill = std::sin(kTwoPi * trillHz * t);
        float am = 0.72f + 0.28f * trill;
        float freq = baseFreq * pitchMul * (1.0f + 0.045f * trill);

        phase += kTwoPi * freq / static_cast<float>(kAudioSampleRate);
        phase2 += kTwoPi * (freq * 2.0f) / static_cast<float>(kAudioSampleRate);

        float tone = std::sin(phase) * 0.80f + std::sin(phase2) * 0.16f + std::sin(phase * 3.0f) * 0.04f;
        float breath = breathLp.Process(rng.NextSigned(), 900.0f) * 0.07f;
        out[static_cast<size_t>(i)] = (tone * am + breath) * env;
    }

    NormalizePeak(out, 0.62f);
    return out;
}

std::vector<float> SynthWingFlap(int variant) {
    // Rapid bursts of soft low-passed air whooshes + subtle chest thump (flushing takeoff).
    const int flaps = (variant == 0) ? 5 : 4;
    const float flapRate = (variant == 0) ? 14.5f : 12.5f;
    const float duration = static_cast<float>(flaps) / flapRate + 0.08f;
    const int n = static_cast<int>(duration * kAudioSampleRate);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);

    SynthRng rng(0xF1A900u + static_cast<uint32_t>(variant * 131));
    LowPass lp;
    HighPass hp;
    LowPass bodyLp;

    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        float overall = SmoothStep(0.0f, 0.03f, t) * (1.0f - SmoothStep(duration - 0.12f, duration, t));
        float flapPos = t * flapRate;
        float frac = flapPos - std::floor(flapPos);
        // Each wing downstroke has a crisp whoosh pulse.
        float pulse = std::pow(std::sin(kPi * frac), 2.2f);
        // Slight decay across consecutive beats as the bird gains altitude.
        float fade = 1.0f - 0.11f * std::floor(flapPos);
        fade = std::max(0.35f, fade);

        float white = rng.NextSigned();
        float air = lp.Process(hp.Process(white, 170.0f), 1100.0f + 500.0f * pulse);
        float thump = bodyLp.Process(std::sin(kTwoPi * (115.0f + 45.0f * (1.0f - frac)) * t), 240.0f) * 0.25f;
        out[static_cast<size_t>(i)] = (air * 0.85f + thump) * pulse * fade * overall;
    }

    NormalizePeak(out, 0.72f);
    return out;
}

std::vector<float> SynthPeck(int variant) {
    const float duration = 0.09f;
    const int n = static_cast<int>(duration * kAudioSampleRate);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);
    SynthRng rng(0x9EC400u + static_cast<uint32_t>(variant * 53));
    LowPass lp;
    HighPass hp;

    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        float tap1 = std::exp(-t * 140.0f);
        float tap2 = (t > 0.038f) ? std::exp(-(t - 0.038f) * 165.0f) * 0.65f : 0.0f;
        float env = tap1 + tap2;
        float noise = lp.Process(hp.Process(rng.NextSigned(), 600.0f), 2600.0f);
        float knock = std::sin(kTwoPi * 950.0f * t) * 0.35f;
        out[static_cast<size_t>(i)] = (noise * 0.75f + knock) * env;
    }
    NormalizePeak(out, 0.42f);
    return out;
}

std::vector<float> SynthFeedToss() {
    const float duration = 0.26f;
    const int n = static_cast<int>(duration * kAudioSampleRate);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);
    SynthRng rng(0xFEED01u);
    LowPass lp;
    HighPass hp;

    // Soft rustling scatter of small bread crumbs hitting concrete.
    static constexpr float kDrops[] = {0.01f, 0.045f, 0.075f, 0.11f, 0.145f, 0.18f};
    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        float env = 0.0f;
        for (float d : kDrops) {
            if (t >= d) env += std::exp(-(t - d) * 95.0f) * 0.45f;
        }
        float rustle = lp.Process(hp.Process(rng.NextSigned(), 900.0f), 3800.0f);
        out[static_cast<size_t>(i)] = rustle * std::min(1.0f, env);
    }
    NormalizePeak(out, 0.45f);
    return out;
}

std::vector<float> SynthBondChirp() {
    // Happy warm rising double-coo chirp when bonding or bringing a gift.
    const float duration = 0.46f;
    const int n = static_cast<int>(duration * kAudioSampleRate);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);
    float phase = 0.0f;

    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        float e1 = SyllableEnv(t, 0.01f, 0.16f);
        float e2 = SyllableEnv(t, 0.19f, 0.24f);
        float env = e1 * 0.85f + e2;

        float freq = 540.0f;
        if (e1 > 0.01f) freq = 520.0f + 130.0f * ((t - 0.01f) / 0.16f);
        else if (e2 > 0.01f) freq = 620.0f + 180.0f * ((t - 0.19f) / 0.24f);

        float trill = std::sin(kTwoPi * 26.0f * t);
        freq *= (1.0f + 0.03f * trill);
        phase += kTwoPi * freq / static_cast<float>(kAudioSampleRate);
        out[static_cast<size_t>(i)] = (std::sin(phase) * 0.82f + std::sin(phase * 2.0f) * 0.18f) * env;
    }
    NormalizePeak(out, 0.58f);
    return out;
}

std::vector<float> SynthWhistle() {
    // Crisp human two-tone whistle call for commanding/rallying the flock.
    const float duration = 0.36f;
    const int n = static_cast<int>(duration * kAudioSampleRate);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);
    SynthRng rng(0x71571Eu);
    LowPass lp;
    HighPass hp;
    float phase = 0.0f;

    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        float e1 = SyllableEnv(t, 0.01f, 0.13f);
        float e2 = SyllableEnv(t, 0.16f, 0.18f);
        float env = e1 + e2;

        float freq = 1480.0f;
        if (e1 > 0.01f) freq = 1380.0f + 360.0f * ((t - 0.01f) / 0.13f);
        else if (e2 > 0.01f) freq = 1760.0f - 280.0f * ((t - 0.16f) / 0.18f);

        phase += kTwoPi * freq / static_cast<float>(kAudioSampleRate);
        float air = lp.Process(hp.Process(rng.NextSigned(), 1200.0f), 3200.0f) * 0.08f;
        out[static_cast<size_t>(i)] = (std::sin(phase) * 0.90f + std::sin(phase * 2.0f) * 0.06f + air) * env;
    }
    NormalizePeak(out, 0.50f);
    return out;
}

std::vector<float> SynthAngrySquawk(int variant) {
    // Harsh rapid alarm coo/screech when provoked or attacking.
    const float duration = 0.34f;
    const int n = static_cast<int>(duration * kAudioSampleRate);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);
    SynthRng rng(0xA96200u + static_cast<uint32_t>(variant * 71));
    LowPass lp;
    float phase = 0.0f;
    float baseFreq = (variant == 0) ? 740.0f : 830.0f;

    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        float e1 = SyllableEnv(t, 0.01f, 0.14f);
        float e2 = SyllableEnv(t, 0.16f, 0.16f);
        float env = e1 + e2 * 0.92f;

        float mod = std::sin(kTwoPi * 42.0f * t);
        float freq = baseFreq * (1.08f - 0.25f * (t / duration)) * (1.0f + 0.09f * mod);
        phase += kTwoPi * freq / static_cast<float>(kAudioSampleRate);

        float harsh = std::tanh((std::sin(phase) * 0.75f + std::sin(phase * 2.0f) * 0.42f +
                                 std::sin(phase * 3.0f) * 0.25f) * 1.6f);
        float grit = lp.Process(rng.NextSigned(), 1900.0f) * 0.18f;
        out[static_cast<size_t>(i)] = (harsh + grit) * (0.68f + 0.32f * mod) * env;
    }
    NormalizePeak(out, 0.68f);
    return out;
}

std::vector<float> SynthDiveSwoosh() {
    // Fast descending aerodynamic air swoosh for dive-bombing pigeons.
    const float duration = 0.30f;
    const int n = static_cast<int>(duration * kAudioSampleRate);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);
    SynthRng rng(0xD17E01u);
    LowPass lp;
    HighPass hp;

    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        float u = t / duration;
        float env = SmoothStep(0.0f, 0.35f, u) * (1.0f - SmoothStep(0.55f, 1.0f, u));
        float cutoff = 1800.0f - 1250.0f * u;  // Doppler pitch drop
        float filtered = lp.Process(hp.Process(rng.NextSigned(), 220.0f), cutoff);
        out[static_cast<size_t>(i)] = filtered * env;
    }
    NormalizePeak(out, 0.64f);
    return out;
}

std::vector<float> SynthSplat() {
    const float duration = 0.14f;
    const int n = static_cast<int>(duration * kAudioSampleRate);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);
    SynthRng rng(0x591A71u);
    LowPass lp;
    float phase = 0.0f;

    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        float env = std::exp(-t * 36.0f);
        float freq = 360.0f * std::exp(-t * 18.0f) + 75.0f;
        phase += kTwoPi * freq / static_cast<float>(kAudioSampleRate);
        float wet = lp.Process(rng.NextSigned(), 1600.0f * env + 300.0f);
        out[static_cast<size_t>(i)] = (wet * 0.72f + std::sin(phase) * 0.45f) * env;
    }
    NormalizePeak(out, 0.56f);
    return out;
}

std::vector<float> SynthHurt() {
    // High startled distress chirp + rapid feather flutter.
    const float duration = 0.24f;
    const int n = static_cast<int>(duration * kAudioSampleRate);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);
    SynthRng rng(0x402701u);
    LowPass lp;
    float phase = 0.0f;

    for (int i = 0; i < n; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kAudioSampleRate);
        float u = t / duration;
        float env = SmoothStep(0.0f, 0.08f, u) * (1.0f - SmoothStep(0.35f, 1.0f, u));
        float freq = 1080.0f - 480.0f * u + 70.0f * std::sin(kTwoPi * 38.0f * t);
        phase += kTwoPi * freq / static_cast<float>(kAudioSampleRate);
        float flutter = lp.Process(rng.NextSigned(), 1400.0f) * 0.35f;
        out[static_cast<size_t>(i)] = (std::sin(phase) * 0.72f + std::sin(phase * 2.0f) * 0.22f + flutter) * env;
    }
    NormalizePeak(out, 0.66f);
    return out;
}

#ifndef PIGEONS_UNIT_TEST

constexpr int kMaxVoices = 10;
constexpr int kNumBuffers = 4;
constexpr int kFramesPerBuffer = 1024;  // ~46ms at 22050 Hz

struct ActiveVoice {
    const std::vector<float>* clip = nullptr;
    float pos = 0.0f;
    float rate = 1.0f;
    float gainL = 0.0f;
    float gainR = 0.0f;
    bool active = false;
};

struct ClipBank {
    std::vector<float> coo[3];
    std::vector<float> wingFlap[2];
    std::vector<float> peck[2];
    std::vector<float> feedToss;
    std::vector<float> bondChirp;
    std::vector<float> whistle;
    std::vector<float> angrySquawk[2];
    std::vector<float> diveSwoosh;
    std::vector<float> splat;
    std::vector<float> hurt;
    bool built = false;

    void BuildOnce() {
        if (built) return;
        for (int i = 0; i < 3; ++i) coo[i] = GeneratePigeonClip(PigeonSound::Coo, i);
        for (int i = 0; i < 2; ++i) wingFlap[i] = GeneratePigeonClip(PigeonSound::WingFlap, i);
        for (int i = 0; i < 2; ++i) peck[i] = GeneratePigeonClip(PigeonSound::Peck, i);
        feedToss = GeneratePigeonClip(PigeonSound::FeedToss, 0);
        bondChirp = GeneratePigeonClip(PigeonSound::BondChirp, 0);
        whistle = GeneratePigeonClip(PigeonSound::Whistle, 0);
        for (int i = 0; i < 2; ++i) angrySquawk[i] = GeneratePigeonClip(PigeonSound::AngrySquawk, i);
        diveSwoosh = GeneratePigeonClip(PigeonSound::DiveSwoosh, 0);
        splat = GeneratePigeonClip(PigeonSound::Splat, 0);
        hurt = GeneratePigeonClip(PigeonSound::Hurt, 0);
        built = true;
    }

    const std::vector<float>* Pick(PigeonSound s, uint32_t r) const {
        switch (s) {
            case PigeonSound::Coo: return &coo[r % 3];
            case PigeonSound::WingFlap: return &wingFlap[r % 2];
            case PigeonSound::Peck: return &peck[r % 2];
            case PigeonSound::FeedToss: return &feedToss;
            case PigeonSound::BondChirp: return &bondChirp;
            case PigeonSound::Whistle: return &whistle;
            case PigeonSound::AngrySquawk: return &angrySquawk[r % 2];
            case PigeonSound::DiveSwoosh: return &diveSwoosh;
            case PigeonSound::Splat: return &splat;
            case PigeonSound::Hurt: return &hurt;
            default: return nullptr;
        }
    }
};

class PigeonAudioEngine {
public:
    void Init() {
        std::lock_guard<std::mutex> lock(m_initMutex);
        if (m_initialized) return;

        m_bank.BuildOnce();
        m_wakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!m_wakeEvent) return;

        WAVEFORMATEX wf{};
        wf.wFormatTag = WAVE_FORMAT_PCM;
        wf.nChannels = 2;
        wf.nSamplesPerSec = kAudioSampleRate;
        wf.wBitsPerSample = 16;
        wf.nBlockAlign = wf.nChannels * (wf.wBitsPerSample / 8);
        wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;

        MMRESULT res = waveOutOpen(&m_waveOut, WAVE_MAPPER, &wf,
                                   reinterpret_cast<DWORD_PTR>(m_wakeEvent), 0, CALLBACK_EVENT);
        if (res != MMSYSERR_NOERROR || !m_waveOut) {
            CloseHandle(m_wakeEvent);
            m_wakeEvent = nullptr;
            m_waveOut = nullptr;
            return;
        }

        for (int i = 0; i < kNumBuffers; ++i) {
            m_pcmBufs[i].assign(static_cast<size_t>(kFramesPerBuffer * 2), 0);
            std::memset(&m_headers[i], 0, sizeof(WAVEHDR));
            m_headers[i].lpData = reinterpret_cast<LPSTR>(m_pcmBufs[i].data());
            m_headers[i].dwBufferLength = static_cast<DWORD>(m_pcmBufs[i].size() * sizeof(int16_t));
            waveOutPrepareHeader(m_waveOut, &m_headers[i], sizeof(WAVEHDR));
            waveOutWrite(m_waveOut, &m_headers[i], sizeof(WAVEHDR));
        }

        m_running.store(true);
        m_initialized = true;
        m_thread = std::thread([this]() { MixerLoop(); });
    }

    void Shutdown() {
        std::lock_guard<std::mutex> lock(m_initMutex);
        if (!m_initialized) return;

        m_running.store(false);
        if (m_wakeEvent) SetEvent(m_wakeEvent);
        if (m_thread.joinable()) m_thread.join();

        if (m_waveOut) {
            waveOutReset(m_waveOut);
            for (int i = 0; i < kNumBuffers; ++i) {
                waveOutUnprepareHeader(m_waveOut, &m_headers[i], sizeof(WAVEHDR));
            }
            waveOutClose(m_waveOut);
            m_waveOut = nullptr;
        }
        if (m_wakeEvent) {
            CloseHandle(m_wakeEvent);
            m_wakeEvent = nullptr;
        }
        {
            std::lock_guard<std::mutex> vlock(m_voiceMutex);
            for (auto& v : m_voices) v.active = false;
        }
        m_initialized = false;
    }

    void UpdateListener(const sa::CVector& pos, const sa::CVector& fwd, const sa::CVector& up,
                        bool muted, float masterVolume01) {
        std::lock_guard<std::mutex> lock(m_voiceMutex);
        m_listenerPos = pos;
        m_listenerFwd = fwd;
        m_listenerUp = up;
        m_muted = muted;
        m_masterVol = std::clamp(masterVolume01, 0.0f, 1.0f);
    }

    void Play(PigeonSound sound, const sa::CVector& worldPos, float gain, bool is2D) {
        if (!m_initialized || gain <= 0.005f) return;

        std::lock_guard<std::mutex> lock(m_voiceMutex);
        if (m_muted || m_masterVol <= 0.005f) return;

        float gL = 0.7071f;
        float gR = 0.7071f;
        if (!is2D) {
            float maxDist = (sound == PigeonSound::Peck) ? 14.0f
                            : (sound == PigeonSound::AngrySquawk ? 42.0f : 34.0f);
            ComputeSpatialGainPan(m_listenerPos, m_listenerFwd, m_listenerUp, worldPos, maxDist, gL, gR);
        }
        gL *= gain * m_masterVol;
        gR *= gain * m_masterVol;
        if (gL < 0.01f && gR < 0.01f) return;

        m_playRng ^= m_playRng << 13;
        m_playRng ^= m_playRng >> 17;
        m_playRng ^= m_playRng << 5;
        const std::vector<float>* clip = m_bank.Pick(sound, m_playRng);
        if (!clip || clip->empty()) return;

        // Slight natural pitch variation (+/- 8%) so simultaneous pigeons sound organic.
        float pitchJitter = 0.92f + (static_cast<float>((m_playRng >> 8) & 0xFFu) / 255.0f) * 0.16f;

        // Pick first free voice, or steal the furthest-along voice.
        int slot = -1;
        float maxProgress = -1.0f;
        for (int i = 0; i < kMaxVoices; ++i) {
            if (!m_voices[i].active) {
                slot = i;
                break;
            }
            float prog = m_voices[i].pos / static_cast<float>(std::max<size_t>(1, m_voices[i].clip->size()));
            if (prog > maxProgress) {
                maxProgress = prog;
                slot = i;
            }
        }
        if (slot < 0) return;

        m_voices[slot].clip = clip;
        m_voices[slot].pos = 0.0f;
        m_voices[slot].rate = pitchJitter;
        m_voices[slot].gainL = gL;
        m_voices[slot].gainR = gR;
        m_voices[slot].active = true;
    }

private:
    void MixBlock(int16_t* dst, int frames) {
        std::lock_guard<std::mutex> lock(m_voiceMutex);
        if (m_muted) {
            std::memset(dst, 0, static_cast<size_t>(frames * 2) * sizeof(int16_t));
            return;
        }

        for (int i = 0; i < frames; ++i) {
            float sumL = 0.0f;
            float sumR = 0.0f;
            for (int v = 0; v < kMaxVoices; ++v) {
                ActiveVoice& av = m_voices[v];
                if (!av.active || !av.clip) continue;
                size_t idx = static_cast<size_t>(av.pos);
                if (idx >= av.clip->size()) {
                    av.active = false;
                    continue;
                }
                float frac = av.pos - static_cast<float>(idx);
                float s0 = (*av.clip)[idx];
                float s1 = (idx + 1 < av.clip->size()) ? (*av.clip)[idx + 1] : 0.0f;
                float sample = s0 + (s1 - s0) * frac;
                sumL += sample * av.gainL;
                sumR += sample * av.gainR;
                av.pos += av.rate;
                if (static_cast<size_t>(av.pos) >= av.clip->size()) {
                    av.active = false;
                }
            }
            // Gentle soft clip so overlapping flock bursts stay clean.
            float outL = std::tanh(sumL);
            float outR = std::tanh(sumR);
            dst[i * 2 + 0] = static_cast<int16_t>(std::clamp(outL * 32000.0f, -32767.0f, 32767.0f));
            dst[i * 2 + 1] = static_cast<int16_t>(std::clamp(outR * 32000.0f, -32767.0f, 32767.0f));
        }
    }

    void MixerLoop() {
        while (m_running.load()) {
            WaitForSingleObject(m_wakeEvent, 60);
            if (!m_running.load()) break;

            for (int i = 0; i < kNumBuffers; ++i) {
                if ((m_headers[i].dwFlags & WHDR_DONE) != 0) {
                    MixBlock(m_pcmBufs[i].data(), kFramesPerBuffer);
                    waveOutWrite(m_waveOut, &m_headers[i], sizeof(WAVEHDR));
                }
            }
        }
    }

    std::mutex m_initMutex;
    std::mutex m_voiceMutex;
    bool m_initialized = false;
    std::atomic<bool> m_running{false};
    HANDLE m_wakeEvent = nullptr;
    HWAVEOUT m_waveOut = nullptr;
    std::thread m_thread;

    ClipBank m_bank;
    std::array<ActiveVoice, kMaxVoices> m_voices{};
    std::array<WAVEHDR, kNumBuffers> m_headers{};
    std::array<std::vector<int16_t>, kNumBuffers> m_pcmBufs{};

    sa::CVector m_listenerPos{};
    sa::CVector m_listenerFwd{0.0f, 1.0f, 0.0f};
    sa::CVector m_listenerUp{0.0f, 0.0f, 1.0f};
    bool m_muted = false;
    float m_masterVol = 0.8f;
    uint32_t m_playRng = 0x51A09E37u;
};

PigeonAudioEngine g_audio;

#endif  // PIGEONS_UNIT_TEST

}  // namespace

std::vector<float> GeneratePigeonClip(PigeonSound sound, int variant) {
    switch (sound) {
        case PigeonSound::Coo: return SynthCoo(variant % 3);
        case PigeonSound::WingFlap: return SynthWingFlap(variant % 2);
        case PigeonSound::Peck: return SynthPeck(variant % 2);
        case PigeonSound::FeedToss: return SynthFeedToss();
        case PigeonSound::BondChirp: return SynthBondChirp();
        case PigeonSound::Whistle: return SynthWhistle();
        case PigeonSound::AngrySquawk: return SynthAngrySquawk(variant % 2);
        case PigeonSound::DiveSwoosh: return SynthDiveSwoosh();
        case PigeonSound::Splat: return SynthSplat();
        case PigeonSound::Hurt: return SynthHurt();
        default: return {};
    }
}

void ComputeSpatialGainPan(const sa::CVector& listenerPos, const sa::CVector& listenerFwd,
                           const sa::CVector& listenerUp, const sa::CVector& sourcePos,
                           float maxDist, float& outLeft, float& outRight) {
    if (maxDist <= 0.5f) {
        outLeft = 0.0f;
        outRight = 0.0f;
        return;
    }

    sa::CVector delta = sourcePos - listenerPos;
    float dist = delta.Length();
    if (dist >= maxDist) {
        outLeft = 0.0f;
        outRight = 0.0f;
        return;
    }

    // Smooth rolloff: full strength within 2.5m, quadratic falloff to 0 at maxDist.
    float t = (dist <= 2.5f) ? 0.0f : ((dist - 2.5f) / (maxDist - 2.5f));
    float atten = (1.0f - t) * (1.0f - t);

    float pan = 0.0f;
    if (dist > 0.15f) {
        sa::CVector fwd = listenerFwd.Normalized();
        sa::CVector up = listenerUp.Normalized();
        // Right vector = Cross(fwd, up) in GTA SA's Z-up coordinate system.
        sa::CVector right{
            fwd.y * up.z - fwd.z * up.y,
            fwd.z * up.x - fwd.x * up.z,
            fwd.x * up.y - fwd.y * up.x,
        };
        float rLen = right.Length();
        if (rLen > 1e-4f) {
            right = right * (1.0f / rLen);
            pan = std::clamp((delta * (1.0f / dist)).Dot(right), -1.0f, 1.0f);
        }
    }

    // Equal-power stereo pan curve: angle in [0, pi/2].
    float angle = (pan + 1.0f) * (0.25f * kPi);
    outLeft = atten * std::cos(angle);
    outRight = atten * std::sin(angle);
}

void InitPigeonAudio() {
#ifndef PIGEONS_UNIT_TEST
    g_audio.Init();
#endif
}

void ShutdownPigeonAudio() {
#ifndef PIGEONS_UNIT_TEST
    g_audio.Shutdown();
#endif
}

void UpdatePigeonAudioListener(const sa::CVector& pos, const sa::CVector& fwd, const sa::CVector& up,
                               bool muted, float masterVolume01) {
#ifndef PIGEONS_UNIT_TEST
    g_audio.UpdateListener(pos, fwd, up, muted, masterVolume01);
#else
    (void)pos; (void)fwd; (void)up; (void)muted; (void)masterVolume01;
#endif
}

void PlayPigeonSound(PigeonSound sound, const sa::CVector& worldPos, float gain, bool is2D) {
#ifndef PIGEONS_UNIT_TEST
    g_audio.Play(sound, worldPos, gain, is2D);
#else
    (void)sound; (void)worldPos; (void)gain; (void)is2D;
#endif
}

}  // namespace pigeons
