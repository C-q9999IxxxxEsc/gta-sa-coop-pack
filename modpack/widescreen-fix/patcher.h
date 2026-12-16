#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace wsfix {

// Audited GTA San Andreas 1.0 US executable layout (matches directory-limits & installer).
constexpr uint32_t kExpectedImageBase = 0x00400000u;
constexpr uint32_t kExpectedEntryPoint = 0x00424570u;
constexpr uint32_t kExpectedSizeOfImage = 0x01177000u;

// Verified GTA SA 1.0 US runtime globals.
constexpr uint32_t kRsGlobalWidthAddr = 0x00C17044u;    // RsGlobal.maximumWidth (int32)
constexpr uint32_t kRsGlobalHeightAddr = 0x00C17048u;   // RsGlobal.maximumHeight (int32)
constexpr uint32_t kDrawFovAddr = 0x008D5038u;          // CDraw::ms_fFOV (float)
constexpr uint32_t kDrawAspectRatioAddr = 0x00C3EFA4u;  // CDraw::ms_fAspectRatio (float)
constexpr uint32_t kCutsceneRunningAddr = 0x00B5F851u;  // CCutsceneMgr::ms_running (uint8)
constexpr uint32_t kHudScaleXConstAddr = 0x00859520u;   // 1.0f / 640.0f constant in .rdata
constexpr uint32_t kHudScaleYConstAddr = 0x00859524u;   // 1.0f / 448.0f constant in .rdata
constexpr uint32_t kWeaponOffsetConstAddr = 0x00866C84u;// Constant-folded 111.0f / 640.0f in .rdata

// Verified GTA SA 1.0 US function addresses and call sites.
constexpr uint32_t kSetFovFnAddr = 0x006FF410u;         // CDraw::SetFOV(float)
constexpr uint32_t kSetFovCallSite = 0x0052C976u;       // CCamera::Process -> CDraw::SetFOV

constexpr uint32_t kCalcAspectFnAddr = 0x006FF420u;     // float CDraw::CalculateAspectRatio()
constexpr std::array<uint32_t, 5> kCalcAspectCallSites = {
    0x0053D694u,  // DoRWStuffStartOfFrame
    0x0053D7B1u,  // DoRWStuffStartOfFrame_Horizon
    0x0053D966u,  // Render2dStuffAfterFade
    0x0053E770u,  // Idle (frontend)
    0x0053EB19u,  // Idle (in-game main render)
};

// CameraSize (0x72FC70): `je 0x72FD16` (74 16) branches to windowed W/H path ignoring aspect arg.
// Only patched when the user explicitly configures ForceAspectRatio != auto.
constexpr uint32_t kCameraSizeWindowedBranchAddr = 0x0072FCFEu;
constexpr std::array<uint8_t, 2> kCameraSizeWindowedOrig = {0x74u, 0x16u};

// Third-person aim FOV sites: stock loads CCam::m_fFOV instead of rendered CDraw::ms_fFOV (0x8D5038).
constexpr uint32_t kAimTargetFovSite = 0x0051497Du;  // CCamera::Find3rdPersonCamTargetVector
constexpr uint32_t kAimPitchFovSite = 0x0050AD4Au;   // CCamera::Find3rdPersonQuickAimPitch
constexpr uint32_t kAimWeaponFovSite = 0x0052198Eu;  // CCam::Process_AimWeapon

constexpr std::array<uint8_t, 7> kAimCamFov7 = {0xD9u, 0x84u, 0x08u, 0x28u, 0x02u, 0x00u, 0x00u};
constexpr std::array<uint8_t, 7> kAimDrawFov7 = {0xD9u, 0x05u, 0x38u, 0x50u, 0x8Du, 0x00u, 0x90u};
constexpr std::array<uint8_t, 6> kAimCamFov6 = {0xD9u, 0x86u, 0xB4u, 0x00u, 0x00u, 0x00u};
constexpr std::array<uint8_t, 6> kAimDrawFov6 = {0xD9u, 0x05u, 0x38u, 0x50u, 0x8Du, 0x00u};

// Video mode enumerator aspect filter branches (`jp skip`) blocking 16:9 / 21:9 / 32:9 modes.
constexpr uint32_t kResFilter1Addr = 0x007459E1u;
constexpr std::array<uint8_t, 2> kResFilter1Orig = {0x7Au, 0x71u};
constexpr uint32_t kResFilter2Addr = 0x00745BC9u;
constexpr std::array<uint8_t, 2> kResFilter2Orig = {0x7Au, 0x6Du};

// Each entry points to the 4-byte memory operand of `fmuls <addr>` (D8 0D) or `flds <addr>` (D9 05).
// Menu, pause-map positioning, fullscreen fades, and centered text wraps keep stock constants intact.
struct FloatOperandSite {
    uint32_t operandAddr;
    uint8_t opcode0;
    uint8_t opcode1;
};

