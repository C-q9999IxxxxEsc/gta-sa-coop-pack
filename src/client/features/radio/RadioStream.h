#pragma once
#include <cstdint>
#include <string>

#include "common/lib/buffer/Buffer.h"
#include "shared/game/Game.h"

namespace coop::radio_stream {

enum CaptureMode : int {
    CAPTURE_OFF = 0,
    CAPTURE_MONO_16K = 1,    // exterior proximity listeners only (~8 KB/s)
    CAPTURE_STEREO_24K = 2,  // passenger listening to driver's User Track Player (~21 KB/s)
};

void InstallHooks();
// Called from Radio.cpp's CAEStreamingChannel::PrepareStream hook right after the original returns.
void OnPrepareStreamAfter(void* channel, int result);

void SetCaptureTarget(CaptureMode mode, uint8_t recipientMask, uint16_t vehNetId, int8_t station);
void Update();
void HandleAudio(uint8_t from, Reader& r);
void HandleWorld(uint8_t from, Reader& r);
void OnPeerLeave(uint8_t id);
void Reset();

// Called by Radio.cpp when the local driver starts or finishes exiting a car whose radio was playing, so the
// parked car's radio keeps playing in 3D proximity for Cfg().radioParkedSeconds without a gap during exit.
void StartParkedCar(game::CVehicle* veh, uint16_t vehNetId, int8_t station, int32_t trackId, int32_t playTimeMs,
                    const std::wstring& userTrackFile, bool exiting = false, int volumePct = 100);
// Stops any active lingering/NPC emitter on a vehicle immediately.
void StopVehicleRadio(game::CVehicle* veh, uint16_t vehNetId, bool broadcastStop);
// Smoothly hands off a vehicle's exterior NPC/parked emitter to GTA's in-car radio: broadcasts stop to peers right
// away, keeps local exterior playback alive at open-door level while GTA loads the track, then fades out once
// FinishHandoffVehicleRadio() is called.
void BeginHandoffVehicleRadio(game::CVehicle* veh, uint16_t vehNetId, bool broadcastStop);
void FinishHandoffVehicleRadio(game::CVehicle* veh, uint16_t vehNetId);
// Queries whether a vehicle currently has an NPC or parked radio playing (used to preserve its station & volume on entry).
bool QueryVehicleRadio(game::CVehicle* veh, uint16_t vehNetId, int8_t& outStation, int32_t& outTrackId,
                       int32_t& outOffsetMs, int32_t* outDurationMs = nullptr, int* outVolumePct = nullptr);

// True if we recently received live audio from this driver for this vehicle and station.
bool IsReceivingFrom(uint8_t driverId, uint16_t vehNetId, int8_t station);

// Driver User Track title (op=4) and live stereo volume (op=5) synced over G_RADIO_WORLD.
void BroadcastUserTrackTitle(uint16_t vehNetId, const std::string& title);
std::string RemoteUserTrackTitle(uint8_t driverId, uint16_t vehNetId);
void BroadcastCarVolume(uint16_t vehNetId, int volumePct);
int CarVolumePct(int handle, int fallback = 100);
void SetCarVolumePct(int handle, int volumePct);

}  // namespace coop::radio_stream
