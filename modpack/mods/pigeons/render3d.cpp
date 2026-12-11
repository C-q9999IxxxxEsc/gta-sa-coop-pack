#include "render3d.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pigeons {

namespace {

using namespace sa;

struct Palette {
    uint32_t body;
    uint32_t chest;
    uint32_t neck;
    uint32_t wingInner;
    uint32_t wingBar;
    uint32_t wingTip;
    uint32_t tail;
    uint32_t head;
    uint32_t beak;
    uint32_t eye;
    uint32_t feet;
};

Palette PaletteFor(const Pigeon& p) {
    Palette pal{};
    switch (p.plumage) {
        case Plumage::White:
            pal = {0xECEBE5, 0xF7F6F0, 0xE2E5E8, 0xF0EFE9, 0xD2D4D8, 0xD8DAE0,
                   0xDDDCD6, 0xF5F4EE, 0xE89B3C, 0x202024, 0xD9767A};
            break;
        case Plumage::Speckled:
            pal = {0x8E7D6E, 0xA89684, 0x6A7567, 0x826E5E, 0x4A3F38, 0x3D3530,
                   0x483E38, 0x7A6B5E, 0xDFA044, 0x201C18, 0xC86E70};
            break;
        case Plumage::King:
            pal = {0x465163, 0x5A667A, 0x3D8A6B, 0x3C4658, 0x222732, 0x1D222C,
                   0x232936, 0x3A4456, 0xF0B240, 0xF0C84B, 0xD47278};
            break;
        case Plumage::Rock:
        default:
            pal = {0x8D96A0, 0xA2ACB6, 0x48826E, 0x86909C, 0x323842, 0x3C434E,
                   0x353B45, 0x626C78, 0xE6A240, 0xD47C28, 0xD67378};
            break;
    }

    // Visual disposition cues on iridescent neck & eyes so players can tell Ally vs Hostile instantly!
    if (p.disposition == Disposition::Ally) {
        pal.neck = 0x52C48A;
        pal.eye = 0xA8F5C8;
    } else if (p.disposition == Disposition::Hostile) {
        pal.neck = (p.aggroFlash > 0.25f) ? 0xD84840 : 0xB84C42;
        pal.eye = 0xFF4238;
    }
    return pal;
}

uint32_t ShadeColor(uint32_t rgb, const CVector& normal, uint8_t alpha = 255) {
    // Warm San Andreas sunlight from upper-southeast + cool ambient fill.
    const CVector sun = CVector{0.42f, -0.35f, 0.84f}.Normalized();
    float ndl = normal.Dot(sun);
    float light = 0.56f + 0.44f * std::clamp(ndl, -0.35f, 1.0f);
    // Subtle sky-up bounce so undersides remain readable.
    light += 0.08f * std::clamp(normal.z, -0.5f, 1.0f);
    light = std::clamp(light, 0.34f, 1.12f);

    int r = std::clamp(static_cast<int>(std::lround(static_cast<float>((rgb >> 16) & 0xFF) * light)), 0, 255);
    int g = std::clamp(static_cast<int>(std::lround(static_cast<float>((rgb >> 8) & 0xFF) * light)), 0, 255);
    int b = std::clamp(static_cast<int>(std::lround(static_cast<float>(rgb & 0xFF) * light)), 0, 255);
    return (static_cast<uint32_t>(alpha) << 24) |
           (static_cast<uint32_t>(r) << 16) |
           (static_cast<uint32_t>(g) << 8) |
           static_cast<uint32_t>(b);
}

void PushTri(std::vector<RwIm3DVertex>& out, const CVector& a, const CVector& b, const CVector& c,
             uint32_t rgb, uint8_t alpha = 255) {
    CVector n = (b - a).Cross(c - a).Normalized();
    uint32_t col = ShadeColor(rgb, n, alpha);
    RwIm3DVertex v{};
    v.normal = n;
    v.color = col;
    v.pos = a;
    out.push_back(v);
    v.pos = b;
    out.push_back(v);
    v.pos = c;
    out.push_back(v);
}

void PushUnlitTri(std::vector<RwIm3DVertex>& out, const CVector& a, const CVector& b, const CVector& c,
                  uint32_t argb) {
    RwIm3DVertex v{};
    v.normal = {0.0f, 0.0f, 1.0f};
    v.color = argb;
    v.pos = a;
    out.push_back(v);
    v.pos = b;
    out.push_back(v);
    v.pos = c;
    out.push_back(v);
}

// RAII RenderWare state guard (exact verified offsets from src/client/features/anims/AnimPreview.cpp).
struct RwStateGuard {
    using RenderStateFn = int(__cdecl*)(int, void*);
    // TEXTURERASTER, ZTESTENABLE, SHADEMODE, ZWRITEENABLE, SRCBLEND, DESTBLEND, VERTEXALPHAENABLE, FOGENABLE, CULLMODE
    static constexpr int kStates[] = {1, 6, 7, 8, 10, 11, 12, 14, 20};
    static constexpr int kCount = sizeof(kStates) / sizeof(kStates[0]);

