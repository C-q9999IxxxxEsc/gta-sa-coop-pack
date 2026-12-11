#include "hud.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace hotreload {

namespace {

struct CRect {
    float left;
    float bottom;
    float right;
    float top;
};

struct CRGBA {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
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

std::string g_toastText;
uint32_t g_toastColor = 0x90CAF9;
uint32_t g_toastStartMs = 0;
uint32_t g_toastEndMs = 0;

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
    CRect rect{x, y + h, x + w, y};
    Call<0x727B60>(&rect, &col);  // CSprite2d::DrawRect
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

void ShowHudToast(const std::string& text, uint32_t rgb, uint32_t nowMs, uint32_t durationMs) {
    g_toastText = text;
    g_toastColor = rgb;
    g_toastStartMs = nowMs;
    g_toastEndMs = nowMs + durationMs;
}

void RenderHudToast(uint32_t nowMs) {
    if (g_toastText.empty() || nowMs >= g_toastEndMs) return;

    const int swInt = Ref<int32_t>(0xC17044);
    const int shInt = Ref<int32_t>(0xC17048);
    if (swInt < 320 || shInt < 240) return;

    const float sw = static_cast<float>(swInt);
    const float sh = static_cast<float>(shInt);

    float alpha = 1.0f;
    uint32_t elapsed = nowMs - g_toastStartMs;
    uint32_t remaining = g_toastEndMs - nowMs;
    if (elapsed < 160) alpha = static_cast<float>(elapsed) / 160.0f;
    if (remaining < 450) alpha = std::min(alpha, static_cast<float>(remaining) / 450.0f);
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    if (alpha <= 0.01f) return;

    uint8_t savedFont[kFontStaticsSize];
    std::memcpy(savedFont, reinterpret_cast<void*>(kFontStatics), sizeof(savedFont));

    const float s = std::clamp(sh / 1080.0f, 0.58f, 2.2f);
    const float textH = 19.0f * s;
    const float padX = 16.0f * s;
    const float padY = 9.0f * s;
    const float accentW = 4.0f * s;

    const float textW = MeasureText(1, textH, g_toastText);
    const float boxW = std::min(sw * 0.85f, textW + padX * 2.0f + accentW);
    const float boxH = textH + padY * 2.0f;
    const float x = (sw - boxW) * 0.5f;
    const float y = 24.0f * s;

    DrawBox(x, y, boxW, boxH, MakeColor(0x0D0F14, 0.84f * alpha));
    DrawBox(x, y, accentW, boxH, MakeColor(g_toastColor, 0.96f * alpha));
    DrawBox(x, y + boxH - 1.5f * s, boxW, 1.5f * s, MakeColor(g_toastColor, 0.45f * alpha));
    PrintText(x + accentW + padX, y + padY - 1.0f * s, 1, textH, g_toastText,
              MakeColor(0xF5F7FA, alpha), 1);

    std::memcpy(reinterpret_cast<void*>(kFontStatics), savedFont, sizeof(savedFont));
}

}  // namespace hotreload
