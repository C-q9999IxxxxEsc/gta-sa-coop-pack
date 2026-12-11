#include "shared/lib/audio/AudioProbe.h"

#include <windows.h>

#include <atomic>
#include <mutex>
#include <string>

#include "common/lib/log/Log.h"
#include "shared/config/Config.h"

namespace coop::audio {

namespace {
std::atomic<int> g_status{0};  // 0 not checked, 1 safe, -1 driver crashed
std::mutex g_mx;
}  // namespace

int WinMMStatus() { return g_status.load(std::memory_order_acquire); }

bool ProbeWinMM() {
    int s = g_status.load(std::memory_order_acquire);
    if (s != 0) return s > 0;
    std::lock_guard<std::mutex> lock(g_mx);
    s = g_status.load(std::memory_order_relaxed);
    if (s != 0) return s > 0;

    std::wstring exe = Cfg().coopDir + L"coop-server.exe";
    std::wstring cmd = L"\"" + exe + L"\" --probe-audio";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        LOGW("Audio: the sound check did not start (error %lu)", GetLastError());
        g_status.store(1, std::memory_order_release);
        return true;
    }
    DWORD wait = WaitForSingleObject(pi.hProcess, 8000), code = 0;
    if (wait == WAIT_TIMEOUT)
        TerminateProcess(pi.hProcess, 0);
    else
        GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (code < 0xC0000000) {
        g_status.store(1, std::memory_order_release);
        return true;
    }
    LOGW("Audio: Windows' sound drivers crashed in the sound check (%08lX): WinMM playback stays off", code);
    g_status.store(-1, std::memory_order_release);
    return false;
}

}  // namespace coop::audio
