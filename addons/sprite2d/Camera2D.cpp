// =============================================================================
// KROM Engine - addons/sprite2d/Camera2D.cpp
// =============================================================================
#include "addons/sprite2d/Camera2D.hpp"

#include "addons/camera/CameraComponents.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace engine::sprite2d {

namespace {

float Ppu(const Camera2DComponent& camera) noexcept
{
    return camera.pixelsPerUnit > 0.f ? camera.pixelsPerUnit : 100.f;
}

} // namespace

Camera2DView ComputeCamera2DView(const Camera2DComponent& camera, uint32_t windowWidth, uint32_t windowHeight) noexcept
{
    Camera2DView view;
    const float vw = static_cast<float>(std::max(camera.virtualWidth, 1u));
    const float vh = static_cast<float>(std::max(camera.virtualHeight, 1u));
    const float w = static_cast<float>(std::max(windowWidth, 1u));
    const float h = static_cast<float>(std::max(windowHeight, 1u));
    const float ppu = Ppu(camera);
    view.aspect = w / h;
    float visibleVirtualHeight = vh;   // virtual pixels from top to bottom of the window
    switch (camera.stretch)
    {
    case Stretch2D::Pixel:
    {
        const float scale = std::max(1.f, std::floor(std::min(w / vw, h / vh)));
        visibleVirtualHeight = h / scale;
        break;
    }
    case Stretch2D::Expand:
        visibleVirtualHeight = vh;
        break;
    case Stretch2D::Fit:
    default:
        visibleVirtualHeight = view.aspect >= vw / vh ? vh : vw / view.aspect;
        break;
    }
    view.screenPixelsPerVirtualPixel = h / visibleVirtualHeight;
    view.orthoHalfHeight = 0.5f * visibleVirtualHeight / ppu;
    return view;
}

math::Vec3 VirtualToWorld(const Camera2DComponent& camera, float x, float y, float z) noexcept
{
    const float ppu = Ppu(camera);
    return {x / ppu, -y / ppu, z};
}

math::Vec2 WorldToVirtual(const Camera2DComponent& camera, const math::Vec3& world) noexcept
{
    const float ppu = Ppu(camera);
    return {world.x * ppu, -world.y * ppu};
}

math::Vec3 Camera2DHome(const Camera2DComponent& camera, float distance) noexcept
{
    const math::Vec3 center = VirtualToWorld(camera, 0.5f * static_cast<float>(camera.virtualWidth),
                                             0.5f * static_cast<float>(camera.virtualHeight));
    return {center.x, center.y, distance};
}

math::Vec2 WindowToVirtual(const Camera2DComponent& camera, const math::Vec3& cameraPosition,
                           uint32_t windowWidth, uint32_t windowHeight, float x, float y) noexcept
{
    const Camera2DView view = ComputeCamera2DView(camera, windowWidth, windowHeight);
    const float scale = view.screenPixelsPerVirtualPixel > 0.f ? view.screenPixelsPerVirtualPixel : 1.f;
    const math::Vec2 center = WorldToVirtual(camera, cameraPosition);
    return {center.x + (x - 0.5f * static_cast<float>(windowWidth)) / scale,
            center.y + (y - 0.5f * static_cast<float>(windowHeight)) / scale};
}

void ApplyCamera2D(const Camera2DComponent& camera2d, CameraComponent& camera, uint32_t windowWidth,
                   uint32_t windowHeight) noexcept
{
    const Camera2DView view = ComputeCamera2DView(camera2d, windowWidth, windowHeight);
    camera.projection = ProjectionType::Orthographic;
    camera.orthoSize = view.orthoHalfHeight;
    camera.aspectRatio = view.aspect;
}

void UpdateCameras2D(ecs::World& world, uint32_t windowWidth, uint32_t windowHeight)
{
    if (windowWidth == 0u || windowHeight == 0u)
        return;
    // Read first, write only what changed: a write stamps the camera as changed
    // (change tracking), which every frame would defeat caches and mark scenes edited.
    std::vector<EntityID> changed;
    std::as_const(world).View<Camera2DComponent, CameraComponent>(
        [&](EntityID id, const Camera2DComponent& camera2d, const CameraComponent& camera) {
            CameraComponent updated = camera;
            ApplyCamera2D(camera2d, updated, windowWidth, windowHeight);
            if (updated.projection != camera.projection || updated.orthoSize != camera.orthoSize ||
                updated.aspectRatio != camera.aspectRatio)
                changed.push_back(id);
        });
    for (const EntityID id : changed)
        if (const Camera2DComponent* camera2d = std::as_const(world).Get<Camera2DComponent>(id))
            if (CameraComponent* camera = world.Get<CameraComponent>(id))
                ApplyCamera2D(*camera2d, *camera, windowWidth, windowHeight);

    // A 2D camera looks along -z at the sprites on z = 0: standing in the sprite
    // plane or behind it, it would show nothing (black game view). Moved in front.
    std::vector<EntityID> behind;
    std::as_const(world).View<Camera2DComponent, CameraComponent, TransformComponent>(
        [&](EntityID id, const Camera2DComponent&, const CameraComponent& camera, const TransformComponent& transform) {
            if (!(transform.localPosition.z > camera.nearPlane))
                behind.push_back(id);
        });
    for (const EntityID id : behind)
        if (TransformComponent* transform = world.Get<TransformComponent>(id))
        {
            transform->localPosition.z = kCamera2DDistance;
            transform->dirty = true;
        }

    // A tilted 2D camera would show the plane askew: only its turn around z stays
    // (twist of the rotation), whatever the editor, a script or the wrapper set.
    std::vector<EntityID> tilted;
    std::as_const(world).View<Camera2DComponent, TransformComponent>(
        [&](EntityID id, const Camera2DComponent&, const TransformComponent& transform) {
            const math::Quat& q = transform.localRotation;
            if (std::abs(q.x) > 1e-6f || std::abs(q.y) > 1e-6f)
                tilted.push_back(id);
        });
    for (const EntityID id : tilted)
        if (TransformComponent* transform = world.Get<TransformComponent>(id))
        {
            const math::Quat& q = transform->localRotation;
            const float length = std::sqrt(q.z * q.z + q.w * q.w);
            transform->localRotation = length > 1e-6f ? math::Quat{0.f, 0.f, q.z / length, q.w / length}
                                                      : math::Quat::Identity();
            transform->dirty = true;
        }
}

