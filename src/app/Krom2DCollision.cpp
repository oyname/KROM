// =============================================================================
// KROM Engine - src/app/Krom2DCollision.cpp
// Krom:: 2D collision (krom2d.h): colliders in virtual pixels, overlaps,
// pixel-exact collision (giDX2D ImagesCollide), hits of this frame, queries.
// =============================================================================
#include "krom2d.h"
#include "src/app/Krom2DSetup.hpp"

#include "addons/sprite2d/Camera2D.hpp"
#include "addons/sprite2d/Collision2D.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"

#include <cmath>
#include <utility>

namespace Krom {

namespace {

using engine::sprite2d::Collider2DComponent;
using engine::sprite2d::Collider2DShape;
using engine::sprite2d::Collider2DShapeType;

engine::ecs::World* LiveWorld(LPENTITY entity)
{
    engine::ecs::World* world = internal::Get2DContext().world;
    return (world && world->IsAlive(entity)) ? world : nullptr;
}

// World units of one virtual pixel (the 2D main camera; 1/100 without one).
float PixelUnit(const engine::ecs::World& world)
{
    const engine::sprite2d::Camera2DComponent* camera = internal::MainCamera2D(world);
    const float ppu = camera && camera->pixelsPerUnit > 0.f ? camera->pixelsPerUnit : 100.f;
    return 1.f / ppu;
}

engine::sprite2d::Camera2DComponent Camera(const engine::ecs::World& world)
{
    if (const auto* camera = internal::MainCamera2D(world))
        return *camera;
    return {};
}

// Sets the collider's shapes (adds the collider when missing); settings stay.
bool SetShapes(LPENTITY entity, std::vector<Collider2DShape> shapes)
{
    engine::ecs::World* world = LiveWorld(entity);
    if (!world)
        return false;
    if (Collider2DComponent* collider = world->Get<Collider2DComponent>(entity))
    {
        collider->shapes = std::move(shapes);
        return true;
    }
    Collider2DComponent collider;
    collider.shapes = std::move(shapes);
    world->Add<Collider2DComponent>(entity, std::move(collider));
    return true;
}

// Pixels around the sprite (y down) to local units (y up).
engine::math::Vec2 Local(float unit, float x, float y) { return {x * unit, -y * unit}; }

bool Finite(std::initializer_list<float> values)
{
    for (const float v : values)
        if (!std::isfinite(v))
            return false;
    return true;
}

} // namespace

bool SpriteCollider(LPENTITY entity)
{
    return SetShapes(entity, {});
}

bool SpriteColliderRect(LPENTITY entity, float width, float height, float offsetX, float offsetY)
{
    engine::ecs::World* world = LiveWorld(entity);
    if (!world || !Finite({width, height, offsetX, offsetY}) || width <= 0.f || height <= 0.f)
        return false;
    const float unit = PixelUnit(*world);
    Collider2DShape shape;
    shape.type = Collider2DShapeType::Rect;
    shape.offset = Local(unit, offsetX, offsetY);
    shape.size = {width * unit, height * unit};
    return SetShapes(entity, {shape});
}

bool SpriteColliderCircle(LPENTITY entity, float radius, float offsetX, float offsetY)
{
    engine::ecs::World* world = LiveWorld(entity);
    if (!world || !Finite({radius, offsetX, offsetY}) || radius <= 0.f)
        return false;
    const float unit = PixelUnit(*world);
    Collider2DShape shape;
    shape.type = Collider2DShapeType::Circle;
    shape.offset = Local(unit, offsetX, offsetY);
    shape.radius = radius * unit;
    return SetShapes(entity, {shape});
}

bool SpriteColliderPolygon(LPENTITY entity, const float* xy, int points)
{
    engine::ecs::World* world = LiveWorld(entity);
    if (!world || !xy || points < 3 || points > static_cast<int>(engine::sprite2d::kCollider2DMaxPoints))
        return false;
    const float unit = PixelUnit(*world);
    std::vector<engine::math::Vec2> local;
    for (int i = 0; i < points; ++i)
    {
        if (!Finite({xy[2 * i], xy[2 * i + 1]}))
            return false;
        local.push_back(Local(unit, xy[2 * i], xy[2 * i + 1]));
    }
    Collider2DShape shape;
    shape.type = Collider2DShapeType::Polygon;
    shape.points = engine::sprite2d::ConvexHull2D(std::move(local));   // any order, kept convex
    if (shape.points.size() < 3u)
        return false;
    return SetShapes(entity, {shape});
}

bool SpriteColliderAuto(LPENTITY entity)
{
    engine::ecs::World* world = LiveWorld(entity);
    const auto* sprite = world ? world->Get<engine::sprite2d::SpriteComponent>(entity) : nullptr;
    if (!sprite)
        return false;
    const auto picture = internal::SpriteView2D().Picture(sprite->image);
    const auto shape = picture ? engine::sprite2d::PolygonFromAlpha2D(*picture, sprite->frame) : std::nullopt;
    return shape && SetShapes(entity, {*shape});
}

bool SpriteColliderPixel(LPENTITY entity)
{
    Collider2DShape shape;
    shape.type = Collider2DShapeType::Pixel;
    return SetShapes(entity, {shape});
}

bool RemoveSpriteCollider(LPENTITY entity)
{
    engine::ecs::World* world = LiveWorld(entity);
    if (!world || !world->Get<Collider2DComponent>(entity))
        return false;
    world->Remove<Collider2DComponent>(entity);
    return true;
}

bool SpriteCollisionLayer(LPENTITY entity, int layer, unsigned mask)
{
    engine::ecs::World* world = LiveWorld(entity);
    if (!world || layer < 0 || layer >= static_cast<int>(engine::sprite2d::kCollider2DLayerCount))
        return false;
    if (!world->Get<Collider2DComponent>(entity) && !SpriteCollider(entity))
        return false;
    Collider2DComponent* collider = world->Get<Collider2DComponent>(entity);
    collider->layer = static_cast<uint32_t>(layer);
    collider->mask = mask;
    return true;
}

bool SpriteTrigger(LPENTITY entity, bool trigger)
{
    engine::ecs::World* world = LiveWorld(entity);
    if (!world || (!world->Get<Collider2DComponent>(entity) && !SpriteCollider(entity)))
        return false;
    world->Get<Collider2DComponent>(entity)->trigger = trigger;
    return true;
}

bool SpriteOverlap(LPENTITY a, LPENTITY b)
{
    const engine::ecs::World* world = LiveWorld(a);
    return world && engine::sprite2d::Overlap2D(*world, a, b, internal::PictureLookup2D());
}

bool SpriteContact(LPENTITY a, LPENTITY b, float* pushX, float* pushY)
{
    const engine::ecs::World* world = LiveWorld(a);
    engine::sprite2d::Contact2D contact;
    if (!world || !engine::sprite2d::Overlap2D(*world, a, b, internal::PictureLookup2D(), &contact))
        return false;
    const float ppu = 1.f / PixelUnit(*world);
    if (pushX)
        *pushX = contact.normal.x * contact.depth * ppu;
    if (pushY)
        *pushY = -contact.normal.y * contact.depth * ppu;   // pixels point down
    return true;
}

bool SpriteCollide(LPENTITY a, LPENTITY b)
{
    const engine::ecs::World* world = LiveWorld(a);
    return world && engine::sprite2d::PixelCollide2D(*world, a, b, internal::PictureLookup2D());
}

bool SpriteHitEnter(LPENTITY entity, LPENTITY other)
{
    return LiveWorld(entity) && internal::Collisions2D().Entered(entity, other);
}

bool SpriteHitExit(LPENTITY entity, LPENTITY other)
{
    // The other one may be gone already (destroyed this frame).
    return internal::Get2DContext().world && internal::Collisions2D().Exited(entity, other);
}

bool SpriteTouching(LPENTITY entity, LPENTITY other)
{
    return LiveWorld(entity) && internal::Collisions2D().Touching(entity, other);
}

LPENTITY SpriteAt(float x, float y)
{
    const engine::ecs::World* world = internal::Get2DContext().world;
    if (!world || !Finite({x, y}))
        return NULL_LPENTITY;
    const engine::math::Vec3 p = engine::sprite2d::VirtualToWorld(Camera(*world), x, y);
    const auto found = engine::sprite2d::QueryPoint2D(*world, {p.x, p.y}, internal::PictureLookup2D());
    return engine::sprite2d::FrontMost2D(*world, found, &internal::SpriteView2D().Layers());
}

LPENTITY SpriteRaycast(float x, float y, float dx, float dy, float maxLength, float* hitX, float* hitY, LPENTITY ignore)
{
    const engine::ecs::World* world = internal::Get2DContext().world;
    if (!world || !Finite({x, y, dx, dy, maxLength}) || maxLength <= 0.f)
        return NULL_LPENTITY;
    const engine::sprite2d::Camera2DComponent camera = Camera(*world);
    const engine::math::Vec3 origin = engine::sprite2d::VirtualToWorld(camera, x, y);
    const auto hit = engine::sprite2d::Raycast2D(*world, {origin.x, origin.y}, {dx, -dy}, maxLength * PixelUnit(*world),
                                                 internal::PictureLookup2D(), 0xFFFFFFFFu, ignore);
    if (!hit)
        return NULL_LPENTITY;
    const engine::math::Vec2 point = engine::sprite2d::WorldToVirtual(camera, {hit->point.x, hit->point.y, 0.f});
    if (hitX)
        *hitX = point.x;
    if (hitY)
        *hitY = point.y;
    return hit->entity;
}

} // namespace Krom
