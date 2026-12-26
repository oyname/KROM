// =============================================================================
// KROM Engine - addons/sprite2d/Collision2DShapes.cpp
// Narrow phase of the 2D collision: separating axes for polygons and circles,
// pixel masks pixel by pixel; point and ray tests; hulls from alpha.
// =============================================================================
#include "addons/sprite2d/Collision2D.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace engine::sprite2d {

namespace {

using math::Vec2;

float Dot(const Vec2& a, const Vec2& b) noexcept { return a.x * b.x + a.y * b.y; }
float Cross(const Vec2& a, const Vec2& b) noexcept { return a.x * b.y - a.y * b.x; }

Vec2 OutwardNormal(const Vec2& from, const Vec2& to) noexcept
{
    // Counter-clockwise polygon: the outside is on the right of each edge.
    return Vec2{to.y - from.y, from.x - to.x}.Normalized();
}

void Project(const WorldShape2D& shape, const Vec2& axis, float& lo, float& hi) noexcept
{
    if (shape.kind == WorldShape2D::Kind::Circle)
    {
        const float c = Dot(shape.center, axis);
        lo = c - shape.radius;
        hi = c + shape.radius;
        return;
    }
    lo = std::numeric_limits<float>::max();
    hi = -lo;
    for (const Vec2& p : shape.points)
    {
        const float d = Dot(p, axis);
        lo = std::min(lo, d);
        hi = std::max(hi, d);
    }
}

// Separating axes; contact normal from a to b. Touching edges do not count.
bool SatOverlap(const WorldShape2D& a, const WorldShape2D& b, Contact2D* contact) noexcept
{
    std::vector<Vec2> axes;
    for (const WorldShape2D* shape : {&a, &b})
        if (shape->kind == WorldShape2D::Kind::Polygon)
            for (size_t i = 0; i < shape->points.size(); ++i)
                axes.push_back(OutwardNormal(shape->points[i], shape->points[(i + 1) % shape->points.size()]));
    // A circle against a polygon also needs the axis to the polygon's nearest corner.
    for (const auto& [circle, polygon] : {std::pair{&a, &b}, std::pair{&b, &a}})
        if (circle->kind == WorldShape2D::Kind::Circle && polygon->kind == WorldShape2D::Kind::Polygon)
        {
            float best = std::numeric_limits<float>::max();
            Vec2 nearest = polygon->center;
            for (const Vec2& p : polygon->points)
                if (const float d = (p - circle->center).LengthSq(); d < best)
                {
                    best = d;
                    nearest = p;
                }
            axes.push_back((nearest - circle->center).Normalized());
        }
    if (a.kind == WorldShape2D::Kind::Circle && b.kind == WorldShape2D::Kind::Circle)
        axes.push_back((b.center - a.center).Normalized());

    float depth = std::numeric_limits<float>::max();
    Vec2 normal{0.f, 1.f};
    for (const Vec2& axis : axes)
    {
        if (axis.LengthSq() < 0.5f)
            continue;   // zero axis (same centres)
        float loA, hiA, loB, hiB;
        Project(a, axis, loA, hiA);
        Project(b, axis, loB, hiB);
        const float overlap = std::min(hiA, hiB) - std::max(loA, loB);
        if (overlap <= 1e-6f)
            return false;
        if (overlap < depth)
        {
            depth = overlap;
            normal = axis;
        }
    }
    if (depth == std::numeric_limits<float>::max())
        depth = a.kind == WorldShape2D::Kind::Circle ? a.radius + b.radius : 0.f;   // concentric circles
    if (Dot(b.center - a.center, normal) < 0.f)
        normal = normal * -1.f;
    if (contact)
    {
        contact->normal = normal;
        contact->depth = depth;
    }
    return true;
}

// Frame pixel coordinates (continuous) of a world point.
bool FrameCoords(const WorldShape2D& s, const Vec2& world, float& a, float& b) noexcept
{
    const float det = Cross(s.stepX, s.stepY);
    if (std::abs(det) < 1e-20f)
        return false;
    const Vec2 d = world - s.origin;
    a = Cross(d, s.stepY) / det;
    b = Cross(s.stepX, d) / det;
    return true;
}

// Calls test(centre) for the solid pixels of a pixel shape inside region; true as soon as one answers true.
template<typename Test>
bool AnySolidPixel(const WorldShape2D& s, const Aabb2D& region, Test&& test)
{
    float loA = std::numeric_limits<float>::max(), hiA = -loA, loB = loA, hiB = -loA;
    for (const Vec2& corner : {region.min, Vec2{region.max.x, region.min.y}, region.max, Vec2{region.min.x, region.max.y}})
    {
        float a, b;
        if (!FrameCoords(s, corner, a, b))
            return false;
        loA = std::min(loA, a);
        hiA = std::max(hiA, a);
        loB = std::min(loB, b);
        hiB = std::max(hiB, b);
    }
    const int i0 = std::max(0, static_cast<int>(std::floor(loA)));
    const int i1 = std::min(static_cast<int>(s.frameWidth) - 1, static_cast<int>(std::floor(hiA)));
    const int j0 = std::max(0, static_cast<int>(std::floor(loB)));
    const int j1 = std::min(static_cast<int>(s.frameHeight) - 1, static_cast<int>(std::floor(hiB)));
    for (int j = j0; j <= j1; ++j)
        for (int i = i0; i <= i1; ++i)
        {
            if (!s.SolidFramePixel(static_cast<uint32_t>(i), static_cast<uint32_t>(j)))
                continue;
            const Vec2 centre = s.origin + s.stepX * (static_cast<float>(i) + 0.5f) + s.stepY * (static_cast<float>(j) + 0.5f);
            if (test(centre))
                return true;
        }
    return false;
}

float PixelArea(const WorldShape2D& s) noexcept { return std::max(std::abs(Cross(s.stepX, s.stepY)), 1e-12f); }

Aabb2D Intersection(const Aabb2D& a, const Aabb2D& b) noexcept
{
    return {{std::max(a.min.x, b.min.x), std::max(a.min.y, b.min.y)}, {std::min(a.max.x, b.max.x), std::min(a.max.y, b.max.y)}};
}

// Enter and exit distance of a ray through a convex polygon (Cyrus-Beck).
bool ClipRayPolygon(const std::vector<Vec2>& points, const Vec2& origin, const Vec2& dir, float maxDistance,
                    float& tEnter, float& tExit, Vec2& normal) noexcept
{
    tEnter = 0.f;
    tExit = maxDistance;
    normal = dir * -1.f;   // starts inside: the normal faces back along the ray
    for (size_t i = 0; i < points.size(); ++i)
    {
        const Vec2& v = points[i];
        const Vec2 n = OutwardNormal(v, points[(i + 1) % points.size()]);
        const float denom = Dot(n, dir);
        const float num = Dot(n, v - origin);   // > 0: origin inside this edge
        if (std::abs(denom) < 1e-12f)
        {
            if (num < 0.f)
                return false;
            continue;
        }
        const float t = num / denom;
        if (denom < 0.f)
        {
            if (t > tEnter)
            {
                tEnter = t;
                normal = n;
            }
        }
        else
            tExit = std::min(tExit, t);
        if (tEnter > tExit)
            return false;
    }
    return true;
}

} // namespace

