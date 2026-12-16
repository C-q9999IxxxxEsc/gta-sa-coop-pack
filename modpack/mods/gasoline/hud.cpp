#include "hud.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace gasoline {

ColorRGBA ComputeFuelBarColor(const Config& cfg, int32_t fuelVal) {
    uint8_t alpha = static_cast<uint8_t>(std::clamp(cfg.lineAlpha, 0, 255));
    if (cfg.lineStaticColor) {
        switch (cfg.lineColor) {
            case 1: return {220, 50, 40, alpha};
            case 2: return {0, 255, 0, alpha};
            case 3: return {55, 135, 235, alpha};
            case 4: return {240, 200, 45, alpha};
            case 5: return {240, 240, 240, alpha};
            case 6: return {25, 25, 28, alpha};
            default: return {240, 240, 240, alpha};
        }
    }
    // Tasteful GTA SA dashboard gradient: crimson reserve (<25%) -> amber (50%) -> sleek emerald (100%).
    float t = std::clamp(static_cast<float>(fuelVal) / 1000.0f, 0.0f, 1.0f);
    float r = 0.0f, g = 0.0f, b = 0.0f;
    if (t < 0.25f) {
        float u = t / 0.25f;
        r = 215.0f + 15.0f * u;
        g = 42.0f + 58.0f * u;
        b = 34.0f + 6.0f * u;
    } else if (t < 0.55f) {
        float u = (t - 0.25f) / 0.30f;
        r = 230.0f - 8.0f * u;
        g = 100.0f + 95.0f * u;
        b = 40.0f + 12.0f * u;
    } else {
        float u = (t - 0.55f) / 0.45f;
        r = 222.0f - 152.0f * u;
        g = 195.0f + 10.0f * u;
        b = 52.0f + 36.0f * u;
    }
    return {
        static_cast<uint8_t>(std::clamp(std::lround(r), 0L, 255L)),
        static_cast<uint8_t>(std::clamp(std::lround(g), 0L, 255L)),
        static_cast<uint8_t>(std::clamp(std::lround(b), 0L, 255L)),
        alpha,
    };
}

#ifndef GASOLINE_UNIT_TEST

