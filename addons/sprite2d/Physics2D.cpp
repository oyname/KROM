// =============================================================================
// KROM Engine - addons/sprite2d/Physics2D.cpp
// =============================================================================
#include "addons/sprite2d/Physics2D.hpp"

#include "addons/sprite2d/Camera2D.hpp"
#include "addons/sprite2d/Collision2D.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"
#include "ecs/World.hpp"

#include <algorithm>

namespace engine::sprite2d {

namespace {

math::Vec2 Mirror(const ColliderSpace2D& space, math::Vec2 p) noexcept
{
    // The picture is mirrored inside its frame: the shapes mirror around the frame centre.
    if (space.flipX)
        p.x = 2.f * space.frameCenter.x - p.x;
    if (space.flipY)
        p.y = 2.f * space.frameCenter.y - p.y;
    return p;
}

// A flat polygon extruded along Z (both faces).
physics::ExternalShape Prism(const std::vector<math::Vec2>& points)
{
    physics::ExternalShape shape;
    shape.kind = physics::ExternalShape::Kind::ConvexHull;
    shape.points.reserve(points.size() * 2u);
    for (const math::Vec2& p : points)
    {
        shape.points.push_back({p.x, p.y, -kPhysics2DHalfDepth});
        shape.points.push_back({p.x, p.y, kPhysics2DHalfDepth});
    }
    return shape;
}

} // namespace

float Physics2DPixelsPerUnit(const ecs::World& world)
{
    const Camera2DComponent* camera = FindMainCamera2D(world);
    return camera && camera->pixelsPerUnit > 0.f ? camera->pixelsPerUnit : 100.f;
}

physics::ExternalBody ToExternalBody(const Rigidbody2DComponent& body)
{
    physics::ExternalBody out;
    RigidBodyComponent& p = out.params;
    p.type = body.type == Body2DType::Static    ? RigidBodyType::Static
           : body.type == Body2DType::Kinematic ? RigidBodyType::Kinematic
                                                : RigidBodyType::Dynamic;
    p.enabled = body.enabled;
    p.mass = std::max(body.mass, 0.001f);
    p.friction = std::max(body.friction, 0.f);
    p.restitution = std::clamp(body.restitution, 0.f, 1.f);
    p.linearDamping = std::max(body.linearDamping, 0.f);
    p.angularDamping = std::max(body.angularDamping, 0.f);
    p.gravityScale = body.gravityScale;
    p.lockRotationZ = body.fixedRotation;
    out.planar = true;
    return out;
}

bool Physics2DShapes::BodyOf(const ecs::World& world, EntityID entity, physics::ExternalBody& out) const
{
    const auto* body = world.Get<Rigidbody2DComponent>(entity);
    if (!body)
        return false;
    out = ToExternalBody(*body);
    return true;
}

void Physics2DShapes::ClearCache()
{
    std::lock_guard lock(m_cacheMutex);
    m_pixelHulls.clear();
}

void Physics2DShapes::ForEachShape(const ecs::World& world,
                                   const std::function<void(EntityID, const physics::ExternalShape&)>& emit) const
{
    world.View<Collider2DComponent>([&](EntityID id, const Collider2DComponent& collider) {
        if (collider.trigger)
            return;   // walked through: 2D collision reports it
        ColliderSpace2D space;
        if (!BuildColliderSpace2D(world, id, m_lookup, space))
            return;
        const auto* sprite = world.Get<SpriteComponent>(id);
        std::optional<SpritePicture> picture;
        if (sprite && m_lookup)
            picture = m_lookup(sprite->image);

        const auto frameRect = [&]() -> std::optional<Collider2DShape> {
            return picture && sprite ? RectFromSprite2D(*picture, sprite->frame, false) : std::nullopt;
        };
        const auto emitRect = [&](const math::Vec2& offset, const math::Vec2& size) {
            physics::ExternalShape box;
            box.kind = physics::ExternalShape::Kind::Box;
            const math::Vec2 c = Mirror(space, offset);
            box.center = {c.x, c.y, 0.f};
            box.halfExtents = {std::max(size.x * 0.5f, 0.001f), std::max(size.y * 0.5f, 0.001f), kPhysics2DHalfDepth};
            emit(id, box);
        };

        if (collider.shapes.empty())
        {
            // The tiles of a tilemap, a sliced sprite's size or the frame.
            for (const Collider2DShape& rect : DefaultCollider2DShapes(world, id, m_lookup))
                emitRect(rect.offset, rect.size);
            return;
        }
        for (const Collider2DShape& shape : collider.shapes)
        {
            switch (shape.type)
            {
            case Collider2DShapeType::Rect:
                emitRect(shape.offset, shape.size);
                break;
            case Collider2DShapeType::Circle:
            {
                physics::ExternalShape cylinder;
                cylinder.kind = physics::ExternalShape::Kind::Cylinder;
                const math::Vec2 c = Mirror(space, shape.offset);
                cylinder.center = {c.x, c.y, 0.f};
                // Jolt's cylinder stands on Y: turn it onto Z.
                cylinder.orientation = math::Quat::FromAxisAngleDeg({1.f, 0.f, 0.f}, 90.f);
                cylinder.radius = std::max(shape.radius, 0.001f);
                cylinder.halfHeight = kPhysics2DHalfDepth;
                emit(id, cylinder);
                break;
            }
            case Collider2DShapeType::Polygon:
            {
                if (shape.points.size() < 3u)
                    break;
                std::vector<math::Vec2> points;
                points.reserve(shape.points.size());
                for (const math::Vec2& p : shape.points)
                    points.push_back(Mirror(space, p + shape.offset));
                emit(id, Prism(ConvexHull2D(points)));
                break;
            }
            case Collider2DShapeType::Pixel:
            {
                if (!picture || !sprite)
                    break;
                std::vector<math::Vec2> hull;
                {
                    std::lock_guard lock(m_cacheMutex);
                    const auto key = std::make_pair(sprite->image, sprite->frame);
                    auto it = m_pixelHulls.find(key);
                    if (it == m_pixelHulls.end())
                    {
                        std::vector<math::Vec2> points;
                        if (const auto polygon = PolygonFromAlpha2D(*picture, sprite->frame, 12u))
                            points = polygon->points;
                        else if (const auto rect = frameRect())
                        {
                            const math::Vec2 h{rect->size.x * 0.5f, rect->size.y * 0.5f}, o = rect->offset;
                            points = {{o.x - h.x, o.y - h.y}, {o.x + h.x, o.y - h.y}, {o.x + h.x, o.y + h.y}, {o.x - h.x, o.y + h.y}};
                        }
                        it = m_pixelHulls.emplace(key, std::move(points)).first;
                    }
                    hull = it->second;
                }
                if (hull.size() < 3u)
                    break;
                for (math::Vec2& p : hull)
                    p = Mirror(space, p);
                emit(id, Prism(ConvexHull2D(hull)));
                break;
            }
            }
        }
    });
}

} // namespace engine::sprite2d