    void* engine = nullptr;
    uintptr_t saved[kCount] = {};

    static RenderStateFn GetFn(void* eng, int off) {
        return Field<RenderStateFn>(eng, off);
    }

    void Set(int state, uintptr_t value) const {
        if (!engine) return;
        GetFn(engine, 0x20)(state, reinterpret_cast<void*>(value));
    }

    RwStateGuard() {
        engine = Ref<void*>(addr::RwEngineInstance);
        if (!engine) return;
        RenderStateFn getFn = GetFn(engine, 0x24);
        for (int i = 0; i < kCount; ++i) {
            getFn(kStates[i], &saved[i]);
        }
        // Opaque/shaded 3D geometry setup: no texture, Z-test & Z-write enabled, Gouraud, alpha blend, no culling.
        const uintptr_t ours[kCount] = {0, 1, 2, 1, 5, 6, 1, 0, 1};
        for (int i = 0; i < kCount; ++i) {
            Set(kStates[i], ours[i]);
        }
    }

    ~RwStateGuard() {
        if (!engine) return;
        for (int i = 0; i < kCount; ++i) {
            Set(kStates[i], saved[i]);
        }
    }
};

void FlushTriList(const std::vector<RwIm3DVertex>& verts) {
    if (verts.size() < 3) return;
    // Chunk into multiples of 3 (<= 900 verts per call) to stay comfortably within RenderWare's Im3D buffer.
    constexpr size_t kChunk = 900;
    size_t total = (verts.size() / 3) * 3;
    for (size_t offset = 0; offset < total; offset += kChunk) {
        size_t count = std::min(kChunk, total - offset);
        auto* ptr = const_cast<RwIm3DVertex*>(verts.data() + offset);
        // flags: rwIM3D_VERTEXXYZ (8) | rwIM3D_VERTEXRGBA (16), primType: rwPRIMTYPETRILIST (3)
        if (Call<0x7EF450, void*>(ptr, static_cast<uint32_t>(count), static_cast<void*>(nullptr),
                                  static_cast<uint32_t>(8 | 16))) {
            Call<0x7EF6B0>(3);  // RwIm3DRenderPrimitive(rwPRIMTYPETRILIST)
            Call<0x7EF520>();   // RwIm3DEnd
        }
    }
}

}  // namespace