namespace {

struct CRect {
    float left, bottom, right, top;
};

struct CRGBA {
    uint8_t r, g, b, a;
};

struct CSprite2d {
    void* texture = nullptr;
};

template <typename T>
inline T& Ref(uintptr_t addr) {
    return *reinterpret_cast<T*>(addr);
}

template <uintptr_t A, typename R = void, typename... Args>
inline R Call(Args... args) {
    return reinterpret_cast<R(__cdecl*)(Args...)>(A)(args...);
}

template <uintptr_t A, typename R = void, typename C, typename... Args>
inline R CallMethod(C* self, Args... args) {
    return reinterpret_cast<R(__thiscall*)(C*, Args...)>(A)(self, args...);
}

constexpr uintptr_t kFontStatics = 0xC71A60;
constexpr size_t kFontStaticsSize = 0x70;
constexpr float kCellAspect = 0.54f;

// 16x16 white-with-black-outline pixel templates upscaled to 32x32 RwTexture* (tinted via CRGBA).
// '.' transparent, 'K' black outline, 'W' bright tintable white, 'S' soft gray shading.
static constexpr const char* kPumpArt[16] = {
    "................",
    "..KKKKKKKKKK....",
    ".KWWWWWWWWWWK...",
    ".KWKKKKKKKKWK...",
    ".KWKSSSSSSKWK...",
    ".KWKSSSSSSKWKK..",
    ".KWKKKKKKKKWK.K.",
    ".KWWWWWWWWWWK.WK",
    ".KWWWWWWWWWWK.WK",
    ".KWWWWWWWWWWK.WK",
    ".KWWWWWWWWWWK.WK",
    ".KWWWWWWWWWWKKW.",
    ".KWWWWWWWWWWKK..",
    "KWWWWWWWWWWWWK..",
    "KKKKKKKKKKKKKK..",
    "................",
};

static constexpr const char* kBatteryArt[16] = {
    "................",
    "................",
    "...KKK....KKK...",
    "..KWWWK..KWWWK..",
    ".KKKKKKKKKKKKKK.",
    ".KWWWWWWWWWWWWK.",
    ".KWSSSSSSSSSSWK.",
    ".KWSKKKSSSKKKWK.",
    ".KWSSKSSSSSKKWK.",
    ".KWSKKKSSSKKKWK.",
    ".KWSSSSSSSSSSWK.",
    ".KWWWWWWWWWWWWK.",
    ".KKKKKKKKKKKKKK.",
    "................",
    "................",
    "................",
};

static constexpr const char* kArrowUpArt[16] = {
    "................",
    ".......KK.......",
    "......KWWK......",
    ".....KWWWWK.....",
    "....KWWWWWWK....",
    "...KWWWWWWWWK...",
    "..KWWWWWWWWWWK..",
    "..KKKKWWWWKKKK..",
    ".....KWWWWK.....",
    ".....KWWWWK.....",
    ".....KWWWWK.....",
    ".....KWWWWK.....",
    ".....KWWWWK.....",
    ".....KKKKKK.....",
    "................",
    "................",
};

static constexpr const char* kCanisterArt[16] = {
    "................",
    "........KKKKK...",
    "....KKKKWKKKWK..",
    "...KWWWWWKKKWK..",
    "..KWWWWWWWWWWK..",
    "..KWWWWWWWWWWK..",
    "..KWWKWWWWKWWK..",
    "..KWWWKWWKWWWK..",
    "..KWWWWKKWWWWK..",
    "..KWWWKWWKWWWK..",
    "..KWWKWWWWKWWK..",
    "..KWWWWWWWWWWK..",
    "..KWWWWWWWWWWK..",
    "..KKKKKKKKKKKK..",
    "................",
    "................",
};

struct HudIcons {
    void* pump = nullptr;
    void* battery = nullptr;
    void* arrowUp = nullptr;
    void* canister = nullptr;
    bool attempted = false;
} g_icons;

void* BuildIconTexture(const char* const art[16]) {
    constexpr int W = 32, H = 32;
    void* raster = Call<0x7FB230, void*>(W, H, 32, 0x0504);  // RwRasterCreate (TEXTURE | FORMAT8888)
    if (!raster) return nullptr;
    auto* pixels = Call<0x7FB2D0, uint8_t*>(raster, static_cast<uint8_t>(0), 1);  // RwRasterLock(WRITE)
    if (!pixels) {
        Call<0x7FB020>(raster);
        return nullptr;
    }
    int stride = *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(raster) + 0x18);
    for (int y = 0; y < H; ++y) {
        const char* row = art[y / 2];
        for (int x = 0; x < W; ++x) {
            char ch = row[x / 2];
            uint8_t* px = pixels + y * stride + x * 4;  // BGRA
            if (ch == 'K') {
                px[0] = 10; px[1] = 10; px[2] = 12; px[3] = 240;
            } else if (ch == 'W') {
                px[0] = 255; px[1] = 255; px[2] = 255; px[3] = 255;
            } else if (ch == 'S') {
                px[0] = 55; px[1] = 58; px[2] = 62; px[3] = 220;
            } else {
                px[0] = 0; px[1] = 0; px[2] = 0; px[3] = 0;
            }
        }
    }
    Call<0x7FAEC0>(raster);  // RwRasterUnlock
    void* tex = Call<0x7F37C0, void*>(raster);  // RwTextureCreate
    if (!tex) {
        Call<0x7FB020>(raster);
        return nullptr;
    }
    *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(tex) + 0x50) = 0x00001102u;  // linear, clamp
    return tex;
}

void EnsureIcons() {
    if (g_icons.attempted) return;
    g_icons.attempted = true;
    g_icons.pump = BuildIconTexture(kPumpArt);
    g_icons.battery = BuildIconTexture(kBatteryArt);
    g_icons.arrowUp = BuildIconTexture(kArrowUpArt);
    g_icons.canister = BuildIconTexture(kCanisterArt);
}

