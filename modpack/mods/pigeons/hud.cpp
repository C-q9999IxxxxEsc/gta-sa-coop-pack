#include "hud.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "game_sa.h"

namespace pigeons {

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
    Call<0x719490>(style);                     // CFont::SetFontStyle
    Call<0x719380>(sy * kCellAspect, sy);      // CFont::SetScale
    Call<0x719430>(color);                     // CFont::SetColor
    Call<0x719510>(CRGBA{0, 0, 0, dropAlpha}); // CFont::SetDropColor
    Call<0x719570>(static_cast<short>(0));     // CFont::SetDropShadowPosition
    Call<0x719590>(outline);                   // CFont::SetOutlinePosition
    Call<0x7195B0>(true);                      // CFont::SetProportional
    Call<0x7195C0>(false, false);              // CFont::SetBackground
    Call<0x719610>(static_cast<uint8_t>(1));   // CFont::SetAlignment(ALIGN_LEFT)
    Call<0x7194D0>(100000.0f);                 // CFont::SetWrapx
    Call<0x719420>(0.0f);                      // CFont::SetSlant
    Call<0x719500>(255.0f);                    // CFont::SetAlphaFade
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

    const bool drawCard = hud.visible && hud.alpha > 0.01f;
    const bool drawToast = hud.toastAlpha > 0.01f && !hud.toastText.empty();
    if (!drawCard && !drawToast) return;

    const float sw = static_cast<float>(ScreenWidth());
    const float sh = static_cast<float>(ScreenHeight());
    if (sw < 320.0f || sh < 240.0f) return;

    // Preserve GTA SA's CFont statics so native HUD/subtitles stay completely untouched.
    uint8_t savedFont[addr::FontStaticsSize];
    std::memcpy(savedFont, reinterpret_cast<void*>(addr::FontStatics), sizeof(savedFont));

    const float s = std::clamp(sh / 1080.0f, 0.58f, 2.2f);
    // Positioned cleanly on the mid-left above the radar (never collides with PedRobbery's bottom-right panel).
    const float marginLeft = 36.0f * s;
    const float anchorBottomY = sh * 0.68f;

    const float titleH = 20.0f * s;
    const float badgeH = 15.0f * s;
    const float statH = 15.5f * s;
    const float labelH = 18.0f * s;
    const float keyTextH = 15.5f * s;

    const float padX = 14.0f * s;
    const float padY = 10.0f * s;
    const float rowH = 26.0f * s;
    const float rowGap = 4.0f * s;
    const float keyBoxH = 20.0f * s;
    const float accentW = 3.5f * s;

    float cardTopY = anchorBottomY;

