// Procedural 2x-supersampled (256x256 -> 128x128) GTA San Andreas radio station logo medallions.
// Each station gets an authentic full-color emblem with custom palette, graphic motif, and TrueType typography
// inspired by GTA San Andreas's official station branding.
#include "features/radio/RadioLogos.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "shared/ui/renderer/Renderer.h"

namespace coop::radio_logos {

namespace {

constexpr int kHi = 256;
constexpr int kLo = 128;
constexpr float kCenter = (float)kHi * 0.5f;
constexpr float kRadius = 120.0f;
constexpr float kPi = 3.14159265359f;

struct Canvas {
    std::vector<uint32_t> px;
    Canvas() : px((size_t)kHi * kHi, 0) {}
};

inline uint32_t Pack(uint8_t a, uint8_t r, uint8_t g, uint8_t b) {
    return ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

inline uint32_t LerpColor(uint32_t c0, uint32_t c1, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    auto ch = [t](uint32_t a, uint32_t b, int shift) -> uint8_t {
        float v0 = (float)((a >> shift) & 0xFF);
        float v1 = (float)((b >> shift) & 0xFF);
        return (uint8_t)std::clamp((int)std::lrint(v0 + (v1 - v0) * t), 0, 255);
    };
    return Pack(ch(c0, c1, 24), ch(c0, c1, 16), ch(c0, c1, 8), ch(c0, c1, 0));
}

inline void BlendPixel(uint32_t& dst, uint32_t src, float extraAlpha = 1.0f) {
    float sa = ((float)((src >> 24) & 0xFF) / 255.0f) * std::clamp(extraAlpha, 0.0f, 1.0f);
    if (sa <= 0.001f) return;
    float da = (float)((dst >> 24) & 0xFF) / 255.0f;
    float outA = sa + da * (1.0f - sa);
    if (outA <= 0.001f) {
        dst = 0;
        return;
    }
    auto mix = [&](int shift) -> uint8_t {
        float sc = (float)((src >> shift) & 0xFF);
        float dc = (float)((dst >> shift) & 0xFF);
        float oc = (sc * sa + dc * da * (1.0f - sa)) / outA;
        return (uint8_t)std::clamp((int)std::lrint(oc), 0, 255);
    };
    dst = Pack((uint8_t)std::clamp((int)std::lrint(outA * 255.0f), 0, 255), mix(16), mix(8), mix(0));
}

void FillRadial(Canvas& c, uint32_t innerCol, uint32_t outerCol, float offX = 0.0f, float offY = -18.0f) {
    for (int y = 0; y < kHi; ++y) {
        for (int x = 0; x < kHi; ++x) {
            float dx = (float)x - (kCenter + offX);
            float dy = (float)y - (kCenter + offY);
            float t = std::clamp(std::sqrt(dx * dx + dy * dy) / (kRadius * 1.15f), 0.0f, 1.0f);
            c.px[(size_t)y * kHi + x] = LerpColor(innerCol, outerCol, t);
        }
    }
}

void FillLinearV(Canvas& c, uint32_t topCol, uint32_t botCol) {
    for (int y = 0; y < kHi; ++y) {
        float t = std::clamp(((float)y - (kCenter - kRadius)) / (2.0f * kRadius), 0.0f, 1.0f);
        uint32_t col = LerpColor(topCol, botCol, t);
        for (int x = 0; x < kHi; ++x) c.px[(size_t)y * kHi + x] = col;
    }
}

void FillRectAA(Canvas& c, float x0, float y0, float x1, float y1, uint32_t col, float radius = 0.0f) {
    int ix0 = std::max(0, (int)std::floor(x0 - 2.0f));
    int iy0 = std::max(0, (int)std::floor(y0 - 2.0f));
    int ix1 = std::min(kHi - 1, (int)std::ceil(x1 + 2.0f));
    int iy1 = std::min(kHi - 1, (int)std::ceil(y1 + 2.0f));
    float cx = 0.5f * (x0 + x1), cy = 0.5f * (y0 + y1);
    float hx = std::max(0.5f * (x1 - x0) - radius, 0.0f);
    float hy = std::max(0.5f * (y1 - y0) - radius, 0.0f);
    for (int y = iy0; y <= iy1; ++y) {
        for (int x = ix0; x <= ix1; ++x) {
            float qx = std::fabs((float)x - cx) - hx;
            float qy = std::fabs((float)y - cy) - hy;
            float dist = std::sqrt(std::max(qx, 0.0f) * std::max(qx, 0.0f) + std::max(qy, 0.0f) * std::max(qy, 0.0f)) +
                         std::min(std::max(qx, qy), 0.0f) - radius;
            float cov = std::clamp(0.5f - dist, 0.0f, 1.0f);
            if (cov > 0.0f) BlendPixel(c.px[(size_t)y * kHi + x], col, cov);
        }
    }
}

void FillDiscAA(Canvas& c, float cx, float cy, float r, uint32_t col) {
    int ix0 = std::max(0, (int)std::floor(cx - r - 2.0f));
    int iy0 = std::max(0, (int)std::floor(cy - r - 2.0f));
    int ix1 = std::min(kHi - 1, (int)std::ceil(cx + r + 2.0f));
    int iy1 = std::min(kHi - 1, (int)std::ceil(cy + r + 2.0f));
    for (int y = iy0; y <= iy1; ++y) {
        for (int x = ix0; x <= ix1; ++x) {
            float d = std::sqrt(((float)x - cx) * ((float)x - cx) + ((float)y - cy) * ((float)y - cy));
            float cov = std::clamp(r + 0.5f - d, 0.0f, 1.0f);
            if (cov > 0.0f) BlendPixel(c.px[(size_t)y * kHi + x], col, cov);
        }
    }
}

void StrokeRingAA(Canvas& c, float cx, float cy, float r, float thickness, uint32_t col) {
    float half = thickness * 0.5f;
    int ix0 = std::max(0, (int)std::floor(cx - r - half - 2.0f));
    int iy0 = std::max(0, (int)std::floor(cy - r - half - 2.0f));
    int ix1 = std::min(kHi - 1, (int)std::ceil(cx + r + half + 2.0f));
    int iy1 = std::min(kHi - 1, (int)std::ceil(cy + r + half + 2.0f));
    for (int y = iy0; y <= iy1; ++y) {
        for (int x = ix0; x <= ix1; ++x) {
            float d = std::sqrt(((float)x - cx) * ((float)x - cx) + ((float)y - cy) * ((float)y - cy));
            float cov = std::clamp(half + 0.5f - std::fabs(d - r), 0.0f, 1.0f);
            if (cov > 0.0f) BlendPixel(c.px[(size_t)y * kHi + x], col, cov);
        }
    }
}

void DrawSegmentAA(Canvas& c, float x0, float y0, float x1, float y1, float thickness, uint32_t col) {
    float half = thickness * 0.5f;
    int ix0 = std::max(0, (int)std::floor(std::min(x0, x1) - half - 2.0f));
    int iy0 = std::max(0, (int)std::floor(std::min(y0, y1) - half - 2.0f));
    int ix1 = std::min(kHi - 1, (int)std::ceil(std::max(x0, x1) + half + 2.0f));
    int iy1 = std::min(kHi - 1, (int)std::ceil(std::max(y0, y1) + half + 2.0f));
    float vx = x1 - x0, vy = y1 - y0;
    float len2 = vx * vx + vy * vy;
    if (len2 < 1e-4f) return;
    for (int y = iy0; y <= iy1; ++y) {
        for (int x = ix0; x <= ix1; ++x) {
            float t = std::clamp((((float)x - x0) * vx + ((float)y - y0) * vy) / len2, 0.0f, 1.0f);
            float px = x0 + vx * t, py = y0 + vy * t;
            float d = std::sqrt(((float)x - px) * ((float)x - px) + ((float)y - py) * ((float)y - py));
            float cov = std::clamp(half + 0.5f - d, 0.0f, 1.0f);
            if (cov > 0.0f) BlendPixel(c.px[(size_t)y * kHi + x], col, cov);
        }
    }
}

void DrawStar5(Canvas& c, float cx, float cy, float rOuter, float rInner, uint32_t col) {
    int ix0 = std::max(0, (int)std::floor(cx - rOuter - 2.0f));
    int iy0 = std::max(0, (int)std::floor(cy - rOuter - 2.0f));
    int ix1 = std::min(kHi - 1, (int)std::ceil(cx + rOuter + 2.0f));
    int iy1 = std::min(kHi - 1, (int)std::ceil(cy + rOuter + 2.0f));
    float vx[10], vy[10];
    for (int i = 0; i < 10; ++i) {
        float a = -kPi * 0.5f + (float)i * (kPi / 5.0f);
        float r = (i & 1) ? rInner : rOuter;
        vx[i] = cx + std::cos(a) * r;
        vy[i] = cy + std::sin(a) * r;
    }
    for (int y = iy0; y <= iy1; ++y) {
        for (int x = ix0; x <= ix1; ++x) {
            bool inside = false;
            float px = (float)x + 0.5f, py = (float)y + 0.5f;
            for (int i = 0, j = 9; i < 10; j = i++) {
                if (((vy[i] > py) != (vy[j] > py)) &&
                    (px < (vx[j] - vx[i]) * (py - vy[i]) / (vy[j] - vy[i] + 1e-6f) + vx[i])) {
                    inside = !inside;
                }
            }
            if (inside) BlendPixel(c.px[(size_t)y * kHi + x], col);
        }
    }
}

// Renders crisp TrueType text via GDI into a temporary mask DIB, then composites with outline/shadow onto Canvas.
void DrawTextCentered(Canvas& c, const wchar_t* text, const wchar_t* face, int heightPx, int weight, bool italic,
                      float cx, float cy, uint32_t fillCol, uint32_t outlineCol = 0xD8000000, int outlineRad = 3,
                      float tiltDeg = 0.0f) {
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = kHi;
    bi.bmiHeader.biHeight = -kHi;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(dc);
        return;
    }
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    memset(bits, 0, (size_t)kHi * kHi * 4);

    int escapement = (int)std::lrint(tiltDeg * 10.0f);
    HFONT font = ::CreateFontW(-heightPx, 0, escapement, escapement, weight, italic ? TRUE : FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                               DEFAULT_PITCH | FF_DONTCARE, face);
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));

