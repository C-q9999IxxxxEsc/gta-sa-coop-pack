#pragma once
// Shared helpers for live PedRobbery & AskForRide gameplay probe scenarios.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <cmath>
#include <cstring>
#include <cwchar>

#include "Fixtures.h"
#include "shared/game/Script.h"
#include "../../../modpack/mods/ask-for-ride/ask_for_ride_probe.h"
#include "../../../modpack/mods/ped-robbery/ped_robbery_api.h"
#include "../../../modpack/mods/self-driving/self_driving_probe.h"

namespace coop::test::pedride {

constexpr uintptr_t kRadarTraces = 0xBA86F0;
constexpr uintptr_t kTargetBlip = game::addr::MenuManager + 0x2C;

template <typename Fn>
inline Fn FindModExport(const wchar_t* stemPrefix, const wchar_t* standaloneName, const char* symbol) {
    if (HMODULE mod = GetModuleHandleW(standaloneName)) {
        if (auto fn = reinterpret_cast<Fn>(GetProcAddress(mod, symbol))) return fn;
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return nullptr;
    Fn found = nullptr;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    size_t plen = wcslen(stemPrefix);
    if (Module32FirstW(snap, &me)) {
        do {
            if (_wcsnicmp(me.szModule, stemPrefix, plen) != 0) continue;
            if (auto fn = reinterpret_cast<Fn>(GetProcAddress(me.hModule, symbol))) {
                found = fn;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

inline bool BlipAlive(int handle) {
    int i = handle & 0xFFFF;
    if (!handle || i < 0 || i >= 175) return false;
    uintptr_t t = kRadarTraces + static_cast<uintptr_t>(i) * 0x28;
    return (game::Ref<uint8_t>(t + 0x25) & 2) && game::Ref<uint16_t>(t + 0x14) == static_cast<uint16_t>(handle >> 16);
}

inline void ClearMapWaypoint() {
    int& h = game::Ref<int32_t>(kTargetBlip);
    if (h) {
        game::Call<0x587CE0>(h);
        h = 0;
    }
}

inline int SetMapWaypoint(game::CVector2D p) {
    ClearMapWaypoint();
    int h = game::Call<0x583820, int>(4, p.x, p.y, 0.0f, 0u, 2, "");
    if (!h) return 0;
    game::Call<0x583D70>(h, static_cast<uint16_t>(41));
    game::Ref<int32_t>(kTargetBlip) = h;
    return BlipAlive(h) ? h : 0;
}

inline bool HasHudAction(const pedrob::api::ProbeState& st, const char* expected) {
    for (uint8_t i = 0; i < st.actionCount && i < pedrob::api::kMaxHudActions; ++i) {
        if (std::strcmp(st.actionLabels[i], expected) == 0) return true;
    }
    return false;
}

inline bool SpawnDriverInCar(Fixtures& fixture, int carModel, int pedModel, game::CVector pos, float headingDeg,
                             int& outCar, int& outDriver) {
    if (!fixture.Ground(pos)) return false;
    outCar = fixture.Vehicle(carModel, pos);
    if (outCar < 0) return false;
    game::script::Cmd(game::script::OP_SET_CAR_HEADING).I(outCar).F(headingDeg).Run();

    outDriver = fixture.Civilian(pedModel, {pos.x + 2.0f, pos.y, pos.z});
    if (outDriver < 0) return false;
    game::script::Cmd(game::script::OP_WARP_CHAR_INTO_CAR).I(outDriver).I(outCar).Run();
    // Keep vehicle parked cleanly until a ride starts.
    game::script::Cmd(0x00AD).I(outCar).F(0.0f).Run();  // SET_CAR_CRUISE_SPEED 0
    if (auto* v = game::GetVehicle(outCar)) {
        v->MoveSpeed() = {0.0f, 0.0f, 0.0f};
        v->TurnSpeed() = {0.0f, 0.0f, 0.0f};
    }
    auto* drv = game::GetPed(outDriver);
    return drv && drv->InVehicle() && drv->Vehicle() == game::GetVehicle(outCar);
}

}  // namespace coop::test::pedride
