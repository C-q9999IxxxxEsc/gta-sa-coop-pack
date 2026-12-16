#pragma once
// PedRobberyGetHostApiV1: versioned C ABI for PedRobbery.asi sub-mods (game thread only).
//
// No C++ standard library containers or borrowed heap allocations cross the DLL boundary.
// Supports both standalone ASI loading (arbitrary load order) and DevHotReload.asi shadow-copied
// DLLs with bidirectional hot-reload safety:
//   - Sub-mod unload: calls host->unregisterExtension(token) in HotReloadShutdown().
//   - Host unload:    host invokes ext->onHostShutdown() before unloading so sub-mods clear
//                     their cached HostApi* and re-discover the next host generation on tick.

#include <cstdint>

namespace pedrob::api {

constexpr uint32_t kVersion = 1;
constexpr uint32_t kMaxHudActions = 6;

enum KeySlot : uint8_t {
    KeySlotRob = 0,
    KeySlotGreet = 1,
    KeySlotAntagonize = 2,
    KeySlotDefuse = 3,
    KeySlotCustom = 4,
};

struct TargetContext {
    void* playerPed;
    int32_t playerHandle;
    void* targetPed;
    int32_t targetHandle;
    void* targetVehicle;
    int32_t targetVehicleHandle;
    int32_t targetPedType;
    uint8_t disposition;        // matches pedrob::PedDisposition
    uint8_t playerInVehicle;
    uint8_t targetInVehicle;
    uint8_t targetIsDriver;
    uint8_t targetIsAlliedGang;
    uint8_t targetIsGang;
    uint8_t weapClass;          // 0 = unarmed, 1 = melee, 2 = firearm
    uint8_t coopOwnership;      // 0 = offline/local, 1 = owned, 2 = transferable, 3 = player/non-transferable, 4 = remote driver
    float distance;
    uint32_t nowMs;
};

struct ActionOffer {
    uint32_t actionId;          // extension-defined action ID echoed to onAction()
    uint8_t keySlot;            // KeySlot enum
    int32_t customVk;           // Win32 VK when keySlot == KeySlotCustom (0 otherwise)
    uint8_t enabled;            // 1 = actionable, 0 = greyed out
    uint8_t danger;             // 1 = danger highlight
    uint8_t replacesHostSlot;   // 1 = suppress PedRobbery fallback on the same keySlot (e.g. Wave On / Farewell)
    uint8_t requireOwnership;   // 1 = PedRobbery requests co-op ped ownership before calling onAction()
    char label[64];             // null-terminated HUD action label
};

struct FrameInput {
    void* playerPed;
    int32_t playerHandle;
    uint32_t nowMs;
    uint8_t controlsOk;
    uint8_t focused;
    uint8_t robPressed;
    uint8_t greetPressed;
    uint8_t antagonizePressed;
    uint8_t defusePressed;
    int32_t robKey;
    int32_t greetKey;
    int32_t antagonizeKey;
    int32_t defuseKey;
};

struct HudActionDesc {
    int32_t vk;                 // Win32 VK or 0 for a hint row (e.g. ESC)
    char keyLabel[16];          // short keycap text (e.g. "X", "Y", "ESC")
    char label[64];             // row label
    uint8_t enabled;
    uint8_t danger;
    uint8_t justPressed;
};

struct HudOverride {
    uint8_t active;             // 1 = extension owns HUD rendering this frame
    uint8_t armedMode;
    char targetTitle[48];
    char statusBadge[48];
    uint32_t statusColor;       // 0xRRGGBB
    uint32_t actionCount;       // clamped to kMaxHudActions
    HudActionDesc actions[kMaxHudActions];
};

struct SpeechIds {
    uint16_t greet;
    uint16_t antagonize;
    uint16_t rob;
    uint16_t robAlt;
    uint16_t robbed;
    uint16_t panic;
    uint16_t defuse;
};

struct HostKeys {
    int32_t robKey;
    int32_t greetKey;
    int32_t antagonizeKey;
    int32_t defuseKey;
};

struct Extension {
    uint32_t size;              // sizeof(Extension)
    uint32_t version;           // kVersion
    const char* id;             // stable ASCII identifier, e.g. "ask-for-ride"

