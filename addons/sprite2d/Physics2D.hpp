#pragma once
// =============================================================================
// KROM Engine - addons/sprite2d/Physics2D.hpp
// 2D physics through Jolt (doc/PLAN_2D.md, step 6): Rigidbody2DComponent and
// the solid Collider2D shapes as a shape source of the physics addon
// (addons/physics/PhysicsShapeSource.hpp, header only, no Jolt here).
//
// Bodies stay in the sprite plane (Jolt Plane2D). The flat shapes are extruded
// along Z: rectangle -> box, circle -> cylinder, polygon -> convex hull, pixel ->
// hull of the solid pixels. Trigger colliders stay 2D collision only.
//
// Units: world units like everything in the physics (a 2D camera shows
// pixelsPerUnit virtual pixels per unit, default 100). The wrapper and the
// scripts give velocities in virtual pixels per second.
// =============================================================================
#include "addons/physics/PhysicsShapeSource.hpp"
#include "addons/sprite2d/SpriteBatch.hpp"

#include <map>
#include <mutex>
#include <string>

namespace engine::sprite2d {

// Half the depth of the extruded shapes (world units).
inline constexpr float kPhysics2DHalfDepth = 0.5f;

class Physics2DShapes final : public physics::IPhysicsShapeSource
{
public:
    // Pictures for frame rectangles and pixel shapes; without it only explicit
    // rect, circle and polygon shapes count.
    void SetPictureLookup(SpritePictureLookup lookup) { m_lookup = std::move(lookup); }

    [[nodiscard]] bool BodyOf(const ecs::World& world, EntityID entity, physics::ExternalBody& out) const override;
    void ForEachShape(const ecs::World& world,
                      const std::function<void(EntityID, const physics::ExternalShape&)>& emit) const override;

    // Forget cached pixel hulls (pictures changed).
    void ClearCache();

private:
    SpritePictureLookup m_lookup;
    // Hull of the solid pixels per image and frame (pixel shapes, built once).
    mutable std::mutex m_cacheMutex;
    mutable std::map<std::pair<std::string, uint32_t>, std::vector<math::Vec2>> m_pixelHulls;
};

// Virtual pixels per world unit of the 2D main camera (100 without one).
[[nodiscard]] float Physics2DPixelsPerUnit(const ecs::World& world);
// Virtual pixels (y down) to world units (y up) and back, for velocities and forces.
[[nodiscard]] inline math::Vec3 PixelsToWorld2D(const math::Vec2& v, float pixelsPerUnit) noexcept
{
    return {v.x / pixelsPerUnit, -v.y / pixelsPerUnit, 0.f};
}
[[nodiscard]] inline math::Vec2 WorldToPixels2D(const math::Vec3& v, float pixelsPerUnit) noexcept
{
    return {v.x * pixelsPerUnit, -v.y * pixelsPerUnit};
}

// The physics parameters of a 2D body (planar, fixedRotation = no turn about Z).
[[nodiscard]] physics::ExternalBody ToExternalBody(const struct Rigidbody2DComponent& body);

} // namespace engine::sprite2d