void AppendPigeonTriangles(const Pigeon& p, std::vector<RwIm3DVertex>& out) {
    const Palette pal = PaletteFor(p);

    // Orthonormal pigeon basis in GTA SA world space (+Y = North/Forward, +X = Right, +Z = Up).
    float sy = std::sin(p.yaw);
    float cy = std::cos(p.yaw);
    float sp = std::sin(p.pitch);
    float cp = std::cos(p.pitch);

    CVector fwd{-sy * cp, cy * cp, sp};
    CVector right0{cy, sy, 0.0f};
    CVector up0 = right0.Cross(fwd).Normalized();

    float sr = std::sin(p.roll);
    float cr = std::cos(p.roll);
    CVector right = right0 * cr - up0 * sr;
    CVector up = right0 * sr + up0 * cr;

    // Stylized scale (~1.25x real pigeon so it reads crisply from GTA's 3rd-person camera).
    const float sc = p.scale * 1.25f;
    // Subtle ground stand height offset so feet rest cleanly on groundZ.
    const float standLift = 0.14f * sc * (0.35f + 0.65f * p.wingFold);
    const CVector origin = p.pos + CVector{0.0f, 0.0f, standLift};

    auto W = [&](float lx, float ly, float lz) -> CVector {
        return origin + right * (lx * sc) + fwd * (ly * sc) + up * (lz * sc);
    };

    // 1. Plump sculpted body (chest, back, belly, flanks, rump).
    CVector chest = W(0.0f, 0.16f, 0.02f);
    CVector back = W(0.0f, 0.01f, 0.095f);
    CVector belly = W(0.0f, 0.01f, -0.075f);
    CVector sideL = W(-0.088f, 0.01f, 0.01f);
    CVector sideR = W(0.088f, 0.01f, 0.01f);
    CVector rump = W(0.0f, -0.17f, 0.01f);

    // Upper body
    PushTri(out, chest, back, sideL, pal.body);
    PushTri(out, chest, sideR, back, pal.body);
    PushTri(out, back, rump, sideL, pal.body);
    PushTri(out, back, sideR, rump, pal.body);
    // Lower chest / belly
    PushTri(out, chest, sideL, belly, pal.chest);
    PushTri(out, chest, belly, sideR, pal.chest);
    PushTri(out, belly, sideL, rump, pal.chest);
    PushTri(out, belly, rump, sideR, pal.chest);

    // 2. Iridescent neck + bobbing/pecking head + beak + eyes.
    bool pecking = (p.state == PigeonState::GroundPeck || p.state == PigeonState::GroundEat) && p.wingFold > 0.6f;
    float bob = pecking ? std::max(0.0f, std::sin(p.peckPhase)) : (0.18f * std::sin(p.peckPhase));
    float headFwd = 0.175f + bob * (pecking ? 0.075f : 0.02f);
    float headUp = 0.145f - bob * (pecking ? 0.155f : 0.015f);

    CVector neckL = W(-0.048f, 0.12f, 0.055f);
    CVector neckR = W(0.048f, 0.12f, 0.055f);
    CVector neckTop = W(0.0f, 0.105f, 0.105f);
    CVector headCenter = W(0.0f, headFwd, headUp);
    CVector headTop = W(0.0f, headFwd - 0.008f, headUp + 0.058f);
    CVector headL = W(-0.044f, headFwd, headUp + 0.008f);
    CVector headR = W(0.044f, headFwd, headUp + 0.008f);
    CVector headBack = W(0.0f, headFwd - 0.052f, headUp + 0.018f);
    CVector headChin = W(0.0f, headFwd + 0.025f, headUp - 0.032f);
    CVector beakTip = W(0.0f, headFwd + 0.095f, headUp - (pecking ? 0.028f : 0.006f));

    // Iridescent collar / neck bridge
    PushTri(out, chest, neckL, headChin, pal.neck);
    PushTri(out, chest, headChin, neckR, pal.neck);
    PushTri(out, neckTop, neckL, headBack, pal.neck);
    PushTri(out, neckTop, headBack, neckR, pal.neck);

    // Head facets
    PushTri(out, headTop, headL, headCenter, pal.head);
    PushTri(out, headTop, headCenter, headR, pal.head);
    PushTri(out, headTop, headBack, headL, pal.head);
    PushTri(out, headTop, headR, headBack, pal.head);
    PushTri(out, headChin, headL, headCenter, pal.head);
    PushTri(out, headChin, headCenter, headR, pal.head);

    // Pointed beak
    PushTri(out, headCenter, headL, beakTip, pal.beak);
    PushTri(out, headCenter, beakTip, headR, pal.beak);
    PushTri(out, headChin, beakTip, headL, pal.beak);
    PushTri(out, headChin, headR, beakTip, pal.beak);

    // Cheek-side eye facets (glow red when hostile, emerald when allied!)
    CVector eyeL0 = W(-0.046f, headFwd + 0.012f, headUp + 0.016f);
    CVector eyeL1 = W(-0.046f, headFwd + 0.028f, headUp + 0.008f);
    CVector eyeL2 = W(-0.046f, headFwd + 0.010f, headUp - 0.002f);
    PushTri(out, eyeL0, eyeL1, eyeL2, pal.eye);

    CVector eyeR0 = W(0.046f, headFwd + 0.012f, headUp + 0.016f);
    CVector eyeR1 = W(0.046f, headFwd + 0.010f, headUp - 0.002f);
    CVector eyeR2 = W(0.046f, headFwd + 0.028f, headUp + 0.008f);
    PushTri(out, eyeR0, eyeR1, eyeR2, pal.eye);

    // 3. Fanned tail with dark charcoal terminal band.
    float tailLift = (p.wingFold > 0.5f) ? -0.02f : 0.02f;
    CVector tailMidL = W(-0.055f, -0.26f, tailLift);
    CVector tailMidR = W(0.055f, -0.26f, tailLift);
    CVector tailTipL = W(-0.088f, -0.34f, tailLift - 0.012f);
    CVector tailTipR = W(0.088f, -0.34f, tailLift - 0.012f);
    PushTri(out, rump, tailMidL, tailMidR, pal.body);
    PushTri(out, tailMidL, tailTipL, tailTipR, pal.tail);
    PushTri(out, tailMidL, tailTipR, tailMidR, pal.tail);

    // 4. Two-segment articulated flapping wings (with dive sweep + perched fold!).
    bool diving = (p.state == PigeonState::AllyDiveAttack || p.state == PigeonState::HostileDiveAttack) &&
                  p.attackCooldown <= 0.0f;
    float spread = 1.0f - p.wingFold;
    float flap = std::sin(p.wingPhase);
    float outerLag = std::sin(p.wingPhase - 0.72f);

    float sweepBack = diving ? -0.14f : 0.0f;
    float innerSpan = 0.088f + spread * (diving ? 0.16f : 0.24f);
    float outerSpan = 0.095f + spread * (diving ? 0.25f : 0.44f);
    float innerZ = (p.wingFold * 0.01f) + spread * (0.045f + flap * (diving ? 0.09f : 0.155f));
    float outerZ = (p.wingFold * -0.01f) + spread * (0.055f + outerLag * (diving ? 0.13f : 0.25f));
    float elbowY = (p.wingFold * -0.09f) + spread * (0.045f + sweepBack * 0.5f);
    float tipY = (p.wingFold * -0.22f) + spread * (-0.065f + sweepBack);

    for (int side = -1; side <= 1; side += 2) {
        float s = static_cast<float>(side);
        CVector shFront = W(s * 0.068f, 0.095f, 0.048f);
        CVector shBack = W(s * 0.068f, -0.095f, 0.032f);
        CVector elbowFront = W(s * innerSpan, elbowY + 0.055f, innerZ);
        CVector elbowBack = W(s * innerSpan, elbowY - 0.085f, innerZ - 0.018f);
        CVector tip = W(s * outerSpan, tipY, outerZ);

        // Inner wing + dark wing-bar accent
        PushTri(out, shFront, elbowFront, elbowBack, pal.wingInner);
        PushTri(out, shFront, elbowBack, shBack, pal.wingBar);
        // Outer primary flight feathers
        PushTri(out, elbowFront, tip, elbowBack, pal.wingTip);
    }

    // 5. Coral-pink legs/feet when perched or landing.
    if (p.wingFold > 0.35f) {
        float legLen = 0.13f * p.wingFold;
        for (int side = -1; side <= 1; side += 2) {
            float s = static_cast<float>(side);
            CVector hip = W(s * 0.038f, -0.01f, -0.055f);
            CVector footF = W(s * 0.042f, 0.038f, -0.055f - legLen);
            CVector footB = W(s * 0.035f, -0.032f, -0.055f - legLen);
            PushTri(out, hip, footF, footB, pal.feet);
        }
    }
}

