#pragma once
#include <cstdint>

#include "common/lib/buffer/Buffer.h"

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
void Handle(uint8_t from, Reader& r);
void OnPeerLeave(uint8_t id);
void Reset();

// True if we recently received live audio from this driver for this vehicle and station.
bool IsReceivingFrom(uint8_t driverId, uint16_t vehNetId, int8_t station);

}  // namespace coop::radio_stream