bool WorldShape2D::SolidFramePixel(uint32_t i, uint32_t j) const noexcept
{
    if (!mask || i >= frameWidth || j >= frameHeight)
        return false;
    const uint32_t x = frameX + (flipX ? frameWidth - 1u - i : i);
    const uint32_t y = frameY + (flipY ? frameHeight - 1u - j : j);
    return mask->Test(x, y);
}

bool WorldShape2D::PixelAt(const math::Vec2& world) const noexcept
{
    float a, b;
    if (!FrameCoords(*this, world, a, b) || a < 0.f || b < 0.f)
        return false;
    const auto i = static_cast<uint32_t>(a), j = static_cast<uint32_t>(b);
    return SolidFramePixel(i, j);
}

bool ShapesOverlap2D(const WorldShape2D& a, const WorldShape2D& b, Contact2D* contact)
{
    if (!a.bounds.Overlaps(b.bounds))
        return false;
    const bool pixelA = a.kind == WorldShape2D::Kind::Pixel, pixelB = b.kind == WorldShape2D::Kind::Pixel;
    if (!pixelA && !pixelB)
        return SatOverlap(a, b, contact);
    const Aabb2D region = Intersection(a.bounds, b.bounds);
    bool hit = false;
    if (pixelA && pixelB)
    {
        // Walk the sprite with fewer pixels in the overlap, test the other one under each.
        const bool walkA = PixelArea(a) >= PixelArea(b);
        const WorldShape2D& walk = walkA ? a : b;
        const WorldShape2D& other = walkA ? b : a;
        hit = AnySolidPixel(walk, region, [&](const Vec2& p) { return other.PixelAt(p); });
    }
    else
    {
        const WorldShape2D& pixels = pixelA ? a : b;
        const WorldShape2D& shape = pixelA ? b : a;
        hit = AnySolidPixel(pixels, region, [&](const Vec2& p) { return ShapeContainsPoint2D(shape, p); });
    }
    if (hit && contact)
    {
        const Vec2 d = b.center - a.center;
        contact->normal = d.LengthSq() > 1e-12f ? d.Normalized() : Vec2{0.f, 1.f};
        contact->depth = 0.f;
    }
    return hit;
}

