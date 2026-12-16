#include "hud.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "game_sa.h"

namespace revents {
namespace {
using namespace sa;

constexpr float kCellAspect = 0.54f;  // the font cell's width to its height, as Ped Robbery's HUD

CRGBA Color(uint32_t rgb, float alpha) {
    auto a = static_cast<uint8_t>(std::clamp(std::lround(alpha * 255.0f), 0L, 255L));
    return {static_cast<uint8_t>(rgb >> 16), static_cast<uint8_t>(rgb >> 8), static_cast<uint8_t>(rgb), a};
}

void DrawBox(float x, float y, float w, float h, CRGBA c) {
    if (c.a == 0 || w <= 0.0f || h <= 0.0f) return;
    CRect r{x, y + h, x + w, y};
    Call<0x727B60>(&r, &c);  // CSprite2d::DrawRect
}

void SetupFont(short style, float px, CRGBA color, short outline) {
    float sy = px / 16.0f;
    Call<0x719490>(style);                        // CFont::SetFontStyle
    Call<0x719380>(sy * kCellAspect, sy);         // CFont::SetScale
    Call<0x719430>(color);                        // CFont::SetColor
    Call<0x719510>(CRGBA{0, 0, 0, static_cast<uint8_t>(outline ? color.a : 0)});  // CFont::SetDropColor
    Call<0x719570>(static_cast<short>(0));        // CFont::SetDropShadowPosition
    Call<0x719590>(outline);                      // CFont::SetOutlinePosition
    Call<0x7195B0>(true);                         // CFont::SetProportional
    Call<0x7195C0>(false, false);                 // CFont::SetBackground
    Call<0x719610>(static_cast<uint8_t>(1));      // CFont::SetAlignment(ALIGN_LEFT): centred and right-aligned text is placed by its measured width
    Call<0x7194D0>(100000.0f);                    // CFont::SetWrapx
    Call<0x719420>(0.0f);                         // CFont::SetSlant
    Call<0x719500>(255.0f);                       // CFont::SetAlphaFade
}

float Measure(short style, float px, const std::string& text) {
    if (text.empty()) return 0.0f;
    std::string buf = text;
    SetupFont(style, px, CRGBA{}, 0);
    return Call<0x71A0E0, float>(buf.data(), true, false);  // CFont::GetStringWidth
}

enum Align { Centre, Left, Right };

float Measure(short style, float px, const std::string& text);

void Print(float x, float y, short style, float px, const std::string& text, CRGBA color, short outline, Align align) {
    if (text.empty() || color.a == 0) return;
    if (align != Left) x -= Measure(style, px, text) * (align == Centre ? 0.5f : 1.0f);
    std::string buf = text;
    SetupFont(style, px, color, outline);
    Call<0x71A700>(x, y, buf.data());  // CFont::PrintString
    Call<0x71A210>();                  // CFont::DrawFonts
}

float Fade(uint32_t until, uint32_t now, uint32_t fadeMs = 400) {
    if (static_cast<int32_t>(until - now) <= 0) return 0.0f;
    uint32_t left = until - now;
    return left >= fadeMs ? 1.0f : static_cast<float>(left) / static_cast<float>(fadeMs);
}

}  // namespace

void RenderHud(const HudModel& hud, uint32_t now) {
    if (GameState() != 9 || MenuActive() || IsPaused() || !HudEnabled()) return;  // 9: GAME_STATE_IDLE (in game)
    const float sw = static_cast<float>(ScreenWidth());
    const float sh = static_cast<float>(ScreenHeight());
    if (sw < 320.0f || sh < 240.0f) return;

    float banner = Fade(hud.bannerUntil, now);
    float line = cam::WideScreenOn() ? 0.0f : Fade(hud.lineUntil, now);
    float toast = Fade(hud.toastUntil, now);
    bool prompt = !hud.actions.empty() && !cam::WideScreenOn();
    if (banner <= 0.0f && line <= 0.0f && toast <= 0.0f && !prompt) return;

    // keep GTA's own CFont settings for its HUD and subtitles
    uint8_t savedFont[addr::FontStaticsSize];
    std::memcpy(savedFont, reinterpret_cast<void*>(addr::FontStatics), sizeof(savedFont));
    const float s = std::clamp(sh / 1080.0f, 0.58f, 2.2f);

    if (banner > 0.0f) {
        float y = sh * 0.20f;
        Print(sw * 0.5f, y, 2, 20.0f * s, hud.bannerTitle, Color(0xD8BE86, banner), 1, Centre);
        Print(sw * 0.5f, y + 26.0f * s, 0, 44.0f * s, hud.bannerName, Color(0xF5F1E6, banner), 2, Centre);
    }

    if (line > 0.0f && !hud.line.empty()) {
        std::string who = hud.speaker.empty() ? std::string() : hud.speaker + ": ";
        float y = sh * 0.86f;
        float ww = Measure(1, 24.0f * s, who);
        float lw = Measure(1, 24.0f * s, hud.line);
        float x = sw * 0.5f - (ww + lw) * 0.5f;
        DrawBox(x - 14.0f * s, y - 7.0f * s, ww + lw + 28.0f * s, 38.0f * s, Color(0x0E0E11, line * 0.55f));
        Print(x, y, 1, 24.0f * s, who, Color(hud.speakerRgb, line), 1, Left);
        Print(x + ww, y, 1, 24.0f * s, hud.line, Color(0xF2EEE4, line), 1, Left);
    }

    if (prompt) {
        const float titleH = 20.0f * s, labelH = 20.0f * s, keyH = 23.0f * s, rowH = 30.0f * s, pad = 14.0f * s;
        float maxW = Measure(2, titleH, hud.promptTitle);
        for (const HudAction& a : hud.actions)
            maxW = std::max(maxW, std::max(keyH, Measure(2, 17.0f * s, a.key) + 12.0f * s) + 11.0f * s +
                                      Measure(1, labelH, a.label));
        float w = maxW + pad * 2.0f + 4.0f * s;
        float h = pad * 2.0f + 28.0f * s + static_cast<float>(hud.actions.size()) * rowH;
        float x = sw - 46.0f * s - w, y = sh - 56.0f * s - h;
        DrawBox(x, y, w, h, Color(0x0E0E11, 0.78f));
        DrawBox(x + w - 4.0f * s, y, 4.0f * s, h, Color(0xD8BE86, 0.92f));
        Print(x + pad, y + pad, 2, titleH, hud.promptTitle, Color(0xF5F1E6, 1.0f), 1, Left);
        float ry = y + pad + 28.0f * s;
        for (const HudAction& a : hud.actions) {
            float kw = std::max(keyH, Measure(2, 17.0f * s, a.key) + 12.0f * s);
            float ky = ry + (rowH - keyH) * 0.5f;
            DrawBox(x + pad, ky, kw, keyH, Color(0xEFECE4, 0.94f));
            Print(x + pad + kw * 0.5f, ky + keyH * 0.12f, 2, 17.0f * s, a.key, Color(0x141418, 1.0f), 0, Centre);
            Print(x + pad + kw + 11.0f * s, ry + (rowH - labelH) * 0.42f, 1, labelH, a.label, Color(0xF2EEE4, 1.0f), 1, Left);
            ry += rowH;
        }
    }

    if (toast > 0.0f && !hud.toast.empty()) {
        Print(sw - 46.0f * s, sh * 0.30f, 3, 34.0f * s, hud.toast, Color(hud.toastRgb, toast), 2, Right);
    }

    std::memcpy(reinterpret_cast<void*>(addr::FontStatics), savedFont, sizeof(savedFont));
}

}  // namespace revents
