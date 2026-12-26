#pragma once
// =============================================================================
// KROM Engine - addons/sprite2d/Camera2D.hpp
// Virtual resolution: the game works in virtualWidth x virtualHeight pixels
// (y down, 0,0 at the top left of the start view), the engine scales that to
// the window. 1 world unit = pixelsPerUnit virtual pixels, world y points up.
//
// What a window with another size or aspect ratio shows:
//   Pixel:  whole multiples only; the rest of the window shows more world.
//   Fit:    the whole virtual area, scaled smoothly; more world on the longer side.
//   Expand: the virtual height, scaled smoothly; wider windows show more width.
// Black bars instead of more world need a viewport rectangle per camera, which
// the renderer does not offer yet (see doc/PLAN_2D.md).
// =============================================================================
#include "addons/sprite2d/SpriteComponents.hpp"
#include "core/Math.hpp"

#include <cstdint>

namespace engine { struct CameraComponent; }
namespace engine::ecs { class World; }

namespace engine::sprite2d {

struct Camera2DView
{
    float orthoHalfHeight = 1.f;   // world units, for CameraComponent::orthoSize
    float aspect = 1.f;            // window width / height
    float screenPixelsPerVirtualPixel = 1.f;
};

[[nodiscard]] Camera2DView ComputeCamera2DView(const Camera2DComponent& camera, uint32_t windowWidth,
                                               uint32_t windowHeight) noexcept;

// Virtual pixels (y down) to world (y up) and back.
[[nodiscard]] math::Vec3 VirtualToWorld(const Camera2DComponent& camera, float x, float y, float z = 0.f) noexcept;
[[nodiscard]] math::Vec2 WorldToVirtual(const Camera2DComponent& camera, const math::Vec3& world) noexcept;
// Distance of a 2D camera in front of the sprite plane (z = 0), in world units.
inline constexpr float kCamera2DDistance = 10.f;
// Where the camera stands so that virtual 0,0 is the top left of its view.
[[nodiscard]] math::Vec3 Camera2DHome(const Camera2DComponent& camera, float distance = 10.f) noexcept;

// A window pixel (0,0 top left) to virtual pixels of the world, for the mouse.
[[nodiscard]] math::Vec2 WindowToVirtual(const Camera2DComponent& camera, const math::Vec3& cameraPosition,
                                         uint32_t windowWidth, uint32_t windowHeight, float x, float y) noexcept;

// Sets projection, ortho size and aspect of every camera that has a
// Camera2DComponent, for this window size. Call once per frame before the view
// is built.
void UpdateCameras2D(ecs::World& world, uint32_t windowWidth, uint32_t windowHeight);

// Switches the camera of an entity (CameraComponent) to 2D with these settings:
// orthographic, looking along -z, virtual 0,0 at the top left of its view.
// False without a camera or with invalid settings.
bool SetCamera2D(ecs::World& world, EntityID camera, const Camera2DComponent& settings, uint32_t windowWidth,
                 uint32_t windowHeight);
// Back to a perspective camera; the position stays.
bool SetCamera3D(ecs::World& world, EntityID camera, float fovYDeg);
// Scrolling: the camera looks at the virtual area whose top left is topLeft.
bool SetCamera2DTopLeft(ecs::World& world, EntityID camera, const math::Vec2& topLeft);
// Camera2D of the main camera, or of the first camera when none is main. Null when the
// main camera is a 3D camera.
[[nodiscard]] const Camera2DComponent* FindMainCamera2D(const ecs::World& world, EntityID* outCamera = nullptr);
void ApplyCamera2D(const Camera2DComponent& camera2d, CameraComponent& camera, uint32_t windowWidth,
                   uint32_t windowHeight) noexcept;

} // namespace engine::sprite2d
