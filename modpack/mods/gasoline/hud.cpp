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
            case 1: return {255, 0, 0, alpha};
            case 2: return {0, 255, 0, alpha};
            case 3: return {0, 0, 255, alpha};
            case 4: return {255, 255, 0, alpha};
            case 5: return {255, 255, 255, alpha};
            case 6: return {0, 0, 0, alpha};
            default: return {255, 255, 255, alpha};
        }
    }
    int g = std::clamp(fuelVal / 4, 15, 255);
    int r = 255 - g;
    return {static_cast<uint8_t>(r), static_cast<uint8_t>(g), 0, alpha};
}

#ifndef GASOLINE_UNIT_TEST

namespace {

struct CRect {
    float left, bottom, right, top;
};

struct CRGBA {
    uint8_t r, g, b, a;
};

template <typename T>
inline T& Ref(uintptr_t addr) {
    return *reinterpret_cast<T*>(addr);
}

template <uintptr_t A, typename R = void, typename... Args>
inline R Call(Args... args) {
    return reinterpret_cast<R(__cdecl*)(Args...)>(A)(args...);
}

constexpr uintptr_t kFontStatics = 0xC71A60;
constexpr size_t kFontStaticsSize = 0x70;
constexpr float kCellAspect = 0.54f;

void DrawBox(float x, float y, float w, float h, CRGBA col) {
    if (col.a == 0 || w <= 0.0f || h <= 0.0f) return;
    CRect rect{x, y + h, x + w, y};
    Call<0x727B60>(&rect, &col);  // CSprite2d::DrawRect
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
    uint8_t dropA = outline > 0 ? static_cast<uint8_t>((static_cast<int>(color.a) * 200) / 255) : 0;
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

    uint8_t savedFont[kFontStaticsSize];
    std::memcpy(savedFont, reinterpret_cast<void*>(kFontStatics), sizeof(savedFont));

    const float sxScale = sw / 640.0f;
    const float syScale = sh / 448.0f;
    const float uiScale = std::clamp(sh / 1080.0f, 0.58f, 2.2f);

    // 1. 3D floating markers for marine / airport refueling zones.
    if (drawMarkers) {
        for (const auto& m : hud.markers3D) {
            float sx = 0.0f, sy = 0.0f, depth = 0.0f;
            if (!api->worldToScreen(m.pos, &sx, &sy, &depth) || depth <= 0.5f) continue;
            float maxDist = (m.kind == fuel::BLIP_AIR) ? 200.0f : 100.0f;
            float t = std::clamp(1.0f - (m.distance / maxDist), 0.0f, 1.0f);
            uint8_t alpha = static_cast<uint8_t>(std::clamp(static_cast<int>(t * 210.0f), 30, 210));
            float boxH = 20.0f * uiScale;
            const std::string tag = (m.kind == fuel::BLIP_AIR) ? "AIR FUEL" : "DOCK FUEL";
            float tw = MeasureText(2, 14.0f * uiScale, tag);
            float boxW = tw + 14.0f * uiScale;
            CRGBA accent = (m.kind == fuel::BLIP_AIR) ? CRGBA{255, 210, 60, alpha} : CRGBA{60, 185, 255, alpha};
            DrawBox(sx - boxW * 0.5f, sy - boxH * 0.5f, boxW, boxH, CRGBA{12, 14, 18, static_cast<uint8_t>(alpha * 3 / 4)});
            DrawBox(sx - boxW * 0.5f, sy + boxH * 0.5f - 2.0f * uiScale, boxW, 2.0f * uiScale, accent);
            PrintText(sx - tw * 0.5f, sy - 7.5f * uiScale, 2, 14.0f * uiScale, tag, accent, 1);
        }
    }

    // 2. Main fuel gauge (horizontal or vertical, classic filled bar or pointer mode).
    if (drawGauge) {
        ColorRGBA bar = ComputeFuelBarColor(cfg, hud.fuel);
        uint8_t frameA = static_cast<uint8_t>(std::clamp(cfg.lineFrameAlpha, 0, 255));
        float cx = cfg.linePosX * sxScale;
        float cy = cfg.linePosY * syScale;
        const bool vertical = (cfg.mode == 2);
        float bw = (vertical ? cfg.lineSizeY : cfg.lineSizeX) * sxScale;
        float bh = (vertical ? cfg.lineSizeX : cfg.lineSizeY) * syScale;
        float bx = cx - bw * 0.5f;
        float by = cy - bh * 0.5f;
        float border = std::max(1.5f, 2.0f * uiScale);

        // Outer frame + dark trough background.
        DrawBox(bx - border, by - border, bw + border * 2.0f, bh + border * 2.0f, CRGBA{0, 0, 0, frameA});
        DrawBox(bx, by, bw, bh, CRGBA{32, 34, 38, static_cast<uint8_t>(std::min<int>(210, frameA))});

        if (cfg.classicStyle) {
            if (vertical) {
                float fillH = bh * hud.fraction;
                DrawBox(bx, by + (bh - fillH), bw, fillH, CRGBA{bar.r, bar.g, bar.b, bar.a});
            } else {
                float fillW = bw * hud.fraction;
                DrawBox(bx, by, fillW, bh, CRGBA{bar.r, bar.g, bar.b, bar.a});
            }
        } else {
            // Arrow/pointer gauge style.
            DrawBox(bx, by, bw, bh, CRGBA{bar.r, bar.g, bar.b, static_cast<uint8_t>(bar.a * 2 / 3)});
            uint8_t arrA = static_cast<uint8_t>(std::clamp(cfg.arrowAlpha, 0, 255));
            float ptrThickness = std::max(2.5f, 3.5f * uiScale);
            if (vertical) {
                float py = by + bh * (1.0f - hud.fraction);
                DrawBox(bx - 2.0f, py - ptrThickness * 0.5f, bw + 4.0f, ptrThickness, CRGBA{15, 15, 18, arrA});
            } else {
                float px = bx + bw * hud.fraction;
                DrawBox(px - ptrThickness * 0.5f, by - 2.0f, ptrThickness, bh + 4.0f, CRGBA{15, 15, 18, arrA});
            }
        }

        // Low-fuel threshold tick mark at 25%.
        if (vertical) {
            float ty = by + bh * 0.75f;
            DrawBox(bx, ty, bw, std::max(1.0f, uiScale), CRGBA{0, 0, 0, 140});
        } else {
            float tx = bx + bw * 0.25f;
            DrawBox(tx, by, std::max(1.0f, uiScale), bh, CRGBA{0, 0, 0, 140});
        }

        if (cfg.showIcon) {
            float labelH = std::max(11.0f, cfg.iconSize * syScale * 1.15f);
            float iy = (cfg.iconPosition == 2) ? (by + bh + 3.0f * uiScale) : (by - labelH - 3.0f * uiScale);
            float ix = (cfg.iconPosition == 3) ? (bx - labelH * 1.4f) : bx;

            // Left badge: FUEL / BAT (blinks red when < 25%).
            CRGBA iconCol{215, 215, 215, 185};
            if (hud.lowFuel) {
                iconCol = hud.lowFuelBlinkOn ? CRGBA{255, 55, 35, 255} : CRGBA{200, 200, 200, 100};
            }
            std::string badge = hud.isElectric ? "BAT" : "FUEL";
            PrintText(ix, iy, 2, labelH, badge, iconCol, 1);

            // Right badge: F (full indicator, blinks when >= 996) or status (+ / $ / EMPTY).
            std::string status;
            CRGBA stCol{200, 200, 200, static_cast<uint8_t>(hud.fullBlinkOn ? 250 : 120)};
            if (hud.noMoneyWarning) {
                status = "$0";
                stCol = CRGBA{255, 55, 30, 235};
            } else if (hud.refueling) {
                status = hud.refuelBlinkOn ? "+FUEL" : "FUEL";
                stCol = CRGBA{90, 235, 120, 240};
            } else if (hud.stalledByFuel) {
                status = "EMPTY";
                stCol = CRGBA{255, 65, 45, 255};
            } else {
                status = "F";
            }
            float stW = MeasureText(2, labelH, status);
            PrintText(bx + bw - stW, iy, 2, labelH, status, stCol, 1);
        }

        // Fuel canister icon + hold progress while driving.
        if (hud.showCanisterIcon) {
            float canSize = std::max(14.0f, cfg.canisterIconSize * syScale * 1.2f);
            float canX = cfg.canisterIconX * sxScale - canSize * 0.5f;
            float canY = cfg.canisterIconY * syScale - canSize * 0.5f;
            bool activeHold = hud.canisterHoldProgress > 0.01f;
            CRGBA bg = activeHold ? CRGBA{210, 45, 30, 230} : CRGBA{30, 34, 40, 175};
            DrawBox(canX - 1.5f, canY - 1.5f, canSize + 3.0f, canSize + 3.0f, CRGBA{0, 0, 0, 200});
            DrawBox(canX, canY, canSize, canSize, bg);
            float cw = MeasureText(2, canSize * 0.65f, "CAN");
            PrintText(canX + (canSize - cw) * 0.5f, canY + canSize * 0.18f, 2, canSize * 0.65f, "CAN",
                      CRGBA{245, 235, 210, 240}, 1);
            if (activeHold) {
                DrawBox(canX, canY + canSize + 2.0f, canSize * hud.canisterHoldProgress, 3.0f * uiScale,
                        CRGBA{95, 235, 115, 245});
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

void RenderHud(const Config&, const HudState&, const fuel::Api*) {}

#endif  // GASOLINE_UNIT_TEST

}  // namespace gasoline
