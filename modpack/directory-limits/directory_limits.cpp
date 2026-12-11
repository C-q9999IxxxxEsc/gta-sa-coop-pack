// DirectoryLimits.asi — lightweight GTA SA 1.0 US Clothes & Cutscene directory limit adjuster.
// Replaces fastman92 Limit Adjuster for Authentic Clothing Pack V2 without startup popups.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "patcher.h"

namespace {

bool IsSupportedGtaExecutable() {
    auto* game = reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    if (reinterpret_cast<uintptr_t>(game) != dirlimits::kExpectedImageBase) {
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
    return nt->OptionalHeader.AddressOfEntryPoint == dirlimits::kExpectedEntryPoint &&
           nt->OptionalHeader.SizeOfImage == dirlimits::kExpectedSizeOfImage;
}

std::string ReadSiblingIni(HMODULE self, std::wstring& outPath) {
    wchar_t path[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return {};
    }
    std::wstring iniPath(path, n);
    size_t dot = iniPath.find_last_of(L'.');
    size_t slash = iniPath.find_last_of(L"\\/");
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) {
        iniPath.replace(dot, iniPath.size() - dot, L".ini");
    } else {
        iniPath += L".ini";
    }
    outPath = iniPath;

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

class ProcessMemoryOps final : public dirlimits::MemoryOps {
public:
    bool ReadU8(uint32_t addr, uint8_t& out) const override {
        MEMORY_BASIC_INFORMATION mbi = {};
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(static_cast<uintptr_t>(addr)), &mbi, sizeof(mbi)) ||
            mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_NOACCESS) || (mbi.Protect & PAGE_GUARD)) {
            return false;
        }
        out = *reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(addr));
        return true;
    }

    bool ReadU32(uint32_t addr, uint32_t& out) const override {
        MEMORY_BASIC_INFORMATION mbi = {};
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(static_cast<uintptr_t>(addr)), &mbi, sizeof(mbi)) ||
            mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_NOACCESS) || (mbi.Protect & PAGE_GUARD)) {
            return false;
        }
        std::memcpy(&out, reinterpret_cast<const void*>(static_cast<uintptr_t>(addr)), sizeof(out));
        return true;
    }

    bool WriteU32(uint32_t addr, uint32_t value) override {
        void* ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(addr));
        DWORD oldProtect = 0;
        if (!VirtualProtect(ptr, sizeof(value), PAGE_EXECUTE_READWRITE, &oldProtect)) {
            return false;
        }
        std::memcpy(ptr, &value, sizeof(value));
        DWORD ignored = 0;
        VirtualProtect(ptr, sizeof(value), oldProtect, &ignored);
        FlushInstructionCache(GetCurrentProcess(), ptr, sizeof(value));
        return true;
    }

    uint32_t AllocZeroed(uint32_t sizeBytes) override {
        void* mem = VirtualAlloc(nullptr, static_cast<SIZE_T>(sizeBytes),
                                 MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!mem) return 0;
        return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(mem));
    }

    void Free(uint32_t addr) override {
        if (addr != 0) {
            VirtualFree(reinterpret_cast<LPVOID>(static_cast<uintptr_t>(addr)), 0, MEM_RELEASE);
        }
    }
};

void ApplyDirectoryLimits(HMODULE self) {
    char logPath[MAX_PATH] = {};
    GetTempPathA(MAX_PATH, logPath);
    lstrcatA(logPath, "DirectoryLimits.log");
    FILE* log = std::fopen(logPath, "w");

    if (!IsSupportedGtaExecutable()) {
        if (log) {
            std::fputs("Unsupported executable (expected GTA SA 1.0 US); no patches applied.\n", log);
            std::fclose(log);
        }
        return;
    }

    std::wstring iniPath;
    const std::string iniText = ReadSiblingIni(self, iniPath);
    const dirlimits::Config cfg = iniText.empty() ? dirlimits::Config{} : dirlimits::ParseConfigText(iniText);

    ProcessMemoryOps mem;
    uint32_t clothesBuf = 0;
    const dirlimits::PatchStatus clothesStatus =
        dirlimits::ApplyClothesLimit(mem, cfg.clothesDirectory, &clothesBuf);
    const dirlimits::PatchStatus cutsceneStatus =
        dirlimits::ApplyCutsceneLimit(mem, cfg.cutsceneDirectory);

    if (log) {
        std::fprintf(log, "Executable: GTA SA 1.0 US verified\n");
        std::fprintf(log, "Config source: %s\n", iniText.empty() ? "defaults" : "DirectoryLimits.ini");
        std::fprintf(log, "ClothesDirectory=%u: %s (buffer=0x%08X)\n",
                     cfg.clothesDirectory, dirlimits::StatusName(clothesStatus), clothesBuf);
        std::fprintf(log, "CutsceneDirectory=%u: %s\n",
                     cfg.cutsceneDirectory, dirlimits::StatusName(cutsceneStatus));
        std::fclose(log);
    }
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        ApplyDirectoryLimits(self);
    }
    return TRUE;
}
