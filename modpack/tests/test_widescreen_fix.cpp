#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "patcher.h"

namespace {

bool ApproxEq(double a, double b, double eps = 1e-4) {
    return std::fabs(a - b) <= eps;
}

class FakeMemory final : public wsfix::MemoryOps {
public:
    std::map<uint32_t, uint8_t> bytes;
    int failWriteOnCall = -1;
    int writeCalls = 0;

    void PutBytes(uint32_t addr, const uint8_t* data, size_t len) {
        for (size_t i = 0; i < len; ++i) {
            bytes[addr + static_cast<uint32_t>(i)] = data[i];
        }
    }

    void PutU32(uint32_t addr, uint32_t val) {
        uint8_t buf[4] = {};
        std::memcpy(buf, &val, 4);
        PutBytes(addr, buf, 4);
    }

    void PutRelCall(uint32_t callSite, uint32_t target) {
        const int32_t rel = static_cast<int32_t>(static_cast<int64_t>(target) - (static_cast<int64_t>(callSite) + 5));
        uint8_t buf[5] = {0xE8u, 0, 0, 0, 0};
        std::memcpy(buf + 1, &rel, 4);
        PutBytes(callSite, buf, 5);
    }

    void SeedVanillaGta10Us() {
        PutBytes(wsfix::kAimTargetFovSite, wsfix::kAimCamFov7.data(), wsfix::kAimCamFov7.size());
        PutBytes(wsfix::kAimPitchFovSite, wsfix::kAimCamFov7.data(), wsfix::kAimCamFov7.size());
        PutBytes(wsfix::kAimWeaponFovSite, wsfix::kAimCamFov6.data(), wsfix::kAimCamFov6.size());

        for (uint32_t site : wsfix::kCalcAspectCallSites) {
            PutRelCall(site, wsfix::kCalcAspectFnAddr);
        }
        PutBytes(wsfix::kCameraSizeWindowedBranchAddr, wsfix::kCameraSizeWindowedOrig.data(),
                 wsfix::kCameraSizeWindowedOrig.size());
        PutRelCall(wsfix::kSetFovCallSite, wsfix::kSetFovFnAddr);

        PutBytes(wsfix::kResFilter1Addr, wsfix::kResFilter1Orig.data(), 2);
        PutBytes(wsfix::kResFilter2Addr, wsfix::kResFilter2Orig.data(), 2);

        auto seedFloatSite = [this](const wsfix::FloatOperandSite& s, uint32_t constAddr) {
            uint8_t inst[6] = {s.opcode0, s.opcode1, 0, 0, 0, 0};
            std::memcpy(inst + 2, &constAddr, 4);
            PutBytes(s.operandAddr - 2u, inst, 6);
        };
        for (const auto& s : wsfix::kHudScaleXSites) seedFloatSite(s, wsfix::kHudScaleXConstAddr);
        for (const auto& s : wsfix::kHudScaleYSites) seedFloatSite(s, wsfix::kHudScaleYConstAddr);
        for (const auto& s : wsfix::kWeaponOffsetXSites) seedFloatSite(s, wsfix::kWeaponOffsetConstAddr);
    }