    // Optional: offer an action for the currently targeted ped. Return 1 if outOffer was populated.
    uint8_t (__cdecl* queryAction)(const TargetContext* ctx, ActionOffer* outOffer);

    // Optional: execute an action previously offered by queryAction().
    void (__cdecl* onAction)(const TargetContext* ctx, uint32_t actionId);

    // Optional: called once per game tick while PedRobbery is active in gameplay.
    // Return 1 (and set outHud->active = 1) when the extension owns the active interaction/HUD.
    uint8_t (__cdecl* onTick)(const FrameInput* input, HudOverride* outHud);

    // Optional: called on save load, new game, death/bust, or PedRobbery reset.
    void (__cdecl* onReset)();

    // Optional: called right before PedRobbery unloads (e.g. hot-reload); sub-mod must drop HostApi*.
    void (__cdecl* onHostShutdown)();
};

struct HostApi {
    uint32_t size;              // sizeof(HostApi)
    uint32_t version;           // kVersion
    uint32_t generation;        // incremented on host init/reload

    uint32_t (__cdecl* registerExtension)(const Extension* ext);
    void (__cdecl* unregisterExtension)(uint32_t token);

    void (__cdecl* showFeedback)(const char* text, uint32_t colorRgb, uint32_t nowMs, uint32_t durationMs);
    void (__cdecl* showSubtitle)(const char* speaker, const char* line, uint32_t speakerRgb,
                                 uint32_t nowMs, uint32_t durationMs);
    void (__cdecl* queueNpcReply)(int32_t pedHandle, int32_t pedType, uint16_t speechCtx,
                                  const char* line, uint32_t nowMs, uint32_t delayMs, uint8_t targetInVehicle);
    void (__cdecl* saySafe)(void* ped, uint16_t primaryCtx, uint16_t fallbackCtx);
    void (__cdecl* setPedDisposition)(int32_t pedHandle, uint8_t disposition);
    const char* (__cdecl* speakerNameForPedType)(int32_t pedType);
    void (__cdecl* formatKeyLabel)(int32_t vk, char* outBuf, uint32_t bufSize);
    void (__cdecl* excludeAmbientPed)(int32_t pedHandle);
    void (__cdecl* getHostSpeechIds)(SpeechIds* outSpeech);
    void (__cdecl* getHostKeys)(HostKeys* outKeys);
};

using GetHostApiFn = const HostApi* (__cdecl*)(uint32_t size, uint32_t version);

inline const HostApi* BindHostApi(GetHostApiFn fn) {
    const HostApi* api = fn ? fn(sizeof(HostApi), kVersion) : nullptr;
    return (api && api->version == kVersion && api->size == sizeof(HostApi)) ? api : nullptr;
}

// Optional live-test probe structs (inert unless explicitly driven by gameplay_tests probe).
struct ProbeInput {
    uint32_t size;              // sizeof(ProbeInput)
    int32_t forceTargetHandle;  // >= 0 to aim at a specific eligible ped handle, -1 for normal camera aim
    uint8_t forceFocused;       // 1 = treat game window as focused (headless sandbox)
    uint8_t forceAiming;        // 1 = simulate aim held
    uint8_t robPulse;           // 1 = pulse Rob/Talk once on next tick
    uint8_t greetPulse;         // 1 = pulse Greet once on next tick
    uint8_t antagonizePulse;    // 1 = pulse Antagonize once on next tick
    uint8_t defusePulse;        // 1 = pulse Defuse/AskRide/Exit once on next tick
    uint8_t pad[2];
};

struct ProbeState {
    uint32_t size;              // sizeof(ProbeState)
    uint32_t tickCount;
    uint32_t extensionCount;
    int32_t currentTargetHandle;
    uint8_t hudVisible;
    uint8_t extOwnsHud;
    uint8_t armedMode;
    uint8_t actionCount;
    char targetTitle[48];
    char statusBadge[48];
    char feedbackText[96];
    char actionLabels[kMaxHudActions][64];
};

using SetProbeInputFn = void(__cdecl*)(const ProbeInput* in);
using GetProbeStateFn = int(__cdecl*)(ProbeState* out);

}  // namespace pedrob::api