// 60 verified GTA SA 1.0 US HUD / Radar / Crosshair / Text sites referencing 0x859520 (1/640).
constexpr std::array<FloatOperandSite, 60> kHudScaleXSites = {{
    // Radio station HUD banner
    {0x004E9F32u, 0xD8u, 0x0Du},  // CAERadioTrackManager::DisplayRadioStationName font scale X

    // Crosshairs (CHud::DrawCrossHairs): circular reticles while center stays screen-relative
    {0x0058E2FCu, 0xD8u, 0x0Du},  // 3rd-person reticle horizontal size
    {0x0058E4EFu, 0xD8u, 0x0Du},  // 1st-person crosshair (M16/rocket/camera) horizontal size
    {0x0058E75Du, 0xD8u, 0x0Du},  // Rocket launcher lock-on reticle horizontal size

    // In-game radar (CRadar): circular disc, ring, altimeter, transform, and unstretched blips
    {0x005834BCu, 0xD8u, 0x0Du},  // CRadar::TransformRadarPointToScreenSpace (in-game branch)
    {0x0058410Du, 0xD8u, 0x0Du},  // CRadar::ShowRadarTraceWithHeight square blip outline width
    {0x00584192u, 0xD8u, 0x0Du},  // CRadar::ShowRadarTraceWithHeight square blip fill width
    {0x0058424Bu, 0xD8u, 0x0Du},  // CRadar::ShowRadarTraceWithHeight up-triangle outline width
    {0x005842E8u, 0xD8u, 0x0Du},  // CRadar::ShowRadarTraceWithHeight up-triangle fill width
    {0x0058439Eu, 0xD8u, 0x0Du},  // CRadar::ShowRadarTraceWithHeight down-triangle outline width
    {0x00584436u, 0xD8u, 0x0Du},  // CRadar::ShowRadarTraceWithHeight down-triangle fill width
    {0x00586041u, 0xD8u, 0x0Du},  // CRadar::DrawRadarSprite blip half-width (shared with co-op/mods)
    {0x005876D6u, 0xD8u, 0x0Du},  // CRadar::DrawBlips centre arrow width (map)
    {0x0058774Du, 0xD8u, 0x0Du},  // CRadar::DrawBlips centre arrow width (radar)
    {0x0058780Cu, 0xD8u, 0x0Du},  // CRadar::DrawBlips circle indicator outer radius
    {0x00587891u, 0xD8u, 0x0Du},  // CRadar::DrawBlips circle indicator inner radius
    {0x00587930u, 0xD8u, 0x0Du},  // CRadar::DrawBlips airstrip sprite width
    {0x00587A1Cu, 0xD8u, 0x0Du},  // CRadar::DrawBlips north/rotating sprite width (map)
    {0x00587AACu, 0xD8u, 0x0Du},  // CRadar::DrawBlips north/rotating sprite width (radar)
    {0x005886CEu, 0xD8u, 0x0Du},  // CRadar::DrawBlips player centre arrow width
    {0x0058A443u, 0xD8u, 0x0Du},  // CRadar::DrawRadarMap radar disc width
    {0x0058A5DAu, 0xD8u, 0x0Du},  // CRadar::DrawRadarMap altimeter background X
    {0x0058A6E0u, 0xD8u, 0x0Du},  // CRadar::DrawRadarMap altimeter bar X
    {0x0058A793u, 0xD8u, 0x0Du},  // CRadar::DrawRadarMap radar ring quadrant 1 X
    {0x0058A830u, 0xD8u, 0x0Du},  // CRadar::DrawRadarMap radar ring quadrant 2 X
    {0x0058A8E1u, 0xD8u, 0x0Du},  // CRadar::DrawRadarMap radar ring quadrant 3 X
    {0x0058A984u, 0xD8u, 0x0Du},  // CRadar::DrawRadarMap radar ring quadrant 4 X

    // Area name, vehicle name, and subtitle font horizontal scales
    {0x0058AD3Cu, 0xD8u, 0x0Du},  // CHud::DrawAreaName font scale X
    {0x0058AD67u, 0xD8u, 0x0Du},  // CHud::DrawAreaName right-justify wrap margin
    {0x0058AE4Cu, 0xD8u, 0x0Du},  // CHud::DrawAreaName right-aligned X
    {0x0058B0A1u, 0xD8u, 0x0Du},  // CHud::DrawVehicleName font scale X
    {0x0058B141u, 0xD9u, 0x05u},  // CHud::DrawVehicleName right-aligned X (flds)
    {0x0058C397u, 0xD8u, 0x0Du},  // CHud::DrawSubtitles cutscene subtitle font scale X
    {0x0058C41Fu, 0xD8u, 0x0Du},  // CHud::DrawSubtitles gameplay subtitle font scale X

    // Top-right HUD (CHud): right-anchored positions, bars, icons, and font horizontal scale
    {0x00589157u, 0xD8u, 0x0Du},  // CHud::DrawArmourBar width
    {0x0058922Fu, 0xD8u, 0x0Du},  // CHud::DrawBreathBar width
    {0x005892CCu, 0xD8u, 0x0Du},  // CHud::DrawHealthBar width
    {0x00589380u, 0xD8u, 0x0Du},  // CHud::DrawHealthBar right-aligned X offset
    {0x005894C7u, 0xD8u, 0x0Du},  // CHud::DrawWeaponAmmo font scale X
    {0x0058D8C5u, 0xD8u, 0x0Du},  // CHud::DrawWeaponIcon weapon icon width
    {0x0058D92Fu, 0xD8u, 0x0Du},  // CHud::DrawWeaponIcon fist icon width
    {0x0058DCBAu, 0xD8u, 0x0Du},  // CHud::DrawWanted base star font scale X
    {0x0058DD02u, 0xD9u, 0x05u},  // CHud::DrawWanted right-aligned X start (flds)
    {0x0058DD80u, 0xD8u, 0x0Du},  // CHud::DrawWanted active star font scale X
    {0x0058DF73u, 0xD8u, 0x0Du},  // CHud::DrawWanted shadow star font scale X
    {0x0058DFE7u, 0xD8u, 0x0Du},  // CHud::DrawWanted star spacing step
    {0x0058EB41u, 0xD8u, 0x0Du},  // CHud::DrawClock font scale X
    {0x0058EC0Eu, 0xD9u, 0x05u},  // CHud::DrawClock right-aligned X (flds)
    {0x0058EE80u, 0xD8u, 0x0Du},  // CHud::DrawHealth P1 right-aligned X
    {0x0058EEF6u, 0xD8u, 0x0Du},  // CHud::DrawHealth P2 right-aligned X
    {0x0058EF52u, 0xD8u, 0x0Du},  // CHud::DrawArmour P1 right-aligned X
    {0x0058EFC7u, 0xD8u, 0x0Du},  // CHud::DrawArmour P2 right-aligned X
    {0x0058F118u, 0xD8u, 0x0Du},  // CHud::DrawBreath P1 right-aligned X
    {0x0058F196u, 0xD8u, 0x0Du},  // CHud::DrawBreath P2 right-aligned X
    {0x0058F55Eu, 0xD8u, 0x0Du},  // CHud::DrawCash font scale X
    {0x0058F5F6u, 0xD8u, 0x0Du},  // CHud::DrawCash right-aligned X
    {0x0058F91Eu, 0xD9u, 0x05u},  // CHud::DrawWeaponIcon P1 right-aligned X (flds)
    {0x0058F995u, 0xD8u, 0x0Du},  // CHud::DrawWeaponIcon P2 right-aligned X
    {0x0058F9D2u, 0xD8u, 0x0Du},  // CHud::DrawWeaponAmmo P1 right-aligned X
    {0x0058FA5Fu, 0xD8u, 0x0Du},  // CHud::DrawWeaponAmmo P2 right-aligned X
}};

