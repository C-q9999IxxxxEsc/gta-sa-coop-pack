#pragma once
#include <cstdio>

#include "sip.h"

namespace lively {

// All on the game thread.
class NativeGame final : public Game {
public:
    FILE* log = nullptr;

    void Frame(ambient::Frame* out) override;
    void Clock(uint8_t* hour, uint8_t* minute) override;
    uint32_t Enumerate(ambient::Ped* out, uint32_t capacity) override;
    bool Resolve(int32_t handle, ambient::Ped* out) override;
    bool Read(int32_t handle, Look* out) override;
    bool Loaded(Clip clip) override;
    Playing Find(int32_t handle, Clip clip) override;
    bool Stand(int32_t handle, uint32_t ms) override;
    bool Play(int32_t handle, Clip clip) override;
    void Abort(int32_t handle) override;
    bool DrinkLoaded() override;
    bool Give(int32_t handle, Drink* out) override;
    bool Holds(int32_t handle, const Drink& drink) override;
    bool TakeBack(int32_t handle, const Drink& drink) override;
    void Log(const probe::State& state) override;

    bool ClipLoaded(const char* block, const char* clip) override;
    Playing FindClip(int32_t handle, const char* block, const char* clip) override;
    bool PlayClip(int32_t handle, const char* block, const char* clip) override;
    bool BlendPartial(int32_t handle, const char* block, const char* clip, bool looped) override;
    void StopPartial(int32_t handle, const char* block, const char* clip) override;
    bool IsRaining() override;
    bool ClearOverhead(int32_t handle) override;
    bool PlayerForward(float* fx, float* fy) override;
    void LogLine(const char* text) override;
    bool PropLoaded(const char* modelName) override;
    bool GiveProp(int32_t handle, const PropSpec& spec, Drink* out) override;
    bool SpotVehicleBlocked(const ambient::Position& pos, float radiusM) override;
    bool SendModData(uint32_t tag, const void* data, uint32_t len) override;
    bool SetModDataCallback(uint32_t tag, void(__cdecl* cb)(uint8_t, uint32_t, const void*, uint32_t));

private:
    const ambient::Api* api = nullptr;
    int(__cdecl* sendModPacket)(uint8_t, uint32_t, const void*, uint32_t) = nullptr;
    void(__cdecl* setModPacketCb)(uint32_t, void(__cdecl*)(uint8_t, uint32_t, const void*, uint32_t)) = nullptr;
    bool missingApiLogged = false;
    bool Bind();
};

}  // namespace lively
