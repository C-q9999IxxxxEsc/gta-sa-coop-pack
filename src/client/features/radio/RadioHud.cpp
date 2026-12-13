#include "features/radio/RadioHud.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "common/lib/util/Util.h"
#include "features/radio/RadioCatalog.h"
#include "features/radio/RadioLogos.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"
#include "shared/ui/chat/Chat.h"
#include "shared/ui/input/Input.h"
#include "shared/ui/renderer/Renderer.h"

namespace coop::radio_hud {

namespace {
constexpr uint64_t kFadeInMs = 160;
constexpr uint64_t kFadeOutMs = 420;
constexpr uint64_t kWheelFadeMs = 130;
constexpr uintptr_t kCutsceneRunning = 0xB5F851;
constexpr float kPi = 3.14159265359f;
constexpr float kTwoPi = 6.28318530718f;

// 13 stations arranged clockwise starting with Radio Off (13) at 6 o'clock (bottom).
constexpr int8_t kWheelStations[13] = {13, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

// ---- Top-center popup state
int8_t g_station = 13;
std::string g_subtitle;
bool g_live = false;
int g_popupVolPct = 100;
bool g_popupShowVol = false;
uint64_t g_showMs = 0;
uint64_t g_holdMs = 3200;
bool g_visible = false;

// ---- TAB Radio Wheel state
bool g_wheelOpen = false;
bool g_wheelOwnsMouse = false;
uint64_t g_wheelOpenMs = 0;
int8_t g_wheelHover = 13;
float g_wheelVis = 0.0f;  // smooth 0..1 animation alpha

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

std::string StationDisplayName(int8_t st) {
    if (st == 13) return TR("Радио выкл.", "Radio Off");
    if (st == 12) return TR("Своя музыка", "User Track Player");
    return std::string(radio_catalog::GetStation(st).name);
}

void ReleaseWheelResources() {
    if (g_wheelOwnsMouse) {
        ui::In().SetMouseCapture(false);
        g_wheelOwnsMouse = false;
    }
    if (game::CPad* pad = game::GetPad(0)) {
        pad->bDisablePlayerDisplayVitalStats = 0;
    }
    g_wheelOpen = false;
}

void RenderPopup() {
    if (!g_visible || !Cfg().radioPopup) return;
    if (g_wheelOpen || g_wheelVis > 0.05f) return;  // hide top card while center wheel is displayed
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

    std::string title = StationDisplayName(g_station);
    bool hasSub = !g_subtitle.empty();
    bool showVol = g_popupShowVol || (g_station != 13 && g_popupVolPct != 100);

    float accentW = 4.0f * s;
    float padX = 12.0f * s;
    float padY = 9.0f * s;
    float logoSz = (hasSub || showVol ? 44.0f : 34.0f) * s;
    float gap = 12.0f * s;
    float minCardW = 240.0f * s;
    float maxCardW = 440.0f * s;

    float titleH = g.LineHeight(ui::FONT_MENU);
    float subH = hasSub ? g.LineHeight(ui::FONT_SMALL) : 0.0f;
    float volRowH = showVol ? 11.0f * s : 0.0f;

    std::string liveTag = g_live ? "LIVE" : "";
    float liveW = g_live ? (g.TextWidth(ui::FONT_SMALL, liveTag) + 12.0f * s) : 0.0f;
    float liveGap = g_live ? 8.0f * s : 0.0f;

    char volStr[16] = {};
    float volTxtW = 0.0f;
    if (showVol) {
        snprintf(volStr, sizeof(volStr), "%d%%", g_popupVolPct);
        volTxtW = g.TextWidth(ui::FONT_SMALL, volStr) + 10.0f * s;
    }

    float titleW = g.TextWidth(ui::FONT_MENU, title) + liveW + liveGap + volTxtW;
    float subW = hasSub ? g.TextWidth(ui::FONT_SMALL, g_subtitle) : 0.0f;
    float textMaxW = std::max(titleW, subW);
    float cardW = std::clamp(accentW + padX + logoSz + gap + textMaxW + padX + 4.0f * s, minCardW, maxCardW);
    float availTextW = cardW - (accentW + padX + logoSz + gap + padX + 4.0f * s);

    float contentH = titleH + (hasSub ? (subH + 2.0f * s) : 0.0f) + (showVol ? (volRowH + 4.0f * s) : 0.0f);
    float cardH = std::max(logoSz, contentH) + padY * 2.0f;

    float x = (g.Width() - cardW) * 0.5f;
    float y = 26.0f * s + slide;

    uint32_t accent = ui::WithAlpha(meta.colorArgb, alpha);
    uint32_t bg = ui::WithAlpha(0xD8101319, alpha);
    uint32_t border = ui::WithAlpha(0x50FFFFFF, alpha);

    // Drop shadow + dark card + station accent bar
    g.Rect(x + 2.0f * s, y + 3.0f * s, cardW, cardH, ui::WithAlpha(0x66000000, alpha));
    g.Rect(x, y, cardW, cardH, bg);
    g.RectOutline(x, y, cardW, cardH, border, std::max(1.0f, 1.0f * s));
    g.Rect(x, y, accentW, cardH, accent);

    // Full-color 128x128 circular station medallion sprite
    float ix = x + accentW + padX;
    float iy = y + (cardH - logoSz) * 0.5f;
    g.Sprite(radio_logos::SpriteId(g_station), ix, iy, logoSz, logoSz, ui::WithAlpha(0xFFFFFFFF, alpha));

    // Station name + optional LIVE badge + optional volume %
    float tx = ix + logoSz + gap;
    float ty = y + (cardH - contentH) * 0.5f;
    std::string fitTitle = FitText(ui::FONT_MENU, title, std::max(availTextW - liveW - liveGap - volTxtW, 40.0f * s));
    g.Text(ui::FONT_MENU, tx, ty, fitTitle, ui::WithAlpha(0xFFF6F8FC, alpha), ui::TEXT_SHADOW);

    if (g_live) {
        float px = tx + g.TextWidth(ui::FONT_MENU, fitTitle) + liveGap;
        float ph = g.LineHeight(ui::FONT_SMALL) + 2.0f * s;
        float py = ty + (titleH - ph) * 0.5f;
        g.Rect(px, py, liveW, ph, ui::WithAlpha(0xDD22D3EE, alpha));
        g.Text(ui::FONT_SMALL, px + liveW * 0.5f, py + 1.0f * s, liveTag, ui::WithAlpha(0xFF0A1018, alpha), ui::TEXT_CENTER);
    }

    if (showVol) {
        uint32_t volCol = (g_popupVolPct == 0)     ? 0xFF94A3B8
                          : (g_popupVolPct > 100)  ? 0xFFF59E0B
                                                   : 0xFFE2E8F0;
        g.Text(ui::FONT_SMALL, x + cardW - padX, ty + (titleH - g.LineHeight(ui::FONT_SMALL)) * 0.5f, volStr,
               ui::WithAlpha(volCol, alpha), ui::TEXT_RIGHT | ui::TEXT_SHADOW);
    }

    float nextY = ty + titleH + 2.0f * s;
    if (hasSub) {
        std::string fitSub = FitText(ui::FONT_SMALL, g_subtitle, std::max(availTextW, 40.0f * s));
        g.Text(ui::FONT_SMALL, tx, nextY, fitSub, ui::WithAlpha(0xFFC8D0DC, alpha), ui::TEXT_SHADOW);
        nextY += subH + 4.0f * s;
    }

    if (showVol) {
        float barW = std::max(availTextW, 60.0f * s);
        float barH = 4.5f * s;
        float barY = nextY + 2.0f * s;
        g.Rect(tx, barY, barW, barH, ui::WithAlpha(0x40FFFFFF, alpha));
        float frac = std::clamp((float)g_popupVolPct / 130.0f, 0.0f, 1.0f);
        uint32_t barCol = (g_popupVolPct > 100) ? 0xFFF59E0B : meta.colorArgb;
        if (frac > 0.001f) {
            g.Rect(tx, barY, barW * frac, barH, ui::WithAlpha(barCol, alpha));
        }
        // Subtle 100% notch marker
        float markX = tx + barW * (100.0f / 130.0f);
        g.Rect(markX, barY - 1.0f * s, std::max(1.0f, 1.5f * s), barH + 2.0f * s, ui::WithAlpha(0xCCFFFFFF, alpha));
    }
}

void RenderWheel(const WheelContext& ctx, float alpha) {
    if (alpha <= 0.01f) return;
    auto& g = ui::Gfx();
    float s = g.Scale();
    float cx = g.Width() * 0.5f;
    float cy = g.Height() * 0.5f;

    float scaleAnim = 0.90f + 0.10f * alpha;
    float rOuter = 232.0f * s * scaleAnim;
    float rInner = 114.0f * s * scaleAnim;
    float rIconRing = 0.5f * (rOuter + rInner);
    float rVolIn = rInner - 9.0f * s * scaleAnim;
    float rVolOut = rInner - 3.0f * s * scaleAnim;
    float rHub = rVolIn - 4.0f * s * scaleAnim;

    const float sectorSpan = kTwoPi / 13.0f;
    const float gapAngle = 0.018f;

    // 1. Soft dark outer halo + translucent ring backdrop
    g.Circle(cx, cy, rOuter + 10.0f * s, ui::WithAlpha(0x52000000, alpha), 64);

    // 2. 13 station wedges around the ring
    for (int i = 0; i < 13; ++i) {
        int8_t st = kWheelStations[i];
        const auto& meta = radio_catalog::GetStation(st);
        float aCenter = kPi * 0.5f + (float)i * sectorSpan;
        float a0 = aCenter - sectorSpan * 0.5f + gapAngle * 0.5f;
        float a1 = aCenter + sectorSpan * 0.5f - gapAngle * 0.5f;

        bool isHover = (st == g_wheelHover);
        bool isCurrent = (st == ctx.activeStation);

        uint32_t wedgeCol = isHover     ? ui::WithAlpha(meta.colorArgb, alpha * 0.34f)
                            : isCurrent ? ui::WithAlpha(meta.colorArgb, alpha * 0.16f)
                                        : ui::WithAlpha(0xB80E121A, alpha);
        g.RingSector(cx, cy, rInner, rOuter, a0, a1, wedgeCol, 14);

        // Outer rim highlight on hovered / active slice
        if (isHover || isCurrent) {
            float rimIn = rOuter - (isHover ? 5.0f : 2.5f) * s;
            uint32_t rimCol = ui::WithAlpha(meta.colorArgb, alpha * (isHover ? 0.95f : 0.55f));
            g.RingSector(cx, cy, rimIn, rOuter, a0, a1, rimCol, 14);
        }

        // Station 128x128 full-color medallion icon
        float iconSz = (isHover ? 60.0f : 48.0f) * s * scaleAnim;
        float ix = cx + std::cos(aCenter) * rIconRing - iconSz * 0.5f;
        float iy = cy + std::sin(aCenter) * rIconRing - iconSz * 0.5f;
        float iconAlpha = isHover ? alpha : alpha * (isCurrent ? 0.95f : 0.78f);
        g.Sprite(radio_logos::SpriteId(st), ix, iy, iconSz, iconSz, ui::WithAlpha(0xFFFFFFFF, iconAlpha));
    }

    // 3. Center frosted hub
    g.Circle(cx, cy, rHub, ui::WithAlpha(0xE00B0E14, alpha), 56);

    // 4. Circular Volume Arc around the hub (0% -> 130%, bottom-left to bottom-right 270 deg sweep)
    const float volStart = kPi * 0.75f;  // 7:30 o'clock
    const float volSweep = kPi * 1.50f;  // 270 degrees clockwise to 4:30 o'clock
    g.RingSector(cx, cy, rVolIn, rVolOut, volStart, volStart + volSweep, ui::WithAlpha(0x38FFFFFF, alpha), 40);

    float volFrac = std::clamp((float)ctx.volumePct / 130.0f, 0.0f, 1.0f);
    const auto& hovMeta = radio_catalog::GetStation(g_wheelHover);
    if (volFrac > 0.001f) {
        uint32_t volCol = (ctx.volumePct > 100) ? 0xFFF59E0B : hovMeta.colorArgb;
        g.RingSector(cx, cy, rVolIn, rVolOut, volStart, volStart + volSweep * volFrac, ui::WithAlpha(volCol, alpha * 0.95f),
                     std::max(6, (int)(volFrac * 40.0f)));
    }
    // 100% nominal tick on the circular volume arc
    float nomAng = volStart + volSweep * (100.0f / 130.0f);
    g.Line(cx + std::cos(nomAng) * (rVolIn - 2.0f * s), cy + std::sin(nomAng) * (rVolIn - 2.0f * s),
           cx + std::cos(nomAng) * (rVolOut + 2.0f * s), cy + std::sin(nomAng) * (rVolOut + 2.0f * s),
           std::max(1.5f, 2.0f * s), ui::WithAlpha(0xDDFFFFFF, alpha));

    // 5. Center hub text: station name, song/genre, volume readout & scroll hint
    float hubTextW = rHub * 1.65f;
    std::string stName = FitText(ui::FONT_MENU, StationDisplayName(g_wheelHover), hubTextW);
    bool hoveringActive = (g_wheelHover == ctx.activeStation);
    std::string subLine;
    if (g_wheelHover == 13) {
        subLine = TR("Отключить радио", "Turn Radio Off");
    } else if (hoveringActive && !ctx.activeSong.empty()) {
        subLine = ctx.activeSong;
    } else {
        subLine = hovMeta.genre;
    }
    subLine = FitText(ui::FONT_SMALL, subLine, hubTextW);

    float nameH = g.LineHeight(ui::FONT_MENU);
    float subH = g.LineHeight(ui::FONT_SMALL);
    float baseY = cy - (nameH + subH + 34.0f * s) * 0.5f;

    g.Text(ui::FONT_MENU, cx, baseY, stName, ui::WithAlpha(hovMeta.colorArgb, alpha), ui::TEXT_CENTER | ui::TEXT_SHADOW);
    g.Text(ui::FONT_SMALL, cx, baseY + nameH + 3.0f * s, subLine, ui::WithAlpha(0xFFDCE3EE, alpha),
           ui::TEXT_CENTER | ui::TEXT_SHADOW);

    // Volume pill readout inside hub
    char volBuf[32];
    if (ctx.volumePct == 0) {
        snprintf(volBuf, sizeof(volBuf), "%s", TR("ЗВУК: ВЫКЛ", "VOL: MUTE"));
    } else {
        snprintf(volBuf, sizeof(volBuf), "%s %d%%", TR("ЗВУК", "VOL"), ctx.volumePct);
    }
    uint32_t volTxtCol = (ctx.volumePct == 0) ? 0xFF94A3B8 : (ctx.volumePct > 100) ? 0xFFF59E0B : 0xFFF8FAFC;
    g.Text(ui::FONT_MENU_SMALL, cx, baseY + nameH + subH + 14.0f * s, volBuf, ui::WithAlpha(volTxtCol, alpha),
           ui::TEXT_CENTER | ui::TEXT_SHADOW);

    const char* hint = ctx.canControl ? TR("Колёсико: громкость", "Scroll: Volume")
                                      : TR("Переключает водитель", "Driver controls radio");
    g.Text(ui::FONT_SMALL, cx, cy + rHub - subH - 12.0f * s, FitText(ui::FONT_SMALL, hint, hubTextW),
           ui::WithAlpha(0x99CBD5E1, alpha), ui::TEXT_CENTER | ui::TEXT_SHADOW);

    // 6. Subtle radial cursor dot so mouse aim inside the wheel feels crisp
    auto& st = ui::In().State();
    float dx = st.mouseX - cx, dy = st.mouseY - cy;
    float dist = std::sqrt(dx * dx + dy * dy);
    if (dist > 8.0f * s) {
        float clamped = std::min(dist, rOuter - 8.0f * s);
        float mx = cx + (dx / dist) * clamped;
        float my = cy + (dy / dist) * clamped;
        g.Circle(mx, my, 4.5f * s, ui::WithAlpha(0xEEFFFFFF, alpha), 16);
    }
}

}  // namespace

void InitIcons() { radio_logos::Init(); }

void Show(int8_t station, const std::string& subtitle, bool liveStream, uint32_t holdMs, int volumePct,
          bool showVolume) {
    if (station < 0 || station > 13) return;
    uint64_t now = NowMs();
    if (!g_visible || now - g_showMs > g_holdMs + kFadeOutMs) {
        g_showMs = now;
    } else if (now - g_showMs > kFadeInMs) {
        g_showMs = now - kFadeInMs;
    }
    g_station = station;
    g_subtitle = subtitle;
    g_live = liveStream;
    g_popupVolPct = std::clamp(volumePct, 0, 130);
    g_popupShowVol = showVolume;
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

bool WheelOpen() { return g_wheelOpen; }

void CloseWheel() {
    ReleaseWheelResources();
    g_wheelVis = 0.0f;
}

WheelOutput RenderAndUpdateWheel(const WheelContext& ctx) {
    WheelOutput out{};
    bool uiBlocked = !core::IsPlayerReady() || core::InterfaceHidden() || Cfg().cleanScreen || game::MenuActive() ||
                     game::Ref<uint8_t>(kCutsceneRunning) != 0 || ui::TheChat().IsOpen() || !game::IsForeground();
    bool otherMenuCaptured = !g_wheelOwnsMouse && (ui::In().MouseCaptured() || ui::In().KeyboardCaptured());
    bool tabDown = !uiBlocked && !otherMenuCaptured && ctx.canOpen && ((GetAsyncKeyState(VK_TAB) & 0x8000) != 0);
    // Avoid opening on Alt+Tab!
    if ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0) tabDown = false;

    if (tabDown && !g_wheelOpen) {
        g_wheelOpen = true;
        g_wheelOpenMs = NowMs();
        g_wheelHover = (ctx.activeStation >= 1 && ctx.activeStation <= 13) ? ctx.activeStation : 13;
        if (!ui::In().MouseCaptured()) {
            ui::In().SetMouseCapture(true);
            g_wheelOwnsMouse = true;
        }
    }

    if (g_wheelOpen) {
        // Keep GTA SA's green vital stats overlay suppressed while TAB holds the Radio Wheel.
        if (game::CPad* pad = game::GetPad(0)) {
            pad->bDisablePlayerDisplayVitalStats = 1;
        }

        auto& in = ui::In().State();
        float s = ui::Gfx().Scale();
        float cx = ui::Gfx().Width() * 0.5f;
        float cy = ui::Gfx().Height() * 0.5f;

        // Radial mouse selection outside the center deadzone
        float dx = in.mouseX - cx;
        float dy = in.mouseY - cy;
        float dist = std::sqrt(dx * dx + dy * dy);
        if (dist >= 36.0f * s) {
            float ang = std::atan2(dy, dx);  // -pi..+pi
            float rel = ang - (kPi * 0.5f - kTwoPi / 26.0f);
            while (rel < 0.0f) rel += kTwoPi;
            while (rel >= kTwoPi) rel -= kTwoPi;
            int idx = std::clamp((int)(rel / (kTwoPi / 13.0f)), 0, 12);
            g_wheelHover = kWheelStations[idx];
        }

        // Mouse wheel adjusts car stereo volume in 10% steps while TAB is held!
        if (in.wheel != 0 && ctx.canControl) {
            out.volumeDeltaPct = in.wheel * 10;
        }

        // Close on TAB release or LMB click (or if player exited car / UI opened).
        bool confirmClick = in.lmbPressed && ctx.canControl;
        if (!tabDown || confirmClick) {
            if (ctx.canControl && g_wheelHover >= 1 && g_wheelHover <= 13 && g_wheelHover != ctx.activeStation) {
                out.pickStation = g_wheelHover;
            }
            ReleaseWheelResources();
        }
    }

    // Smooth wheel open/close alpha animation
    if (g_wheelOpen) {
        uint64_t age = NowMs() - g_wheelOpenMs;
        g_wheelVis = std::min(1.0f, (float)age / (float)kWheelFadeMs);
    } else {
        g_wheelVis = std::max(0.0f, g_wheelVis - (1.0f / 8.0f));
    }
    if (g_wheelVis > 0.01f && !uiBlocked) {
        RenderWheel(ctx, g_wheelVis);
    }
    RenderPopup();
    return out;
}

}  // namespace coop::radio_hud
