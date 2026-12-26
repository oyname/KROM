#pragma once
// =============================================================================
// KROM Engine - addons/physics/PhysicsShapeSource.hpp
// Bodies and shapes that other addons give the physics, without the physics
// knowing their components (and without Jolt). The 2D addon (sprite2d) uses it:
// Rigidbody2DComponent becomes a body that stays in the XY plane, its
// Collider2D shapes become flat Jolt shapes.
//
// PhysicsWorld::SetShapeSource registers one source; Sync asks it in every
// frame like it reads RigidBodyComponent and ColliderComponent.
// =============================================================================
#include "addons/physics/PhysicsComponents.hpp"
#include "core/Math.hpp"
#include "core/Types.hpp"

#include <functional>
#include <vector>

namespace engine::ecs { class World; }

namespace engine::physics {

struct ExternalBody
{
    RigidBodyComponent params{};
    // Only X/Y translation and the rotation about Z (Jolt Plane2D): 2D games.
    bool planar = false;
};

struct ExternalShape
{
    enum class Kind : uint8_t { Box, Sphere, Capsule, Cylinder, ConvexHull };
    Kind kind = Kind::Box;
    // In the entity's own space, before its scale (like ColliderComponent shapes).
    math::Vec3 center{0.f, 0.f, 0.f};
    math::Quat orientation = math::Quat::Identity();
    math::Vec3 halfExtents{0.5f, 0.5f, 0.5f};   // Box
    float radius = 0.5f;                          // Sphere, Capsule, Cylinder
    float halfHeight = 0.5f;                      // Capsule (cylinder part), Cylinder; along the local Y axis
    std::vector<math::Vec3> points;               // ConvexHull, at least 4 not in one plane
};

class IPhysicsShapeSource
{
public:
    virtual ~IPhysicsShapeSource() = default;
    // True when the entity is a body of this source; the walk up the hierarchy
    // asks it like RigidBodyComponent (the topmost body owns the shapes below).
    [[nodiscard]] virtual bool BodyOf(const ecs::World& world, EntityID entity, ExternalBody& out) const = 0;
    // Every solid shape of this source, with the entity it sits on.
    virtual void ForEachShape(const ecs::World& world,
                              const std::function<void(EntityID, const ExternalShape&)>& emit) const = 0;
};

} // namespace engine::physics
