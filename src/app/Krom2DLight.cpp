// =============================================================================
// KROM Engine - src/app/Krom2DLight.cpp
// Krom:: 2D light (krom2d.h): entities with a Light2DComponent. Radius and
// height in virtual pixels of the main 2D camera, colours 0..255 (sRGB).
// =============================================================================
#include "krom2d.h"
#include "KromEntityApi.hpp"
#include "src/app/Krom2DSetup.hpp"

#include "addons/sprite2d/Camera2D.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"

#include <algorithm>
#include <cmath>

namespace Krom {

namespace {

using engine::sprite2d::Light2DComponent;

engine::ecs::World* LiveWorld()
{
    return internal::Get2DContext().world;
}

Light2DComponent* LightOf(LPENTITY entity)
{
    engine::ecs::World* world = LiveWorld();
    return world && world->IsAlive(entity) ? world->Get<Light2DComponent>(entity) : nullptr;
}

engine::sprite2d::Camera2DComponent Camera(const engine::ecs::World& world)
{
    if (const auto* camera = internal::MainCamera2D(world))
        return *camera;
    return {};
}

float PixelsPerUnit()
{
    const engine::ecs::World* world = LiveWorld();
    const float ppu = world ? Camera(*world).pixelsPerUnit : 100.f;
    return ppu > 0.f ? ppu : 100.f;
}

engine::math::Vec4 Color255(int r, int g, int b)
{
    return {static_cast<float>(std::clamp(r, 0, 255)) / 255.f, static_cast<float>(std::clamp(g, 0, 255)) / 255.f,
            static_cast<float>(std::clamp(b, 0, 255)) / 255.f, 1.f};
}

} // namespace

LPENTITY CreateLight2D(int type, float x, float y, float radius, int r, int g, int b, float intensity)
{
    engine::ecs::World* world = LiveWorld();
    if (!world || (type != LIGHT_POINT && type != LIGHT_GLOBAL) || !std::isfinite(radius) || !std::isfinite(intensity))
        return NULL_LPENTITY;
    const LPENTITY entity = internal::CreateEntity(world, type == LIGHT_GLOBAL ? "Global Light 2D" : "Light 2D");
    if (!entity.IsValid())
        return NULL_LPENTITY;
    Light2DComponent light;
    light.type = type == LIGHT_GLOBAL ? engine::sprite2d::Light2DType::Global : engine::sprite2d::Light2DType::Point;
    light.color = Color255(r, g, b);
    light.intensity = std::max(intensity, 0.f);
    light.radius = std::max(radius, 0.f) / PixelsPerUnit();
    world->Add<Light2DComponent>(entity, light);
    (void)internal::SetPosition(world, entity, engine::sprite2d::VirtualToWorld(Camera(*world), x, y));
    return entity;
}

bool Light2DColor(LPENTITY entity, int r, int g, int b, float intensity)
{
    Light2DComponent* light = LightOf(entity);
    if (!light || !std::isfinite(intensity))
        return false;
    light->color = Color255(r, g, b);
    light->intensity = std::max(intensity, 0.f);
    return true;
}

bool Light2DRadius(LPENTITY entity, float radius, float falloff)
{
    Light2DComponent* light = LightOf(entity);
    if (!light || !std::isfinite(radius) || !std::isfinite(falloff) || radius < 0.f || falloff <= 0.f)
        return false;
    light->radius = radius / PixelsPerUnit();
    light->falloff = falloff;
    return true;
}

bool Light2DHeight(LPENTITY entity, float height)
{
    Light2DComponent* light = LightOf(entity);
    if (!light || !std::isfinite(height) || height < 0.f)
        return false;
    light->height = height / PixelsPerUnit();
    return true;
}

bool Light2DEnable(LPENTITY entity, bool enabled)
{
    Light2DComponent* light = LightOf(entity);
    if (!light)
        return false;
    light->enabled = enabled;
    return true;
}

bool Light2DShadows(LPENTITY light, bool enabled, float strength)
{
    engine::ecs::World* world = internal::Get2DContext().world;
    auto* component = world && world->IsAlive(light) ? world->Get<engine::sprite2d::Light2DComponent>(light) : nullptr;
    if (!component || !std::isfinite(strength))
        return false;
    component->shadows = enabled;
    component->shadowStrength = std::clamp(strength, 0.f, 1.f);
    return true;
}

bool ShadowCaster(LPENTITY entity, bool enabled, bool selfShadow)
{
    engine::ecs::World* world = internal::Get2DContext().world;
    if (!world || !world->IsAlive(entity))
        return false;
    engine::sprite2d::ShadowCaster2DComponent caster;
    caster.enabled = enabled;
    caster.selfShadow = selfShadow;
    world->SetComponent(entity, caster);
    return true;
}

} // namespace Krom