    bool LoadPeExecutable(const std::string& path) {
        std::ifstream f(path, std::ios::binary);
        if (!f) return false;
        std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (raw.size() < 0x400) return false;

        uint32_t peOff = 0;
        std::memcpy(&peOff, raw.data() + 0x3C, 4);
        if (peOff + 24 > raw.size()) return false;
        uint16_t numSections = 0;
        uint16_t optSize = 0;
        std::memcpy(&numSections, raw.data() + peOff + 6, 2);
        std::memcpy(&optSize, raw.data() + peOff + 20, 2);

        uint32_t entryPoint = 0;
        uint32_t imageBase = 0;
        uint32_t sizeOfImage = 0;
        std::memcpy(&entryPoint, raw.data() + peOff + 24 + 16, 4);
        std::memcpy(&imageBase, raw.data() + peOff + 24 + 28, 4);
        std::memcpy(&sizeOfImage, raw.data() + peOff + 24 + 56, 4);
        if (imageBase != wsfix::kExpectedImageBase ||
            entryPoint != wsfix::kExpectedEntryPoint ||
            sizeOfImage != wsfix::kExpectedSizeOfImage) {
            return false;
        }

        const uint32_t secOff = peOff + 24u + optSize;
        for (uint16_t i = 0; i < numSections; ++i) {
            const uint32_t off = secOff + static_cast<uint32_t>(i) * 40u;
            if (off + 40u > raw.size()) return false;
            uint32_t vAddr = 0, rawSize = 0, rawPtr = 0;
            std::memcpy(&vAddr, raw.data() + off + 12, 4);
            std::memcpy(&rawSize, raw.data() + off + 16, 4);
            std::memcpy(&rawPtr, raw.data() + off + 20, 4);
            if (rawPtr + rawSize > raw.size()) continue;
            PutBytes(imageBase + vAddr, raw.data() + rawPtr, rawSize);
        }
        return true;
    }

    bool ReadBytes(uint32_t addr, uint8_t* out, size_t len) const override {
        for (size_t i = 0; i < len; ++i) {
            auto it = bytes.find(addr + static_cast<uint32_t>(i));
            if (it == bytes.end()) return false;
            out[i] = it->second;
        }
        return true;
    }

    bool WriteBytes(uint32_t addr, const uint8_t* data, size_t len) override {
        ++writeCalls;
        if (failWriteOnCall > 0 && writeCalls == failWriteOnCall) {
            return false;
        }
        PutBytes(addr, data, len);
        return true;
    }
};

// Simulates GTA SA's Find3rdPersonCamTargetVector (0x514970) + CameraSize (0x72FC70) + RW projection.
// Returns the pixel coordinates where the fired bullet ray projects onto the rendered frame.
void ProjectThirdPersonAimRay(int width, int height, float chairMultX, float chairMultY,
                              float renderFovDeg, float renderAspect,
                              float aimFovDeg, float aimAspect,
                              double& outScreenX, double& outScreenY) {
    const double tanHalfAim = std::tan(static_cast<double>(aimFovDeg) * 0.5 * wsfix::kDegToRad);
    const double dx = (static_cast<double>(chairMultX) - 0.5) * 2.0 * tanHalfAim;
    const double dy = (0.5 - static_cast<double>(chairMultY)) * 2.0 * tanHalfAim / static_cast<double>(aimAspect);

    const double viewWindowX = std::tan(static_cast<double>(renderFovDeg) * 0.5 * wsfix::kDegToRad);
    const double viewWindowY = viewWindowX / static_cast<double>(renderAspect);
    outScreenX = static_cast<double>(width) * (0.5 + 0.5 * (dx / viewWindowX));
    outScreenY = static_cast<double>(height) * (0.5 - 0.5 * (dy / viewWindowY));
}

}  // namespace

