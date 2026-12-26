// =============================================================================
// KROM Engine - addons/sprite2d/Shadow2D.cpp
// =============================================================================
#include "addons/sprite2d/Shadow2D.hpp"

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

// Scan each grid line for runs with solid pixels on just one side. Joining
// adjacent edges preserves holes and gaps without spending an edge per pixel.
void PixelEdges(const WorldShape2D& shape, std::vector<ShadowCaster2D::Edge>& edges)
{
    if (!shape.mask || Cross(shape.stepX, shape.stepY) == 0.f)
        return;
    const auto scan = [&](bool horizontal) {
        const Vec2 along = horizontal ? shape.stepX : shape.stepY;
        const Vec2 across = horizontal ? shape.stepY : shape.stepX;
        const uint32_t length = horizontal ? shape.frameWidth : shape.frameHeight;
        const uint32_t lines = horizontal ? shape.frameHeight : shape.frameWidth;
        const auto solid = [&](uint32_t i, uint32_t j) {
            return horizontal ? shape.SolidFramePixel(i, j) : shape.SolidFramePixel(j, i);
        };
        for (uint32_t line = 0; line <= lines; ++line)
        {
            int side = 0;
            uint32_t start = 0;
            for (uint32_t i = 0; i <= length; ++i)
            {
                const bool positive = i < length && line < lines && solid(i, line);
                const bool negative = i < length && line > 0 && solid(i, line - 1u);
                const int next = int(positive) - int(negative);
                if (next == side)
                    continue;
                if (side != 0)
                {
                    const Vec2 base = shape.origin + across * static_cast<float>(line);
                    Vec2 a = base + along * static_cast<float>(start);
                    Vec2 b = base + along * static_cast<float>(i);
                    if ((side > 0) != (Cross(along, across) > 0.f))
                        std::swap(a, b);
                    edges.push_back({a, b});
                }
                start = i;
                side = next;
            }
        }
    };
    scan(true);
    scan(false);
}

void ShapeEdges(const WorldShape2D& shape, std::vector<ShadowCaster2D::Edge>& edges)
{
    if (shape.kind == WorldShape2D::Kind::Pixel)
    {
        PixelEdges(shape, edges);
        return;
    }
    if (shape.kind == WorldShape2D::Kind::Circle)
    {
        if (shape.radius <= 0.f)
            return;
        constexpr int kCorners = 16;
        const Vec2 first{shape.center.x + shape.radius, shape.center.y};
        Vec2 previous = first;
        for (int i = 1; i < kCorners; ++i)
        {
            const float a = 6.2831853f * static_cast<float>(i) / kCorners;
            const Vec2 next{shape.center.x + std::cos(a) * shape.radius, shape.center.y + std::sin(a) * shape.radius};
            edges.push_back({previous, next});
            previous = next;
        }
        edges.push_back({previous, first});
        return;
    }
    const auto& points = shape.points;
    float area = 0.f;
    for (size_t i = 2; i < points.size(); ++i)
        area += Cross(points[i - 1u] - points[0], points[i] - points[0]);
    if (area == 0.f)
        return;
    for (size_t i = 0; i < points.size(); ++i)
        edges.push_back({points[i], points[(i + 1u) % points.size()]});
}

bool BuildCaster(const ecs::World& world, EntityID id, const ShadowCaster2DComponent& caster,
                 const SpritePictureLookup& lookup, float snapUnit, ShadowCaster2D& entry)
{
    std::vector<WorldShape2D> shapes;
    if (!caster.enabled || !BuildWorldShapes2D(world, id, lookup, shapes, snapUnit))
        return false;
    entry.entity = id;
    entry.selfShadow = caster.selfShadow;
    entry.bounds = shapes.front().bounds;
    for (const WorldShape2D& shape : shapes)
    {
        ShapeEdges(shape, entry.edges);
        entry.bounds.min = {std::min(entry.bounds.min.x, shape.bounds.min.x), std::min(entry.bounds.min.y, shape.bounds.min.y)};
        entry.bounds.max = {std::max(entry.bounds.max.x, shape.bounds.max.x), std::max(entry.bounds.max.y, shape.bounds.max.y)};
    }
    return !entry.edges.empty();
}

} // namespace

bool HasShadowCaster2D(const ecs::World& world, const SpritePictureLookup& lookup)
{
    bool found = false;
    world.View<ShadowCaster2DComponent>([&](EntityID id, const ShadowCaster2DComponent& caster) {
        if (found)
            return;
        ShadowCaster2D entry;
        found = BuildCaster(world, id, caster, lookup, 0.f, entry);
    });
    return found;
}

std::vector<ShadowCaster2D> CollectShadowCasters2D(const ecs::World& world, const SpritePictureLookup& lookup,
                                                   float snapUnit)
{
    std::vector<ShadowCaster2D> casters;
    world.View<ShadowCaster2DComponent>([&](EntityID id, const ShadowCaster2DComponent& caster) {
        ShadowCaster2D entry;
        if (BuildCaster(world, id, caster, lookup, snapUnit, entry))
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
    uint32_t order = 0u;
    for (const ShadowCaster2D& caster : casters)
    {
        // Whole caster out of reach: none of its edges matter.
        const Vec2 nearest{std::clamp(light.x, caster.bounds.min.x, caster.bounds.max.x),
                           std::clamp(light.y, caster.bounds.min.y, caster.bounds.max.y)};
        if (Dot({nearest.x - light.x, nearest.y - light.y}, {nearest.x - light.x, nearest.y - light.y}) > radius * radius)
            continue;
        for (const auto& [a, b] : caster.edges)
        {
            // With solid material on the left, a light on the right sees the edge.
            if (Cross(b - a, light - a) >= 0.f)
                continue;
            const float distance = DistanceToSegment(light, a, b);
            if (distance <= radius)
                candidates.push_back({{a, b, caster.id}, distance, order++});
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
