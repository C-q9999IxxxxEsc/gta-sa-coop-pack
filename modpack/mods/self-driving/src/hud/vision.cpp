#include "vision.h"

#include <algorithm>
#include <cmath>

#include "driving/world_reader.h"
#include "game/game_sa.h"

namespace selfdrive {
namespace {

using planner::Mark;

struct Rgba {
    uint8_t r, g, b, a;
};

struct Style {
    uint32_t rgb;
    float alpha;
    float width;  // of lines, in pixels at 1080p
};

// By planner::Paint. Faint enough to see the road and traffic through it.
constexpr Style kStyles[] = {
    {0x5FE08A, .36f, 0.f},   // Drive
    {0xF2B441, .42f, 0.f},   // Brake
    {0x74A9FF, .42f, 0.f},   // Reverse
    {0xFFFFFF, .40f, 1.6f},  // Option
    {0xF0604F, .38f, 1.4f},  // Rejected
    {0xF59A3C, .80f, 2.0f},  // Actor
    {0xF59A3C, .45f, 1.6f},  // Forecast
    {0x74A9FF, .55f, 1.5f},  // Solid
};
static_assert(std::size(kStyles) == size_t(planner::Paint::Count));

struct Point {
    float x{}, y{}, depth{};
};

Point Between(const Point& a, const Point& b, float t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.depth + (b.depth - a.depth) * t};
}

bool Contains(const Point (&quad)[4], float x, float y) {
    bool left = false, right = false;
    for (int i = 0; i < 4; ++i) {
        const Point &a = quad[i], &b = quad[(i + 1) % 4];
        const float side = (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
        left |= side > 0.f;
        right |= side < 0.f;
    }
    return left != right;
}

struct Screen {
    float width, height, scale;
    Point car[6][4];  // the sides of our car's box
    int sides{};

    // Marks stay faint in front of the car we look at.
    void SetCar(const planner::Body& body) {
        const auto& [lo, hi] = body.bounds;
        Point corners[8];
        for (int i = 0; i < 8; ++i) {
            const float x = i & 1 ? hi.x : lo.x, y = i & 2 ? hi.y : lo.y, z = i & 4 ? hi.z : lo.z;
            const auto offset = body.right * x + body.forward * y + body.up * z;
            if (!Project(body.position + offset, corners[i])) return;
        }
        constexpr int kSides[6][4] = {{0, 1, 3, 2}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 3, 7, 5}};
        for (; sides < 6; ++sides)
            for (int i = 0; i < 4; ++i) car[sides][i] = corners[kSides[sides][i]];
    }

    bool OverCar(const Point (&quad)[4]) const {
        const float x = .25f * (quad[0].x + quad[1].x + quad[2].x + quad[3].x);
        const float y = .25f * (quad[0].y + quad[1].y + quad[2].y + quad[3].y);
        return std::any_of(car, car + sides, [&](const auto& side) { return Contains(side, x, y); });
    }

    bool Project(const sa::CVector& world, Point& out) const {
        sa::CVector in = world, at;
        float w = 0.f, h = 0.f;
        // CSprite::CalcScreenCoors. Its own clip checks need values that are gone at the end of the frame.
        sa::Call<0x70CE30, bool>(&in, &at, &w, &h, false, false);
        out = {at.x, at.y, at.z};
        return at.z > 2.5f && std::fabs(at.x) < 8.f * width && std::fabs(at.y) < 8.f * height;
    }

    // Keep the radar and the panel readable.
    bool Covered(const Point& p) const {
        const bool radar = p.x < .24f * width && p.y > .70f * height;
        const float up = (height - p.y) / scale;
        return radar || (p.x > width - 330.f * scale && up > 320.f && up < 450.f);
    }
};

void Quad(const Point (&p)[4], Rgba color) {
    // CSprite2d::Draw2DPolygon draws a fan from its third corner: 3, 4, 2, 1.
    sa::Call<0x7285B0>(p[3].x, p[3].y, p[2].x, p[2].y, p[0].x, p[0].y, p[1].x, p[1].y, &color);
}

void Draw(void* context, const Mark* mark) {
    const auto& screen = *static_cast<const Screen*>(context);
    const auto& style = kStyles[size_t(mark->paint)];
    Point p[4];
    float depth = 0.f;
    for (int i = 0; i < mark->corners; ++i) {
        if (!screen.Project(mark->points[i], p[i]) || screen.Covered(p[i])) return;
        depth = std::max(depth, p[i].depth);
    }
    // Fade out from 25 to 70 m.
    const float alpha = style.alpha * std::clamp((70.f - depth) / 45.f, 0.f, 1.f);
    if (alpha < .02f) return;
    if (mark->corners == 2) {
        const Point a = p[0], b = p[1];
        const float dx = b.x - a.x, dy = b.y - a.y, length = std::hypot(dx, dy);
        if (length < .5f) return;
        const float half = .5f * std::max(1.f, style.width * screen.scale) / length;
        const float x = -dy * half, y = dx * half;
        p[0] = {a.x + x, a.y + y, a.depth};
        p[1] = {a.x - x, a.y - y, a.depth};
        p[2] = {b.x - x, b.y - y, b.depth};
        p[3] = {b.x + x, b.y + y, b.depth};
    }
    // In pieces along its length, so that the part over the car can be fainter.
    const int pieces = depth < 20.f ? 6 : 1;
    for (int i = 0; i < pieces; ++i) {
        const float from = float(i) / pieces, to = float(i + 1) / pieces;
        const Point piece[4] = {Between(p[0], p[3], from), Between(p[1], p[2], from), Between(p[1], p[2], to),
                                Between(p[0], p[3], to)};
        const float visible = alpha * (screen.OverCar(piece) ? .3f : 1.f);
        Quad(piece, {uint8_t(style.rgb >> 16), uint8_t(style.rgb >> 8), uint8_t(style.rgb), uint8_t(visible * 255.f)});
    }
}

}  // namespace

void DrawVision(const planner::Driver* driver, sa::CVehicle* car, int overlay) {
    if (!sa::InGameplay() || !sa::HudEnabled()) return;
    const float height = float(sa::ScreenHeight());
    Screen screen{float(sa::ScreenWidth()), height, std::clamp(height / 1080.f, .58f, 2.2f)};
    screen.SetCar(ReadVehicle(car).body);
    planner::sd_view(driver, uint8_t(overlay), sa::TimeMs(), &screen, Draw);
}

}  // namespace selfdrive
