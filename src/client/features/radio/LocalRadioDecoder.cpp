#include "features/radio/LocalRadioDecoder.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"

namespace coop::radio_decoder {

namespace {

// ---- Dynamic vorbisFile.dll API (standard cdecl ABI on i686 Windows)

struct VorbisInfo {
    int version;
    int channels;
    long rate;
    long bitrateUpper;
    long bitrateNominal;
    long bitrateLower;
    long bitrateWindow;
    void* codecSetup;
};

struct OvCallbacks {
    size_t(__cdecl* read_func)(void* ptr, size_t size, size_t nmemb, void* datasource);
    int(__cdecl* seek_func)(void* datasource, int64_t offset, int whence);
    int(__cdecl* close_func)(void* datasource);
    long(__cdecl* tell_func)(void* datasource);
};

using OvOpenCallbacksFn = int(__cdecl*)(void*, void*, const char*, long, OvCallbacks);
using OvReadFn = long(__cdecl*)(void*, char*, int, int, int, int, int*);
using OvInfoFn = VorbisInfo*(__cdecl*)(void*, int);
using OvTimeSeekFn = int(__cdecl*)(void*, double);
using OvTimeTellFn = double(__cdecl*)(void*);
using OvTimeTotalFn = double(__cdecl*)(void*, int);
using OvClearFn = int(__cdecl*)(void*);

struct VorbisApi {
    OvOpenCallbacksFn openCallbacks = nullptr;
    OvReadFn read = nullptr;
    OvInfoFn info = nullptr;
    OvTimeSeekFn timeSeek = nullptr;
    OvTimeTellFn timeTell = nullptr;
    OvTimeTotalFn timeTotal = nullptr;
    OvClearFn clear = nullptr;
    bool ok = false;
};

#pragma pack(push, 1)
struct TrackLookupEntry {
    uint8_t pakIdx;
    uint8_t pad[3];
    uint32_t offset;
    uint32_t length;
};
#pragma pack(pop)
static_assert(sizeof(TrackLookupEntry) == 12);

VorbisApi g_ov;
std::wstring g_streamsDir;
std::vector<std::wstring> g_pakNames;
std::vector<TrackLookupEntry> g_tracks;
bool g_ready = false;
bool g_initTried = false;
std::mutex g_initMx;

bool LoadVorbisApi() {
    HMODULE mod = GetModuleHandleA("vorbisHooked.dll");
    if (!mod) mod = GetModuleHandleA("vorbisFile.dll");
    if (!mod) mod = LoadLibraryA("vorbisFile.dll");
    if (!mod) return false;

    g_ov.openCallbacks = reinterpret_cast<OvOpenCallbacksFn>(GetProcAddress(mod, "ov_open_callbacks"));
    g_ov.read = reinterpret_cast<OvReadFn>(GetProcAddress(mod, "ov_read"));
    g_ov.info = reinterpret_cast<OvInfoFn>(GetProcAddress(mod, "ov_info"));
    g_ov.timeSeek = reinterpret_cast<OvTimeSeekFn>(GetProcAddress(mod, "ov_time_seek"));
    g_ov.timeTell = reinterpret_cast<OvTimeTellFn>(GetProcAddress(mod, "ov_time_tell"));
    g_ov.timeTotal = reinterpret_cast<OvTimeTotalFn>(GetProcAddress(mod, "ov_time_total"));
    g_ov.clear = reinterpret_cast<OvClearFn>(GetProcAddress(mod, "ov_clear"));
    g_ov.ok = g_ov.openCallbacks && g_ov.read && g_ov.info && g_ov.clear;
    return g_ov.ok;
}

bool EndsWithNoCase(const std::wstring& s, const wchar_t* suffix) {
    size_t slen = wcslen(suffix);
    if (s.size() < slen) return false;
    return _wcsicmp(s.c_str() + (s.size() - slen), suffix) == 0;
}

}  // namespace

struct StreamPlayer::VorbisSource {
    HANDLE file = INVALID_HANDLE_VALUE;
    uint64_t startOff = 0;
    uint64_t length = 0;
    uint64_t curRel = 0;
    bool xorEncrypted = false;
};

namespace {

size_t __cdecl CbRead(void* ptr, size_t size, size_t nmemb, void* ds) {
    auto* s = reinterpret_cast<StreamPlayer::VorbisSource*>(ds);
    if (!s || s->file == INVALID_HANDLE_VALUE || size == 0 || nmemb == 0) return 0;
    uint64_t avail = s->curRel < s->length ? (s->length - s->curRel) : 0;
    uint64_t want = (uint64_t)size * (uint64_t)nmemb;
    uint32_t toRead = (uint32_t)std::min<uint64_t>(want, avail);
    if (toRead == 0) return 0;

    DWORD got = 0;
    if (!ReadFile(s->file, ptr, toRead, &got, nullptr) || got == 0) return 0;
    if (s->xorEncrypted) {
        DecryptStreamBytes(reinterpret_cast<uint8_t*>(ptr), got, s->startOff + s->curRel);
    }
    s->curRel += got;
    return got / size;
}

int __cdecl CbSeek(void* ds, int64_t offset, int whence) {
    auto* s = reinterpret_cast<StreamPlayer::VorbisSource*>(ds);
    if (!s || s->file == INVALID_HANDLE_VALUE) return -1;
    int64_t target = 0;
    if (whence == 0)
        target = offset;
    else if (whence == 1)
        target = (int64_t)s->curRel + offset;
    else if (whence == 2)
        target = (int64_t)s->length + offset;
    else
        return -1;
    if (target < 0 || (uint64_t)target > s->length) return -1;

    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)(s->startOff + (uint64_t)target);
    if (!SetFilePointerEx(s->file, li, nullptr, FILE_BEGIN)) return -1;
    s->curRel = (uint64_t)target;
    return 0;
}

int __cdecl CbClose(void* ds) {
    (void)ds;
    return 0;  // StreamPlayer::Close owns and closes the handle after ov_clear
}

long __cdecl CbTell(void* ds) {
    auto* s = reinterpret_cast<StreamPlayer::VorbisSource*>(ds);
    return s ? (long)s->curRel : -1;
}

}  // namespace

