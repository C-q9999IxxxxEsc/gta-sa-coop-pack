#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace dirlimits {

// Audited GTA San Andreas 1.0 US executable layout (matches shopping-compat & installer).
constexpr uint32_t kExpectedImageBase = 0x00400000u;
constexpr uint32_t kExpectedEntryPoint = 0x00424570u;
constexpr uint32_t kExpectedSizeOfImage = 0x01177000u;

// Size of GTA SA's CDirectory::DirectoryInfo (offset:4, streamingSize:2, sizeInArchive:2, name:24).
constexpr uint32_t kDirectoryInfoSize = 32u;

// Vanilla GTA SA 1.0 US limits & static buffer address.
constexpr uint32_t kVanillaCutsceneLimit = 512u;
constexpr uint32_t kVanillaClothesLimit = 550u;
constexpr uint32_t kVanillaClothesBufferAddr = 0x00BBCDC8u;

// Default expanded limits (matching Authentic Clothing Pack V2 requirements).
constexpr uint32_t kDefaultCutsceneLimit = 800u;
constexpr uint32_t kDefaultClothesLimit = 800u;
constexpr uint32_t kMaxDirectoryLimit = 16384u;

// x86 `push imm32` opcode.
constexpr uint8_t kPushImm32Opcode = 0x68u;

// CCutsceneMgr::Initialise: `push 512` (68 00 02 00 00) passed to CDirectory::CDirectory(int).
constexpr uint32_t kCutscenePushOpcodeAddr = 0x004D5A79u;
constexpr uint32_t kCutsceneLimitImmAddr = 0x004D5A7Au;

// CClothesBuilder::LoadCdDirectory (0x5A4190): `push 0xBBCDC8; push 550` -> CDirectory::Init.
constexpr uint32_t kClothesLoadBufOpcodeAddr = 0x005A4190u;
constexpr uint32_t kClothesLoadBufImmAddr = 0x005A4191u;
constexpr uint32_t kClothesLoadCapOpcodeAddr = 0x005A4195u;
constexpr uint32_t kClothesLoadCapImmAddr = 0x005A4196u;

// CClothesBuilder::Init (0x5A69E3): `push 0xBBCDC8; push 550` -> CDirectory::Init.
constexpr uint32_t kClothesInitBufOpcodeAddr = 0x005A69E3u;
constexpr uint32_t kClothesInitBufImmAddr = 0x005A69E4u;
constexpr uint32_t kClothesInitCapOpcodeAddr = 0x005A69E8u;
constexpr uint32_t kClothesInitCapImmAddr = 0x005A69E9u;

struct Config {
    uint32_t clothesDirectory = kDefaultClothesLimit;
    uint32_t cutsceneDirectory = kDefaultCutsceneLimit;
};

enum class PatchStatus {
    Applied,
    SkippedVanilla,
    UnexpectedBytes,
    AllocFailed,
    WriteFailed,
};

inline const char* StatusName(PatchStatus status) {
    switch (status) {
        case PatchStatus::Applied: return "APPLIED";
        case PatchStatus::SkippedVanilla: return "SKIPPED (vanilla limit)";
        case PatchStatus::UnexpectedBytes: return "SKIPPED (unexpected bytes; already patched or unsupported build)";
        case PatchStatus::AllocFailed: return "FAILED (memory allocation failed)";
        case PatchStatus::WriteFailed: return "FAILED (memory write failed)";
    }
    return "UNKNOWN";
}

struct MemoryOps {
    virtual ~MemoryOps() = default;
    virtual bool ReadU8(uint32_t addr, uint8_t& out) const = 0;
    virtual bool ReadU32(uint32_t addr, uint32_t& out) const = 0;
    virtual bool WriteU32(uint32_t addr, uint32_t value) = 0;
    virtual uint32_t AllocZeroed(uint32_t sizeBytes) = 0;
    virtual void Free(uint32_t addr) = 0;
};

inline std::string Trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

inline std::string ToLower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

inline bool ParseUint32(const std::string& raw, uint32_t& out) {
    std::string s = Trim(raw);
    if (s.empty() || s[0] == '-' || s[0] == '+') return false;
    uint64_t val = 0;
    for (char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        val = val * 10u + static_cast<uint64_t>(c - '0');
        if (val > 0xFFFFFFFFull) {
            val = 0xFFFFFFFFull;
        }
    }
    out = static_cast<uint32_t>(val);
    return true;
}

inline uint32_t ClampLimit(uint32_t value, uint32_t minVal) {
    return std::max(minVal, std::min(value, kMaxDirectoryLimit));
}

