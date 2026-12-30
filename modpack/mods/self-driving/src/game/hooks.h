#pragma once
#include <windows.h>
#include <array>
#include <cstdint>
#include <cstring>

namespace selfdrive::hooks {
static_assert(sizeof(void*) == 4);

// A hook group is installed by the game thread, before the next use. Check
// every site and acquire all page permissions before changing the first one.
struct Patch {
    uintptr_t site;
    unsigned size;
    std::array<uint8_t, 6> before{}, after{};
    DWORD protection{};

    static Patch Pointer(uintptr_t slot, uintptr_t expected, uintptr_t target) {
        Patch p{slot, 4};
        std::memcpy(p.before.data(), &expected, 4);
        std::memcpy(p.after.data(), &target, 4);
        return p;
    }

    static Patch Branch(uintptr_t site, uint8_t opcode, uintptr_t expected, uintptr_t target) {
        auto p = Pointer(site, expected - site - 5, target - site - 5);
        p.size = 5;
        for (auto* bytes : {&p.before, &p.after}) {
            std::memmove(bytes->data() + 1, bytes->data(), 4);
            (*bytes)[0] = opcode;
        }
        return p;
    }
};

template<size_t N>
bool Install(Patch (&group)[N]) {
    for (const auto& p : group)
        if (std::memcmp(reinterpret_cast<void*>(p.site), p.before.data(), p.size)) return false;
    size_t n = 0;
    for (auto& p : group) {
        if (!VirtualProtect(reinterpret_cast<void*>(p.site), p.size, PAGE_EXECUTE_READWRITE, &p.protection)) break;
        ++n;
    }
    const bool ready = n == N;
    // Reverse order also restores the initial permissions for shared pages.
    while (n) {
        auto& p = group[--n];
        auto* address = reinterpret_cast<void*>(p.site);
        if (ready) {
            std::memcpy(address, p.after.data(), p.size);
            FlushInstructionCache(GetCurrentProcess(), address, p.size);
        }
        DWORD ignored;
        VirtualProtect(address, p.size, p.protection, &ignored);
    }
    return ready;
}

// The two Idle calls may have been redirected by an earlier ASI. Retain its
// target, but reject other instruction formats and non-executable targets.
using VoidFn = void(__cdecl*)();
inline VoidFn Previous(uintptr_t site) {
    if (*reinterpret_cast<uint8_t*>(site) != 0xE8) return nullptr;
    uintptr_t rel;
    std::memcpy(&rel, reinterpret_cast<void*>(site + 1), 4);
    auto* target = reinterpret_cast<void*>(site + 5 + rel);
    MEMORY_BASIC_INFORMATION info{};
    constexpr DWORD exec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!VirtualQuery(target, &info, sizeof info) || info.State != MEM_COMMIT ||
        !(info.Protect & exec) || (info.Protect & PAGE_GUARD)) return nullptr;
    return reinterpret_cast<VoidFn>(target);
}
}