bool Init(const std::wstring& gameDir) {
    std::lock_guard<std::mutex> lock(g_initMx);
    if (g_initTried) return g_ready;
    g_initTried = true;

    if (!LoadVorbisApi()) {
        LOGW("LocalRadioDecoder: vorbisFile.dll exports unavailable; NPC/parked radio audio disabled");
        return false;
    }

    std::wstring base = gameDir;
    if (!base.empty() && base.back() != L'\\' && base.back() != L'/') base += L'\\';
    g_streamsDir = base + L"audio\\STREAMS\\";

    std::vector<uint8_t> paksBytes, lkupBytes;
    if (!ReadFileBytes(base + L"audio\\CONFIG\\STRMPAKS.DAT", paksBytes) ||
        !ReadFileBytes(base + L"audio\\CONFIG\\TRAKLKUP.DAT", lkupBytes)) {
        LOGW("LocalRadioDecoder: could not read audio\\CONFIG\\STRMPAKS.DAT or TRAKLKUP.DAT");
        return false;
    }

    size_t pakCount = paksBytes.size() / 16;
    g_pakNames.clear();
    g_pakNames.reserve(pakCount);
    for (size_t i = 0; i < pakCount; ++i) {
        const char* raw = reinterpret_cast<const char*>(paksBytes.data() + i * 16);
        size_t len = strnlen(raw, 16);
        g_pakNames.push_back(Utf8ToWide(std::string(raw, len)));
    }

    size_t trackCount = lkupBytes.size() / sizeof(TrackLookupEntry);
    g_tracks.resize(trackCount);
    if (trackCount) memcpy(g_tracks.data(), lkupBytes.data(), trackCount * sizeof(TrackLookupEntry));

    g_ready = !g_pakNames.empty() && !g_tracks.empty();
    if (g_ready) {
        LOGI("LocalRadioDecoder: loaded %u stream packs and %u tracks", (unsigned)g_pakNames.size(), (unsigned)g_tracks.size());
    }
    return g_ready;
}

