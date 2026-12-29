// BLOOD_CC for native Blood 0.0.26 tests on machines with LLVM-MinGW but
// no MSVC SDK. Only the x64 test host uses this adapter, never the game.
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

// _wspawnv joins arguments with spaces. Clang receives paths (including its
// own argv[0]) and flags here, not arbitrary shell syntax.
static const wchar_t *quote(const wchar_t *arg) {
    if (!wcspbrk(arg, L" \t")) return arg;
    size_t size = wcslen(arg) + 3;
    wchar_t *out = calloc(size, sizeof(*out));
    if (!out) exit(1);
    swprintf(out, size, L"\"%ls\"", arg);
    return out;
}

int wmain(int argc, wchar_t **argv) {
    const wchar_t **args = calloc(argc + 4, sizeof(*args));
    if (!args) return 1;
    int n = 0;
    args[n++] = quote(CLANG_PATH);
    args[n++] = L"--no-default-config";
    args[n++] = L"-rtlib=compiler-rt";
    for (int i = 1; i < argc; ++i) {
        const wchar_t *a = argv[i];
        if (!wcscmp(a, L"--target=x86_64-pc-windows-msvc")) a = L"--target=x86_64-w64-windows-gnu";
        else if (!wcscmp(a, L"-Wl,/STACK:8388608")) a = L"-Wl,--stack,8388608";
        else if (!wcscmp(a, L"-Wl,/Brepro")) a = L"-Wl,--no-insert-timestamp";
        else if (!wcscmp(a, L"-Wl,/NODEFAULTLIB:libcmt") || !wcscmp(a, L"-Wl,/OPT:NOREF") ||
                 !wcscmp(a, L"-Wl,/INCREMENTAL:NO") || !wcscmp(a, L"-Wl,/DEBUG:NONE") ||
                 !wcscmp(a, L"-Wl,/MANIFEST:NO") || !wcscmp(a, L"-fms-runtime-lib=dll") ||
                 !wcscmp(a, L"-llegacy_stdio_definitions") || !wcscmp(a, L"-lvcruntime")) continue;
        args[n++] = quote(a);
    }
    return (int)_wspawnv(_P_WAIT, CLANG_PATH, args);
}
