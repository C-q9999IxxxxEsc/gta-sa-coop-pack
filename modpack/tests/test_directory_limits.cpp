#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "patcher.h"

namespace {

class FakeMemory final : public dirlimits::MemoryOps {
public:
    std::map<uint32_t, uint8_t> bytes;
    std::map<uint32_t, std::vector<uint8_t>> allocs;
    uint32_t nextAlloc = 0x20000000u;
    bool failAlloc = false;
    int failWriteOnCall = -1;
    int writeCalls = 0;

    void PutU8(uint32_t addr, uint8_t v) { bytes[addr] = v; }

    void PutU32(uint32_t addr, uint32_t v) {
        for (uint32_t i = 0; i < 4; ++i) {
            bytes[addr + i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
        }
    }

    void PutPushImm32(uint32_t opcodeAddr, uint32_t imm) {
        PutU8(opcodeAddr, dirlimits::kPushImm32Opcode);
        PutU32(opcodeAddr + 1, imm);
    }

    void SeedVanillaGta10Us() {
        PutPushImm32(dirlimits::kCutscenePushOpcodeAddr, dirlimits::kVanillaCutsceneLimit);
        PutPushImm32(dirlimits::kClothesLoadBufOpcodeAddr, dirlimits::kVanillaClothesBufferAddr);
        PutPushImm32(dirlimits::kClothesLoadCapOpcodeAddr, dirlimits::kVanillaClothesLimit);
        PutPushImm32(dirlimits::kClothesInitBufOpcodeAddr, dirlimits::kVanillaClothesBufferAddr);
        PutPushImm32(dirlimits::kClothesInitCapOpcodeAddr, dirlimits::kVanillaClothesLimit);
    }

    bool ReadU8(uint32_t addr, uint8_t& out) const override {
        auto it = bytes.find(addr);
        if (it == bytes.end()) return false;
        out = it->second;
        return true;
    }

    bool ReadU32(uint32_t addr, uint32_t& out) const override {
        uint32_t v = 0;
        for (uint32_t i = 0; i < 4; ++i) {
            auto it = bytes.find(addr + i);
            if (it == bytes.end()) return false;
            v |= static_cast<uint32_t>(it->second) << (i * 8);
        }
        out = v;
        return true;
    }

    bool WriteU32(uint32_t addr, uint32_t value) override {
        ++writeCalls;
        if (failWriteOnCall > 0 && writeCalls == failWriteOnCall) {
            return false;
        }
        PutU32(addr, value);
        return true;
    }

    uint32_t AllocZeroed(uint32_t sizeBytes) override {
        if (failAlloc || sizeBytes == 0) return 0;
        uint32_t addr = nextAlloc;
        nextAlloc += ((sizeBytes + 0xFFF) & ~0xFFFu) + 0x1000u;
        allocs[addr] = std::vector<uint8_t>(sizeBytes, 0);
        return addr;
    }

    void Free(uint32_t addr) override { allocs.erase(addr); }
};

uint32_t MustReadU32(const FakeMemory& mem, uint32_t addr) {
    uint32_t v = 0;
    assert(mem.ReadU32(addr, v));
    return v;
}

}  // namespace

int main() {
    using namespace dirlimits;

    // 1. INI parsing: comments, BOM, case-insensitivity, clamping, invalid input fallback.
    {
        const std::string ini =
            "\xEF\xBB\xBF"
            "; leading comment\r\n"
            "# hash comment\r\n"
            "[directorylimits]\r\n"
            "ClothesDirectory = 1200 ; inline\r\n"
            "CutsceneDirectory = 950 # inline\r\n"
            "[OtherSection]\r\n"
            "ClothesDirectory = 9999\r\n";
        Config cfg = ParseConfigText(ini);
        assert(cfg.clothesDirectory == 1200u);
        assert(cfg.cutsceneDirectory == 950u);
    }
    {
        const std::string ini =
            "[DirectoryLimits]\n"
            "ClothesDirectory=100\n"
            "CutsceneDirectory=999999\n";
        Config cfg = ParseConfigText(ini);
        assert(cfg.clothesDirectory == kVanillaClothesLimit);
        assert(cfg.cutsceneDirectory == kMaxDirectoryLimit);
    }
    {
        const std::string ini =
            "[DirectoryLimits]\n"
            "ClothesDirectory=-50\n"
            "CutsceneDirectory=notanumber\n";
        Config cfg = ParseConfigText(ini);
        assert(cfg.clothesDirectory == kDefaultClothesLimit);
        assert(cfg.cutsceneDirectory == kDefaultCutsceneLimit);
    }

    // 2. Happy path: both patches apply cleanly against vanilla GTA SA 1.0 US bytes.
    {
        FakeMemory mem;
        mem.SeedVanillaGta10Us();

        uint32_t bufAddr = 0;
        assert(ApplyClothesLimit(mem, 800, &bufAddr) == PatchStatus::Applied);
        assert(bufAddr != 0);
        assert(mem.allocs.count(bufAddr) == 1);
        assert(mem.allocs[bufAddr].size() == 800u * kDirectoryInfoSize);

        assert(MustReadU32(mem, kClothesLoadBufImmAddr) == bufAddr);
        assert(MustReadU32(mem, kClothesLoadCapImmAddr) == 800u);
        assert(MustReadU32(mem, kClothesInitBufImmAddr) == bufAddr);
        assert(MustReadU32(mem, kClothesInitCapImmAddr) == 800u);

        assert(ApplyCutsceneLimit(mem, 800) == PatchStatus::Applied);
        assert(MustReadU32(mem, kCutsceneLimitImmAddr) == 800u);

        // Re-running after patching detects non-vanilla bytes cleanly without mutating or leaking.
        uint32_t secondBuf = 0;
        assert(ApplyClothesLimit(mem, 1000, &secondBuf) == PatchStatus::UnexpectedBytes);
        assert(secondBuf == 0);
        assert(mem.allocs.size() == 1);
        assert(ApplyCutsceneLimit(mem, 1000) == PatchStatus::UnexpectedBytes);
    }

    // 3. Vanilla limits skip without touching memory or allocating.
    {
        FakeMemory mem;
        mem.SeedVanillaGta10Us();
        uint32_t bufAddr = 0xDEADBEEFu;
        assert(ApplyClothesLimit(mem, kVanillaClothesLimit, &bufAddr) == PatchStatus::SkippedVanilla);
        assert(bufAddr == 0);
        assert(mem.allocs.empty());
        assert(ApplyCutsceneLimit(mem, kVanillaCutsceneLimit) == PatchStatus::SkippedVanilla);
        assert(MustReadU32(mem, kCutsceneLimitImmAddr) == kVanillaCutsceneLimit);
    }

    // 4. Atomic verification: mismatch on the 4th clothes site leaves all sites untouched and allocates nothing.
    {
        FakeMemory mem;
        mem.SeedVanillaGta10Us();
        mem.PutU32(kClothesInitCapImmAddr, 999u);
        uint32_t bufAddr = 0;
        assert(ApplyClothesLimit(mem, 800, &bufAddr) == PatchStatus::UnexpectedBytes);
        assert(bufAddr == 0);
        assert(mem.allocs.empty());
        assert(MustReadU32(mem, kClothesLoadBufImmAddr) == kVanillaClothesBufferAddr);
        assert(MustReadU32(mem, kClothesLoadCapImmAddr) == kVanillaClothesLimit);
        assert(MustReadU32(mem, kClothesInitBufImmAddr) == kVanillaClothesBufferAddr);
    }

    // 5. Mid-patch write failure rolls back earlier clothes writes and frees allocated buffer.
    {
        FakeMemory mem;
        mem.SeedVanillaGta10Us();
        mem.failWriteOnCall = 3;  // fail on 3rd site after writing sites 1 and 2
        uint32_t bufAddr = 0;
        assert(ApplyClothesLimit(mem, 800, &bufAddr) == PatchStatus::WriteFailed);
        assert(bufAddr == 0);
        assert(mem.allocs.empty());
        assert(MustReadU32(mem, kClothesLoadBufImmAddr) == kVanillaClothesBufferAddr);
        assert(MustReadU32(mem, kClothesLoadCapImmAddr) == kVanillaClothesLimit);
        assert(MustReadU32(mem, kClothesInitBufImmAddr) == kVanillaClothesBufferAddr);
        assert(MustReadU32(mem, kClothesInitCapImmAddr) == kVanillaClothesLimit);
    }

    // 6. Allocation failure leaves all sites untouched.
    {
        FakeMemory mem;
        mem.SeedVanillaGta10Us();
        mem.failAlloc = true;
        uint32_t bufAddr = 0;
        assert(ApplyClothesLimit(mem, 800, &bufAddr) == PatchStatus::AllocFailed);
        assert(bufAddr == 0);
        assert(MustReadU32(mem, kClothesLoadBufImmAddr) == kVanillaClothesBufferAddr);
    }

    std::puts("test_directory_limits: ALL PASSED");
    return 0;
}
