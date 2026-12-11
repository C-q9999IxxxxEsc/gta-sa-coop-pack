#pragma once
// Procedural articulated 3D pigeon renderer using GTA SA's native RenderWare Im3D pipeline.
// Mesh-building helpers are pure C++ so geometry & wing-flap kinematics can be unit-tested offline.
#include <vector>

#include "flock.h"
#include "game_sa.h"

namespace pigeons {

// Appends shaded 3D triangles (trilist: every 3 vertices = 1 triangle) for one animated pigeon.
void AppendPigeonTriangles(const Pigeon& p, std::vector<sa::RwIm3DVertex>& out);

// Appends soft translucent ground shadow triangles beneath a pigeon.
void AppendShadowTriangles(const Pigeon& p, std::vector<sa::RwIm3DVertex>& out);

// Appends 3D golden-tan bread crumb chunks for a crumb pile.
void AppendCrumbTriangles(const CrumbPile& pile, std::vector<sa::RwIm3DVertex>& out);

// Appends spinning 3D feather triangles.
void AppendFeatherTriangles(const FeatherParticle& f, std::vector<sa::RwIm3DVertex>& out);

// Appends falling dropping projectile triangles.
void AppendDroppingTriangles(const DroppingProjectile& d, std::vector<sa::RwIm3DVertex>& out);

// Renders all live pigeons, crumbs, droppings, shadows, and feathers into GTA SA's active 3D scene.
void RenderFlock3D(const FlockSimulation& sim);

// Overload for rendering a co-op mirrored flock directly.
void RenderFlock3D(const std::vector<Pigeon>& pigeons, const std::vector<CrumbPile>& crumbs,
                   const std::vector<FeatherParticle>& feathers,
                   const std::vector<DroppingProjectile>& droppings);

}  // namespace pigeons
