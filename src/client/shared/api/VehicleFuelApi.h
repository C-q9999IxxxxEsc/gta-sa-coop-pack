#pragma once
// CoopGetVehicleFuelApiV1: game thread only. No borrowed game objects or C++ containers across modules.
#include <cstdint>

namespace fuel {

constexpr uint32_t Version = 1;

struct Position {
    float x, y, z;
};

struct Frame {
    uint32_t world, gameTime, now;
    int32_t playerMoney;
    int32_t screenW, screenH;
    Position playerPos;
    uint8_t local, online, isHost, ready, restarting;
    uint8_t mission, scene, saving, prologue, partnerCheats;
    uint8_t hudVisible, menuActive, paused, foreground;
    uint8_t playerAlive, playerControllable, playerOnFoot, playerStopped;
    int8_t playerArea;
    uint8_t pad[3];
};

struct Vehicle {
    int32_t handle;
    uint16_t netId, model;
    uint8_t owner, isMirror, valid, wrecked;
    uint8_t isDriver, isPassenger, isBig, isElectric;
    uint8_t isGarageSpawn, engineOn, stopped, pad;
    int32_t subclass;
    float speed, gasPedal, brakePedal, health, rotorSpeed;
    Position pos;
};

enum BlipKind : uint8_t {
    BLIP_GROUND = 0,
    BLIP_NEARBY = 1,
    BLIP_BOAT = 2,
    BLIP_AIR = 3,
};

struct Api {
    uint32_t size, version;
    void(__cdecl* frame)(Frame*);
    int(__cdecl* playerVehicle)(Vehicle*);
    int(__cdecl* resolveHandle)(int32_t handle, Vehicle*);
    int(__cdecl* resolveNetId)(uint16_t netId, Vehicle*);
    int(__cdecl* nearestVehicle)(Position pos, float radius, Vehicle*);
    int(__cdecl* nearPump)(Position pos, float radius, Position* outPump);
    // Owner-only validated mutation. rotorCap > 0 caps CHeli::m_fHeliRotorSpeed when turning engine off.
    int(__cdecl* setEngine)(uint32_t world, int32_t handle, uint8_t on, float rotorCap);
    // Adjusts local player money (negative to spend). Refuses to drop balance below zero.
    int(__cdecl* chargeMoney)(uint32_t world, int32_t delta);
    int(__cdecl* worldToScreen)(Position worldPos, float* sx, float* sy, float* depth);
    void(__cdecl* setRadarCallback)(void(__cdecl* cb)());
    void(__cdecl* drawRadarBlip)(float worldX, float worldY, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                                 uint8_t shortRange, uint8_t kind);
    // Telemetry hook (no-op in release; intercepted by gameplay test probe).
    void(__cdecl* reportState)(int32_t handle, uint16_t netId, int32_t fuel, uint8_t stalled, uint8_t refueling,
                               uint8_t hasCanister);
    // Optional test-probe hook for deterministic input / low-fuel setup (returns 0 in normal play).
    int(__cdecl* testOverride)(uint8_t* buyPressed, uint8_t* useHeld, int32_t* forceHandle, int32_t* forceFuel);
};

using GetApi = const Api*(__cdecl*)(uint32_t size, uint32_t version);
inline const Api* Bind(GetApi get) {
    auto api = get ? get(sizeof(Api), Version) : nullptr;
    return api && api->version == Version && api->size == sizeof(Api) ? api : nullptr;
}

}  // namespace fuel

namespace coop {
// Invoked by Waypoint.cpp inside CRadar::DrawBlips so mods draw custom radar/map markers cleanly.
void InvokeFuelRadarOverlay();
}  // namespace coop