    SIZE sz{};
    int len = (int)wcslen(text);
    GetTextExtentPoint32W(dc, text, len, &sz);

    // For tilted text, offset along rotated baseline so visual center lands on (cx, cy).
    float rad = -tiltDeg * kPi / 180.0f;
    float ox = -0.5f * (float)sz.cx, oy = -0.5f * (float)sz.cy;
    float tx = cx + ox * std::cos(rad) - oy * std::sin(rad);
    float ty = cy + ox * std::sin(rad) + oy * std::cos(rad);
    TextOutW(dc, (int)std::lrint(tx), (int)std::lrint(ty), text, len);
    GdiFlush();

    const uint32_t* mask = (const uint32_t*)bits;

    // 1. Soft outline / drop shadow pass
    if ((outlineCol >> 24) > 0 && outlineRad > 0) {
        std::vector<uint8_t> dilated((size_t)kHi * kHi, 0);
        for (int y = 0; y < kHi; ++y) {
            for (int x = 0; x < kHi; ++x) {
                uint8_t a = (uint8_t)(mask[(size_t)y * kHi + x] & 0xFF);
                if (a == 0) continue;
                for (int dy = -outlineRad; dy <= outlineRad; ++dy) {
                    int ny = y + dy;
                    if (ny < 0 || ny >= kHi) continue;
                    for (int dx = -outlineRad; dx <= outlineRad; ++dx) {
                        if (dx * dx + dy * dy > outlineRad * outlineRad + 1) continue;
                        int nx = x + dx;
                        if (nx < 0 || nx >= kHi) continue;
                        uint8_t& d = dilated[(size_t)ny * kHi + nx];
                        if (a > d) d = a;
                    }
                }
            }
        }
        for (int i = 0; i < kHi * kHi; ++i) {
            if (dilated[(size_t)i]) {
                BlendPixel(c.px[(size_t)i], outlineCol, (float)dilated[(size_t)i] / 255.0f);
            }
        }
    }