bool SetCamera2D(ecs::World& world, EntityID camera, const Camera2DComponent& settings, uint32_t windowWidth,
                 uint32_t windowHeight)
{
    if (!world.IsAlive(camera) || settings.virtualWidth == 0u || settings.virtualHeight == 0u ||
        !std::isfinite(settings.pixelsPerUnit) || settings.pixelsPerUnit <= 0.f ||
        static_cast<uint32_t>(settings.stretch) > static_cast<uint32_t>(Stretch2D::Expand))
        return false;
    CameraComponent* component = world.Get<CameraComponent>(camera);
    if (!component)
        return false;
    ApplyCamera2D(settings, *component, windowWidth, windowHeight);
    const float nearPlane = component->nearPlane;   // Add below may move the components
    if (Camera2DComponent* existing = world.Get<Camera2DComponent>(camera))
        *existing = settings;
    else
        world.Add<Camera2DComponent>(camera, settings);
    if (TransformComponent* transform = world.Get<TransformComponent>(camera))
    {
        transform->localPosition = Camera2DHome(settings, transform->localPosition.z > nearPlane
                                                              ? transform->localPosition.z : kCamera2DDistance);
        transform->localRotation = math::Quat::Identity();
        transform->dirty = true;
    }
    return true;
}

bool SetCamera3D(ecs::World& world, EntityID camera, float fovYDeg)
{
    if (!world.IsAlive(camera) || !std::isfinite(fovYDeg) || fovYDeg <= 1.f || fovYDeg >= 179.f)
        return false;
    CameraComponent* component = world.Get<CameraComponent>(camera);
    if (!component)
        return false;
    component->projection = ProjectionType::Perspective;
    component->fovYDeg = fovYDeg;
    if (std::as_const(world).Get<Camera2DComponent>(camera))
        world.Remove<Camera2DComponent>(camera);
    return true;
}

bool SetCamera2DTopLeft(ecs::World& world, EntityID camera, const math::Vec2& topLeft)
{
    const Camera2DComponent* camera2d = world.IsAlive(camera) ? std::as_const(world).Get<Camera2DComponent>(camera) : nullptr;
    if (!camera2d || !std::isfinite(topLeft.x) || !std::isfinite(topLeft.y))
        return false;
    const Camera2DComponent settings = *camera2d;
    TransformComponent* transform = world.Get<TransformComponent>(camera);
    if (!transform)
        return false;
    transform->localPosition = VirtualToWorld(settings, topLeft.x + 0.5f * static_cast<float>(settings.virtualWidth),
                                              topLeft.y + 0.5f * static_cast<float>(settings.virtualHeight),
                                              transform->localPosition.z);
    transform->dirty = true;
    return true;
}

const Camera2DComponent* FindMainCamera2D(const ecs::World& world, EntityID* outCamera)
{
    const Camera2DComponent* found = nullptr;
    const Camera2DComponent* fallback = nullptr;
    EntityID foundId = NULL_ENTITY, fallbackId = NULL_ENTITY;
    bool anyMain = false;
    world.View<CameraComponent>([&](EntityID id, const CameraComponent& camera) {
        const Camera2DComponent* camera2d = world.Get<Camera2DComponent>(id);
        anyMain = anyMain || camera.isMainCamera;
        if (camera2d && camera.isMainCamera && !found) { found = camera2d; foundId = id; }
        if (camera2d && !fallback) { fallback = camera2d; fallbackId = id; }
    });
    // A main camera without 2D means 3D, even if another camera has 2D.
    if (!found && !anyMain)
    {
        found = fallback;
        foundId = fallbackId;
    }
    if (outCamera)
        *outCamera = found ? foundId : NULL_ENTITY;
    return found;
}

} // namespace engine::sprite2d