bool Ready() { return g_ready; }

std::string ReadUserTrackPath(int32_t userTrackId, const std::wstring& userFilesDir) {
    if (userTrackId < 0) return {};
    constexpr uintptr_t kUserTrackMgr = 0xB6B970;  // AEUserRadioTrackManager
    uint16_t count = game::Ref<uint16_t>(kUserTrackMgr + 0x06);
    if ((uint32_t)userTrackId >= count) return {};
    const uint8_t* table = game::Ref<const uint8_t*>(kUserTrackMgr + 0x00);
    if (!table) return {};

    uint32_t off = 0, len = 0;
    memcpy(&off, table + (size_t)userTrackId * 12 + 0, 4);
    memcpy(&len, table + (size_t)userTrackId * 12 + 4, 4);
    if (len == 0 || len > 1024) return {};

    std::wstring path = userFilesDir;
    if (!path.empty() && path.back() != L'\\' && path.back() != L'/') path += L'\\';
    path += L"sa-ufiles.dat";

    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};

    LARGE_INTEGER li{};
    li.QuadPart = off;
    std::string out(len, '\0');
    DWORD got = 0;
    bool ok = SetFilePointerEx(h, li, nullptr, FILE_BEGIN) && ReadFile(h, out.data(), len, &got, nullptr) && got == len;
    CloseHandle(h);
    if (!ok) return {};
    while (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
}