void DrawBox(float x, float y, float w, float h, CRGBA col) {
    if (col.a == 0 || w <= 0.0f || h <= 0.0f) return;
    CRect rect{x, y + h, x + w, y};
    Call<0x727B60>(&rect, &col);  // CSprite2d::DrawRect
}

void DrawIcon(void* tex, float x, float y, float w, float h, CRGBA col) {
    if (!tex || col.a == 0 || w <= 0.0f || h <= 0.0f) return;
    CSprite2d sprite{tex};
    CRect rect{x, y + h, x + w, y};
    CallMethod<0x728350>(&sprite, &rect, &col);  // CSprite2d::Draw(const CRect&, const CRGBA&)
}

void SetupFont(short style, float pixelHeight, CRGBA color, short outline, uint8_t dropAlpha) {
    float sy = pixelHeight / 16.0f;
    Call<0x719490>(style);                              // CFont::SetFontStyle
    Call<0x719380>(sy * kCellAspect, sy);               // CFont::SetScale
    Call<0x719430>(color);                              // CFont::SetColor
    Call<0x719510>(CRGBA{0, 0, 0, dropAlpha});          // CFont::SetDropColor
    Call<0x719570>(static_cast<short>(0));              // CFont::SetDropShadowPosition
    Call<0x719590>(outline);                            // CFont::SetOutlinePosition
    Call<0x7195B0>(true);                               // CFont::SetProportional
    Call<0x7195C0>(false, false);                       // CFont::SetBackground
    Call<0x719610>(static_cast<uint8_t>(1));            // CFont::SetAlignment(ALIGN_LEFT)
    Call<0x7194D0>(100000.0f);                          // CFont::SetWrapx
    Call<0x719420>(0.0f);                               // CFont::SetSlant
    Call<0x719500>(255.0f);                             // CFont::SetAlphaFade
}

float MeasureText(short style, float pixelHeight, const std::string& text) {
    if (text.empty()) return 0.0f;
    std::string buf = text;
    SetupFont(style, pixelHeight, CRGBA{255, 255, 255, 255}, 0, 0);
    return Call<0x71A0E0, float>(buf.data(), true, false);  // CFont::GetStringWidth
}

void PrintText(float x, float y, short style, float pixelHeight, const std::string& text,
               CRGBA color, short outline = 1) {
    if (text.empty() || color.a == 0) return;
    std::string buf = text;
    uint8_t dropA = outline > 0 ? static_cast<uint8_t>((static_cast<int>(color.a) * 210) / 255) : 0;
    SetupFont(style, pixelHeight, color, outline, dropA);
    Call<0x71A700>(x, y, buf.data());  // CFont::PrintString
    Call<0x71A210>();                  // CFont::DrawFonts
}

CRGBA RgbToRgba(uint32_t rgb, uint8_t a) {
    return {
        static_cast<uint8_t>((rgb >> 16) & 0xFF),
        static_cast<uint8_t>((rgb >> 8) & 0xFF),
        static_cast<uint8_t>(rgb & 0xFF),
        a,
    };
}

}  // namespace

void ShutdownHud() {
    auto destroy = [](void*& tex) {
        if (tex) {
            Call<0x7F3820>(tex);  // RwTextureDestroy
            tex = nullptr;
        }
    };
    destroy(g_icons.pump);
    destroy(g_icons.battery);
    destroy(g_icons.arrowUp);
    destroy(g_icons.canister);
    g_icons.attempted = false;
}

