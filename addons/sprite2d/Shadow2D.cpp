// =============================================================================
// KROM Engine - addons/sprite2d/Shadow2D.cpp
// =============================================================================
#include "addons/sprite2d/Shadow2D.hpp"

#include "ecs/HierarchyState.hpp"
#include "ecs/World.hpp"

#include <algorithm>
#include <cmath>

namespace engine::sprite2d {
namespace {

using math::Vec2;

float Cross(const Vec2& a, const Vec2& b) noexcept { return a.x * b.y - a.y * b.x; }
float Dot(const Vec2& a, const Vec2& b) noexcept { return a.x * b.x + a.y * b.y; }

float DistanceToSegment(const Vec2& p, const Vec2& a, const Vec2& b) noexcept
{
    const Vec2 ab{b.x - a.x, b.y - a.y};
    const float len = Dot(ab, ab);
    const float t = len > 1e-12f ? std::clamp(Dot({p.x - a.x, p.y - a.y}, ab) / len, 0.f, 1.f) : 0.f;
    const Vec2 q{a.x + ab.x * t - p.x, a.y + ab.y * t - p.y};
    return std::sqrt(Dot(q, q));
}

// The outline of a shape, counter-clockwise (circles as 16 corners).
void Outline(const WorldShape2D& shape, std::vector<Vec2>& out)
{
    out.clear();
    if (shape.kind == WorldShape2D::Kind::Circle)
    {
        constexpr int kCorners = 16;
        for (int i = 0; i < kCorners; ++i)
        {
            const float a = 6.2831853f * static_cast<float>(i) / kCorners;
            out.push_back({shape.center.x + std::cos(a) * shape.radius, shape.center.y + std::sin(a) * shape.radius});
        }
        return;
    }
    out = shape.points;
}

} // namespace

std::vector<ShadowCaster2D> CollectShadowCasters2D(const ecs::World& world, const SpritePictureLookup& lookup)
{
    std::vector<ShadowCaster2D> casters;
    world.View<ShadowCaster2DComponent>([&](EntityID id, const ShadowCaster2DComponent& caster) {
        if (!caster.enabled || !IsEntityActiveInHierarchy(world, id))
            return;
        ShadowCaster2D entry;
        entry.entity = id;
        entry.selfShadow = caster.selfShadow;
        if (!BuildWorldShapes2D(world, id, lookup, entry.shapes))
            return;
        entry.bounds = entry.shapes.front().bounds;
        for (const WorldShape2D& shape : entry.shapes)
        {
            entry.bounds.min = {std::min(entry.bounds.min.x, shape.bounds.min.x), std::min(entry.bounds.min.y, shape.bounds.min.y)};
            entry.bounds.max = {std::max(entry.bounds.max.x, shape.bounds.max.x), std::max(entry.bounds.max.y, shape.bounds.max.y)};
        }
        casters.push_back(std::move(entry));
    });
    // Entity order: the same ids and edges every frame.
    std::sort(casters.begin(), casters.end(),
              [](const ShadowCaster2D& a, const ShadowCaster2D& b) { return a.entity.value < b.entity.value; });
    for (size_t i = 0; i < casters.size(); ++i)
        casters[i].id = static_cast<uint32_t>(i + 1u);
    return casters;
}

uint32_t AppendShadowSegments2D(std::span<const ShadowCaster2D> casters, const Vec2& light, float radius,
                                std::vector<SpriteShadowSegment>& out, size_t maxTotal)
{
    if (radius <= 0.f || out.size() >= maxTotal)
        return 0u;
    struct Candidate { SpriteShadowSegment segment; float distance; uint32_t order; };
    std::vector<Candidate> candidates;
    std::vector<Vec2> outline;
    uint32_t order = 0u;
    for (const ShadowCaster2D& caster : casters)
    {
        // Whole caster out of reach: none of its edges matter.
        const Vec2 nearest{std::clamp(light.x, caster.bounds.min.x, caster.bounds.max.x),
                           std::clamp(light.y, caster.bounds.min.y, caster.bounds.max.y)};
        if (Dot({nearest.x - light.x, nearest.y - light.y}, {nearest.x - light.x, nearest.y - light.y}) > radius * radius)
            continue;
        for (const WorldShape2D& shape : caster.shapes)
        {
            Outline(shape, outline);
            if (outline.size() < 2u)
                continue;
            for (size_t i = 0; i < outline.size(); ++i)
            {
                const Vec2 a = outline[i], b = outline[(i + 1u) % outline.size()];
                // Outward normal of a counter-clockwise edge; only edges facing the light
                // can block it (a line into the shape crosses one of them first).
                const Vec2 normal{b.y - a.y, a.x - b.x};
                const Vec2 toLight{light.x - (a.x + b.x) * 0.5f, light.y - (a.y + b.y) * 0.5f};
                if (Dot(normal, toLight) <= 0.f)
                    continue;
                const float distance = DistanceToSegment(light, a, b);
                if (distance > radius)
                    continue;
                candidates.push_back({{a, b, caster.id}, distance, order++});
            }
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& x, const Candidate& y) {
        if (x.distance != y.distance) return x.distance < y.distance;
        return x.order < y.order;
    });
    uint32_t added = 0u;
    for (const Candidate& candidate : candidates)
    {
        if (out.size() >= maxTotal)
            break;
        out.push_back(candidate.segment);
        ++added;
    }
    return added;
}

bool ShadowBlocked2D(std::span<const SpriteShadowSegment> segments, const Vec2& point, const Vec2& light,
                     uint32_t ignoreCaster) noexcept
{
    const Vec2 r{light.x - point.x, light.y - point.y};
    for (const SpriteShadowSegment& segment : segments)
    {
        if (ignoreCaster != 0u && segment.caster == ignoreCaster)
            continue;
        const Vec2 s{segment.b.x - segment.a.x, segment.b.y - segment.a.y};
        const float denom = Cross(r, s);
        if (std::abs(denom) < 1e-12f)
            continue;
        const Vec2 q{segment.a.x - point.x, segment.a.y - point.y};
        const float t = Cross(q, s) / denom;   // along point -> light
        const float u = Cross(q, r) / denom;   // along the edge
        if (t > 1e-4f && t < 1.f && u >= 0.f && u <= 1.f)
            return true;
    }
    return false;
}

} // namespace engine::sprite2d
