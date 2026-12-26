// =============================================================================
// KROM Engine - src/app/Krom2DPhysics.cpp
// Krom:: 2D physics (krom2d.h): Rigidbody2DComponent on sprites, velocities and
// forces in virtual pixels through the game's physics (script::IPhysicsService,
// so the wrapper links without Jolt). Without physics in the build the body
// commands still set the component; moving it gives false.
// =============================================================================
#include "krom2d.h"
#include "src/app/Krom2DSetup.hpp"

#include "addons/script/IPhysicsService.hpp"
#include "addons/sprite2d/Physics2D.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"

#include <algorithm>

namespace Krom {

namespace {

using engine::sprite2d::Rigidbody2DComponent;

Rigidbody2DComponent* Body(LPENTITY entity)
{
    engine::ecs::World* world = internal::Get2DContext().world;
    return world && world->IsAlive(entity) ? world->Get<Rigidbody2DComponent>(entity) : nullptr;
}

float PixelsPerUnit()
{
    const engine::ecs::World* world = internal::Get2DContext().world;
    return world ? engine::sprite2d::Physics2DPixelsPerUnit(*world) : 100.f;
}

} // namespace

bool SpriteBody(LPENTITY entity, int type, float mass)
{
    engine::ecs::World* world = internal::Get2DContext().world;
    if (!world || !world->IsAlive(entity) || type < BODY_STATIC || type > BODY_KINEMATIC)
        return false;
    Rigidbody2DComponent body;
    if (const auto* existing = world->Get<Rigidbody2DComponent>(entity))
        body = *existing;
    body.type = static_cast<engine::sprite2d::Body2DType>(type);
    body.mass = std::max(mass, 0.001f);
    world->SetComponent(entity, body);
    // A body needs a form: the frame rectangle when there is no collider.
    if (!world->Get<engine::sprite2d::Collider2DComponent>(entity))
        world->SetComponent(entity, engine::sprite2d::Collider2DComponent{});
    return true;
}

bool RemoveSpriteBody(LPENTITY entity)
{
    engine::ecs::World* world = internal::Get2DContext().world;
    if (!world || !world->IsAlive(entity) || !world->Get<Rigidbody2DComponent>(entity))
        return false;
    world->Remove<Rigidbody2DComponent>(entity);
    return true;
}

bool SpriteBodyMaterial(LPENTITY entity, float friction, float bounce)
{
    Rigidbody2DComponent* body = Body(entity);
    if (!body)
        return false;
    body->friction = std::max(friction, 0.f);
    body->restitution = std::clamp(bounce, 0.f, 1.f);
    return true;
}

bool SpriteBodyDamping(LPENTITY entity, float linear, float angular)
{
    Rigidbody2DComponent* body = Body(entity);
    if (!body)
        return false;
    body->linearDamping = std::max(linear, 0.f);
    body->angularDamping = std::max(angular, 0.f);
    return true;
}

bool SpriteGravityScale(LPENTITY entity, float scale)
{
    Rigidbody2DComponent* body = Body(entity);
    if (!body)
        return false;
    body->gravityScale = scale;
    return true;
}

bool SpriteFixedRotation(LPENTITY entity, bool fixed)
{
    Rigidbody2DComponent* body = Body(entity);
    if (!body)
        return false;
    body->fixedRotation = fixed;
    return true;
}

bool SpriteVelocity(LPENTITY entity, float vx, float vy)
{
    engine::script::IPhysicsService* physics = internal::Get2DContext().physics;
    return physics && Body(entity) &&
           physics->SetLinearVelocity(entity, engine::sprite2d::PixelsToWorld2D({vx, vy}, PixelsPerUnit()));
}

bool SpriteGetVelocity(LPENTITY entity, float* vx, float* vy)
{
    engine::script::IPhysicsService* physics = internal::Get2DContext().physics;
    engine::math::Vec3 velocity{};
    if (!physics || !Body(entity) || !physics->GetLinearVelocity(entity, velocity))
        return false;
    const engine::math::Vec2 pixels = engine::sprite2d::WorldToPixels2D(velocity, PixelsPerUnit());
    if (vx) *vx = pixels.x;
    if (vy) *vy = pixels.y;
    return true;
}

bool SpriteImpulse(LPENTITY entity, float ix, float iy)
{
    engine::script::IPhysicsService* physics = internal::Get2DContext().physics;
    return physics && Body(entity) &&
           physics->AddImpulse(entity, engine::sprite2d::PixelsToWorld2D({ix, iy}, PixelsPerUnit()));
}

bool SpriteForce(LPENTITY entity, float fx, float fy)
{
    engine::script::IPhysicsService* physics = internal::Get2DContext().physics;
    return physics && Body(entity) &&
           physics->AddForce(entity, engine::sprite2d::PixelsToWorld2D({fx, fy}, PixelsPerUnit()));
}

bool Gravity2D(float gx, float gy)
{
    engine::script::IPhysicsService* physics = internal::Get2DContext().physics;
    return physics && physics->SetGravity(engine::sprite2d::PixelsToWorld2D({gx, gy}, PixelsPerUnit()));
}

} // namespace Krom