bool ShapeContainsPoint2D(const WorldShape2D& shape, const math::Vec2& point)
{
    switch (shape.kind)
    {
    case WorldShape2D::Kind::Circle:
        return (point - shape.center).LengthSq() <= shape.radius * shape.radius;
    case WorldShape2D::Kind::Pixel:
        return shape.PixelAt(point);
    case WorldShape2D::Kind::Polygon:
        break;
    }
    if (shape.points.size() < 3u)
        return false;
    for (size_t i = 0; i < shape.points.size(); ++i)
    {
        const Vec2& v = shape.points[i];
        if (Cross(shape.points[(i + 1) % shape.points.size()] - v, point - v) < 0.f)
            return false;
    }
    return true;
}

std::optional<float> RaycastShape2D(const WorldShape2D& shape, const math::Vec2& origin, const math::Vec2& dir,
                                    float maxDistance, math::Vec2* normal)
{
    if (shape.kind == WorldShape2D::Kind::Circle)
    {
        const Vec2 m = origin - shape.center;
        const float b = Dot(m, dir);
        const float c = m.LengthSq() - shape.radius * shape.radius;
        if (c <= 0.f)
        {
            if (normal)
                *normal = dir * -1.f;
            return 0.f;   // starts inside
        }
        const float disc = b * b - c;
        if (b > 0.f || disc < 0.f)
            return std::nullopt;
        const float t = -b - std::sqrt(disc);
        if (t > maxDistance)
            return std::nullopt;
        if (normal)
            *normal = (origin + dir * t - shape.center).Normalized();
        return t;
    }
    float tEnter = 0.f, tExit = 0.f;
    Vec2 n;
    if (shape.points.size() < 3u || !ClipRayPolygon(shape.points, origin, dir, maxDistance, tEnter, tExit, n))
        return std::nullopt;
    if (shape.kind == WorldShape2D::Kind::Polygon)
    {
        if (normal)
            *normal = n;
        return tEnter;
    }
    // Pixels: walk through the frame in half-pixel steps to the first solid one.
    const float step = 0.5f * std::max(1e-6f, std::min(shape.stepX.Length(), shape.stepY.Length()));
    for (float t = tEnter; t <= tExit; t += step)
        if (shape.PixelAt(origin + dir * t))
        {
            if (normal)
                *normal = dir * -1.f;
            return t;
        }
    return std::nullopt;
}

