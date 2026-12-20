// vorbisFile.dll — ASI loader for a game that has none (clean GTA San Andreas 1.0 US).
//
// gta_sa.exe imports vorbisFile.dll at start-up, so this is the earliest point to load plugins. The real
// vorbisfile functions are forwarded to the original DLL (renamed to vorbisHooked.dll by the installer,
// see vorbisFile.def). Like the common ASI loaders it loads every *.asi of the game folder and of
// "scripts\" in alphabetical order, so other mods added later work too.
#include <windows.h>

#include <algorithm>
#include <string>
#include <vector>

namespace {

// 1.0 US: CFileMgr::Initialise (0x5386F0) records the working directory.
// SetDir (0x5387D0) appends subdirectories to the 128-byte buffer at
// 0xB71A60. An overrun replaces the root at 0xB71AE0 and breaks later opens.
bool GameDirectoryFits() {
    constexpr char suffix[] = "\\data\\decision\\allowed\\";
    char cwd[128 - (sizeof(suffix) - 1)];  // include space for the terminating NUL
    DWORD n = GetCurrentDirectoryA(sizeof(cwd), cwd);
    return n && n < sizeof(cwd);
}

bool PrepareGameDirectory(std::wstring& dir) {
    if (GameDirectoryFits()) return true;
    wchar_t alias[MAX_PATH];
    DWORD n = GetShortPathNameW(dir.c_str(), alias, MAX_PATH);
    if (!n || n >= MAX_PATH || !SetCurrentDirectoryW(alias) || !GameDirectoryFits()) return false;
    // Mod Loader compares its own folder with the game directory by name.
    // Use the same spelling for the ASI paths and the working directory.
    dir = alias;
    if (dir.back() != L'\\') dir += L'\\';
    return true;
}

void LoadFrom(const std::wstring& dir) {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"*.asi").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) names.push_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    for (const std::wstring& name : names) {
        std::wstring path = dir + name;
        if (GetModuleHandleW(path.c_str())) continue;  // another loader may have it already
        if (!LoadLibraryW(path.c_str())) {
            std::wstring error = std::to_wstring(GetLastError());
            // no config of its own here: the language of Windows
            std::wstring msg = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN
                                   ? L"Не удалось загрузить плагин " + name + L" (ошибка " + error + L")."
                                   : L"Could not load the plugin " + name + L" (error " + error + L").";
            MessageBoxW(nullptr, msg.c_str(), L"ASI loader", MB_ICONWARNING);
        }
    }
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
        wchar_t exe[MAX_PATH];
        DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (!n || n >= MAX_PATH) return FALSE;
        std::wstring dir(exe, n);
        dir.resize(dir.find_last_of(L"\\/") + 1);
        if (!PrepareGameDirectory(dir)) {
            MessageBoxW(nullptr,
                        PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN
                            ? L"Слишком длинный путь к игре. Переместите сборку в папку с коротким путём, например C:\\GTA."
                            : L"The game folder path is too long. Move the pack to a shorter path such as C:\\GTA.",
                        L"ASI loader", MB_ICONERROR);
            return FALSE;
        }
        LoadFrom(dir);
        LoadFrom(dir + L"scripts\\");
    }
    return TRUE;
}
