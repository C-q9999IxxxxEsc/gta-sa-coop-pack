#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdio>

// Keep the vendor binary intact; permit its initialization-time code patches.
// Preserves the locally tested initialization sequence. Moving work out of
// DllMain needs separate load-order/gameplay testing (see modpack/README.md).
static void LoadShoppingPlugin(HMODULE self) {
    char logPath[MAX_PATH] = {};
    GetTempPathA(MAX_PATH, logPath);
    lstrcatA(logPath, "ShoppingDatCompatibility.log");
    FILE* log = fopen(logPath, "w");
    auto game = reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(game);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(game + dos->e_lfanew);
    if (reinterpret_cast<ULONG_PTR>(game) != 0x400000 ||
        nt->OptionalHeader.AddressOfEntryPoint != 0x424570 ||
        nt->OptionalHeader.SizeOfImage != 0x1177000) {
        if (log) { fputs("Unsupported executable; plugin not loaded.\n", log); fclose(log); }
        return;
    }
    struct Region { void* address; SIZE_T size; DWORD protection; };
    Region changed[96] = {};
    unsigned count = 0;
    bool ready = true;
    for (SIZE_T offset = 0; offset < nt->OptionalHeader.SizeOfImage;) {
        MEMORY_BASIC_INFORMATION mbi = {};
        if (!VirtualQuery(game + offset, &mbi, sizeof(mbi)) || !mbi.RegionSize) {
            ready = false; break;
        }
        const DWORD protection = mbi.Protect & 0xff;
        if (mbi.State == MEM_COMMIT &&
            (protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
             protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY)) {
            if (count == 96) { ready = false; break; }
            DWORD old = 0;
            if (!VirtualProtect(mbi.BaseAddress, mbi.RegionSize, PAGE_EXECUTE_READWRITE, &old)) {
                ready = false; break;
            }
            changed[count++] = {mbi.BaseAddress, mbi.RegionSize, old};
        }
        offset = static_cast<unsigned char*>(mbi.BaseAddress) + mbi.RegionSize - game;
    }
    HMODULE plugin = nullptr;
    DWORD error = 0;
    if (ready) {
        wchar_t path[MAX_PATH] = {};
        DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
        if (n && n < MAX_PATH) {
            wchar_t* slash = wcsrchr(path, L'\\');
            if (slash && (slash - path) + 32 < MAX_PATH) {
                lstrcpyW(slash + 1, L"ShoppingDatLimitAdjusterSA.dll");
                plugin = LoadLibraryW(path);
                error = plugin ? 0 : GetLastError();
            }
        }
    }
    bool restored = true;
    while (count) {
        auto& r = changed[--count];
        DWORD ignored = 0;
        if (!VirtualProtect(r.address, r.size, r.protection, &ignored)) restored = false;
    }
    FlushInstructionCache(GetCurrentProcess(), game, nt->OptionalHeader.SizeOfImage);
    if (log) {
        fprintf(log, "Preparation: %s\nVendor plugin: %s\nLoad error: %lu\nPage protections restored: %s\n",
                ready ? "OK" : "FAILED", plugin ? "LOADED" : "FAILED", error,
                restored ? "YES" : "NO");
        fclose(log);
    }
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        LoadShoppingPlugin(self);
    }
    return TRUE;
}
