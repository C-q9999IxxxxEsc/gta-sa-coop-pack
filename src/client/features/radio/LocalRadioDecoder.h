#pragma once
// Local Ogg Vorbis & WAV decoder for GTA SA's audio\STREAMS\* radio archives (used for NPC cars and lingering
// parked cars). Dynamically uses GTA's already-loaded vorbisFile.dll / vorbisHooked.dll with GTA SA's exact
// 16-byte XOR stream key and 0x1F84 track header offset—zero third-party libraries needed.
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace coop::radio_decoder {

constexpr int kOutRate = 24000;
constexpr int kOutFrameSamples = 480;  // 20 ms at 24 kHz
using StereoFrame = std::array<int16_t, kOutFrameSamples * 2>;

// Exact 16-byte XOR key from CAEStreamTransformer::Initialise (0x4F1750) in gta_sa.exe 1.0 US.
inline constexpr uint8_t kStreamXorKey[16] = {
    0xEA, 0x3A, 0xC4, 0xA1, 0x9A, 0xA8, 0x14, 0xF3,
    0x48, 0xB0, 0xD7, 0x23, 0x9D, 0xE8, 0xFF, 0xF1,
};
constexpr uint32_t kStreamTrackHeaderBytes = 0x1F84;

inline void DecryptStreamBytes(uint8_t* buf, size_t len, uint64_t absFilePos) {
    for (size_t i = 0; i < len; ++i) {
        buf[i] ^= kStreamXorKey[(absFilePos + i) & 0xFu];
    }
}

// Loads audio\CONFIG\STRMPAKS.DAT and TRAKLKUP.DAT from gameDir and resolves vorbisFile.dll exports.
bool Init(const std::wstring& gameDir);
bool Ready();

// Reads a User Track file path from AEUserRadioTrackManager (0xB6B970) + <userFilesDir>\sa-ufiles.dat.
std::string ReadUserTrackPath(int32_t userTrackId, const std::wstring& userFilesDir);

// Independent streaming decoder instance (one per active NPC or parked car emitter).
class StreamPlayer {
public:
    struct VorbisSource;

    StreamPlayer() = default;
    ~StreamPlayer() { Close(); }
    StreamPlayer(const StreamPlayer&) = delete;
    StreamPlayer& operator=(const StreamPlayer&) = delete;

    // Opens a GTA SA radio archive track by trackId (from TRAKLKUP.DAT) and seeks to offsetMs.
    bool OpenGameTrack(int32_t trackId, int32_t offsetMs);
    // Opens an unencrypted local .ogg or .wav file (for parked User Track Player cars).
    bool OpenLocalFile(const std::wstring& path, int32_t offsetMs);
    // Loads a pre-decoded 24 kHz stereo PCM buffer (e.g. tail from CAEStreamingChannel shadow buffer).
    bool OpenPcmBuffer(std::vector<int16_t> stereo24k);

    // Produces the next 20 ms (480-frame) 24 kHz stereo chunk with optional Doppler pitchScale. Returns false on EOF.
    bool ReadFrame(StereoFrame& out, float pitchScale = 1.0f);
    void Close();
    bool IsOpen() const { return m_kind != Kind::None; }
    int32_t TrackId() const { return m_trackId; }
    int32_t PositionMs() const { return m_startMs + (int32_t)m_playedMs; }
    int32_t DurationMs() const { return m_durationMs; }

private:
    enum class Kind { None, Vorbis, Wav, PcmBuf };

    bool OpenVorbisSlice(const std::wstring& filePath, uint64_t startOff, uint64_t length, bool xorEncrypted,
                         int32_t offsetMs);
    bool ReadSourcePcm(std::vector<int16_t>& stereoOut);

    Kind m_kind = Kind::None;
    int32_t m_trackId = -1;
    int32_t m_startMs = 0;
    double m_playedMs = 0.0;
    int32_t m_durationMs = 0;
    int m_srcRate = 32000;
    int m_srcChannels = 2;

    // Vorbis backend (opaque OggVorbis_File storage, large enough for any 32-bit libvorbisfile build).
    std::array<uint8_t, 2048> m_vf{};
    VorbisSource* m_vsrc = nullptr;

    // WAV backend
    void* m_wavFile = nullptr;
    uint64_t m_wavDataEnd = 0;
    uint64_t m_wavPos = 0;
    int m_wavBits = 16;

    // Pre-decoded PCM backend
    std::vector<int16_t> m_pcmBuf;
    size_t m_pcmCursor = 0;

    // Linear resampler state (srcRate stereo -> 24 kHz stereo)
    double m_phase = 0.0;
    int16_t m_prevL = 0, m_prevR = 0;
    bool m_havePrev = false;
    std::vector<int16_t> m_inBuf;
    std::vector<int16_t> m_outAccum;
};

}  // namespace coop::radio_decoder