void AppendShadowTriangles(const Pigeon& p, std::vector<RwIm3DVertex>& out) {
    float alt = std::max(0.0f, p.pos.z - p.groundZ);
    if (alt > 16.0f) return;

    float fade = std::clamp(1.0f - alt / 16.0f, 0.0f, 1.0f);
    uint8_t alpha = static_cast<uint8_t>(std::lround(fade * fade * 115.0f));
    if (alpha < 6) return;

    float r = (0.19f + 0.022f * alt) * p.scale;
    CVector center{p.pos.x, p.pos.y, p.groundZ + 0.035f};
    uint32_t col = (static_cast<uint32_t>(alpha) << 24) | 0x00101216u;

    constexpr int kSegs = 6;
    for (int i = 0; i < kSegs; ++i) {
        float a0 = (6.2831853f * static_cast<float>(i)) / static_cast<float>(kSegs);
        float a1 = (6.2831853f * static_cast<float>(i + 1)) / static_cast<float>(kSegs);
        CVector p0 = center + CVector{std::cos(a0) * r, std::sin(a0) * r, 0.0f};
        CVector p1 = center + CVector{std::cos(a1) * r, std::sin(a1) * r, 0.0f};
        PushUnlitTri(out, center, p0, p1, col);
    }
}

void AppendCrumbTriangles(const CrumbPile& pile, std::vector<RwIm3DVertex>& out) {
    int pieces = std::clamp(pile.bitesRemaining, 1, 8);
    for (int i = 0; i < pieces; ++i) {
        float ang = static_cast<float>(i) * 2.399963f;  // golden-angle scatter
        float rad = 0.12f + 0.065f * static_cast<float>(i);
        CVector c = pile.pos + CVector{std::cos(ang) * rad, std::sin(ang) * rad, 0.02f};
        float s = 0.055f + (i % 2) * 0.018f;
        uint32_t col = (i % 2 == 0) ? 0xD8A854 : 0xC48E3C;

        CVector top = c + CVector{0.0f, 0.0f, s * 0.85f};
        CVector b0 = c + CVector{s, 0.0f, 0.0f};
        CVector b1 = c + CVector{-s * 0.5f, s * 0.86f, 0.0f};
        CVector b2 = c + CVector{-s * 0.5f, -s * 0.86f, 0.0f};
        PushTri(out, top, b0, b1, col);
        PushTri(out, top, b1, b2, col);
        PushTri(out, top, b2, b0, col);
    }
}