// 59 verified GTA SA 1.0 US paired vertical HUD / Radar / Crosshair sites referencing 0x859524 (1/448).
constexpr std::array<FloatOperandSite, 59> kHudScaleYSites = {{
    // Radio station HUD banner
    {0x004E9F1Cu, 0xD8u, 0x0Du},  // CAERadioTrackManager::DisplayRadioStationName font scale Y
    {0x004E9FCDu, 0xD8u, 0x0Du},  // CAERadioTrackManager::DisplayRadioStationName top Y position

    // Crosshairs (CHud::DrawCrossHairs)
    {0x0058E31Bu, 0xD8u, 0x0Du},  // 3rd-person reticle vertical size
    {0x0058E529u, 0xD8u, 0x0Du},  // 1st-person crosshair vertical size
    {0x0058E775u, 0xD8u, 0x0Du},  // Rocket launcher lock-on reticle vertical size

    // In-game radar (CRadar)
    {0x005834EEu, 0xD9u, 0x05u},  // CRadar::TransformRadarPointToScreenSpace (in-game branch, flds)
    {0x0058412Du, 0xD8u, 0x0Du},  // CRadar::ShowRadarTraceWithHeight square blip outline height
    {0x005841B2u, 0xD8u, 0x0Du},  // CRadar::ShowRadarTraceWithHeight square blip fill height
    {0x00584209u, 0xD8u, 0x0Du},  // CRadar::ShowRadarTraceWithHeight up-triangle outline height
    {0x005842C8u, 0xD8u, 0x0Du},  // CRadar::ShowRadarTraceWithHeight up-triangle fill height
    {0x00584348u, 0xD8u, 0x0Du},  // CRadar::ShowRadarTraceWithHeight down-triangle outline height
    {0x0058440Eu, 0xD8u, 0x0Du},  // CRadar::ShowRadarTraceWithHeight down-triangle fill height
    {0x0058605Au, 0xD8u, 0x0Du},  // CRadar::DrawRadarSprite blip half-height
    {0x005876BEu, 0xD8u, 0x0Du},  // CRadar::DrawBlips centre arrow height (map)
    {0x00587735u, 0xD8u, 0x0Du},  // CRadar::DrawBlips centre arrow height (radar)
    {0x00587918u, 0xD8u, 0x0Du},  // CRadar::DrawBlips airstrip sprite height
    {0x00587A04u, 0xD8u, 0x0Du},  // CRadar::DrawBlips north/rotating sprite height (map)
    {0x00587A94u, 0xD8u, 0x0Du},  // CRadar::DrawBlips north/rotating sprite height (radar)
    {0x0058A475u, 0xD9u, 0x05u},  // CRadar::DrawRadarMap radar disc height (flds)
    {0x0058A602u, 0xD9u, 0x05u},  // CRadar::DrawRadarMap altimeter background Y (flds)
    {0x0058A6A0u, 0xD8u, 0x0Du},  // CRadar::DrawRadarMap altimeter bar height
    {0x0058A706u, 0xD9u, 0x05u},  // CRadar::DrawRadarMap altimeter bar Y (flds)
    {0x0058A7BBu, 0xD9u, 0x05u},  // CRadar::DrawRadarMap radar ring quadrant 1 Y (flds)
    {0x0058A85Cu, 0xD9u, 0x05u},  // CRadar::DrawRadarMap radar ring quadrant 2 Y (flds)
    {0x0058A90Bu, 0xD9u, 0x05u},  // CRadar::DrawRadarMap radar ring quadrant 3 Y (flds)
    {0x0058A9BFu, 0xD9u, 0x05u},  // CRadar::DrawRadarMap radar ring quadrant 4 Y (flds)

    // Area name, vehicle name, and subtitle font vertical scales
    {0x0058AD26u, 0xD8u, 0x0Du},  // CHud::DrawAreaName font scale Y
    {0x0058AE0Fu, 0xD9u, 0x05u},  // CHud::DrawAreaName bottom-aligned Y (flds)
    {0x0058B08Bu, 0xD8u, 0x0Du},  // CHud::DrawVehicleName font scale Y
    {0x0058B12Fu, 0xD8u, 0x0Du},  // CHud::DrawVehicleName bottom-aligned Y
    {0x0058C381u, 0xD8u, 0x0Du},  // CHud::DrawSubtitles cutscene subtitle font scale Y
    {0x0058C409u, 0xD8u, 0x0Du},  // CHud::DrawSubtitles gameplay subtitle font scale Y

    // Top-right HUD (CHud)
    {0x00588B9Eu, 0xD8u, 0x0Du},  // CHud::GetYPosBasedOnHealth vertical shift
    {0x00589140u, 0xD8u, 0x0Du},  // CHud::DrawArmourBar height
    {0x00589218u, 0xD8u, 0x0Du},  // CHud::DrawBreathBar height
    {0x00589348u, 0xD8u, 0x0Du},  // CHud::DrawHealthBar height
    {0x005894B1u, 0xD8u, 0x0Du},  // CHud::DrawWeaponAmmo font scale Y
    {0x0058D884u, 0xD8u, 0x0Du},  // CHud::DrawWeaponIcon weapon icon height
    {0x0058D947u, 0xD8u, 0x0Du},  // CHud::DrawWeaponIcon fist icon height
    {0x0058DCA4u, 0xD8u, 0x0Du},  // CHud::DrawWanted base star font scale Y
    {0x0058DD6Au, 0xD8u, 0x0Du},  // CHud::DrawWanted active star font scale Y
    {0x0058DDF6u, 0xD8u, 0x0Du},  // CHud::DrawWanted active star Y
    {0x0058DEE6u, 0xD8u, 0x0Du},  // CHud::DrawWanted flashing star Y
    {0x0058DF57u, 0xD8u, 0x0Du},  // CHud::DrawWanted shadow star font scale Y
    {0x0058DF9Du, 0xD8u, 0x0Du},  // CHud::DrawWanted shadow star Y
    {0x0058EB2Bu, 0xD8u, 0x0Du},  // CHud::DrawClock font scale Y
    {0x0058EBFBu, 0xD8u, 0x0Du},  // CHud::DrawClock top Y
    {0x0058EE62u, 0xD8u, 0x0Du},  // CHud::DrawHealth P1 top Y
    {0x0058EECAu, 0xD8u, 0x0Du},  // CHud::DrawHealth P2 top Y
    {0x0058EF34u, 0xD8u, 0x0Du},  // CHud::DrawArmour P1 top Y
    {0x0058EF9Bu, 0xD8u, 0x0Du},  // CHud::DrawArmour P2 top Y
    {0x0058F0FAu, 0xD8u, 0x0Du},  // CHud::DrawBreath P1 top Y
    {0x0058F16Au, 0xD8u, 0x0Du},  // CHud::DrawBreath P2 top Y
    {0x0058F548u, 0xD8u, 0x0Du},  // CHud::DrawCash font scale Y
    {0x0058F5D0u, 0xD8u, 0x0Du},  // CHud::DrawCash top Y
    {0x0058F90Du, 0xD8u, 0x0Du},  // CHud::DrawWeaponIcon P1 top Y
    {0x0058F974u, 0xD8u, 0x0Du},  // CHud::DrawWeaponIcon P2 top Y
    {0x0058F9C2u, 0xD8u, 0x0Du},  // CHud::DrawWeaponAmmo P1 top Y
    {0x0058FA4Cu, 0xD8u, 0x0Du},  // CHud::DrawWeaponAmmo P2 top Y
}};

