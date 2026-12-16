// WidescreenFix.asi — native GTA SA 1.0 US widescreen, Hor+ FOV, third-person aim alignment,
// unstretched HUD/radar/crosshair/text scaling, and widescreen resolution unlock.
// Replaces the archived third-party GTASA.WidescreenFix.asi (gtasa-wshps), which deadlocked
// waiting for Wesser's wshps.asi.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "patcher.h"

namespace {

wsfix::Config g_cfg{};
float g_hudScaleX = wsfix::kBaseHudScaleX * wsfix::kDefaultHudScale;
float g_hudScaleY = wsfix::kBaseHudScaleY * wsfix::kDefaultHudScale;
float g_weaponOffsetX = wsfix::ComputeWeaponOffsetX(wsfix::kBaseHudScaleX * wsfix::kDefaultHudScale);

bool IsSupportedGtaExecutable() {
    auto* game = reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    if (reinterpret_cast<uintptr_t>(game) != wsfix::kExpectedImageBase) {
        return false;
    }
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(game);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(game + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return false;
    }
    return nt->OptionalHeader.AddressOfEntryPoint == wsfix::kExpectedEntryPoint &&
           nt->OptionalHeader.SizeOfImage == wsfix::kExpectedSizeOfImage;
}

std::string ReadSiblingIni(HMODULE self) {
    wchar_t path[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return {};
    }
    std::wstring iniPath(path, n);
    const size_t dot = iniPath.find_last_of(L'.');
    const size_t slash = iniPath.find_last_of(L"\\/");
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) {
        iniPath.replace(dot, iniPath.size() - dot, L".ini");
    } else {
        iniPath += L".ini";
    }

    HANDLE h = CreateFileW(iniPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::string content;
    char buf[4096];
    DWORD readBytes = 0;
    while (ReadFile(h, buf, sizeof(buf), &readBytes, nullptr) && readBytes > 0) {
        content.append(buf, readBytes);
        if (content.size() > 65536) break;
    }
    CloseHandle(h);
    return content;
}

class ProcessMemoryOps final : public wsfix::MemoryOps {
public:
    bool ReadBytes(uint32_t addr, uint8_t* out, size_t len) const override {
        if (len == 0) return true;
        MEMORY_BASIC_INFORMATION mbi = {};
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(static_cast<uintptr_t>(addr)), &mbi, sizeof(mbi)) ||
            mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_NOACCESS) || (mbi.Protect & PAGE_GUARD)) {
            return false;
        }
        std::memcpy(out, reinterpret_cast<const void*>(static_cast<uintptr_t>(addr)), len);
        return true;
    }

    bool WriteBytes(uint32_t addr, const uint8_t* data, size_t len) override {
        if (len == 0) return true;
        void* ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(addr));
        DWORD oldProtect = 0;
        if (!VirtualProtect(ptr, len, PAGE_EXECUTE_READWRITE, &oldProtect)) {
            return false;
        }
        std::memcpy(ptr, data, len);
        DWORD ignored = 0;
        VirtualProtect(ptr, len, oldProtect, &ignored);
        FlushInstructionCache(GetCurrentProcess(), ptr, len);
        return true;
    }
};

// Replaces CDraw::CalculateAspectRatio() (returns float in x87 st(0) and stores in CDraw::ms_fAspectRatio).
float __cdecl HookCalculateAspectRatio() {
    const int w = *reinterpret_cast<const int32_t*>(static_cast<uintptr_t>(wsfix::kRsGlobalWidthAddr));
    const int h = *reinterpret_cast<const int32_t*>(static_cast<uintptr_t>(wsfix::kRsGlobalHeightAddr));
    const float aspect = wsfix::ComputeAspectRatio(w, h, g_cfg.forcedAspectRatio);
    *reinterpret_cast<float*>(static_cast<uintptr_t>(wsfix::kDrawAspectRatioAddr)) = aspect;
    if (g_cfg.fixHudAspect) {
        g_hudScaleX = wsfix::ComputeHudScaleX(aspect, g_cfg.hudScale, g_cfg.hudWidthScale);
        g_hudScaleY = wsfix::ComputeHudScaleY(g_cfg.hudScale, g_cfg.hudHeightScale);
        g_weaponOffsetX = wsfix::ComputeWeaponOffsetX(g_hudScaleX);
    }
    return aspect;
}

