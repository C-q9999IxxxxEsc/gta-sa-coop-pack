#pragma once
// CoopGetAmbientPedApiV1: game thread only. No borrowed game objects or C++ containers across modules.
#include <cstdint>

namespace ambient {

constexpr uint32_t Version = 1;
constexpr int MaxPlayers = 4;
constexpr uint8_t Cop = 6;

struct Position { float x, y, z; };
struct Player {
    Position pos;
    uint32_t age;
    uint8_t present, known, alive, wanted;
    int8_t area;
};
struct Frame {
    uint32_t world, gameTime, now, slots;
    uint8_t local, online, ready, restarting, mission, scene, saving, prologue;
    Player players[MaxPlayers];
};
struct Identity {
    int32_t handle;
    uint16_t netId;
    uint8_t owner, player;
};
struct Ped {
    Identity id;
    Position pos;
    uint32_t stateTime, age, damageTime;
    int32_t source;
    int8_t area, fireType;  // -1: unknown
    uint8_t type, eligible, alive, onFoot, event;
    uint8_t patrolSeat;  // stable car/bike seat; both mobility flags are false during entry/exit
};
static_assert(sizeof(Ped) == 44);  // patrolSeat uses the V1 trailing padding
struct Task {
    int32_t status, primary, target;
    uint8_t busy, matching;
};

// Keep the V1 integer ABI. ResumePatrol also cancels a still-matching intervention.
enum RetireMode : int { Forget = 0, Cancel = 1, ResumePatrol = 2 };

struct Api {
    uint32_t size, version;
    void (__cdecl *frame)(Frame*);
    // Copies occupied slots in ascending order, up to capacity. All lookups verify handle generations.
    uint32_t (__cdecl *enumerate)(Ped*, uint32_t capacity);
    int (__cdecl *resolve)(int32_t handle, Ped*);
    int (__cdecl *network)(uint8_t owner, uint16_t netId, Ped*);  // zero: player's own ped
    int (__cdecl *spotted)(int32_t cop, int32_t suspect);
    void (__cdecl *exclude)(int32_t handle);
    int (__cdecl *inspect)(const Identity*, uint32_t token, Task*);
    int (__cdecl *loaded)(uint8_t longRange);
    void (__cdecl *request)(uint8_t longRange);
    uint32_t (__cdecl *assign)(uint32_t world, const Identity*, const Identity*, uint8_t longRange);
    void (__cdecl *retire)(uint32_t token, int mode);
};
using GetApi = const Api* (__cdecl *)(uint32_t size, uint32_t version);
inline const Api* Bind(GetApi get) {
    auto api = get ? get(sizeof(Api), Version) : nullptr;
    return api && api->version == Version && api->size == sizeof(Api) ? api : nullptr;
}

}  // namespace ambient