// 3 verified sites where MSVC constant-folded `111.0f / 640.0f` into 0x866C84 (`0.1734305f`).
// Without redirecting these, the weapon icon and ammo text drift far left of the clock/health bar.
constexpr std::array<FloatOperandSite, 3> kWeaponOffsetXSites = {{
    {0x0058F92Fu, 0xD8u, 0x0Du},  // CHud::DrawWeaponIcon P1 X offset from right
    {0x0058F9F7u, 0xD8u, 0x0Du},  // CHud::DrawWeaponAmmo P1 X offset from right
    {0x0058FA90u, 0xD8u, 0x0Du},  // CHud::DrawWeaponAmmo P2 X offset from right
}};

// Math constants.
constexpr float kBaseAspect43 = 4.0f / 3.0f;
constexpr float kBaseHudScaleX = 1.0f / 640.0f;
constexpr float kBaseHudScaleY = 1.0f / 448.0f;
constexpr float kWeaponOffsetUnits = 111.0f;
constexpr float kDefaultHudScale = 0.80f;
constexpr float kMinAspectRatio = 0.5f;
constexpr float kMaxAspectRatio = 6.0f;
constexpr float kMinFovDeg = 5.0f;
constexpr float kMaxFovDeg = 150.0f;
constexpr float kMinScaleMult = 0.5f;
constexpr float kMaxScaleMult = 2.0f;
constexpr double kDegToRad = 3.14159265358979323846 / 180.0;