// Wraps CCamera::Process -> CDraw::SetFOV(float) with Hor+ FOV scaling.
void __cdecl HookSetFov(float baseFov) {
    const int w = *reinterpret_cast<const int32_t*>(static_cast<uintptr_t>(wsfix::kRsGlobalWidthAddr));
    const int h = *reinterpret_cast<const int32_t*>(static_cast<uintptr_t>(wsfix::kRsGlobalHeightAddr));
    const float aspect = wsfix::ComputeAspectRatio(w, h, g_cfg.forcedAspectRatio);
    const bool inCutscene =
        *reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(wsfix::kCutsceneRunningAddr)) != 0;
    const float scaledFov = wsfix::ComputeHorPlusFov(
        baseFov, aspect, g_cfg.horPlusFov, inCutscene, g_cfg.restoreCutsceneFov, g_cfg.fovMultiplier);
    using SetFovFn = void(__cdecl*)(float);
    reinterpret_cast<SetFovFn>(static_cast<uintptr_t>(wsfix::kSetFovFnAddr))(scaledFov);
}

void ApplyWidescreenFix(HMODULE self) {
    char logPath[MAX_PATH] = {};
    GetTempPathA(MAX_PATH, logPath);
    lstrcatA(logPath, "WidescreenFix.log");
    FILE* log = std::fopen(logPath, "w");

    if (!IsSupportedGtaExecutable()) {
        if (log) {
            std::fputs("Unsupported executable (expected GTA SA 1.0 US); no patches applied.\n", log);
            std::fclose(log);
        }
        return;
    }

    const std::string iniText = ReadSiblingIni(self);
    g_cfg = iniText.empty() ? wsfix::Config{} : wsfix::ParseConfigText(iniText);
    g_hudScaleX = wsfix::ComputeHudScaleX(wsfix::kBaseAspect43, g_cfg.hudScale, g_cfg.hudWidthScale);
    g_hudScaleY = wsfix::ComputeHudScaleY(g_cfg.hudScale, g_cfg.hudHeightScale);
    g_weaponOffsetX = wsfix::ComputeWeaponOffsetX(g_hudScaleX);

    ProcessMemoryOps mem;
    const wsfix::PatchStatus aimStatus = wsfix::ApplyAimFovAlignment(mem);
    const wsfix::PatchStatus aspectStatus = wsfix::ApplyAspectRatioCalls(
        mem,
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&HookCalculateAspectRatio)),
        g_cfg.forcedAspectRatio > 0.0f);
    const wsfix::PatchStatus fovStatus = wsfix::ApplySetFovCall(
        mem,
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&HookSetFov)),
        g_cfg);
    const wsfix::PatchStatus hudStatus = wsfix::ApplyHudAspectSites(
        mem,
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_hudScaleX)),
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_hudScaleY)),
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_weaponOffsetX)),
        g_cfg.fixHudAspect);
    const wsfix::PatchStatus resStatus = wsfix::ApplyResolutionUnlock(mem, g_cfg.unlockResolutions);

    if (log) {
        std::fprintf(log, "Executable: GTA SA 1.0 US verified\n");
        std::fprintf(log, "Config source: %s\n", iniText.empty() ? "defaults" : "WidescreenFix.ini");
        std::fprintf(log, "Options: ForceAspectRatio=%.4f HorPlusFOV=%d RestoreCutsceneFOV=%d FovMultiplier=%.3f FixHudAspect=%d HudScale=%.3f HudWidthScale=%.3f HudHeightScale=%.3f UnlockResolutions=%d\n",
                     g_cfg.forcedAspectRatio, g_cfg.horPlusFov ? 1 : 0, g_cfg.restoreCutsceneFov ? 1 : 0,
                     g_cfg.fovMultiplier, g_cfg.fixHudAspect ? 1 : 0, g_cfg.hudScale,
                     g_cfg.hudWidthScale, g_cfg.hudHeightScale, g_cfg.unlockResolutions ? 1 : 0);
        std::fprintf(log, "AimFovAlignment: %s\n", wsfix::StatusName(aimStatus));
        std::fprintf(log, "AspectRatioCalls: %s\n", wsfix::StatusName(aspectStatus));
        std::fprintf(log, "HorPlusSetFov: %s\n", wsfix::StatusName(fovStatus));
        std::fprintf(log, "HudAspectSites (X=%zu, Y=%zu, WeaponOffset=%zu): %s\n",
                     wsfix::kHudScaleXSites.size(), wsfix::kHudScaleYSites.size(),
                     wsfix::kWeaponOffsetXSites.size(), wsfix::StatusName(hudStatus));
        std::fprintf(log, "ResolutionUnlock: %s\n", wsfix::StatusName(resStatus));
        std::fclose(log);
    }
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        ApplyWidescreenFix(self);
    }
    return TRUE;
}