    // 2. Crisp fill pass
    for (int i = 0; i < kHi * kHi; ++i) {
        uint8_t a = (uint8_t)(mask[(size_t)i] & 0xFF);
        if (a) BlendPixel(c.px[(size_t)i], fillCol, (float)a / 255.0f);
    }

    SelectObject(dc, oldFont);
    DeleteObject(font);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

// Finishes a medallion with subtle top gloss, crisp rim ring, and smooth circular alpha mask.
void FinishMedallion(Canvas& c, uint32_t rimCol) {
    // Subtle top specular arc for depth (not overly glossy)
    for (int y = 0; y < kHi; ++y) {
        for (int x = 0; x < kHi; ++x) {
            float dx = (float)x - kCenter;
            float dy = (float)y - kCenter;
            float d = std::sqrt(dx * dx + dy * dy);
            if (d < kRadius - 3.0f && dy < -8.0f) {
                float gloss = std::clamp((-dy - 8.0f) / (kRadius * 0.9f), 0.0f, 1.0f);
                gloss = gloss * gloss * 0.14f;
                BlendPixel(c.px[(size_t)y * kHi + x], 0xFFFFFFFF, gloss);
            }
        }
    }
    // Crisp dark outer edge + colored metallic inner rim
    StrokeRingAA(c, kCenter, kCenter, kRadius - 2.0f, 5.0f, 0xE0080A0E);
    StrokeRingAA(c, kCenter, kCenter, kRadius - 6.0f, 4.0f, rimCol);

    // Circular anti-aliased alpha clip
    for (int y = 0; y < kHi; ++y) {
        for (int x = 0; x < kHi; ++x) {
            float dx = (float)x - kCenter;
            float dy = (float)y - kCenter;
            float d = std::sqrt(dx * dx + dy * dy);
            float cov = std::clamp(kRadius + 0.5f - d, 0.0f, 1.0f);
            uint32_t& p = c.px[(size_t)y * kHi + x];
            uint32_t a = (uint32_t)std::lrint((float)((p >> 24) & 0xFF) * cov);
            p = (p & 0x00FFFFFFu) | (a << 24);
        }
    }
}

// 2x2 box-filter downsample (256x256 -> 128x128) with premultiplied-alpha weighting to avoid dark halos.
std::vector<uint32_t> Downsample(const Canvas& c) {
    std::vector<uint32_t> out((size_t)kLo * kLo, 0);
    for (int y = 0; y < kLo; ++y) {
        for (int x = 0; x < kLo; ++x) {
            float sa = 0, sr = 0, sg = 0, sb = 0;
            for (int dy = 0; dy < 2; ++dy) {
                for (int dx = 0; dx < 2; ++dx) {
                    uint32_t p = c.px[(size_t)(y * 2 + dy) * kHi + (x * 2 + dx)];
                    float a = (float)((p >> 24) & 0xFF) / 255.0f;
                    sa += a;
                    sr += (float)((p >> 16) & 0xFF) * a;
                    sg += (float)((p >> 8) & 0xFF) * a;
                    sb += (float)(p & 0xFF) * a;
                }
            }
            float outA = sa * 0.25f;
            if (outA <= 0.001f) {
                out[(size_t)y * kLo + x] = 0;
            } else {
                uint8_t a = (uint8_t)std::clamp((int)std::lrint(outA * 255.0f), 0, 255);
                uint8_t r = (uint8_t)std::clamp((int)std::lrint(sr / sa), 0, 255);
                uint8_t g = (uint8_t)std::clamp((int)std::lrint(sg / sa), 0, 255);
                uint8_t b = (uint8_t)std::clamp((int)std::lrint(sb / sa), 0, 255);
                out[(size_t)y * kLo + x] = Pack(a, r, g, b);
            }
        }
    }
    return out;
}

Canvas BuildStationLogo(int station) {
    Canvas c;
    switch (station) {
        case 0: {  // Emergency / Police Scanner
            FillRadial(c, 0xFF1A3A6A, 0xFF0A1424);
            DrawStar5(c, kCenter, kCenter - 4.0f, 66.0f, 28.0f, 0x443B82F6);
            StrokeRingAA(c, kCenter, kCenter, 88.0f, 4.0f, 0x99FACC15);
            DrawTextCentered(c, L"LSPD", L"Impact", 54, FW_BOLD, false, kCenter, kCenter - 8.0f, 0xFFF8FAFC, 0xE0000000, 4);
            DrawTextCentered(c, L"DISPATCH", L"Arial", 22, FW_BOLD, false, kCenter, kCenter + 38.0f, 0xFFFACC15, 0xD0000000, 2);
            FinishMedallion(c, 0xFF60A5FA);
            break;
        }
        case 1: {  // Playback FM — Classic East Coast Hip-Hop (black & gold boombox/cassette vibe)
            FillRadial(c, 0xFF2B2418, 0xFF0E0C0A);
            // Subtle gold cassette spool rings behind typography
            StrokeRingAA(c, kCenter - 46.0f, kCenter + 4.0f, 34.0f, 5.0f, 0x45F5C542);
            StrokeRingAA(c, kCenter + 46.0f, kCenter + 4.0f, 34.0f, 5.0f, 0x45F5C542);
            FillRectAA(c, 36.0f, 82.0f, 220.0f, 146.0f, 0xEE14110C, 12.0f);
            FillRectAA(c, 36.0f, 82.0f, 220.0f, 88.0f, 0xFFF5C542, 3.0f);
            DrawTextCentered(c, L"PLAYBACK", L"Impact", 46, FW_BOLD, true, kCenter, 118.0f, 0xFFF5C542, 0xF0000000, 4, 4.0f);
            FillRectAA(c, 92.0f, 152.0f, 164.0f, 192.0f, 0xFFF5C542, 16.0f);
            DrawTextCentered(c, L"FM", L"Impact", 32, FW_BOLD, false, kCenter, 173.0f, 0xFF14110C, 0x00000000, 0);
            FinishMedallion(c, 0xFFF5C542);
            break;
        }
        case 2: {  // K-Rose — Country Western (warm crimson/burgundy crest, cream serif & gold star)
            FillRadial(c, 0xFF8C2132, 0xFF330A12);
            StrokeRingAA(c, kCenter, kCenter, 98.0f, 3.0f, 0xB8F5D0A9);
            StrokeRingAA(c, kCenter, kCenter, 89.0f, 2.0f, 0x70F5D0A9);
            DrawStar5(c, kCenter, 66.0f, 22.0f, 9.0f, 0xFFF5C97B);
            DrawTextCentered(c, L"K·ROSE", L"Georgia", 52, FW_BOLD, false, kCenter, 132.0f, 0xFFFFF4E6, 0xE824060B, 4);
            DrawTextCentered(c, L"COUNTRY", L"Georgia", 20, FW_BOLD, false, kCenter, 178.0f, 0xFFF5C97B, 0xC024060B, 2);
            FinishMedallion(c, 0xFFE87A8A);
            break;
        }
        case 3: {  // K-DST — Classic Rock "The Dust" (70s desert sunset + rays)
            FillLinearV(c, 0xFFF59E0B, 0xFF7C2D12);
            // Stylized 70s sunbeams radiating from horizon
            for (int i = 0; i < 12; ++i) {
                float a = -kPi + (float)i * (kPi / 11.0f);
                DrawSegmentAA(c, kCenter, 155.0f, kCenter + std::cos(a) * 140.0f, 155.0f + std::sin(a) * 140.0f, 7.0f,
                              0x2CFFFBEB);
            }
            FillDiscAA(c, kCenter, 148.0f, 52.0f, 0x55FDE68A);
            FillRectAA(c, 22.0f, 148.0f, 234.0f, 240.0f, 0xCC451A03);
            DrawTextCentered(c, L"K-DST", L"Impact", 66, FW_BOLD, true, kCenter, 116.0f, 0xFFFFFBEB, 0xF0451A03, 5);
            DrawTextCentered(c, L"THE DUST", L"Arial", 24, FW_BOLD, false, kCenter, 178.0f, 0xFFFCD34D, 0xD02A0E02, 3);
            FinishMedallion(c, 0xFFFB923C);
            break;
        }
        case 4: {  // Bounce FM — 70s/80s Funk & Disco (electric purple -> hot magenta glow)
            FillRadial(c, 0xFFD946EF, 0xFF3B0764, 0.0f, -12.0f);
            // Funky diagonal disco stripe + sparkle dots
            DrawSegmentAA(c, 32.0f, 196.0f, 224.0f, 64.0f, 26.0f, 0x30FDF4FF);
            DrawStar5(c, 66.0f, 72.0f, 14.0f, 5.0f, 0xDDFFF0FE);
            DrawStar5(c, 196.0f, 174.0f, 12.0f, 4.5f, 0xDDFDE047);
            DrawTextCentered(c, L"BOUNCE", L"Impact", 52, FW_BOLD, true, kCenter, 114.0f, 0xFFFFFFFF, 0xF0581C87, 5, 5.0f);
            FillDiscAA(c, kCenter, 176.0f, 26.0f, 0xFFFEF08A);
            DrawTextCentered(c, L"FM", L"Impact", 30, FW_BOLD, false, kCenter, 176.0f, 0xFF581C87, 0x00000000, 0);
            FinishMedallion(c, 0xFFE879F9);
            break;
        }
        case 5: {  // SF-UR — San Fierro Underground House (midnight navy + electric cyan club bars)
            FillRadial(c, 0xFF0F2942, 0xFF050D18);
            DrawSegmentAA(c, 24.0f, 172.0f, 232.0f, 94.0f, 12.0f, 0x3538BDF8);
            // Crisp cyan club equalizer bars across bottom
            const float eqH[7] = {24.0f, 44.0f, 34.0f, 54.0f, 40.0f, 48.0f, 22.0f};
            for (int i = 0; i < 7; ++i) {
                float bx = 66.0f + (float)i * 19.0f;
                FillRectAA(c, bx, 192.0f - eqH[i], bx + 11.0f, 192.0f, 0xBB38BDF8, 4.0f);
            }
            DrawTextCentered(c, L"SF-UR", L"Bahnschrift", 64, FW_BOLD, false, kCenter, 108.0f, 0xFFE0F2FE, 0xF00369A1, 4);
            FinishMedallion(c, 0xFF38BDF8);
            break;
        }
        case 6: {  // Radio Los Santos — West Coast Hip-Hop (Grove Street green & gold emblem)
            FillRadial(c, 0xFF166534, 0xFF052E16);
            StrokeRingAA(c, kCenter, kCenter, 97.0f, 4.0f, 0xCCFACC15);
            FillRectAA(c, 42.0f, 152.0f, 214.0f, 186.0f, 0xDD052E16, 12.0f);
            DrawTextCentered(c, L"RLS", L"Georgia", 76, FW_BOLD, false, kCenter, 106.0f, 0xFFFDE047, 0xF0021A0B, 5);
            DrawTextCentered(c, L"LOS SANTOS", L"Impact", 25, FW_BOLD, false, kCenter, 170.0f, 0xFFDCFCE7, 0xD0000000, 2);
            FinishMedallion(c, 0xFF4ADE80);
            break;
        }
        case 7: {  // Radio X — 90s Grunge / Alternative Rock (charcoal & crimson slashed giant X)
            FillRadial(c, 0xFF271316, 0xFF0B090A);
            // Iconic huge crimson & white grunge X slash
            DrawSegmentAA(c, 58.0f, 64.0f, 198.0f, 198.0f, 34.0f, 0xFFDC2626);
            DrawSegmentAA(c, 198.0f, 64.0f, 58.0f, 198.0f, 34.0f, 0xFFDC2626);
            DrawSegmentAA(c, 64.0f, 70.0f, 192.0f, 192.0f, 14.0f, 0xFFFEE2E2);
            DrawSegmentAA(c, 192.0f, 70.0f, 64.0f, 192.0f, 14.0f, 0xFFFEE2E2);
            FillRectAA(c, 56.0f, 108.0f, 200.0f, 148.0f, 0xEE0B090A, 6.0f);
            DrawTextCentered(c, L"RADIO X", L"Impact", 38, FW_BOLD, false, kCenter, 128.0f, 0xFFFFFFFF, 0xE0000000, 3);
            FinishMedallion(c, 0xFFEF4444);
            break;
        }
        case 8: {  // CSR 103.9 — New Jack Swing / 90s R&B (sleek violet & gold frequency pill)
            FillRadial(c, 0xFF5B21B6, 0xFF1E1038);
            StrokeRingAA(c, kCenter, kCenter, 94.0f, 3.0f, 0x77FDE047);
            DrawTextCentered(c, L"CSR", L"Impact", 72, FW_BOLD, true, kCenter, 104.0f, 0xFFF5F3FF, 0xE81E1038, 5);
            FillRectAA(c, 68.0f, 148.0f, 188.0f, 190.0f, 0xFFFACC15, 18.0f);
            DrawTextCentered(c, L"103.9", L"Impact", 32, FW_BOLD, false, kCenter, 170.0f, 0xFF1E1038, 0x00000000, 0);
            FinishMedallion(c, 0xFFA78BFA);
            break;
        }
        case 9: {  // K-JAH West — Reggae & Dub (authentic Rasta Red / Gold / Green horizontal tri-band!)
            for (int y = 0; y < kHi; ++y) {
                uint32_t col = (y < 92) ? 0xFFDC2626 : (y < 164) ? 0xFFFACC15 : 0xFF16A34A;
                for (int x = 0; x < kHi; ++x) c.px[(size_t)y * kHi + x] = col;
            }
            // Subtle dark vignette at edges so the tri-band feels rich, not flat
            for (int y = 0; y < kHi; ++y) {
                for (int x = 0; x < kHi; ++x) {
                    float d = std::sqrt(((float)x - kCenter) * ((float)x - kCenter) + ((float)y - kCenter) * ((float)y - kCenter));
                    float vig = std::clamp((d - 60.0f) / 80.0f, 0.0f, 1.0f) * 0.42f;
                    BlendPixel(c.px[(size_t)y * kHi + x], 0xFF000000, vig);
                }
            }
            DrawTextCentered(c, L"K-JAH", L"Impact", 64, FW_BOLD, false, kCenter, 114.0f, 0xFFFFFFFF, 0xFF0A0A0A, 6);
            FillRectAA(c, 74.0f, 156.0f, 182.0f, 188.0f, 0xE00A0A0A, 10.0f);
            DrawTextCentered(c, L"WEST", L"Impact", 26, FW_BOLD, false, kCenter, 173.0f, 0xFFFACC15, 0x00000000, 0);
            FinishMedallion(c, 0xFFFACC15);
            break;
        }
        case 10: {  // Master Sounds 98.3 — Classic Soul / Rare Groove (realistic vinyl record + warm orange label)
            FillRadial(c, 0xFF26221F, 0xFF0C0B0A);
            // Concentric vinyl grooves
            for (float r = 64.0f; r <= 108.0f; r += 7.0f) {
                StrokeRingAA(c, kCenter, kCenter, r, 1.8f, 0x32FFFFFF);
            }
            // Warm ochre/orange vintage 45-RPM center label
            FillDiscAA(c, kCenter, kCenter, 58.0f, 0xFFEA580C);
            StrokeRingAA(c, kCenter, kCenter, 54.0f, 2.5f, 0xAAFEF3C7);
            DrawTextCentered(c, L"98.3", L"Impact", 46, FW_BOLD, false, kCenter, 114.0f, 0xFFFFFBEB, 0xD0431407, 3);
            DrawTextCentered(c, L"MASTER", L"Arial", 19, FW_BOLD, false, kCenter, 152.0f, 0xFFFEF3C7, 0xC0431407, 2);
            FillDiscAA(c, kCenter, kCenter - 36.0f, 5.0f, 0xFF14110F);  // vinyl spindle hint
            FinishMedallion(c, 0xFFFB923C);
            break;
        }
        case 11: {  // WCTR — West Coast Talk Radio (news desk navy/crimson broadcast plate + ON AIR dot)
            FillRadial(c, 0xFF1E3A5F, 0xFF0B1526);
            FillRectAA(c, 16.0f, 146.0f, 240.0f, 210.0f, 0xFF991B1B);
            FillRectAA(c, 16.0f, 142.0f, 240.0f, 148.0f, 0xFFF8FAFC);
            DrawTextCentered(c, L"WCTR", L"Impact", 62, FW_BOLD, false, kCenter, 102.0f, 0xFFFFFFFF, 0xE0050A14, 4);
            FillDiscAA(c, 74.0f, 174.0f, 9.0f, 0xFFFF4D4D);
            DrawTextCentered(c, L"ON AIR", L"Arial", 24, FW_BOLD, false, 140.0f, 174.0f, 0xFFF8FAFC, 0xB0000000, 2);
            FinishMedallion(c, 0xFF94A3B8);
            break;
        }
        case 12: {  // User Track Player — Sleek brushed gunmetal + electric cyan waveform & USER badge
            FillRadial(c, 0xFF163240, 0xFF0A141A);
            // Crisp cyan waveform bars
            const float wf[9] = {20.0f, 42.0f, 68.0f, 48.0f, 80.0f, 56.0f, 70.0f, 38.0f, 22.0f};
            for (int i = 0; i < 9; ++i) {
                float bx = 56.0f + (float)i * 17.0f;
                float hh = wf[i] * 0.5f;
                FillRectAA(c, bx, 102.0f - hh, bx + 9.0f, 102.0f + hh, 0xFF22D3EE, 4.5f);
            }
            FillRectAA(c, 58.0f, 152.0f, 198.0f, 192.0f, 0xEE082F49, 14.0f);
            DrawTextCentered(c, L"USER", L"Impact", 32, FW_BOLD, false, kCenter, 172.0f, 0xFFE0F2FE, 0x00000000, 0);
            FinishMedallion(c, 0xFF22D3EE);
            break;
        }
        case 13:
        default: {  // Radio Off — Clean minimalist matte charcoal + crisp power-off icon
            FillRadial(c, 0xFF272A30, 0xFF121417);
            // Open power ring (270 degrees with gap at top)
            for (int y = 0; y < kHi; ++y) {
                for (int x = 0; x < kHi; ++x) {
                    float dx = (float)x - kCenter, dy = (float)y - (kCenter + 4.0f);
                    float d = std::sqrt(dx * dx + dy * dy);
                    float ang = std::atan2(dy, dx);  // -pi/2 is top
                    float topDiff = std::fabs(ang + kPi * 0.5f);
                    if (topDiff > 0.55f) {
                        float cov = std::clamp(8.5f - std::fabs(d - 46.0f), 0.0f, 1.0f);
                        if (cov > 0.0f) BlendPixel(c.px[(size_t)y * kHi + x], 0xFFD4D4D8, cov);
                    }
                }
            }
            DrawSegmentAA(c, kCenter, 62.0f, kCenter, 118.0f, 16.0f, 0xFFEF4444);
            FinishMedallion(c, 0xFF71717A);
            break;
        }
    }
    return c;
}

bool g_init = false;

}  // namespace

int SpriteId(int8_t station) {
    if (station < 0 || station > 13) station = 13;
    return kSpriteBase + (int)station;
}

void Init() {
    if (g_init) return;
    g_init = true;
    auto& gfx = ui::Gfx();
    for (int i = 0; i <= 13; ++i) {
        Canvas hi = BuildStationLogo(i);
        std::vector<uint32_t> lo = Downsample(hi);
        gfx.SetSprite(kSpriteBase + i, kLo, kLo, lo.data());
    }
}

}  // namespace coop::radio_logos