struct Config {
    float forcedAspectRatio = 0.0f;  // 0.0f = auto (width / height)
    bool horPlusFov = true;
    bool restoreCutsceneFov = true;
    float fovMultiplier = 1.0f;
    bool fixHudAspect = true;
    float hudScale = kDefaultHudScale;
    float hudWidthScale = 1.0f;
    float hudHeightScale = 1.0f;
    bool unlockResolutions = true;
};

enum class PatchStatus {
    Applied,
    AlreadyApplied,
    SkippedDisabled,
    UnexpectedBytes,
    WriteFailed,
};

inline const char* StatusName(PatchStatus status) {
    switch (status) {
        case PatchStatus::Applied: return "APPLIED";
        case PatchStatus::AlreadyApplied: return "OK (already applied)";
        case PatchStatus::SkippedDisabled: return "SKIPPED (disabled in INI)";
        case PatchStatus::UnexpectedBytes: return "SKIPPED (unexpected bytes; another mod or unsupported build)";
        case PatchStatus::WriteFailed: return "FAILED (memory write failed)";
    }
    return "UNKNOWN";
}

struct MemoryOps {
    virtual ~MemoryOps() = default;
    virtual bool ReadBytes(uint32_t addr, uint8_t* out, size_t len) const = 0;
    virtual bool WriteBytes(uint32_t addr, const uint8_t* data, size_t len) = 0;
};

// ---------------------------------------------------------------- pure math

inline float ComputeAspectRatio(int width, int height, float forcedAspect = 0.0f) {
    if (forcedAspect >= kMinAspectRatio && forcedAspect <= kMaxAspectRatio) {
        return forcedAspect;
    }
    if (width <= 0 || height <= 0) {
        return kBaseAspect43;
    }
    const float raw = static_cast<float>(width) / static_cast<float>(height);
    return std::clamp(raw, kMinAspectRatio, kMaxAspectRatio);
}

// Exact Hor+ horizontal FOV preserving the original 4:3 vertical FOV:
//   tan(fov_hor+ / 2) = tan(fov_43 / 2) * (aspect / (4/3))
inline float ComputeHorPlusFov(float baseFovDeg, float aspect, bool horPlusEnabled,
                               bool inCutscene, bool restoreCutsceneFov, float fovMultiplier) {
    const float clampedBase = std::clamp(baseFovDeg, kMinFovDeg, kMaxFovDeg);
    const float clampedMult = std::clamp(fovMultiplier, kMinScaleMult, kMaxScaleMult);
    const float clampedAspect = std::clamp(aspect, kMinAspectRatio, kMaxAspectRatio);

    if (!horPlusEnabled || (inCutscene && restoreCutsceneFov)) {
        return std::clamp(clampedBase * clampedMult, kMinFovDeg, kMaxFovDeg);
    }

    const double halfRad = static_cast<double>(clampedBase) * 0.5 * kDegToRad;
    const double scale = (static_cast<double>(clampedAspect) / (4.0 / 3.0)) * static_cast<double>(clampedMult);
    const double scaledTan = std::tan(halfRad) * scale;
    const double horPlusDeg = (2.0 * std::atan(scaledTan)) / kDegToRad;
    return std::clamp(static_cast<float>(horPlusDeg), kMinFovDeg, kMaxFovDeg);
}