void AppendFeatherTriangles(const FeatherParticle& f, std::vector<RwIm3DVertex>& out) {
    float t = std::clamp(1.0f - f.age / std::max(0.1f, f.maxAge), 0.0f, 1.0f);
    uint8_t a = static_cast<uint8_t>(std::lround(t * 235.0f));
    if (a < 8) return;

    float c = std::cos(f.yaw);
    float s = std::sin(f.yaw);
    CVector axis1{c * f.size, s * f.size, std::sin(f.yaw * 1.7f) * f.size * 0.35f};
    CVector axis2{-s * f.size * 0.38f, c * f.size * 0.38f, f.size * 0.28f};

    uint32_t argb = (static_cast<uint32_t>(a) << 24) | (f.colorArgb & 0x00FFFFFFu);
    CVector tipA = f.pos + axis1;
    CVector tipB = f.pos - axis1;
    CVector sideA = f.pos + axis2;
    CVector sideB = f.pos - axis2;
    PushUnlitTri(out, tipA, sideA, tipB, argb);
    PushUnlitTri(out, tipA, tipB, sideB, argb);
}

void AppendDroppingTriangles(const DroppingProjectile& d, std::vector<RwIm3DVertex>& out) {
    if (!d.active) return;
    float s = 0.055f;
    CVector top = d.pos + CVector{0.0f, 0.0f, s * 1.8f};
    CVector bot = d.pos - CVector{0.0f, 0.0f, s * 1.1f};
    CVector e0 = d.pos + CVector{s, 0.0f, 0.0f};
    CVector e1 = d.pos + CVector{-s * 0.5f, s * 0.86f, 0.0f};
    CVector e2 = d.pos + CVector{-s * 0.5f, -s * 0.86f, 0.0f};

    uint32_t col = 0xF4F2E8;
    PushTri(out, top, e0, e1, col);
    PushTri(out, top, e1, e2, col);
    PushTri(out, top, e2, e0, col);
    PushTri(out, bot, e1, e0, col);
    PushTri(out, bot, e2, e1, col);
    PushTri(out, bot, e0, e2, col);
}

