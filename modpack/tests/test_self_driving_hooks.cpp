// Exercise the real installer against private, non-executable fixture pages.
// This process never opens GTA and never executes the installed branches.
#include <cassert>
#include <cstdio>
#include "game/hooks.h"
#include "game/host.h"
#include "game/PlayerSteering.h"
#include "game/game_sa.h"

using namespace selfdrive;
using sa::Ref;

int main() {
    SetEnvironmentVariableW(L"TEMP", L"build");
    const auto cfg = ParseConfigText("[General]\nDrawGPS=0\nAutoClearWaypoint=0\n");
    assert(!cfg.drawGps && !cfg.autoClearWaypoint);
    assert(Config{}.drawGps && Config{}.autoClearWaypoint);
    void* page = VirtualAlloc(nullptr, 0x480000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    assert(page);
    auto site = [page](uintptr_t address) { return uintptr_t(page) + (address - 0x400000); };
    auto install = [page](Config c) { return host::Install(c, uintptr_t(page)).player; };
    auto& car = Ref<uintptr_t>(site(0x871180));
    auto& monster = Ref<uintptr_t>(site(0x871838));
    auto& bike = Ref<uintptr_t>(site(0x8713C0));
    auto& bmx = Ref<uintptr_t>(site(0x871588));
    auto* factor = &Ref<uint8_t>(site(0x6B2A2E));
    auto* radar = &Ref<uint8_t>(site(0x58AA2D));
    const uint8_t jump[] = {0xE9, 0x1E, 0xD6, 0xFF, 0xFF};
    auto stock = [&] {
        car = monster = 0x6AD690;
        bike = bmx = 0x6BE310;
        std::memcpy(factor, coop::kPlayerSteerFactorCode, 6);
        std::memcpy(radar, jump, 5);
    };
    stock();
    assert(!install({}));  // ThePaths moved
    assert(car == 0x6AD690 && !std::memcmp(radar, jump, 5));
    Ref<uint8_t>(site(0x491483)) = 0xB9;
    Ref<uint32_t>(site(0x491484)) = 0x96F050;
    factor[0] = 0x90;
    assert(!install(cfg));
    assert(car == 0x6AD690 && monster == car && factor[0] == 0x90);
    stock();
    monster = 0x123456;
    assert(!install(cfg));
    assert(car == 0x6AD690 && monster == 0x123456 && factor[0] == 0xD8);
    stock();
    assert(install(cfg));
    assert(!std::memcmp(radar, jump, 5) && car != 0x6AD690 && monster == car);
    assert(factor[0] == 0xE8 && factor[5] == 0x90);
    assert(bike != 0x6BE310 && bike != car && bmx == bike);
    stock();
    bmx = 0x123456;
    assert(install(cfg) && car != 0x6AD690);  // bike conflict must not disable cars
    assert(bmx == 0x123456 && bike == 0x6BE310);
    stock();
    radar[0] = 0x90;
    assert(install({}) && radar[0] == 0x90);  // conflicting HUD stays intact
    stock();
    const auto* api = install({});
    assert(api && api->version == drive::Version && api->pointSize == sizeof(drive::RoadPoint));
    assert(radar[0] == 0xE9 && std::memcmp(radar, jump, 5));
    assert(!api->setControlOverride(-1, nullptr));
    api->clearControlOverride(-1);
    assert(!hooks::Previous(site(0x58AA2D))); // not a call
    assert(VirtualFree(page, 0, MEM_RELEASE));
    std::puts("standalone hook guards and settings passed");
}