bool StreamPlayer::OpenVorbisSlice(const std::wstring& filePath, uint64_t startOff, uint64_t length, bool xorEncrypted,
                                   int32_t offsetMs) {
    Close();
    if (!g_ov.ok || length == 0) return false;

    HANDLE h = CreateFileW(filePath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER fsz{};
    if (!GetFileSizeEx(h, &fsz) || startOff >= (uint64_t)fsz.QuadPart) {
        CloseHandle(h);
        return false;
    }
    uint64_t maxLen = (uint64_t)fsz.QuadPart - startOff;
    uint64_t sliceLen = std::min(length, maxLen);

    LARGE_INTEGER seekTo{};
    seekTo.QuadPart = (LONGLONG)startOff;
    if (!SetFilePointerEx(h, seekTo, nullptr, FILE_BEGIN)) {
        CloseHandle(h);
        return false;
    }

    auto* src = new VorbisSource();
    src->file = h;
    src->startOff = startOff;
    src->length = sliceLen;
    src->curRel = 0;
    src->xorEncrypted = xorEncrypted;

    m_vf.fill(0);
    OvCallbacks cb{&CbRead, &CbSeek, &CbClose, &CbTell};
    if (g_ov.openCallbacks(src, m_vf.data(), nullptr, 0, cb) != 0) {
        CloseHandle(h);
        delete src;
        return false;
    }

    VorbisInfo* vi = g_ov.info(m_vf.data(), -1);
    if (!vi || vi->channels < 1 || vi->channels > 2 || vi->rate < 8000 || vi->rate > 96000) {
        g_ov.clear(m_vf.data());
        CloseHandle(h);
        delete src;
        return false;
    }

    m_vsrc = src;
    m_kind = Kind::Vorbis;
    m_srcRate = (int)vi->rate;
    m_srcChannels = vi->channels;
    m_startMs = 0;
    m_playedMs = 0.0;
    m_durationMs = 0;

    double total = g_ov.timeTotal ? g_ov.timeTotal(m_vf.data(), -1) : 0.0;
    if (total > 0.5 && std::isfinite(total)) {
        m_durationMs = (int32_t)(total * 1000.0);
    }

    if (offsetMs > 0 && g_ov.timeSeek) {
        double secs = (double)offsetMs / 1000.0;
        if (total > 1.0 && secs >= total) secs = std::fmod(secs, total);
        if (g_ov.timeSeek(m_vf.data(), secs) == 0) {
            double actual = g_ov.timeTell ? g_ov.timeTell(m_vf.data()) : secs;
            if (actual >= 0.0 && std::isfinite(actual)) {
                m_startMs = (int32_t)(actual * 1000.0);
            } else {
                m_startMs = (int32_t)(secs * 1000.0);
            }
        }
    }
    return true;
}

bool StreamPlayer::OpenGameTrack(int32_t trackId, int32_t offsetMs) {
    if (!g_ready || trackId < 0 || (size_t)trackId >= g_tracks.size()) return false;
    const TrackLookupEntry& e = g_tracks[(size_t)trackId];
    if (e.pakIdx >= g_pakNames.size() || e.length == 0) return false;

    std::wstring path = g_streamsDir + g_pakNames[e.pakIdx];
    uint64_t oggStart = (uint64_t)e.offset + kStreamTrackHeaderBytes;
    if (!OpenVorbisSlice(path, oggStart, e.length, true, offsetMs)) return false;
    m_trackId = trackId;
    return true;
}

bool StreamPlayer::OpenLocalFile(const std::wstring& path, int32_t offsetMs) {
    Close();
    if (path.empty()) return false;

    if (EndsWithNoCase(path, L".ogg")) {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER sz{};
        bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart > 0;
        CloseHandle(h);
        return ok && OpenVorbisSlice(path, 0, (uint64_t)sz.QuadPart, false, offsetMs);
    }

    if (EndsWithNoCase(path, L".wav")) {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;

        uint8_t riff[12] = {};
        DWORD got = 0;
        if (!ReadFile(h, riff, 12, &got, nullptr) || got != 12 || memcmp(riff, "RIFF", 4) != 0 ||
            memcmp(riff + 8, "WAVE", 4) != 0) {
            CloseHandle(h);
            return false;
        }

        uint16_t audioFmt = 0, channels = 0, bits = 0;
        uint32_t rate = 0;
        uint64_t dataOff = 0, dataSize = 0;
        uint64_t pos = 12;

        while (true) {
            uint8_t chdr[8] = {};
            if (!ReadFile(h, chdr, 8, &got, nullptr) || got != 8) break;
            uint32_t csize = 0;
            memcpy(&csize, chdr + 4, 4);
            pos += 8;
            if (memcmp(chdr, "fmt ", 4) == 0 && csize >= 16) {
                uint8_t fmt[16] = {};
                if (!ReadFile(h, fmt, 16, &got, nullptr) || got != 16) break;
                memcpy(&audioFmt, fmt + 0, 2);
                memcpy(&channels, fmt + 2, 2);
                memcpy(&rate, fmt + 4, 4);
                memcpy(&bits, fmt + 14, 2);
                if (csize > 16) {
                    LARGE_INTEGER skip{};
                    skip.QuadPart = (LONGLONG)(csize - 16);
                    SetFilePointerEx(h, skip, nullptr, FILE_CURRENT);
                }
            } else if (memcmp(chdr, "data", 4) == 0) {
                dataOff = pos;
                dataSize = csize;
                break;
            } else {
                LARGE_INTEGER skip{};
                skip.QuadPart = (LONGLONG)csize;
                SetFilePointerEx(h, skip, nullptr, FILE_CURRENT);
            }
            pos += csize;
            if (csize & 1u) {
                LARGE_INTEGER pad{};
                pad.QuadPart = 1;
                SetFilePointerEx(h, pad, nullptr, FILE_CURRENT);
                pos += 1;
            }
        }

        if (audioFmt != 1 || (channels != 1 && channels != 2) || (bits != 8 && bits != 16) || rate < 8000 ||
            rate > 96000 || dataSize == 0) {
            CloseHandle(h);
            return false;
        }

        uint32_t bytesPerFrame = (uint32_t)channels * (bits / 8);
        uint64_t startByte = 0;
        if (offsetMs > 0) {
            uint64_t byteOff = ((uint64_t)offsetMs * rate / 1000) * bytesPerFrame;
            if (byteOff < dataSize) startByte = byteOff;
        }
        LARGE_INTEGER seekTo{};
        seekTo.QuadPart = (LONGLONG)(dataOff + startByte);
        SetFilePointerEx(h, seekTo, nullptr, FILE_BEGIN);

        m_wavFile = h;
        m_wavPos = dataOff + startByte;
        m_wavDataEnd = dataOff + dataSize;
        m_wavBits = bits;
        m_srcRate = (int)rate;
        m_srcChannels = channels;
        m_kind = Kind::Wav;
        return true;
    }

    return false;
}

bool StreamPlayer::OpenPcmBuffer(std::vector<int16_t> stereo24k) {
    Close();
    if (stereo24k.size() < 2) return false;
    m_pcmBuf = std::move(stereo24k);
    m_pcmCursor = 0;
    m_srcRate = kOutRate;
    m_srcChannels = 2;
    m_kind = Kind::PcmBuf;
    return true;
}

bool StreamPlayer::ReadSourcePcm(std::vector<int16_t>& stereoOut) {
    stereoOut.clear();
    if (m_kind == Kind::Vorbis) {
        char raw[4096];
        int section = 0;
        long got = 0;
        // Skip Vorbis hole errors (< 0) up to a few times.
        for (int tries = 0; tries < 4; ++tries) {
            got = g_ov.read(m_vf.data(), raw, sizeof(raw), 0, 2, 1, &section);
            if (got >= 0) break;
        }
        if (got <= 0) return false;
        int samples = (int)(got / 2);
        const int16_t* s = reinterpret_cast<const int16_t*>(raw);
        if (m_srcChannels == 2) {
            stereoOut.assign(s, s + (samples & ~1));
        } else {
            stereoOut.resize((size_t)samples * 2);
            for (int i = 0; i < samples; ++i) {
                stereoOut[(size_t)i * 2] = s[i];
                stereoOut[(size_t)i * 2 + 1] = s[i];
            }
        }
        return !stereoOut.empty();
    }

    if (m_kind == Kind::Wav) {
        if (!m_wavFile || m_wavPos >= m_wavDataEnd) return false;
        uint32_t avail = (uint32_t)std::min<uint64_t>(4096, m_wavDataEnd - m_wavPos);
        uint32_t frameBytes = (uint32_t)m_srcChannels * (m_wavBits / 8);
        avail = (avail / frameBytes) * frameBytes;
        if (avail == 0) return false;

        uint8_t raw[4096];
        DWORD got = 0;
        if (!ReadFile((HANDLE)m_wavFile, raw, avail, &got, nullptr) || got == 0) return false;
        m_wavPos += got;

        if (m_wavBits == 16) {
            int samples = (int)(got / 2);
            const int16_t* s = reinterpret_cast<const int16_t*>(raw);
            if (m_srcChannels == 2) {
                stereoOut.assign(s, s + (samples & ~1));
            } else {
                stereoOut.resize((size_t)samples * 2);
                for (int i = 0; i < samples; ++i) {
                    stereoOut[(size_t)i * 2] = s[i];
                    stereoOut[(size_t)i * 2 + 1] = s[i];
                }
            }
        } else {
            int samples = (int)got;
            if (m_srcChannels == 2) {
                int frames = samples / 2;
                stereoOut.resize((size_t)frames * 2);
                for (int i = 0; i < frames; ++i) {
                    stereoOut[(size_t)i * 2] = (int16_t)(((int)raw[i * 2] - 128) << 8);
                    stereoOut[(size_t)i * 2 + 1] = (int16_t)(((int)raw[i * 2 + 1] - 128) << 8);
                }
            } else {
                stereoOut.resize((size_t)samples * 2);
                for (int i = 0; i < samples; ++i) {
                    int16_t v = (int16_t)(((int)raw[i] - 128) << 8);
                    stereoOut[(size_t)i * 2] = v;
                    stereoOut[(size_t)i * 2 + 1] = v;
                }
            }
        }
        return !stereoOut.empty();
    }

    return false;
}

bool StreamPlayer::ReadFrame(StereoFrame& out, float pitchScale) {
    if (m_kind == Kind::None) return false;

    const double pitch = std::clamp((double)pitchScale, 0.85, 1.18);

    if (m_kind == Kind::PcmBuf) {
        size_t need = kOutFrameSamples * 2;
        if (m_pcmCursor >= m_pcmBuf.size()) return false;
        size_t take = std::min(need, m_pcmBuf.size() - m_pcmCursor);
        memcpy(out.data(), m_pcmBuf.data() + m_pcmCursor, take * sizeof(int16_t));
        if (take < need) memset(out.data() + take, 0, (need - take) * sizeof(int16_t));
        m_pcmCursor += take;
        m_playedMs += 20.0;
        return true;
    }

    const size_t need = kOutFrameSamples * 2;
    const double step = ((double)m_srcRate / (double)kOutRate) * pitch;

    while (m_outAccum.size() < need) {
        if (!ReadSourcePcm(m_inBuf)) {
            if (m_outAccum.empty()) return false;
            // Pad final partial frame with silence.
            m_outAccum.resize(need, 0);
            break;
        }
        size_t inFrames = m_inBuf.size() / 2;
        if (inFrames == 0) continue;
        if (!m_havePrev) {
            m_prevL = m_inBuf[0];
            m_prevR = m_inBuf[1];
            m_havePrev = true;
            m_phase = 0.0;
        }
        double pos = std::max(m_phase, -1.0);
        while (pos < (double)inFrames - 1.0) {
            int idx0 = (int)std::floor(pos);
            double frac = pos - (double)idx0;
            int16_t l0 = idx0 < 0 ? m_prevL : m_inBuf[(size_t)idx0 * 2];
            int16_t r0 = idx0 < 0 ? m_prevR : m_inBuf[(size_t)idx0 * 2 + 1];
            int16_t l1 = m_inBuf[(size_t)(idx0 + 1) * 2];
            int16_t r1 = m_inBuf[(size_t)(idx0 + 1) * 2 + 1];
            int l = (int)std::lrint(l0 + (l1 - l0) * frac);
            int r = (int)std::lrint(r0 + (r1 - r0) * frac);
            m_outAccum.push_back((int16_t)std::clamp(l, -32768, 32767));
            m_outAccum.push_back((int16_t)std::clamp(r, -32768, 32767));
            pos += step;
        }
        m_prevL = m_inBuf[(inFrames - 1) * 2];
        m_prevR = m_inBuf[(inFrames - 1) * 2 + 1];
        m_phase = pos - (double)inFrames;
    }

    memcpy(out.data(), m_outAccum.data(), need * sizeof(int16_t));
    m_outAccum.erase(m_outAccum.begin(), m_outAccum.begin() + need);
    m_playedMs += 20.0 * pitch;
    return true;
}

void StreamPlayer::Close() {
    if (m_kind == Kind::Vorbis) {
        if (g_ov.clear) g_ov.clear(m_vf.data());
        if (m_vsrc) {
            if (m_vsrc->file != INVALID_HANDLE_VALUE) CloseHandle(m_vsrc->file);
            delete m_vsrc;
            m_vsrc = nullptr;
        }
    } else if (m_kind == Kind::Wav) {
        if (m_wavFile) {
            CloseHandle((HANDLE)m_wavFile);
            m_wavFile = nullptr;
        }
    }
    m_kind = Kind::None;
    m_trackId = -1;
    m_startMs = 0;
    m_playedMs = 0.0;
    m_durationMs = 0;
    m_pcmBuf.clear();
    m_pcmCursor = 0;
    m_phase = 0.0;
    m_havePrev = false;
    m_inBuf.clear();
    m_outAccum.clear();
}

}  // namespace coop::radio_decoder