void RenderHud(const Config& cfg, const HudState& hud, const fuel::Api* api) {
    if (!cfg.enabled) return;
    if (Ref<int32_t>(0xC8D4C0) != 9 || Ref<uint8_t>(0xBA6748 + 0x5C) != 0 ||
        Ref<uint8_t>(0xB7CB49) != 0 || Ref<uint8_t>(0xB7CB48) != 0 ||
        Ref<uint8_t>(0xB6F028 + 0x3D) != 0 || Ref<uint8_t>(0xBA6769) == 0) {
        return;
    }

    const float sw = static_cast<float>(Ref<int32_t>(0xC17044));
    const float sh = static_cast<float>(Ref<int32_t>(0xC17048));
    if (sw < 320.0f || sh < 240.0f) return;

    const bool drawGauge = hud.showGauge;
    const bool drawPrompt = !hud.promptText.empty();
    const bool drawToast = hud.toastAlpha > 0.01f && !hud.toastText.empty();
    const bool drawMarkers = !hud.markers3D.empty() && api && api->worldToScreen;
    if (!drawGauge && !drawPrompt && !drawToast && !drawMarkers) return;

    EnsureIcons();

    uint8_t savedFont[kFontStaticsSize];
    std::memcpy(savedFont, reinterpret_cast<void*>(kFontStatics), sizeof(savedFont));

    // Match live radar HUD scales (WidescreenFix redirects 0x5834BC / 0x5834EE to its live scale floats).
    const float* radarScaleXPtr = Ref<const float*>(0x5834BC);
    const float* radarScaleYPtr = Ref<const float*>(0x5834EE);
    const float hudScaleX = (radarScaleXPtr && *radarScaleXPtr > 0.0001f && *radarScaleXPtr < 0.01f)
                                ? *radarScaleXPtr
                                : (1.0f / 640.0f);
    const float hudScaleY = (radarScaleYPtr && *radarScaleYPtr > 0.0001f && *radarScaleYPtr < 0.01f)
                                ? *radarScaleYPtr
                                : (1.0f / 448.0f);
    const float sxScale = sw * hudScaleX;
    const float syScale = sh * hudScaleY;
    const float uiScale = std::clamp((syScale * 448.0f) / 1080.0f, 0.50f, 2.2f);

    // 1. 3D floating markers for marine / airport refueling zones.
    if (drawMarkers) {
        for (const auto& m : hud.markers3D) {
            float sx = 0.0f, sy = 0.0f, depth = 0.0f;
            if (!api->worldToScreen(m.pos, &sx, &sy, &depth) || depth <= 0.5f) continue;
            float maxDist = (m.kind == fuel::BLIP_AIR) ? 200.0f : 100.0f;
            float t = std::clamp(1.0f - (m.distance / maxDist), 0.0f, 1.0f);
            uint8_t alpha = static_cast<uint8_t>(std::clamp(static_cast<int>(t * 215.0f), 35, 215));
            float iconSz = 24.0f * uiScale;
            CRGBA accent = (m.kind == fuel::BLIP_AIR) ? CRGBA{255, 210, 60, alpha} : CRGBA{75, 195, 255, alpha};
            DrawIcon(g_icons.pump, sx - iconSz * 0.5f, sy - iconSz * 0.5f, iconSz, iconSz, accent);
        }
    }

    // 2. Main fuel gauge — sleek GTA SA dashboard bar with real gas-pump icon and E / | | | / F markings.
    if (drawGauge) {
        ColorRGBA bar = ComputeFuelBarColor(cfg, hud.fuel);
        uint8_t frameA = static_cast<uint8_t>(std::clamp(cfg.lineFrameAlpha, 0, 255));
        const bool vertical = (cfg.mode == 2);

        // Original GSMOD 'line' texture has ~42% opaque bar thickness inside lineSizeY; match GTA SA health bar height.
        float longPx = cfg.lineSizeX * syScale * 0.98f;
        float thickPx = std::clamp(cfg.lineSizeY * syScale * 0.34f, 6.0f * uiScale, 18.0f * uiScale);
        float bw = vertical ? thickPx : longPx;
        float bh = vertical ? longPx : thickPx;
        // Anchor near the bottom-left radar using live HUD scales so widescreen/ultrawide never leaves a wide gap.
        const float radarRight = (40.0f + 94.0f) * sxScale;
        const bool radarAdjacent = (cfg.linePosX >= 134.0f && cfg.linePosX <= 200.0f && cfg.linePosY >= 350.0f);
        float bx = radarAdjacent ? (radarRight + (cfg.linePosX - 134.0f) * sxScale)
                                 : (cfg.linePosX * (sw / 640.0f) - bw * 0.5f);
        float cx = bx + bw * 0.5f;
        float cy = (cfg.linePosY >= 350.0f) ? (sh - (448.0f - cfg.linePosY) * syScale) : (cfg.linePosY * syScale);
        float by = cy - bh * 0.5f;
        float border = std::max(2.0f, 2.5f * uiScale);

        // Outer crisp GTA black border + dark dashboard trough.
        DrawBox(bx - border, by - border, bw + border * 2.0f, bh + border * 2.0f, CRGBA{0, 0, 0, frameA});
        DrawBox(bx, by, bw, bh, CRGBA{22, 24, 28, static_cast<uint8_t>(std::min<int>(220, frameA))});

        // Subtle red reserve zone (bottom 25%) visible inside the empty trough.
        if (vertical) {
            float resH = bh * 0.25f;
            DrawBox(bx, by + bh - resH, bw, resH, CRGBA{110, 24, 20, 115});
        } else {
            float resW = bw * 0.25f;
            DrawBox(bx, by, resW, bh, CRGBA{110, 24, 20, 115});
        }

        if (cfg.classicStyle) {
            if (vertical) {
                float fillH = bh * hud.fraction;
                float fy = by + (bh - fillH);
                DrawBox(bx, fy, bw, fillH, CRGBA{bar.r, bar.g, bar.b, bar.a});
                // Subtle left sheen strip.
                DrawBox(bx, fy, std::max(1.5f, bw * 0.22f), fillH,
                        CRGBA{255, 255, 255, static_cast<uint8_t>(bar.a / 5)});
            } else {
                float fillW = bw * hud.fraction;
                DrawBox(bx, by, fillW, bh, CRGBA{bar.r, bar.g, bar.b, bar.a});
                // Subtle top sheen + bottom shade (gives a crisp metallic GTA HUD bar look).
                DrawBox(bx, by, fillW, std::max(1.5f, bh * 0.28f),
                        CRGBA{255, 255, 255, static_cast<uint8_t>(bar.a / 5)});
                DrawBox(bx, by + bh - std::max(1.5f, bh * 0.24f), fillW, std::max(1.5f, bh * 0.24f),
                        CRGBA{0, 0, 0, static_cast<uint8_t>(bar.a / 4)});
            }
        } else {
            // Pointer / needle gauge style.
            DrawBox(bx, by, bw, bh, CRGBA{bar.r, bar.g, bar.b, static_cast<uint8_t>(bar.a * 3 / 5)});
            uint8_t arrA = static_cast<uint8_t>(std::clamp(cfg.arrowAlpha, 0, 255));
            float needle = std::max(2.5f, 3.0f * uiScale);
            if (vertical) {
                float py = by + bh * (1.0f - hud.fraction);
                DrawBox(bx - 2.5f, py - needle * 0.5f, bw + 5.0f, needle, CRGBA{245, 245, 245, arrA});
            } else {
                float px = bx + bw * hud.fraction;
                DrawBox(px - needle * 0.5f, by - 2.5f, needle, bh + 5.0f, CRGBA{245, 245, 245, arrA});
            }
        }

        // Clean dashboard quarter-tank notch ticks (25%, 50%, 75%).
        float tickThick = std::max(1.0f, 1.4f * uiScale);
        for (int q = 1; q <= 3; ++q) {
            float frac = 0.25f * static_cast<float>(q);
            float notchScale = (q == 2) ? 0.55f : 0.38f;
            if (vertical) {
                float ty = by + bh * (1.0f - frac);
                float tw = bw * notchScale;
                DrawBox(bx + bw - tw, ty - tickThick * 0.5f, tw, tickThick, CRGBA{0, 0, 0, 175});
            } else {
                float tx = bx + bw * frac;
                float th = bh * notchScale;
                DrawBox(tx - tickThick * 0.5f, by + bh - th, tickThick, th, CRGBA{0, 0, 0, 175});
            }
        }

        if (cfg.showIcon) {
            float iconPx = std::clamp(cfg.iconSize * syScale * 0.92f, 14.0f * uiScale, 28.0f * uiScale);
            float markH = std::clamp(13.0f * uiScale, 10.0f, 22.0f);
            void* mainIcon = hud.isElectric ? g_icons.battery : g_icons.pump;

            // Pump/battery icon color: clean light silver normally, pulsing amber-red on low fuel, green when refueling.
            CRGBA iconCol{230, 232, 235, 235};
            if (hud.refueling) {
                iconCol = hud.refuelBlinkOn ? CRGBA{100, 235, 130, 255} : CRGBA{210, 235, 215, 200};
            } else if (hud.lowFuel) {
                iconCol = hud.lowFuelBlinkOn ? CRGBA{245, 68, 45, 255} : CRGBA{195, 195, 195, 110};
            }

            if (vertical) {
                float ix = (cfg.iconPosition == 3) ? (bx - border - iconPx - 3.0f * uiScale)
                                                   : (bx + bw + border + 3.0f * uiScale);
                float iy = by + bh - iconPx;
                DrawIcon(mainIcon, ix, iy, iconPx, iconPx, iconCol);
                PrintText(ix + iconPx * 0.25f, by - 2.0f * uiScale, 2, markH, "F",
                          CRGBA{235, 235, 235, static_cast<uint8_t>(hud.fullBlinkOn ? 255 : 155)}, 1);
            } else {
                // Horizontal dashboard layout:
                // [PumpIcon]  E                     (up-arrow / $ / EMPTY)                     F
                //             [==================|=========|=========|=========]
                float rowY = (cfg.iconPosition == 2) ? (by + bh + border + 2.0f * uiScale)
                                                     : (by - border - iconPx - 1.0f * uiScale);
                float textY = (cfg.iconPosition == 2) ? (by + bh + border + 2.0f * uiScale)
                                                      : (by - border - markH - 2.0f * uiScale);

                if (cfg.iconPosition == 3) {
                    // Icon seated cleanly to the left of the bar.
                    DrawIcon(mainIcon, bx - border - iconPx - 4.0f * uiScale, by + (bh - iconPx) * 0.5f,
                             iconPx, iconPx, iconCol);
                } else {
                    DrawIcon(mainIcon, bx, rowY, iconPx, iconPx, iconCol);
                }

                // 'E' beside the pump icon (or left edge) and 'F' at the right edge.
                CRGBA eCol = hud.lowFuel ? CRGBA{245, 72, 50, 245} : CRGBA{210, 212, 216, 185};
                float eX = (cfg.iconPosition == 3) ? bx : (bx + iconPx + 3.0f * uiScale);
                PrintText(eX, textY, 2, markH, "E", eCol, 1);

                float fW = MeasureText(2, markH, "F");
                CRGBA fCol{230, 232, 235, static_cast<uint8_t>(hud.fullBlinkOn ? 255 : 175)};
                PrintText(bx + bw - fW, textY, 2, markH, "F", fCol, 1);

                // Center status cue (only one at a time, never duplicate text!).
                if (hud.noMoneyWarning) {
                    float w = MeasureText(2, markH, "$");
                    PrintText(cx - w * 0.5f, textY, 2, markH, "$", CRGBA{245, 65, 45, 250}, 1);
                } else if (hud.refueling && hud.refuelBlinkOn) {
                    float arrSz = iconPx * 0.85f;
                    DrawIcon(g_icons.arrowUp, cx - arrSz * 0.5f, rowY + (iconPx - arrSz) * 0.5f,
                             arrSz, arrSz, CRGBA{95, 235, 125, 245});
                } else if (hud.stalledByFuel) {
                    float w = MeasureText(2, markH, "EMPTY");
                    PrintText(cx - w * 0.5f, textY, 2, markH, "EMPTY",
                              CRGBA{245, 68, 48, static_cast<uint8_t>(hud.lowFuelBlinkOn ? 255 : 170)}, 1);
                }
            }
        }

        // Fuel canister icon + hold progress while driving.
        if (hud.showCanisterIcon) {
            float canSz = std::clamp(cfg.canisterIconSize * syScale * 0.78f, 18.0f * uiScale, 34.0f * uiScale);
            float canX = cfg.canisterIconX * sxScale - canSz * 0.5f;
            float canY = ((cfg.canisterIconY >= 350.0f) ? (sh - (448.0f - cfg.canisterIconY) * syScale)
                                                        : (cfg.canisterIconY * syScale)) - canSz * 0.5f;
            bool holding = hud.canisterHoldProgress > 0.01f;
            CRGBA tint = holding ? CRGBA{245, 85, 50, 255} : CRGBA{235, 175, 55, 225};
            DrawIcon(g_icons.canister, canX, canY, canSz, canSz, tint);
            if (holding) {
                float pbh = 3.5f * uiScale;
                DrawBox(canX - 1.0f, canY + canSz + 2.0f, canSz + 2.0f, pbh + 2.0f, CRGBA{0, 0, 0, 210});
                DrawBox(canX, canY + canSz + 3.0f, canSz * hud.canisterHoldProgress, pbh, CRGBA{95, 235, 120, 245});
            }
        }
    }

    // 3. On-foot prompt (buy canister / refuel vehicle) + hold progress bar.
    if (drawPrompt) {
        float fontH = 18.0f * uiScale;
        float tw = MeasureText(2, fontH, hud.promptText);
        float padX = 14.0f * uiScale;
        float boxW = tw + padX * 2.0f;
        float boxH = 30.0f * uiScale;
        float px = (sw - boxW) * 0.5f;
        float py = sh - 120.0f * uiScale;
        DrawBox(px - 1.0f, py - 1.0f, boxW + 2.0f, boxH + 2.0f, CRGBA{5, 5, 6, 170});
        DrawBox(px, py, boxW, boxH, CRGBA{14, 15, 19, 205});
        DrawBox(px, py, 3.5f * uiScale, boxH, CRGBA{235, 165, 45, 240});
        PrintText(px + padX, py + (boxH - fontH) * 0.42f, 2, fontH, hud.promptText, CRGBA{245, 241, 230, 245}, 1);
        if (hud.canisterHoldProgress > 0.01f) {
            DrawBox(px, py + boxH + 3.0f * uiScale, boxW * hud.canisterHoldProgress, 4.0f * uiScale,
                    CRGBA{95, 235, 115, 245});
        }
    }

    // 4. Transient feedback toast.
    if (drawToast) {
        uint8_t a = static_cast<uint8_t>(std::clamp(std::lround(hud.toastAlpha * 240.0f), 0L, 240L));
        float fontH = 17.0f * uiScale;
        float tw = MeasureText(2, fontH, hud.toastText);
        float boxW = tw + 24.0f * uiScale;
        float boxH = 26.0f * uiScale;
        float tx = (sw - boxW) * 0.5f;
        float ty = sh - 160.0f * uiScale;
        CRGBA accent = RgbToRgba(hud.toastColorRgb, a);
        DrawBox(tx, ty, boxW, boxH, CRGBA{14, 14, 18, static_cast<uint8_t>(a * 4 / 5)});
        DrawBox(tx, ty, 3.0f * uiScale, boxH, accent);
        PrintText(tx + 12.0f * uiScale, ty + (boxH - fontH) * 0.42f, 2, fontH, hud.toastText, accent, 1);
    }

    std::memcpy(reinterpret_cast<void*>(kFontStatics), savedFont, sizeof(savedFont));
}

#else

void ShutdownHud() {}
void RenderHud(const Config&, const HudState&, const fuel::Api*) {}

#endif  // GASOLINE_UNIT_TEST

}  // namespace gasoline
