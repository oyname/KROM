// =============================================================================
// KROM Engine - src/app/Krom2DCamera.cpp
// Krom:: 2D camera (krom2d.h): a camera is 2D while it has a Camera2DComponent.
// The projection follows the window each frame (Update2DCameras).
// =============================================================================
#include "krom2d.h"
#include "KromEntityApi.hpp"
#include "src/app/Krom2DSetup.hpp"

#include "addons/camera/CameraComponents.hpp"
#include "addons/sprite2d/Camera2D.hpp"
#include "addons/sprite2d/SpriteComponents.hpp"

#include <cmath>

namespace Krom {

namespace {

using engine::sprite2d::Camera2DComponent;

bool ValidStretch(int stretch)
{
    return stretch == STRETCH_PIXEL || stretch == STRETCH_FIT || stretch == STRETCH_EXPAND;
}

} // namespace

LPENTITY Create2DCamera(int virtualWidth, int virtualHeight, int stretch, float pixelsPerUnit, const char* name)
{
    engine::ecs::World* world = internal::Get2DContext().world;
    if (!world)
        return NULL_LPENTITY;
    // The new camera is the main camera: the others stop being it.
    world->View<engine::CameraComponent>([](engine::EntityID, engine::CameraComponent& camera) {
        camera.isMainCamera = false;
    });
    const LPENTITY camera = internal::CreateCamera(world, name, {0.f, 0.f, 10.f}, 60.0f, true);
    if (!camera.IsValid())
        return NULL_LPENTITY;
    if (!Set2DMode(camera, virtualWidth, virtualHeight, stretch, pixelsPerUnit))
    {
        internal::DestroyEntityRecursive(*world, camera);
        return NULL_LPENTITY;
    }
    return camera;
}

bool Set2DMode(LPENTITY camera, int virtualWidth, int virtualHeight, int stretch, float pixelsPerUnit)
{
    const internal::Wrapper2DContext ctx = internal::Get2DContext();
    if (!ctx.world || virtualWidth <= 0 || virtualHeight <= 0 || !ValidStretch(stretch))
        return false;
    Camera2DComponent settings;
    if (const Camera2DComponent* existing = ctx.world->IsAlive(camera) ? ctx.world->Get<Camera2DComponent>(camera) : nullptr)
        settings = *existing;
    settings.virtualWidth = static_cast<uint32_t>(virtualWidth);
    settings.virtualHeight = static_cast<uint32_t>(virtualHeight);
    settings.stretch = static_cast<engine::sprite2d::Stretch2D>(stretch);
    settings.pixelsPerUnit = pixelsPerUnit;
    return engine::sprite2d::SetCamera2D(*ctx.world, camera, settings, ctx.viewportWidth, ctx.viewportHeight);
}

bool Set3DMode(LPENTITY camera, float fovYDeg)
{
    engine::ecs::World* world = internal::Get2DContext().world;
    return world && engine::sprite2d::SetCamera3D(*world, camera, fovYDeg);
}

bool Is2DMode(LPENTITY camera)
{
    const engine::ecs::World* world = internal::Get2DContext().world;
    return world && world->IsAlive(camera) && world->Get<engine::CameraComponent>(camera) &&
           world->Get<Camera2DComponent>(camera);
}

bool Camera2DPosition(LPENTITY camera, float x, float y)
{
    engine::ecs::World* world = internal::Get2DContext().world;
    return world && engine::sprite2d::SetCamera2DTopLeft(*world, camera, {x, y});
}

engine::math::Vec2 ScreenToVirtual(LPENTITY camera, float windowX, float windowY)
{
    const internal::Wrapper2DContext ctx = internal::Get2DContext();
    const engine::ecs::World* world = ctx.world;
    if (!world || !world->IsAlive(camera))
        return {};
    const Camera2DComponent* camera2d = world->Get<Camera2DComponent>(camera);
    if (!camera2d)
        return {};
    // The world transform, unless the camera moved since the last frame.
    engine::math::Vec3 position{};
    const auto* transform = world->Get<engine::TransformComponent>(camera);
    const auto* worldTransform = world->Get<engine::WorldTransformComponent>(camera);
    if (worldTransform && !(transform && transform->dirty))
        position = worldTransform->position;
    else if (transform)
        position = transform->localPosition;
    return engine::sprite2d::WindowToVirtual(*camera2d, position, ctx.viewportWidth, ctx.viewportHeight, windowX,
                                             windowY);
}

namespace {
engine::math::Vec2 MouseVirtual()
{
    const internal::Wrapper2DContext ctx = internal::Get2DContext();
    if (!ctx.world)
        return {};
    engine::EntityID camera;
    if (!internal::MainCamera2D(*ctx.world, &camera))
        return {};
    return ScreenToVirtual(camera, static_cast<float>(MouseX()), static_cast<float>(MouseY()));
}
} // namespace

float MouseX2D() { return MouseVirtual().x; }
float MouseY2D() { return MouseVirtual().y; }

} // namespace Krom