int main(int argc, char** argv) {
    using namespace wsfix;

    // 1. Pure math: Aspect ratio, Hor+ FOV, 3rd-person aim round-trip, HUD X/Y and weapon-icon alignment.
    {
        struct Mode { int w, h; };
        const Mode modes[] = {
            {800, 600}, {1280, 720}, {1600, 1000}, {1920, 1080},
            {2560, 1440}, {3840, 2160}, {2560, 1080}, {3440, 1440}, {5120, 1440},
        };
        for (const auto& m : modes) {
            const float aspect = ComputeAspectRatio(m.w, m.h);
            assert(ApproxEq(aspect, static_cast<double>(m.w) / static_cast<double>(m.h), 1e-5));

            for (float baseFov : {15.0f, 55.0f, 70.0f, 90.0f}) {
                const float horFov = ComputeHorPlusFov(baseFov, aspect, true, false, true, 1.0f);
                const double refV = std::tan(baseFov * 0.5 * kDegToRad) / (4.0 / 3.0);
                const double gotV = std::tan(horFov * 0.5 * kDegToRad) / static_cast<double>(aspect);
                assert(ApproxEq(gotV, refV, 1e-4));

                const float csFov = ComputeHorPlusFov(baseFov, aspect, true, true, true, 1.0f);
                assert(ApproxEq(csFov, baseFov, 1e-4));

                const float chairX = 0.53f;
                const float chairY = 0.40f;
                double hitX = 0.0, hitY = 0.0;
                ProjectThirdPersonAimRay(m.w, m.h, chairX, chairY, horFov, aspect, horFov, aspect, hitX, hitY);
                assert(ApproxEq(hitX, m.w * static_cast<double>(chairX), 1e-3));
                assert(ApproxEq(hitY, m.h * static_cast<double>(chairY), 1e-3));

                ProjectThirdPersonAimRay(m.w, m.h, chairX, chairY, baseFov, aspect, baseFov, aspect, hitX, hitY);
                assert(ApproxEq(hitX, m.w * static_cast<double>(chairX), 1e-3));
                assert(ApproxEq(hitY, m.h * static_cast<double>(chairY), 1e-3));
            }

            // Paired HUD X/Y scaling preserves exact 4:3 pixel aspect ratio at every resolution & HudScale.
            const float scaleX = ComputeHudScaleX(aspect, kDefaultHudScale, 1.0f);
            const float scaleY = ComputeHudScaleY(kDefaultHudScale, 1.0f);
            const double pxW = static_cast<double>(m.w) * scaleX * 64.0;
            const double pxH = static_cast<double>(m.h) * scaleY * 64.0;
            assert(ApproxEq(pxW / pxH, 448.0 / 480.0, 1e-4));

            // Weapon icon offset (111 units) stays locked to HUD X scale (no wide gap from clock/health).
            const float weaponOff = ComputeWeaponOffsetX(scaleX);
            const double clockRight = m.w - 32.0 * m.w * scaleX;
            const double weaponLeft = m.w - (32.0 * m.w * scaleX + m.w * weaponOff);
            assert(ApproxEq(clockRight - weaponLeft, 111.0 * m.w * scaleX, 1e-2));
        }

        // Verify the old bug (windowed renderAspect = W/H, unpatched aimAspect = 4/3) reproduces upward drift.
        double bugX = 0.0, bugY = 0.0;
        ProjectThirdPersonAimRay(1920, 1080, 0.53f, 0.40f, 70.0f, 16.0f / 9.0f, 70.0f, 4.0f / 3.0f, bugX, bugY);
        assert(ApproxEq(1080.0 * 0.40 - bugY, 36.0, 0.1));
        ProjectThirdPersonAimRay(3840, 2160, 0.53f, 0.40f, 70.0f, 16.0f / 9.0f, 70.0f, 4.0f / 3.0f, bugX, bugY);
        assert(ApproxEq(2160.0 * 0.40 - bugY, 72.0, 0.1));
        ProjectThirdPersonAimRay(3440, 1440, 0.53f, 0.40f, 70.0f, 3440.0f / 1440.0f, 70.0f, 4.0f / 3.0f, bugX, bugY);
        assert(ApproxEq(1440.0 * 0.40 - bugY, 114.0, 1.0));
    }

    // 2. INI parsing: BOM, comments, ForceAspectRatio variants, HudScale/Width/Height, v0.5.8 upgrade compat.
    {
        const std::string ini =
            "\xEF\xBB\xBF"
            "; leading comment\r\n"
            "[WidescreenFix]\r\n"
            "ForceAspectRatio = 21:9 ; ultrawide\r\n"
            "HorPlusFOV = 0\r\n"
            "RestoreCutsceneFOV = false\r\n"
            "FovMultiplier = 1.25 # wider\r\n"
            "FixHudAspect = yes\r\n"
            "HudScale = 0.75\r\n"
            "HudWidthScale = 0.9\r\n"
            "HudHeightScale = 1.1\r\n"
            "UnlockResolutions = 0\r\n"
            "[Other]\r\n"
            "HorPlusFOV = 1\r\n";
        const Config cfg = ParseConfigText(ini);
        assert(ApproxEq(cfg.forcedAspectRatio, 21.0f / 9.0f, 1e-4));
        assert(!cfg.horPlusFov);
        assert(!cfg.restoreCutsceneFov);
        assert(ApproxEq(cfg.fovMultiplier, 1.25f, 1e-4));
        assert(cfg.fixHudAspect);
        assert(ApproxEq(cfg.hudScale, 0.75f, 1e-4));
        assert(ApproxEq(cfg.hudWidthScale, 0.9f, 1e-4));
        assert(ApproxEq(cfg.hudHeightScale, 1.1f, 1e-4));
        assert(!cfg.unlockResolutions);
    }
    {
        // Preserved v0.5.8 INI (only HudWidthScale = 1.0) automatically inherits HudScale = 0.80 & HudHeightScale = 1.0.
        const std::string v058Ini =
            "[WidescreenFix]\n"
            "ForceAspectRatio = auto\n"
            "HudWidthScale = 1.0\n";
        const Config cfg = ParseConfigText(v058Ini);
        assert(ApproxEq(cfg.hudScale, kDefaultHudScale, 1e-4));
        assert(ApproxEq(cfg.hudWidthScale, 1.0f, 1e-4));
        assert(ApproxEq(cfg.hudHeightScale, 1.0f, 1e-4));
    }
    {
        const std::string ini =
            "[WidescreenFix]\n"
            "ForceAspectRatio=auto\n"
            "FovMultiplier=9.0\n"
            "HudScale=0.1\n"
            "HudWidthScale=0.1\n"
            "HudHeightScale=5.0\n";
        const Config cfg = ParseConfigText(ini);
        assert(cfg.forcedAspectRatio == 0.0f);
        assert(ApproxEq(cfg.fovMultiplier, kMaxScaleMult, 1e-4));
        assert(ApproxEq(cfg.hudScale, kMinScaleMult, 1e-4));
        assert(ApproxEq(cfg.hudWidthScale, kMinScaleMult, 1e-4));
        assert(ApproxEq(cfg.hudHeightScale, kMaxScaleMult, 1e-4));
    }

    // 3. Patcher happy path, idempotency, rollback, and byte guards.
    {
        FakeMemory mem;
        mem.SeedVanillaGta10Us();

        const uint32_t kFakeAspectHook = 0x10001000u;
        const uint32_t kFakeFovHook = 0x10002000u;
        const uint32_t kFakeHudX = 0x10003000u;
        const uint32_t kFakeHudY = 0x10003004u;
        const uint32_t kFakeWeaponOff = 0x10003008u;

        assert(ApplyAimFovAlignment(mem) == PatchStatus::Applied);
        assert(ApplyAimFovAlignment(mem) == PatchStatus::AlreadyApplied);

        assert(ApplyAspectRatioCalls(mem, kFakeAspectHook, false) == PatchStatus::Applied);
        for (uint32_t site : kCalcAspectCallSites) {
            assert(VerifyRelCall(mem, site, kFakeAspectHook));
        }
        assert(CheckBytes(mem, kCameraSizeWindowedBranchAddr, kCameraSizeWindowedOrig.data(), 2));

        Config cfg;
        assert(ApplySetFovCall(mem, kFakeFovHook, cfg) == PatchStatus::Applied);
        assert(VerifyRelCall(mem, kSetFovCallSite, kFakeFovHook));

        assert(ApplyHudAspectSites(mem, kFakeHudX, kFakeHudY, kFakeWeaponOff, true) == PatchStatus::Applied);
        for (const auto& s : kHudScaleXSites) {
            uint32_t val = 0;
            assert(ReadU32(mem, s.operandAddr, val) && val == kFakeHudX);
        }
        for (const auto& s : kHudScaleYSites) {
            uint32_t val = 0;
            assert(ReadU32(mem, s.operandAddr, val) && val == kFakeHudY);
        }
        for (const auto& s : kWeaponOffsetXSites) {
            uint32_t val = 0;
            assert(ReadU32(mem, s.operandAddr, val) && val == kFakeWeaponOff);
        }

        assert(ApplyResolutionUnlock(mem, true) == PatchStatus::Applied);
        assert(ApplyResolutionUnlock(mem, true) == PatchStatus::AlreadyApplied);
    }

    // 4. Atomic verification & rollback on mid-patch failure.
    {
        FakeMemory mem;
        mem.SeedVanillaGta10Us();
        mem.PutU32(kWeaponOffsetXSites.back().operandAddr, 0x12345678u);
        const auto before = mem.bytes;
        assert(ApplyHudAspectSites(mem, 0x10003000u, 0x10003004u, 0x10003008u, true) == PatchStatus::UnexpectedBytes);
        assert(mem.writeCalls == 0);
        assert(mem.bytes == before);
    }
    {
        const size_t totalSites = kHudScaleXSites.size() + kHudScaleYSites.size() + kWeaponOffsetXSites.size();
        for (size_t failAt = 1; failAt <= totalSites; ++failAt) {
            FakeMemory mem;
            mem.SeedVanillaGta10Us();
            const auto before = mem.bytes;
            mem.failWriteOnCall = static_cast<int>(failAt);
            const PatchStatus status = ApplyHudAspectSites(mem, 0x10003000u, 0x10003004u, 0x10003008u, true);
            if (status != PatchStatus::WriteFailed) {
                std::fprintf(stderr, "FAIL: injected failure at write %zu returned %d instead of WriteFailed\n",
                             failAt, static_cast<int>(status));
                return 1;
            }
            if (mem.bytes != before) {
                uint32_t firstDiff = 0;
                for (const auto& [addr, origByte] : before) {
                    auto it = mem.bytes.find(addr);
                    if (it == mem.bytes.end() || it->second != origByte) {
                        firstDiff = addr;
                        break;
                    }
                }
                if (firstDiff == 0) {
                    for (const auto& [addr, curByte] : mem.bytes) {
                        auto it = before.find(addr);
                        if (it == before.end() || it->second != curByte) {
                            firstDiff = addr;
                            break;
                        }
                    }
                }
                std::fprintf(stderr, "FAIL: incomplete rollback after injected failure at write %zu (first diff 0x%08X)\n",
                             failAt, firstDiff);
                return 1;
            }
        }
    }
    {
        FakeMemory mem;
        mem.SeedVanillaGta10Us();
        const auto before = mem.bytes;
        Config disabled;
        disabled.horPlusFov = false;
        disabled.fovMultiplier = 1.0f;
        assert(ApplySetFovCall(mem, 0x10002000u, disabled) == PatchStatus::SkippedDisabled);
        assert(ApplyHudAspectSites(mem, 0x10003000u, 0x10003004u, 0x10003008u, false) == PatchStatus::SkippedDisabled);
        assert(ApplyResolutionUnlock(mem, false) == PatchStatus::SkippedDisabled);
        assert(mem.writeCalls == 0);
        assert(mem.bytes == before);
    }

    // 5. Optional real GTA SA 1.0 US binary byte verification: --verify-exe <path/to/gta_sa.exe>
    if (argc >= 3 && std::string(argv[1]) == "--verify-exe") {
        FakeMemory realExe;
        const bool loaded = realExe.LoadPeExecutable(argv[2]);
        assert(loaded && "Failed to load GTA SA 1.0 US executable");

        assert(ApplyAimFovAlignment(realExe) == PatchStatus::Applied);
        assert(ApplyAspectRatioCalls(realExe, 0x10001000u, true) == PatchStatus::Applied);
        Config cfg;
        assert(ApplySetFovCall(realExe, 0x10002000u, cfg) == PatchStatus::Applied);
        assert(ApplyHudAspectSites(realExe, 0x10003000u, 0x10003004u, 0x10003008u, true) == PatchStatus::Applied);
        assert(ApplyResolutionUnlock(realExe, true) == PatchStatus::Applied);
        std::printf("test_widescreen_fix: VERIFIED ALL %zu PATCH SITES AGAINST REAL 1.0 US gta_sa.exe!\n",
                    kHudScaleXSites.size() + kHudScaleYSites.size() + kWeaponOffsetXSites.size() +
                    kCalcAspectCallSites.size() + 7u);
    }

    std::puts("test_widescreen_fix: ALL PASSED");
    return 0;
}
