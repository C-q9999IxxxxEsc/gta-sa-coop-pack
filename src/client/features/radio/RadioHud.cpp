#include "features/radio/RadioHud.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "common/lib/util/Util.h"
#include "features/radio/RadioCatalog.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"
#include "shared/ui/renderer/Renderer.h"

namespace coop::radio_hud {

namespace {
constexpr wchar_t kIconBase = 0xE010;  // Private-use codepoints 0xE010..0xE01D (0xE000 is Voice's mic icon)
constexpr uint64_t kFadeInMs = 160;
constexpr uint64_t kFadeOutMs = 420;
constexpr uintptr_t kCutsceneRunning = 0xB5F851;

int8_t g_station = 13;
std::string g_subtitle;
bool g_live = false;
uint64_t g_showMs = 0;
uint64_t g_holdMs = 3200;
bool g_visible = false;
bool g_iconsReady = false;

std::string EncodeUtf8(wchar_t ch) {
    char buf[4] = {};
    uint32_t cp = (uint32_t)ch;
    if (cp < 0x80) {
        buf[0] = (char)cp;
        return std::string(buf, 1);
    }
    if (cp < 0x800) {
        buf[0] = (char)(0xC0 | (cp >> 6));
        buf[1] = (char)(0x80 | (cp & 0x3F));
        return std::string(buf, 2);
    }
    buf[0] = (char)(0xE0 | (cp >> 12));
    buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    buf[2] = (char)(0x80 | (cp & 0x3F));
    return std::string(buf, 3);
}

std::string FitText(ui::FontId font, const std::string& text, float maxW) {
    auto& g = ui::Gfx();
    if (g.TextWidth(font, text) <= maxW) return text;
    std::wstring w = ui::Widen(text);
    while (w.size() > 3) {
        w.pop_back();
        std::string cand = ui::Narrow(w) + "...";
        if (g.TextWidth(font, cand) <= maxW) return cand;
    }
    return "...";
}

}  // namespace

void InitIcons() {
    if (g_iconsReady) return;
    g_iconsReady = true;
    auto& g = ui::Gfx();
    for (int i = 0; i < 14; ++i) {
        const auto& meta = radio_catalog::GetStation((int8_t)i);
        if (meta.svg && meta.svg[0]) {
            g.SetIcon((wchar_t)(kIconBase + i), meta.svg);
        }
    }
}

void Show(int8_t station, const std::string& subtitle, bool liveStream, uint32_t holdMs) {
    if (station < 0 || station > 13) return;
    uint64_t now = NowMs();
    // If already visible, keep fade-in smooth instead of restarting from 0 alpha.
    if (!g_visible || now - g_showMs > g_holdMs + kFadeOutMs) {
        g_showMs = now;
    } else if (now - g_showMs > kFadeInMs) {
        g_showMs = now - kFadeInMs;
    }
    g_station = station;
    g_subtitle = subtitle;
    g_live = liveStream;
    g_holdMs = holdMs;
    g_visible = true;
}

void UpdateSubtitle(int8_t station, const std::string& subtitle, bool liveStream) {
    if (!g_visible || g_station != station) return;
    g_subtitle = subtitle;
    g_live = liveStream;
}

void Hide() {
    g_visible = false;
    g_subtitle.clear();
    g_live = false;
}

void Render() {
    if (!g_visible || !Cfg().radioPopup) return;
    if (!core::IsPlayerReady() || core::InterfaceHidden() || Cfg().cleanScreen) return;
    if (game::MenuActive() || game::Ref<uint8_t>(kCutsceneRunning) != 0) return;

    uint64_t now = NowMs();
    uint64_t age = now >= g_showMs ? (now - g_showMs) : 0;
    uint64_t totalMs = g_holdMs + kFadeOutMs;
    if (age >= totalMs) {
        g_visible = false;
        return;
    }

    float alpha = 1.0f;
    float slide = 0.0f;
    if (age < kFadeInMs) {
        float t = (float)age / (float)kFadeInMs;
        float ease = 1.0f - (1.0f - t) * (1.0f - t);
        alpha = ease;
        slide = (1.0f - ease) * -10.0f;
    } else if (age > g_holdMs) {
        float t = (float)(age - g_holdMs) / (float)kFadeOutMs;
        alpha = 1.0f - t * t;
    }
    if (alpha <= 0.01f) return;

    auto& g = ui::Gfx();
    float s = g.Scale();
    const auto& meta = radio_catalog::GetStation(g_station);

    std::string title = (g_station == 13) ? TR("Радио выкл.", "Radio Off")
                      : (g_station == 12) ? TR("Своя музыка", "User Track Player")
                                          : std::string(meta.name);
    bool hasSub = !g_subtitle.empty();

    float accentW = 4.0f * s;
    float padX = 12.0f * s;
    float padY = 9.0f * s;
    float iconBox = (hasSub ? 40.0f : 30.0f) * s;
    float gap = 12.0f * s;
    float maxTextW = 340.0f * s;

    std::string subLine = hasSub ? FitText(ui::FONT_SMALL, g_subtitle, maxTextW) : std::string();
    float titleW = g.TextWidth(ui::FONT_NORMAL, title);
    float liveW = 0.0f;
    std::string liveTag = TR("ЭФИР", "LIVE");
    if (g_live) {
        liveW = g.TextWidth(ui::FONT_SMALL, liveTag) + 18.0f * s;
    }
    float subW = hasSub ? g.TextWidth(ui::FONT_SMALL, subLine) : 0.0f;
    float contentW = std::max(titleW + liveW, subW);

    float cardW = std::clamp(accentW + padX + iconBox + gap + contentW + padX + 4.0f * s, 210.0f * s, 450.0f * s);
    float line1H = g.LineHeight(ui::FONT_NORMAL);
    float line2H = hasSub ? g.LineHeight(ui::FONT_SMALL) : 0.0f;
    float textBlockH = hasSub ? (line1H + 2.0f * s + line2H) : line1H;
    float cardH = std::max(iconBox, textBlockH) + padY * 2.0f;

    float x = (g.Width() - cardW) * 0.5f;
    float y = 28.0f * s + slide;

    // Subtle drop shadow
    g.Rect(x + 2.0f * s, y + 3.0f * s, cardW, cardH, ui::WithAlpha(0x78000000, alpha));

    // Main dark translucent card & border
    g.Rect(x, y, cardW, cardH, ui::WithAlpha(ui::Argb(218, 14, 17, 24), alpha));
    g.RectOutline(x, y, cardW, cardH, ui::WithAlpha(ui::Argb(58, 255, 255, 255), alpha), 1.0f);

    // Signature station accent stripe on left edge
    uint32_t accent = ui::WithAlpha(meta.colorArgb, alpha);
    g.Rect(x, y, accentW, cardH, accent);

    // Tinted icon badge
    float ix = x + accentW + padX;
    float iy = y + (cardH - iconBox) * 0.5f;
    uint32_t badgeBg = ui::WithAlpha((meta.colorArgb & 0x00FFFFFF) | 0x33000000, alpha);
    uint32_t badgeBorder = ui::WithAlpha((meta.colorArgb & 0x00FFFFFF) | 0x66000000, alpha);
    g.Rect(ix, iy, iconBox, iconBox, badgeBg);
    g.RectOutline(ix, iy, iconBox, iconBox, badgeBorder, 1.0f);

    // Vector station icon centered inside the badge
    wchar_t iconCp = (wchar_t)(kIconBase + g_station);
    ui::FontId iconFont = hasSub ? ui::FONT_BIG : ui::FONT_NORMAL;
    if (g.HasIcon(iconCp)) {
        std::string iconStr = EncodeUtf8(iconCp);
        float iw = g.TextWidth(iconFont, iconStr);
        float ih = g.LineHeight(iconFont);
        g.Text(iconFont, ix + (iconBox - iw) * 0.5f, iy + (iconBox - ih) * 0.5f, iconStr, accent, 0);
    } else {
        float ih = g.LineHeight(ui::FONT_NORMAL);
        g.Text(ui::FONT_NORMAL, ix + iconBox * 0.5f, iy + (iconBox - ih) * 0.5f, "FM", accent, ui::TEXT_CENTER);
    }

    // Text stack
    float tx = ix + iconBox + gap;
    float ty = y + (cardH - textBlockH) * 0.5f;
    g.Text(ui::FONT_NORMAL, tx, ty, title, ui::WithAlpha(0xFFFFFFFF, alpha), ui::TEXT_SHADOW);

    if (g_live) {
        float pillW = g.TextWidth(ui::FONT_SMALL, liveTag) + 10.0f * s;
        float pillH = g.LineHeight(ui::FONT_SMALL) + 2.0f * s;
        float px = tx + titleW + 8.0f * s;
        float py = ty + (line1H - pillH) * 0.5f;
        g.Rect(px, py, pillW, pillH, ui::WithAlpha((meta.colorArgb & 0x00FFFFFF) | 0x44000000, alpha));
        g.RectOutline(px, py, pillW, pillH, accent, 1.0f);
        g.Text(ui::FONT_SMALL, px + 5.0f * s, py + 1.0f * s, liveTag, accent, 0);
    }

    if (hasSub) {
        g.Text(ui::FONT_SMALL, tx, ty + line1H + 2.0f * s, subLine, ui::WithAlpha(ui::Argb(235, 206, 216, 232), alpha),
               ui::TEXT_SHADOW);
    }
}

}  // namespace coop::radio_hud
