#pragma once
// Quite OK Audio (QOA) codec for streaming car radio music (3.2 bits/sample, 1 or 2 channels).
// Each packet carries its own LMS filter state so lost UDP frames never desynchronize the decoder:
//   [u8 channels (1|2)][u16 samplesPerChannel][channels x (4xi16 history + 4xi16 weights)][slices x u64]
// A 20 ms 24 kHz stereo frame is 419 bytes; a 20 ms 16 kHz mono frame is 147 bytes (both fit inside kRelayMtu = 576).
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace coop::qoa {

constexpr int kSliceLen = 20;
constexpr int kLmsLen = 4;
constexpr int kMaxChannels = 2;

inline constexpr int kQuantTab[17] = {7, 7, 7, 5, 5, 3, 3, 1, 0, 0, 2, 2, 4, 4, 6, 6, 6};
inline constexpr int kReciprocalTab[16] = {65536, 9363, 3121, 1457, 781, 475, 311, 216, 156, 117, 90, 71, 57, 47, 39, 32};
inline constexpr int kDequantTab[16][8] = {
    {1, -1, 3, -3, 5, -5, 7, -7},
    {5, -5, 18, -18, 32, -32, 49, -49},
    {16, -16, 53, -53, 95, -95, 147, -147},
    {34, -34, 113, -113, 203, -203, 315, -315},
    {63, -63, 210, -210, 378, -378, 588, -588},
    {104, -104, 345, -345, 621, -621, 966, -966},
    {158, -158, 528, -528, 950, -950, 1477, -1477},
    {228, -228, 760, -760, 1368, -1368, 2128, -2128},
    {316, -316, 1053, -1053, 1895, -1895, 2947, -2947},
    {422, -422, 1405, -1405, 2529, -2529, 3934, -3934},
    {548, -548, 1828, -1828, 3290, -3290, 5117, -5117},
    {696, -696, 2320, -2320, 4176, -4176, 6496, -6496},
    {868, -868, 2893, -2893, 5207, -5207, 8099, -8099},
    {1064, -1064, 3548, -3548, 6386, -6386, 9933, -9933},
    {1286, -1286, 4288, -4288, 7718, -7718, 12005, -12005},
    {1536, -1536, 5120, -5120, 9216, -9216, 14336, -14336},
};

struct Lms {
    int history[kLmsLen] = {};
    int weights[kLmsLen] = {0, 0, -(1 << 13), 1 << 14};

    int Predict() const {
        int p = 0;
        for (int i = 0; i < kLmsLen; ++i) p += weights[i] * history[i];
        return p >> 13;
    }

    void Update(int sample, int residual) {
        int delta = residual >> 4;
        for (int i = 0; i < kLmsLen; ++i) weights[i] += history[i] < 0 ? -delta : delta;
        for (int i = 0; i < kLmsLen - 1; ++i) history[i] = history[i + 1];
        history[kLmsLen - 1] = sample;
    }

    void ClampToInt16() {
        for (int i = 0; i < kLmsLen; ++i) {
            history[i] = std::clamp(history[i], -32768, 32767);
            weights[i] = std::clamp(weights[i], -32768, 32767);
        }
    }
};

struct EncoderState {
    Lms lms[kMaxChannels];
    int lastSf[kMaxChannels] = {};

    void Reset() {
        for (int c = 0; c < kMaxChannels; ++c) {
            lms[c] = Lms{};
            lastSf[c] = 0;
        }
    }
};

inline int Div(int v, int sf) {
    int n = (v * kReciprocalTab[sf] + (1 << 15)) >> 16;
    n += ((v > 0) - (v < 0)) - ((n > 0) - (n < 0));
    return n;
}

inline int ClampS16(int v) { return std::clamp(v, -32768, 32767); }

inline std::vector<uint8_t> Encode(const int16_t* pcm, int samplesPerCh, int channels, EncoderState& st) {
    if (channels < 1 || channels > kMaxChannels || samplesPerCh <= 0 || samplesPerCh > 4096) return {};
    int slices = (samplesPerCh + kSliceLen - 1) / kSliceLen;
    std::vector<uint8_t> out(3 + channels * 16 + slices * channels * 8);
    uint8_t* p = out.data();
    *p++ = (uint8_t)channels;
    uint16_t n16 = (uint16_t)samplesPerCh;
    memcpy(p, &n16, 2);
    p += 2;

    // Write the initial LMS state (clamped to int16 so encoder & decoder start identically).
    for (int c = 0; c < channels; ++c) {
        st.lms[c].ClampToInt16();
        for (int i = 0; i < kLmsLen; ++i) {
            int16_t v = (int16_t)st.lms[c].history[i];
            memcpy(p, &v, 2);
            p += 2;
        }
        for (int i = 0; i < kLmsLen; ++i) {
            int16_t v = (int16_t)st.lms[c].weights[i];
            memcpy(p, &v, 2);
            p += 2;
        }
    }

    for (int offset = 0; offset < samplesPerCh; offset += kSliceLen) {
        int len = std::min(kSliceLen, samplesPerCh - offset);
        for (int c = 0; c < channels; ++c) {
            uint64_t bestRank = UINT64_MAX;
            uint64_t bestSlice = 0;
            Lms bestLms{};
            int bestSf = 0;
            int prevSf = st.lastSf[c];

            for (int sfi = 0; sfi < 16; ++sfi) {
                int sf = (sfi + prevSf) & 15;
                Lms lms = st.lms[c];
                uint64_t slice = (uint64_t)sf;
                uint64_t curRank = 0;

                for (int i = 0; i < len; ++i) {
                    int sample = pcm[(offset + i) * channels + c];
                    int pred = lms.Predict();
                    int residual = sample - pred;
                    int scaled = Div(residual, sf);
                    int clamped = std::clamp(scaled, -8, 8);
                    int q = kQuantTab[clamped + 8];
                    int dequant = kDequantTab[sf][q];
                    int recon = ClampS16(pred + dequant);

                    int64_t wsum = (int64_t)lms.weights[0] * lms.weights[0] +
                                   (int64_t)lms.weights[1] * lms.weights[1] +
                                   (int64_t)lms.weights[2] * lms.weights[2] +
                                   (int64_t)lms.weights[3] * lms.weights[3];
                    int64_t wp = (wsum >> 18) - 0x8ff;
                    if (wp > 0) curRank += (uint64_t)(wp * wp);

                    int64_t err = sample - recon;
                    curRank += (uint64_t)(err * err);
                    if (curRank >= bestRank) break;

                    lms.Update(recon, dequant);
                    slice = (slice << 3) | (uint64_t)q;
                }

                if (curRank < bestRank) {
                    bestRank = curRank;
                    bestSlice = slice << ((kSliceLen - len) * 3);
                    bestLms = lms;
                    bestSf = sf;
                }
            }

            st.lms[c] = bestLms;
            st.lastSf[c] = bestSf;
            memcpy(p, &bestSlice, 8);
            p += 8;
        }
    }
    return out;
}

inline bool Decode(const uint8_t* data, size_t size, std::vector<int16_t>& pcm, int& outChannels, int& outSamplesPerCh) {
    if (size < 3) return false;
    int channels = data[0];
    uint16_t n16 = 0;
    memcpy(&n16, data + 1, 2);
    int samplesPerCh = n16;
    if (channels < 1 || channels > kMaxChannels || samplesPerCh <= 0 || samplesPerCh > 4096) return false;
    int slices = (samplesPerCh + kSliceLen - 1) / kSliceLen;
    size_t expected = 3 + (size_t)channels * 16 + (size_t)slices * (size_t)channels * 8;
    if (size != expected) return false;

    const uint8_t* p = data + 3;
    Lms lms[kMaxChannels];
    for (int c = 0; c < channels; ++c) {
        for (int i = 0; i < kLmsLen; ++i) {
            int16_t v = 0;
            memcpy(&v, p, 2);
            p += 2;
            lms[c].history[i] = v;
        }
        for (int i = 0; i < kLmsLen; ++i) {
            int16_t v = 0;
            memcpy(&v, p, 2);
            p += 2;
            lms[c].weights[i] = v;
        }
    }

    pcm.resize((size_t)samplesPerCh * (size_t)channels);
    for (int offset = 0; offset < samplesPerCh; offset += kSliceLen) {
        int len = std::min(kSliceLen, samplesPerCh - offset);
        for (int c = 0; c < channels; ++c) {
            uint64_t slice = 0;
            memcpy(&slice, p, 8);
            p += 8;
            int sf = (int)((slice >> 60) & 0xF);
            for (int i = 0; i < len; ++i) {
                int shift = (kSliceLen - 1 - i) * 3;
                int q = (int)((slice >> shift) & 7);
                int pred = lms[c].Predict();
                int dequant = kDequantTab[sf][q];
                int recon = ClampS16(pred + dequant);
                lms[c].Update(recon, dequant);
                pcm[(size_t)(offset + i) * (size_t)channels + (size_t)c] = (int16_t)recon;
            }
        }
    }
    outChannels = channels;
    outSamplesPerCh = samplesPerCh;
    return true;
}

}  // namespace coop::qoa