// Horizontal HUD scale replacing 1/640 so widths stay unstretched relative to height.
inline float ComputeHudScaleX(float aspect, float hudScale, float hudWidthScale = 1.0f) {
    const float clampedAspect = std::clamp(aspect, kMinAspectRatio, kMaxAspectRatio);
    const float clampedScale = std::clamp(hudScale, kMinScaleMult, kMaxScaleMult);
    const float clampedMult = std::clamp(hudWidthScale, kMinScaleMult, kMaxScaleMult);
    return kBaseHudScaleX * (kBaseAspect43 / clampedAspect) * clampedScale * clampedMult;
}

// Vertical HUD scale replacing 1/448 so HUD scales cleanly on large high-res displays.
inline float ComputeHudScaleY(float hudScale, float hudHeightScale = 1.0f) {
    const float clampedScale = std::clamp(hudScale, kMinScaleMult, kMaxScaleMult);
    const float clampedMult = std::clamp(hudHeightScale, kMinScaleMult, kMaxScaleMult);
    return kBaseHudScaleY * clampedScale * clampedMult;
}

// Weapon icon / ammo horizontal offset replacing constant-folded 111/640 at 0x866C84.
inline float ComputeWeaponOffsetX(float hudScaleX) {
    return kWeaponOffsetUnits * hudScaleX;
}

// ---------------------------------------------------------------- INI parsing

inline std::string Trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

inline std::string ToLower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

inline bool ParseBool(const std::string& raw, bool& out) {
    const std::string s = ToLower(Trim(raw));
    if (s == "1" || s == "true" || s == "yes" || s == "on") {
        out = true;
        return true;
    }
    if (s == "0" || s == "false" || s == "no" || s == "off") {
        out = false;
        return true;
    }
    return false;
}

inline bool ParseFloat(const std::string& raw, float& out) {
    const std::string s = Trim(raw);
    if (s.empty()) return false;
    char* end = nullptr;
    const float val = std::strtof(s.c_str(), &end);
    if (end == s.c_str() || *end != '\0' || !std::isfinite(val)) return false;
    out = val;
    return true;
}

inline bool ParseAspectRatioOption(const std::string& raw, float& out) {
    const std::string s = ToLower(Trim(raw));
    if (s.empty() || s == "auto" || s == "0") {
        out = 0.0f;
        return true;
    }
    const size_t sep = s.find_first_of(":/x");
    if (sep != std::string::npos) {
        float w = 0.0f;
        float h = 0.0f;
        if (!ParseFloat(s.substr(0, sep), w) || !ParseFloat(s.substr(sep + 1), h) || w <= 0.0f || h <= 0.0f) {
            return false;
        }
        const float ratio = w / h;
        if (ratio < kMinAspectRatio || ratio > kMaxAspectRatio) return false;
        out = ratio;
        return true;
    }
    float ratio = 0.0f;
    if (!ParseFloat(s, ratio) || ratio < kMinAspectRatio || ratio > kMaxAspectRatio) {
        return false;
    }
    out = ratio;
    return true;
}

inline Config ParseConfigText(const std::string& text) {
    Config cfg;
    std::string section;
    size_t pos = 0;
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        pos = 3;
    }

    while (pos < text.size()) {
        const size_t nl = text.find('\n', pos);
        std::string line = (nl == std::string::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = (nl == std::string::npos) ? text.size() : nl + 1;

        const size_t comment = line.find_first_of(";#");
        if (comment != std::string::npos) line.resize(comment);
        line = Trim(line);
        if (line.empty()) continue;

        if (line.front() == '[' && line.back() == ']') {
            section = ToLower(Trim(line.substr(1, line.size() - 2)));
            continue;
        }
        if (!section.empty() && section != "widescreenfix" && section != "main") {
            continue;
        }

        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = ToLower(Trim(line.substr(0, eq)));
        const std::string valStr = Trim(line.substr(eq + 1));

        if (key == "forceaspectratio") {
            float parsed = 0.0f;
            if (ParseAspectRatioOption(valStr, parsed)) cfg.forcedAspectRatio = parsed;
        } else if (key == "horplusfov") {
            bool b = false;
            if (ParseBool(valStr, b)) cfg.horPlusFov = b;
        } else if (key == "restorecutscenefov") {
            bool b = false;
            if (ParseBool(valStr, b)) cfg.restoreCutsceneFov = b;
        } else if (key == "fovmultiplier") {
            float f = 1.0f;
            if (ParseFloat(valStr, f)) cfg.fovMultiplier = std::clamp(f, kMinScaleMult, kMaxScaleMult);
        } else if (key == "fixhudaspect") {
            bool b = false;
            if (ParseBool(valStr, b)) cfg.fixHudAspect = b;
        } else if (key == "hudscale") {
            float f = kDefaultHudScale;
            if (ParseFloat(valStr, f)) cfg.hudScale = std::clamp(f, kMinScaleMult, kMaxScaleMult);
        } else if (key == "hudwidthscale") {
            float f = 1.0f;
            if (ParseFloat(valStr, f)) cfg.hudWidthScale = std::clamp(f, kMinScaleMult, kMaxScaleMult);
        } else if (key == "hudheightscale") {
            float f = 1.0f;
            if (ParseFloat(valStr, f)) cfg.hudHeightScale = std::clamp(f, kMinScaleMult, kMaxScaleMult);
        } else if (key == "unlockresolutions") {
            bool b = false;
            if (ParseBool(valStr, b)) cfg.unlockResolutions = b;
        }
    }
    return cfg;
}

