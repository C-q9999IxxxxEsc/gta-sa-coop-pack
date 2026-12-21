// A test game leaves the desktop's mouse to whoever is working beside it: GTA and the connect menu put the cursor in
// the middle of the window as they start, and GTA can hold it inside. Linked into test builds only.
#include <windows.h>

#include "common/lib/log/Log.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop::test {
namespace {

BOOL(WINAPI* setCursorPos)(int, int) = nullptr;
BOOL(WINAPI* clipCursor)(const RECT*) = nullptr;

BOOL WINAPI KeepCursor(int x, int y) {
    static bool told = false;
    if (!told) LOGI("Test desktop: cursor move to %d, %d ignored", x, y);
    told = true;
    return TRUE;
}

BOOL WINAPI KeepCursorFree(const RECT*) { return clipCursor(nullptr); }

struct Desktop final : Module {
    Desktop() { core::RegisterModule(this); }
    const char* Name() const override { return "TestDesktop"; }
    void OnInstallHooks() override {
        // In user32 itself, for the game's calls and the client's alike.
        HMODULE user = GetModuleHandleW(L"user32.dll");
        mem::HookFn((uintptr_t)GetProcAddress(user, "SetCursorPos"), &KeepCursor, &setCursorPos, "SetCursorPos");
        mem::HookFn((uintptr_t)GetProcAddress(user, "ClipCursor"), &KeepCursorFree, &clipCursor, "ClipCursor");
    }
} desktop;

}  // namespace
}  // namespace coop::test