inline Config ParseConfigText(const std::string& text) {
    Config cfg;
    std::string section;
    size_t pos = 0;
    // Strip UTF-8 BOM if present.
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        pos = 3;
    }

    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        std::string line = (nl == std::string::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = (nl == std::string::npos) ? text.size() : nl + 1;

        size_t comment = line.find_first_of(";#");
        if (comment != std::string::npos) {
            line.resize(comment);
        }
        line = Trim(line);
        if (line.empty()) continue;

        if (line.front() == '[' && line.back() == ']') {
            section = ToLower(Trim(line.substr(1, line.size() - 2)));
            continue;
        }

        if (!section.empty() && section != "directorylimits") {
            continue;
        }

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = ToLower(Trim(line.substr(0, eq)));
        std::string valStr = Trim(line.substr(eq + 1));

        uint32_t parsed = 0;
        if (!ParseUint32(valStr, parsed)) continue;

        if (key == "clothesdirectory") {
            cfg.clothesDirectory = ClampLimit(parsed, kVanillaClothesLimit);
        } else if (key == "cutscenedirectory") {
            cfg.cutsceneDirectory = ClampLimit(parsed, kVanillaCutsceneLimit);
        }
    }
    return cfg;
}

inline bool VerifyPushImm32(const MemoryOps& mem, uint32_t opcodeAddr, uint32_t immAddr, uint32_t expectedImm) {
    uint8_t opcode = 0;
    uint32_t imm = 0;
    return mem.ReadU8(opcodeAddr, opcode) &&
           opcode == kPushImm32Opcode &&
           mem.ReadU32(immAddr, imm) &&
           imm == expectedImm;
}

inline PatchStatus ApplyCutsceneLimit(MemoryOps& mem, uint32_t limit) {
    limit = ClampLimit(limit, kVanillaCutsceneLimit);
    if (limit <= kVanillaCutsceneLimit) {
        return PatchStatus::SkippedVanilla;
    }
    if (!VerifyPushImm32(mem, kCutscenePushOpcodeAddr, kCutsceneLimitImmAddr, kVanillaCutsceneLimit)) {
        return PatchStatus::UnexpectedBytes;
    }
    if (!mem.WriteU32(kCutsceneLimitImmAddr, limit)) {
        return PatchStatus::WriteFailed;
    }
    return PatchStatus::Applied;
}

inline PatchStatus ApplyClothesLimit(MemoryOps& mem, uint32_t limit, uint32_t* outBufferAddr = nullptr) {
    if (outBufferAddr) *outBufferAddr = 0;
    limit = ClampLimit(limit, kVanillaClothesLimit);
    if (limit <= kVanillaClothesLimit) {
        return PatchStatus::SkippedVanilla;
    }

    // Verify all 4 instruction sites before allocating or mutating anything.
    if (!VerifyPushImm32(mem, kClothesLoadBufOpcodeAddr, kClothesLoadBufImmAddr, kVanillaClothesBufferAddr) ||
        !VerifyPushImm32(mem, kClothesLoadCapOpcodeAddr, kClothesLoadCapImmAddr, kVanillaClothesLimit) ||
        !VerifyPushImm32(mem, kClothesInitBufOpcodeAddr, kClothesInitBufImmAddr, kVanillaClothesBufferAddr) ||
        !VerifyPushImm32(mem, kClothesInitCapOpcodeAddr, kClothesInitCapImmAddr, kVanillaClothesLimit)) {
        return PatchStatus::UnexpectedBytes;
    }

    const uint32_t allocBytes = limit * kDirectoryInfoSize;
    const uint32_t newBuf = mem.AllocZeroed(allocBytes);
    if (newBuf == 0) {
        return PatchStatus::AllocFailed;
    }

    struct Site {
        uint32_t addr;
        uint32_t original;
        uint32_t replacement;
    };
    const Site sites[4] = {
        {kClothesLoadBufImmAddr, kVanillaClothesBufferAddr, newBuf},
        {kClothesLoadCapImmAddr, kVanillaClothesLimit, limit},
        {kClothesInitBufImmAddr, kVanillaClothesBufferAddr, newBuf},
        {kClothesInitCapImmAddr, kVanillaClothesLimit, limit},
    };

    for (size_t i = 0; i < 4; ++i) {
        if (!mem.WriteU32(sites[i].addr, sites[i].replacement)) {
            for (size_t j = i; j > 0; --j) {
                mem.WriteU32(sites[j - 1].addr, sites[j - 1].original);
            }
            mem.Free(newBuf);
            return PatchStatus::WriteFailed;
        }
    }

    if (outBufferAddr) *outBufferAddr = newBuf;
    return PatchStatus::Applied;
}

}  // namespace dirlimits