// ---------------------------------------------------------------- memory patch helpers

inline bool CheckBytes(const MemoryOps& mem, uint32_t addr, const uint8_t* expected, size_t len) {
    std::vector<uint8_t> actual(len);
    return mem.ReadBytes(addr, actual.data(), len) && std::memcmp(actual.data(), expected, len) == 0;
}

inline bool ReadU32(const MemoryOps& mem, uint32_t addr, uint32_t& out) {
    uint8_t buf[4] = {};
    if (!mem.ReadBytes(addr, buf, 4)) return false;
    std::memcpy(&out, buf, 4);
    return true;
}

inline bool WriteU32(MemoryOps& mem, uint32_t addr, uint32_t val) {
    uint8_t buf[4] = {};
    std::memcpy(buf, &val, 4);
    return mem.WriteBytes(addr, buf, 4);
}

inline bool VerifyRelCall(const MemoryOps& mem, uint32_t callSite, uint32_t expectedTarget) {
    uint8_t buf[5] = {};
    if (!mem.ReadBytes(callSite, buf, 5) || buf[0] != 0xE8u) return false;
    int32_t rel = 0;
    std::memcpy(&rel, buf + 1, 4);
    const uint32_t target = static_cast<uint32_t>(static_cast<int64_t>(callSite) + 5 + rel);
    return target == expectedTarget;
}

inline bool PatchRelCall(MemoryOps& mem, uint32_t callSite, uint32_t newTarget) {
    const int32_t rel = static_cast<int32_t>(static_cast<int64_t>(newTarget) - (static_cast<int64_t>(callSite) + 5));
    uint8_t buf[5] = {0xE8u, 0, 0, 0, 0};
    std::memcpy(buf + 1, &rel, 4);
    return mem.WriteBytes(callSite, buf, 5);
}

// 1. Third-person aim FOV alignment (idempotent with coop.asi).
inline PatchStatus ApplyAimFovAlignment(MemoryOps& mem) {
    const bool tOrig = CheckBytes(mem, kAimTargetFovSite, kAimCamFov7.data(), kAimCamFov7.size());
    const bool tDone = CheckBytes(mem, kAimTargetFovSite, kAimDrawFov7.data(), kAimDrawFov7.size());
    const bool pOrig = CheckBytes(mem, kAimPitchFovSite, kAimCamFov7.data(), kAimCamFov7.size());
    const bool pDone = CheckBytes(mem, kAimPitchFovSite, kAimDrawFov7.data(), kAimDrawFov7.size());
    const bool aOrig = CheckBytes(mem, kAimWeaponFovSite, kAimCamFov6.data(), kAimCamFov6.size());
    const bool aDone = CheckBytes(mem, kAimWeaponFovSite, kAimDrawFov6.data(), kAimDrawFov6.size());

    if (!(tOrig || tDone) || !(pOrig || pDone) || !(aOrig || aDone)) {
        return PatchStatus::UnexpectedBytes;
    }
    if (tDone && pDone && aDone) {
        return PatchStatus::AlreadyApplied;
    }

    if (!mem.WriteBytes(kAimTargetFovSite, kAimDrawFov7.data(), kAimDrawFov7.size())) {
        return PatchStatus::WriteFailed;
    }
    if (!mem.WriteBytes(kAimPitchFovSite, kAimDrawFov7.data(), kAimDrawFov7.size())) {
        if (tOrig) mem.WriteBytes(kAimTargetFovSite, kAimCamFov7.data(), kAimCamFov7.size());
        return PatchStatus::WriteFailed;
    }
    if (!mem.WriteBytes(kAimWeaponFovSite, kAimDrawFov6.data(), kAimDrawFov6.size())) {
        if (tOrig) mem.WriteBytes(kAimTargetFovSite, kAimCamFov7.data(), kAimCamFov7.size());
        if (pOrig) mem.WriteBytes(kAimPitchFovSite, kAimCamFov7.data(), kAimCamFov7.size());
        return PatchStatus::WriteFailed;
    }
    return PatchStatus::Applied;
}

// 2. Redirect all 5 CDraw::CalculateAspectRatio call sites (and optional CameraSize windowed branch).
inline PatchStatus ApplyAspectRatioCalls(MemoryOps& mem, uint32_t hookFnAddr, bool forceWindowedAspect) {
    for (uint32_t site : kCalcAspectCallSites) {
        if (!VerifyRelCall(mem, site, kCalcAspectFnAddr)) {
            return PatchStatus::UnexpectedBytes;
        }
    }
    if (forceWindowedAspect &&
        !CheckBytes(mem, kCameraSizeWindowedBranchAddr, kCameraSizeWindowedOrig.data(), kCameraSizeWindowedOrig.size())) {
        return PatchStatus::UnexpectedBytes;
    }

    for (size_t i = 0; i < kCalcAspectCallSites.size(); ++i) {
        if (!PatchRelCall(mem, kCalcAspectCallSites[i], hookFnAddr)) {
            for (size_t j = i; j > 0; --j) {
                PatchRelCall(mem, kCalcAspectCallSites[j - 1], kCalcAspectFnAddr);
            }
            return PatchStatus::WriteFailed;
        }
    }

    if (forceWindowedAspect) {
        static constexpr uint8_t kNop2[2] = {0x90u, 0x90u};
        if (!mem.WriteBytes(kCameraSizeWindowedBranchAddr, kNop2, 2)) {
            for (uint32_t site : kCalcAspectCallSites) {
                PatchRelCall(mem, site, kCalcAspectFnAddr);
            }
            return PatchStatus::WriteFailed;
        }
    }
    return PatchStatus::Applied;
}