void RenderFlock3D(const std::vector<Pigeon>& pigeons, const std::vector<CrumbPile>& crumbs,
                   const std::vector<FeatherParticle>& feathers,
                   const std::vector<DroppingProjectile>& droppings) {
    if (GameState() != GAME_STATE_IDLE || MenuActive() || cam::WideScreenOn()) return;
    if (!Ref<void*>(addr::SceneCamera) || !Ref<void*>(addr::RwEngineInstance)) return;

    CPed* player = FindPlayerPed(0);
    if (!player || player->AreaCode() != 0) return;

    if (pigeons.empty() && crumbs.empty() && feathers.empty() && droppings.empty()) return;

    static std::vector<RwIm3DVertex> opaqueBatch;
    static std::vector<RwIm3DVertex> alphaBatch;
    opaqueBatch.clear();
    alphaBatch.clear();
    opaqueBatch.reserve(pigeons.size() * 114 + crumbs.size() * 64 + droppings.size() * 18);
    alphaBatch.reserve(pigeons.size() * 18 + feathers.size() * 6);

    const CVector camPos = cam::Source();
    const CVector camFwd = cam::Front().Normalized();

    for (const Pigeon& p : pigeons) {
        // Quick behind-camera & distance frustum cull so we only transform visible birds.
        CVector rel = p.pos - camPos;
        float distSq = rel.LengthSq();
        if (distSq > 95.0f * 95.0f) continue;
        if (distSq > 9.0f && rel.Dot(camFwd) < -2.0f) continue;

        AppendPigeonTriangles(p, opaqueBatch);
        AppendShadowTriangles(p, alphaBatch);
    }

    for (const CrumbPile& pile : crumbs) {
        if ((pile.pos - camPos).LengthSq() > 60.0f * 60.0f) continue;
        AppendCrumbTriangles(pile, opaqueBatch);
    }

    for (const DroppingProjectile& d : droppings) {
        AppendDroppingTriangles(d, opaqueBatch);
    }

    for (const FeatherParticle& f : feathers) {
        AppendFeatherTriangles(f, alphaBatch);
    }

    if (opaqueBatch.empty() && alphaBatch.empty()) return;

    RwStateGuard guard;
    if (!opaqueBatch.empty()) {
        FlushTriList(opaqueBatch);
    }
    if (!alphaBatch.empty()) {
        // Translucent shadows & feathers: keep Z-test ON so they don't show through walls, turn Z-write OFF.
        guard.Set(8 /* rwRENDERSTATEZWRITEENABLE */, 0);
        FlushTriList(alphaBatch);
    }
}

void RenderFlock3D(const FlockSimulation& sim) {
    if (!sim.GetConfig().enabled) return;
    RenderFlock3D(sim.Pigeons(), sim.Crumbs(), sim.Feathers(), sim.Droppings());
}

}  // namespace pigeons
