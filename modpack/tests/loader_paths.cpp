// Stand-in for gta_sa.exe: check the real ASI loader without game assets.
#include <windows.h>

#include <cassert>
#include <string>

int main() {
    char before[MAX_PATH], after[MAX_PATH], plugin[MAX_PATH];
    DWORD original = GetCurrentDirectoryA(MAX_PATH, before);
    assert(original && original < MAX_PATH);
    assert(LoadLibraryW(L".\\loader.dll"));
    DWORD current = GetCurrentDirectoryA(MAX_PATH, after);
    assert(current && current + sizeof("\\data\\decision\\allowed\\") <= 128);
    if (original <= 104) assert(std::string(before) == after);

    // Two spellings of the same directory trigger Mod Loader's duplicate warning.
    HMODULE asi = GetModuleHandleW(L"fixture.asi");
    assert(asi && GetModuleFileNameA(asi, plugin, MAX_PATH));
    assert(!_stricmp(plugin, (std::string(after) + "\\fixture.asi").c_str()));
}