// 3. Redirect CCamera::Process -> CDraw::SetFOV call site for Hor+ FOV scaling.
inline PatchStatus ApplySetFovCall(MemoryOps& mem, uint32_t hookFnAddr, const Config& cfg) {
    if (!cfg.horPlusFov && std::fabs(cfg.fovMultiplier - 1.0f) < 1e-4f) {
        return PatchStatus::SkippedDisabled;
    }
    if (!VerifyRelCall(mem, kSetFovCallSite, kSetFovFnAddr)) {
        return PatchStatus::UnexpectedBytes;
    }
    if (!PatchRelCall(mem, kSetFovCallSite, hookFnAddr)) {
        return PatchStatus::WriteFailed;
    }
    return PatchStatus::Applied;
}

// 4. Redirect verified HUD / radar / crosshair X, Y, and weapon-offset operand sites atomically.
inline PatchStatus ApplyHudAspectSites(MemoryOps& mem, uint32_t hudScaleXAddr, uint32_t hudScaleYAddr,
                                       uint32_t weaponOffsetXAddr, bool enabled) {
    if (!enabled) return PatchStatus::SkippedDisabled;

    struct PatchEntry {
        FloatOperandSite site;
        uint32_t expectedConstAddr;
        uint32_t replacementAddr;
    };

    std::vector<PatchEntry> entries;
    entries.reserve(kHudScaleXSites.size() + kHudScaleYSites.size() + kWeaponOffsetXSites.size());
    for (const auto& s : kHudScaleXSites) entries.push_back({s, kHudScaleXConstAddr, hudScaleXAddr});
    for (const auto& s : kHudScaleYSites) entries.push_back({s, kHudScaleYConstAddr, hudScaleYAddr});
    for (const auto& s : kWeaponOffsetXSites) entries.push_back({s, kWeaponOffsetConstAddr, weaponOffsetXAddr});

    // Atomic pre-check of every instruction before writing any.
    for (const auto& e : entries) {
        uint8_t inst[6] = {};
        if (!mem.ReadBytes(e.site.operandAddr - 2u, inst, 6)) {
            return PatchStatus::UnexpectedBytes;
        }
        uint32_t addrImm = 0;
        std::memcpy(&addrImm, inst + 2, 4);
        if (inst[0] != e.site.opcode0 || inst[1] != e.site.opcode1 || addrImm != e.expectedConstAddr) {
            return PatchStatus::UnexpectedBytes;
        }
    }

    for (size_t i = 0; i < entries.size(); ++i) {
        if (!WriteU32(mem, entries[i].site.operandAddr, entries[i].replacementAddr)) {
            for (size_t j = i; j > 0; --j) {
                WriteU32(mem, entries[j - 1].site.operandAddr, entries[j - 1].expectedConstAddr);
            }
            return PatchStatus::WriteFailed;
        }
    }
    return PatchStatus::Applied;
}

// 5. Unlock widescreen and ultrawide resolutions in GTA SA's Display Setup video mode filter.
inline PatchStatus ApplyResolutionUnlock(MemoryOps& mem, bool enabled) {
    if (!enabled) return PatchStatus::SkippedDisabled;

    static constexpr uint8_t kNop2[2] = {0x90u, 0x90u};
    const bool r1Orig = CheckBytes(mem, kResFilter1Addr, kResFilter1Orig.data(), 2);
    const bool r1Done = CheckBytes(mem, kResFilter1Addr, kNop2, 2);
    const bool r2Orig = CheckBytes(mem, kResFilter2Addr, kResFilter2Orig.data(), 2);
    const bool r2Done = CheckBytes(mem, kResFilter2Addr, kNop2, 2);

    if (!(r1Orig || r1Done) || !(r2Orig || r2Done)) {
        return PatchStatus::UnexpectedBytes;
    }
    if (r1Done && r2Done) {
        return PatchStatus::AlreadyApplied;
    }
    if (!mem.WriteBytes(kResFilter1Addr, kNop2, 2)) {
        return PatchStatus::WriteFailed;
    }
    if (!mem.WriteBytes(kResFilter2Addr, kNop2, 2)) {
        if (r1Orig) mem.WriteBytes(kResFilter1Addr, kResFilter1Orig.data(), 2);
        return PatchStatus::WriteFailed;
    }
    return PatchStatus::Applied;
}

}  // namespace wsfix