    if (drawCard) {
        const float a = hud.alpha;
        const std::string title = "PIGEON FLOCK";

        char statBuf[64];
        if (hud.hostileCount > 0) {
            std::snprintf(statBuf, sizeof(statBuf), "HOSTILE: %d  |  ALLIES: %d  |  TRUST %+d",
                          hud.hostileCount, hud.allyCount, hud.trust);
        } else {
            std::snprintf(statBuf, sizeof(statBuf), "ALLIES: %d  |  NEARBY: %d  |  TRUST %+d",
                          hud.allyCount, hud.totalCount, hud.trust);
        }
        std::string statLine(statBuf);

        struct PromptRow {
            std::string key;
            std::string label;
            bool highlight;
            bool danger;
        };
        PromptRow rows[3] = {
            {hud.feedKey, "Feed Crumbs", false, false},
            {hud.commandKey, hud.commandAction, hud.aimingTarget, false},
            {hud.provokeKey, "Provoke Flock", false, true},
        };

        float headerW = MeasureText(2, titleH, title) + MeasureText(2, badgeH, hud.attitude) + 22.0f * s;
        float maxW = std::max(headerW, MeasureText(2, statH, statLine));
        for (const PromptRow& r : rows) {
            float kw = std::max(keyBoxH, MeasureText(2, keyTextH, r.key) + 10.0f * s);
            float lw = MeasureText(1, labelH, r.label);
            maxW = std::max(maxW, kw + 10.0f * s + lw);
        }

        const float panelW = std::max(255.0f * s, maxW + padX * 2.0f + accentW);
        const float headerH = 23.0f * s;
        const float statRowH = 20.0f * s;
        const float barH = 4.0f * s;
        const float rowsH = 3.0f * rowH + 2.0f * rowGap;
        const float panelH = padY + headerH + 4.0f * s + statRowH + 5.0f * s + barH + 9.0f * s + rowsH + padY;

        const float px = marginLeft;
        const float py = anchorBottomY - panelH;
        cardTopY = py;

        // Card frame + dark translucent background + left attitude accent bar.
        DrawBox(px - 1.0f, py - 1.0f, panelW + 2.0f, panelH + 2.0f, MakeColor(0x050506, a * 0.45f));
        DrawBox(px, py, panelW, panelH, MakeColor(0x0E1014, a * 0.78f));
        DrawBox(px, py, accentW, panelH, MakeColor(hud.attitudeColor, a * 0.94f));

        // Trust meter bar (-100..+100 centered at midpoint).
        const float barX = px + accentW + padX;
        const float barW = panelW - accentW - padX * 2.0f;
        const float barY = py + padY + headerH + 4.0f * s + statRowH + 4.0f * s;
        DrawBox(barX, barY, barW, barH, MakeColor(0x262A32, a * 0.85f));
        float midX = barX + barW * 0.5f;
        float fillFrac = static_cast<float>(std::abs(hud.trust)) / 100.0f;
        float fillW = (barW * 0.5f) * fillFrac;
        if (hud.trust >= 0 && fillW > 0.5f) {
            DrawBox(midX, barY, fillW, barH, MakeColor(0x7EE09E, a * 0.92f));
        } else if (hud.trust < 0 && fillW > 0.5f) {
            DrawBox(midX - fillW, barY, fillW, barH, MakeColor(0xE85A52, a * 0.92f));
        }
        DrawBox(midX - 0.7f * s, barY - 1.0f * s, 1.4f * s, barH + 2.0f * s, MakeColor(0xECE6D6, a * 0.5f));

        // Keycap boxes.
        const float rowsStartY = barY + barH + 9.0f * s;
        for (int i = 0; i < 3; ++i) {
            float ry = rowsStartY + static_cast<float>(i) * (rowH + rowGap);
            float kw = std::max(keyBoxH, MeasureText(2, keyTextH, rows[i].key) + 10.0f * s);
            float kx = barX;
            float ky = ry + (rowH - keyBoxH) * 0.5f;
            uint32_t capRgb = rows[i].highlight ? 0x8BE0A4 : (rows[i].danger ? 0xF2E2DE : 0xEFECE4);
            DrawBox(kx, ky, kw, keyBoxH, MakeColor(capRgb, a * 0.94f));
        }

        // Header + attitude pill + stats line.
        PrintText(barX, py + padY, 2, titleH, title, MakeColor(0xF5F1E6, a), 1);
        float attW = MeasureText(2, badgeH, hud.attitude);
        PrintText(px + panelW - padX - attW, py + padY + 3.0f * s, 2, badgeH, hud.attitude,
                  MakeColor(hud.attitudeColor, a), 1);

        PrintText(barX, py + padY + headerH + 3.0f * s, 2, statH, statLine, MakeColor(0xCFD6DF, a * 0.92f), 1);

        // Keycap glyphs + prompt labels.
        for (int i = 0; i < 3; ++i) {
            float ry = rowsStartY + static_cast<float>(i) * (rowH + rowGap);
            float keyTextW = MeasureText(2, keyTextH, rows[i].key);
            float kw = std::max(keyBoxH, keyTextW + 10.0f * s);
            float kx = barX;
            float ky = ry + (rowH - keyBoxH) * 0.5f;

            PrintText(kx + (kw - keyTextW) * 0.5f, ky + (keyBoxH - keyTextH) * 0.42f,
                      2, keyTextH, rows[i].key, MakeColor(0x141418, a), 0);

            uint32_t lblRgb = rows[i].highlight ? 0x9AF0BA : (rows[i].danger ? 0xF5DCD8 : 0xF2EEE4);
            PrintText(kx + kw + 10.0f * s, ry + (rowH - labelH) * 0.42f,
                      1, labelH, rows[i].label, MakeColor(lblRgb, a), 1);
        }
    }

    // Transient event toast directly above the card.
    if (drawToast) {
        const float ta = hud.toastAlpha;
        const float toastFontH = 17.0f * s;
        const float tw = MeasureText(2, toastFontH, hud.toastText);
        const float boxW = tw + 24.0f * s;
        const float boxH = 27.0f * s;
        const float tx = marginLeft;
        const float ty = (drawCard ? (cardTopY - boxH - 8.0f * s) : (anchorBottomY - boxH));

        DrawBox(tx, ty, boxW, boxH, MakeColor(0x0E1014, ta * 0.80f));
        DrawBox(tx, ty, accentW, boxH, MakeColor(hud.toastColor, ta * 0.94f));
        PrintText(tx + accentW + 10.0f * s, ty + (boxH - toastFontH) * 0.42f,
                  2, toastFontH, hud.toastText, MakeColor(hud.toastColor, ta), 1);
    }

    std::memcpy(reinterpret_cast<void*>(addr::FontStatics), savedFont, sizeof(savedFont));
}

}  // namespace pigeons