std::vector<math::Vec2> ConvexHull2D(std::vector<math::Vec2> points)
{
    std::sort(points.begin(), points.end(),
              [](const Vec2& a, const Vec2& b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
    points.erase(std::unique(points.begin(), points.end(),
                             [](const Vec2& a, const Vec2& b) { return a.x == b.x && a.y == b.y; }),
                 points.end());
    if (points.size() < 3u)
        return points;
    std::vector<Vec2> hull(points.size() * 2u);
    size_t k = 0;
    for (const Vec2& p : points)   // lower hull
    {
        while (k >= 2u && Cross(hull[k - 1] - hull[k - 2], p - hull[k - 2]) <= 0.f)
            --k;
        hull[k++] = p;
    }
    const size_t lower = k + 1u;
    for (size_t i = points.size() - 1u; i > 0u; --i)   // upper hull
    {
        const Vec2& p = points[i - 1u];
        while (k >= lower && Cross(hull[k - 1] - hull[k - 2], p - hull[k - 2]) <= 0.f)
            --k;
        hull[k++] = p;
    }
    hull.resize(k - 1u);
    return hull;
}

std::vector<math::Vec2> SimplifyHull2D(std::vector<math::Vec2> hull, size_t maxPoints)
{
    maxPoints = std::max<size_t>(maxPoints, 3u);
    while (hull.size() > maxPoints)
    {
        size_t best = 0;
        float bestArea = std::numeric_limits<float>::max();
        for (size_t i = 0; i < hull.size(); ++i)
        {
            const Vec2& prev = hull[(i + hull.size() - 1u) % hull.size()];
            const Vec2& next = hull[(i + 1u) % hull.size()];
            const float area = std::abs(Cross(hull[i] - prev, next - prev));
            if (area < bestArea)
            {
                bestArea = area;
                best = i;
            }
        }
        hull.erase(hull.begin() + static_cast<std::ptrdiff_t>(best));
    }
    return hull;
}

namespace {

// Frame pixel (x right, y down) to the sprite's local units (y up, around the pivot).
Vec2 FrameToLocal(const SpriteSheet& sheet, const SpriteFrameRect& rect, float px, float py) noexcept
{
    const float ppu = sheet.pixelsPerUnit > 0.f ? sheet.pixelsPerUnit : 100.f;
    return {(px - sheet.pivot.x * static_cast<float>(rect.width)) / ppu,
            (sheet.pivot.y * static_cast<float>(rect.height) - py) / ppu};
}

} // namespace

std::optional<Collider2DShape> PolygonFromAlpha2D(const SpritePicture& picture, uint32_t frame, size_t maxPoints)
{
    SpriteFrameRect rect;
    if (!picture.mask || !SpriteFrame(picture.sheet, picture.width, picture.height, frame, rect))
        return std::nullopt;
    // The outermost solid pixel of each row: its corners span the hull.
    std::vector<Vec2> corners;
    for (uint32_t j = 0; j < rect.height; ++j)
    {
        int left = -1, right = -1;
        for (uint32_t i = 0; i < rect.width; ++i)
            if (picture.mask->Test(rect.x + i, rect.y + j))
            {
                if (left < 0)
                    left = static_cast<int>(i);
                right = static_cast<int>(i);
            }
        if (left < 0)
            continue;
        const float y0 = static_cast<float>(j), y1 = y0 + 1.f;
        const float x0 = static_cast<float>(left), x1 = static_cast<float>(right) + 1.f;
        for (const Vec2& p : {Vec2{x0, y0}, Vec2{x0, y1}, Vec2{x1, y0}, Vec2{x1, y1}})
            corners.push_back(FrameToLocal(picture.sheet, rect, p.x, p.y));
    }
    std::vector<Vec2> hull = ConvexHull2D(std::move(corners));
    if (hull.size() < 3u)
        return std::nullopt;
    Collider2DShape shape;
    shape.type = Collider2DShapeType::Polygon;
    shape.points = SimplifyHull2D(std::move(hull), std::min(maxPoints, kCollider2DMaxPoints));
    return shape;
}

std::optional<Collider2DShape> RectFromSprite2D(const SpritePicture& picture, uint32_t frame, bool solidOnly)
{
    SpriteFrameRect rect;
    if (!SpriteFrame(picture.sheet, picture.width, picture.height, frame, rect) || rect.width == 0u || rect.height == 0u)
        return std::nullopt;
    uint32_t x0 = 0u, y0 = 0u, x1 = rect.width, y1 = rect.height;
    if (solidOnly && picture.mask)
    {
        x0 = rect.width;
        y0 = rect.height;
        x1 = y1 = 0u;
        for (uint32_t j = 0; j < rect.height; ++j)
            for (uint32_t i = 0; i < rect.width; ++i)
                if (picture.mask->Test(rect.x + i, rect.y + j))
                {
                    x0 = std::min(x0, i);
                    y0 = std::min(y0, j);
                    x1 = std::max(x1, i + 1u);
                    y1 = std::max(y1, j + 1u);
                }
        if (x1 <= x0 || y1 <= y0)
            return std::nullopt;
    }
    const Vec2 a = FrameToLocal(picture.sheet, rect, static_cast<float>(x0), static_cast<float>(y0));
    const Vec2 b = FrameToLocal(picture.sheet, rect, static_cast<float>(x1), static_cast<float>(y1));
    Collider2DShape shape;
    shape.type = Collider2DShapeType::Rect;
    shape.offset = {(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
    shape.size = {std::abs(b.x - a.x), std::abs(b.y - a.y)};
    return shape;
}

} // namespace engine::sprite2d
