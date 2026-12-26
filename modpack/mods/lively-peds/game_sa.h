#pragma once
#include <cstdio>

#include "sip.h"

namespace lively {

// All on the game thread.
class NativeGame final : public Game {
public:
    FILE* log = nullptr;

    void Frame(ambient::Frame* out) override;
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

private:
    const ambient::Api* api = nullptr;
    bool missingApiLogged = false;
    bool Bind();
};

}  // namespace lively
