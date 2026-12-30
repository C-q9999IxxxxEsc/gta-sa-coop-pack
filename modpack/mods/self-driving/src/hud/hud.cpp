#include "hud.h"

#include <algorithm>
#include <cstring>

#include "game/game_sa.h"

namespace selfdrive {
namespace {

using sa::Call;

struct Rgba {
    uint8_t r, g, b, a;
};

struct Rect {
    float left, bottom, right, top;
};

Rgba Color(uint32_t rgb, float alpha = 1.f) {
    return {uint8_t(rgb >> 16), uint8_t(rgb >> 8), uint8_t(rgb), uint8_t(alpha * 255.f)};
}

void Box(float x, float y, float w, float h, Rgba color) {
    Rect rect{x, y + h, x + w, y};
    Call<0x727B60>(&rect, &color);  // CSprite2d::DrawRect
}

void SetFont(float height, Rgba color, bool outline) {
    constexpr float kCellAspect = 0.54f;
    const float scale = height / 16.f;
    Call<0x719490>(short{2});                            // CFont::SetFontStyle
    Call<0x719380>(scale * kCellAspect, scale);          // CFont::SetScale
    Call<0x719430>(color);                               // CFont::SetColor
    Call<0x719510>(Rgba{0, 0, 0, uint8_t(outline ? 200 : 0)});  // CFont::SetDropColor
    Call<0x719570>(short{0});                            // CFont::SetDropShadowPosition
    Call<0x719590>(short(outline ? 1 : 0));              // CFont::SetOutlinePosition
    Call<0x7195B0>(true);                                // CFont::SetProportional
    Call<0x7195C0>(false, false);                        // CFont::SetBackground
    Call<0x719610>(uint8_t{1});                          // CFont::SetAlignment, left
    Call<0x7194D0>(100000.f);                            // CFont::SetWrapx
    Call<0x719420>(0.f);                                 // CFont::SetSlant
    Call<0x719500>(255.f);                               // CFont::SetAlphaFade
}

float TextWidth(std::string text, float height) {
    if (text.empty()) return 0.f;
    SetFont(height, {255, 255, 255, 255}, false);
    return Call<0x71A0E0, float>(text.data(), true, false);  // CFont::GetStringWidth
}

void Print(float x, float y, std::string text, float height, Rgba color, bool outline = true) {
    if (text.empty()) return;
    SetFont(height, color, outline);
    Call<0x71A700>(x, y, text.data());  // CFont::PrintString
    Call<0x71A210>();                   // CFont::DrawFonts
}

}  // namespace

void DrawHud(const HudPanel& panel, const HudToast& toast) {
    const bool showToast = !toast.text.empty() && sa::TimeMs() < toast.untilMs;
    if ((panel.title.empty() && !showToast) || !sa::InGameplay() || !sa::HudEnabled()) return;
    const float width = float(sa::ScreenWidth()), height = float(sa::ScreenHeight());
    if (width < 320.f || height < 240.f) return;

    uint8_t savedFont[sa::addr::FontStaticsSize];
    std::memcpy(savedFont, reinterpret_cast<void*>(sa::addr::FontStatics), sizeof(savedFont));

    const float s = std::clamp(height / 1080.f, .58f, 2.2f);
    const float right = width - 46.f * s, pad = 14.f * s, row = 30.f * s, text = 18.f * s;
    // PedRobbery's panel uses the corner below, also while driving slowly past people.
    float bottom = height - 330.f * s;

    if (!panel.title.empty()) {
        float inner = TextWidth(panel.title, text) + 24.f * s + TextWidth(panel.badge, text);
        for (const auto& [key, label] : panel.actions)
            inner = std::max(inner, TextWidth(key, text) + 26.f * s + TextWidth(label, text));
        const float w = std::max(245.f * s, inner + 2.f * pad);
        const float h = 2.f * pad + row * float(1 + panel.actions.size());
        const float x = right - w;
        float y = bottom - h;
        Box(x, y, w, h, Color(0x0E0E11, .78f));
        Box(right - 3.5f * s, y, 3.5f * s, h, Color(0xD8BE86, .92f));
        y += pad;
        Print(x + pad, y, panel.title, text, Color(0xF5F1E6));
        Print(right - pad - TextWidth(panel.badge, text), y, panel.badge, text, Color(panel.badgeColor));
        for (const auto& [key, label] : panel.actions) {
            y += row;
            const float keyWidth = TextWidth(key, text) + 12.f * s;
            Box(x + pad, y - 1.f * s, keyWidth, 23.f * s, Color(0xEFECE4, .94f));
            Print(x + pad + 6.f * s, y + 2.f * s, key, text, Color(0x141418), false);
            Print(x + pad + keyWidth + 11.f * s, y + 2.f * s, label, text, Color(0xF2EEE4));
        }
        bottom -= h + 10.f * s;
    }
    if (showToast) {
        const float w = TextWidth(toast.text, text) + 34.f * s, h = 28.f * s;
        Box(right - w, bottom - h, w, h, Color(0x0E0E11, .76f));
        Box(right - 3.5f * s, bottom - h, 3.5f * s, h, Color(toast.color, .92f));
        Print(right - w + 10.f * s, bottom - h + 4.f * s, toast.text, text, Color(toast.color));
    }

    std::memcpy(reinterpret_cast<void*>(sa::addr::FontStatics), savedFont, sizeof(savedFont));
}

}  // namespace selfdrive
