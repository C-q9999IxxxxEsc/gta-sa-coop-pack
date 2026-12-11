#include "hud.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#include "game_sa.h"

namespace pedrob {

namespace {

using namespace sa;

constexpr float kCellAspect = 0.54f;

CRGBA MakeColor(uint32_t rgb, float alpha) {
    uint8_t a = static_cast<uint8_t>(std::clamp(std::lround(alpha * 255.0f), 0L, 255L));
    return {
        static_cast<uint8_t>((rgb >> 16) & 0xFF),
        static_cast<uint8_t>((rgb >> 8) & 0xFF),
        static_cast<uint8_t>(rgb & 0xFF),
        a,
    };
}

void DrawBox(float x, float y, float w, float h, CRGBA col) {
    if (col.a == 0 || w <= 0.0f || h <= 0.0f) return;
    CRect rect{x, y + h, x + w, y};  // CRect: left, bottom, right, top
    Call<0x727B60>(&rect, &col);     // CSprite2d::DrawRect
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

}  // namespace

void RenderHud(const HudModel& hud) {
    if (GameState() != GAME_STATE_IDLE || MenuActive() || IsPaused() || cam::WideScreenOn() || !HudEnabled()) {
        return;
    }

    const bool drawPanel = hud.alpha > 0.01f && !hud.actions.empty();
    const bool drawToast = hud.feedbackAlpha > 0.01f && !hud.feedbackText.empty();
    const bool drawSub = hud.subtitleAlpha > 0.01f && !hud.subtitleText.empty();
    if (!drawPanel && !drawToast && !drawSub) return;

    const float sw = static_cast<float>(ScreenWidth());
    const float sh = static_cast<float>(ScreenHeight());
    if (sw < 320.0f || sh < 240.0f) return;

    // Preserve GTA SA's CFont statics so native HUD/subtitles are untouched.
    uint8_t savedFont[addr::FontStaticsSize];
    std::memcpy(savedFont, reinterpret_cast<void*>(addr::FontStatics), sizeof(savedFont));

    const float s = std::clamp(sh / 1080.0f, 0.58f, 2.2f);
    const float marginRight = 46.0f * s;
    const float marginBottom = 56.0f * s;

    const float titleH = 22.0f * s;
    const float badgeH = 16.0f * s;
    const float labelH = 20.0f * s;
    const float keyTextH = 17.0f * s;

    const float padX = 16.0f * s;
    const float padY = 12.0f * s;
    const float rowH = 30.0f * s;
    const float rowGap = 5.0f * s;
    const float keyBoxH = 23.0f * s;
    const float accentW = 3.5f * s;

    float panelTopY = sh - marginBottom;

    if (drawPanel) {
        const float a = hud.alpha;
        const float titleW = MeasureText(2, titleH, hud.targetTitle);
        const float statusW = hud.statusBadge.empty() ? 0.0f : (MeasureText(2, badgeH, hud.statusBadge) + 18.0f * s);

        float maxRowW = titleW + statusW + 10.0f * s;
        for (const HudAction& act : hud.actions) {
            float kw = std::max(keyBoxH, MeasureText(2, keyTextH, act.keyLabel) + 12.0f * s);
            float lw = MeasureText(1, labelH, act.label);
            maxRowW = std::max(maxRowW, kw + 12.0f * s + lw);
        }

        const float panelW = std::max(245.0f * s, maxRowW + padX * 2.0f + accentW);
        const float headerH = 26.0f * s;
        const float dividerGap = 10.0f * s;
        const float rowsTotalH = static_cast<float>(hud.actions.size()) * rowH +
                                 static_cast<float>(std::max<size_t>(1, hud.actions.size()) - 1) * rowGap;
        const float panelH = padY + headerH + dividerGap + rowsTotalH + padY;

        const float px = sw - marginRight - panelW;
        const float py = sh - marginBottom - panelH;
        panelTopY = py;

        // 1. Dark RDR2-inspired translucent card + subtle outer frame + right accent bar.
        DrawBox(px - 1.0f, py - 1.0f, panelW + 2.0f, panelH + 2.0f, MakeColor(0x050506, a * 0.45f));
        DrawBox(px, py, panelW, panelH, MakeColor(0x0E0E11, a * 0.78f));

        uint32_t accentRgb = hud.armedMode ? 0xC43830 : 0xD8BE86;
        DrawBox(px + panelW - accentW, py, accentW, panelH, MakeColor(accentRgb, a * 0.92f));

        // 2. Thin horizontal separator under the target header.
        const float divY = py + padY + headerH + 3.0f * s;
        DrawBox(px + padX, divY, panelW - padX * 2.0f - accentW, std::max(1.0f, 1.4f * s),
                MakeColor(0xDCD2BE, a * 0.36f));

        // 3. Keycap badges (draw all rects before text for clean layering).
        const float rowsStartY = divY + dividerGap - 3.0f * s;
        for (size_t i = 0; i < hud.actions.size(); ++i) {
            const HudAction& act = hud.actions[i];
            float ry = rowsStartY + static_cast<float>(i) * (rowH + rowGap);
            float kw = std::max(keyBoxH, MeasureText(2, keyTextH, act.keyLabel) + 12.0f * s);
            float kx = px + padX;
            float ky = ry + (rowH - keyBoxH) * 0.5f;

            float itemAlpha = act.enabled ? a : (a * 0.42f);
            uint32_t capRgb = act.justPressed ? 0xE8C266 : (act.danger ? 0xF4EAE6 : 0xEFECE4);
            DrawBox(kx, ky, kw, keyBoxH, MakeColor(capRgb, itemAlpha * 0.94f));
        }

        // 4. Target header & optional status pill text.
        const float headerTextY = py + padY + 1.0f * s;
        PrintText(px + padX, headerTextY, 2, titleH, hud.targetTitle, MakeColor(0xF5F1E6, a), 1);

        if (!hud.statusBadge.empty()) {
            float swText = MeasureText(2, badgeH, hud.statusBadge);
            float sx = px + panelW - accentW - padX - swText;
            float sy = py + padY + 4.0f * s;
            PrintText(sx, sy, 2, badgeH, hud.statusBadge, MakeColor(hud.statusColor, a), 1);
        }

        // 5. Keycap characters & action labels.
        for (size_t i = 0; i < hud.actions.size(); ++i) {
            const HudAction& act = hud.actions[i];
            float ry = rowsStartY + static_cast<float>(i) * (rowH + rowGap);
            float keyTextW = MeasureText(2, keyTextH, act.keyLabel);
            float kw = std::max(keyBoxH, keyTextW + 12.0f * s);
            float kx = px + padX;
            float ky = ry + (rowH - keyBoxH) * 0.5f;

            float itemAlpha = act.enabled ? a : (a * 0.42f);
            // Dark ink inside bright keycap (no outline so it stays super crisp).
            PrintText(kx + (kw - keyTextW) * 0.5f, ky + (keyBoxH - keyTextH) * 0.42f,
                      2, keyTextH, act.keyLabel, MakeColor(0x141418, itemAlpha), 0);

            uint32_t labelRgb = act.justPressed ? 0xF5D98A : (act.danger ? 0xF8ECE8 : 0xF2EEE4);
            PrintText(kx + kw + 11.0f * s, ry + (rowH - labelH) * 0.42f,
                      1, labelH, act.label, MakeColor(labelRgb, itemAlpha), 1);
        }
    }

    // 6. Transient feedback toast directly above the panel (or at bottom-right when panel is hidden).
    if (drawToast) {
        const float ta = hud.feedbackAlpha;
        const float toastFontH = 18.0f * s;
        const float tw = MeasureText(2, toastFontH, hud.feedbackText);
        const float boxW = tw + 24.0f * s;
        const float boxH = 28.0f * s;
        const float tx = sw - marginRight - boxW;
        const float ty = (drawPanel ? (panelTopY - boxH - 10.0f * s) : (sh - marginBottom - boxH));

        DrawBox(tx, ty, boxW, boxH, MakeColor(0x0E0E11, ta * 0.76f));
        DrawBox(tx + boxW - accentW, ty, accentW, boxH, MakeColor(hud.feedbackColor, ta * 0.92f));
        PrintText(tx + 10.0f * s, ty + (boxH - toastFontH) * 0.42f,
                  2, toastFontH, hud.feedbackText, MakeColor(hud.feedbackColor, ta), 1);
    }

    // 7. Bottom-center GTA-style conversation subtitle (CJ line -> NPC reply).
    if (drawSub) {
        const float sa = hud.subtitleAlpha;
        const float subH = 24.0f * s;
        const std::string prefix = hud.subtitleSpeaker.empty() ? std::string() : (hud.subtitleSpeaker + ": ");
        const float prefixW = prefix.empty() ? 0.0f : MeasureText(1, subH, prefix);
        const float lineW = MeasureText(1, subH, hud.subtitleText);
        const float totalW = prefixW + lineW;

        const float padSubX = 16.0f * s;
        const float padSubY = 7.0f * s;
        const float boxW = totalW + padSubX * 2.0f;
        const float boxH = subH + padSubY * 2.0f;
        const float bx = std::max(16.0f * s, (sw - boxW) * 0.5f);
        const float by = sh - 90.0f * s - boxH * 0.5f;

        DrawBox(bx, by, boxW, boxH, MakeColor(0x0A0A0D, sa * 0.56f));

        const float textX = bx + padSubX;
        const float textY = by + padSubY - 1.0f * s;
        if (!prefix.empty()) {
            PrintText(textX, textY, 1, subH, prefix, MakeColor(hud.subtitleSpeakerColor, sa), 2);
        }
        PrintText(textX + prefixW, textY, 1, subH, hud.subtitleText, MakeColor(0xF7F5EE, sa), 2);
    }

    std::memcpy(reinterpret_cast<void*>(addr::FontStatics), savedFont, sizeof(savedFont));
}

}  // namespace pedrob
