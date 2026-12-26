#pragma once
// =============================================================================
// KROM Engine - addons/sprite2d/Shadow2D.hpp
// 2D shadows: the edges of the shadow casters (ShadowCaster2DComponent) that
// face a point light and lie in its reach. The sprite shader tests the line from
// each pixel to the light against them: crossing one = in shadow (hard edge, as
// exact as the pixel). The CPU test below gives the same answer for scripts and
// tests.
// =============================================================================
#include "addons/sprite2d/Collision2D.hpp"
#include "addons/sprite2d/SpriteBatch.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace engine::ecs { class World; }

namespace engine::sprite2d {

struct ShadowCaster2D
{
    EntityID entity;
    uint32_t id = 0u;              // 1 ..., in entity order
    bool selfShadow = false;
    // Directed boundaries with solid material on the left, shared by all lights.
    struct Edge { math::Vec2 a, b; };
    std::vector<Edge> edges;
    Aabb2D bounds;
};

// The inspector uses the same eligibility and geometry checks as drawing.
[[nodiscard]] bool HasShadowCaster2D(const ecs::World& world, const SpritePictureLookup& lookup);
[[nodiscard]] std::vector<ShadowCaster2D> CollectShadowCasters2D(const ecs::World& world,
                                                               const SpritePictureLookup& lookup, float snapUnit = 0.f);
// Appends the edges of the casters that face a light at position and lie in its
// radius, nearest first, until out holds maxTotal. Returns how many were added.
uint32_t AppendShadowSegments2D(std::span<const ShadowCaster2D> casters, const math::Vec2& light, float radius,
                                std::vector<SpriteShadowSegment>& out, size_t maxTotal = kMaxShadowSegments);
// Whether the line from point to light crosses one of the segments; segments of
// ignoreCaster (the point's own caster without self shadow) do not count.
[[nodiscard]] bool ShadowBlocked2D(std::span<const SpriteShadowSegment> segments, const math::Vec2& point,
                                   const math::Vec2& light, uint32_t ignoreCaster = 0u) noexcept;

} // namespace engine::sprite2d
