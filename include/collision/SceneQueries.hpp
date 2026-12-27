#pragma once
#include "core/Math.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include <vector>

namespace engine::collision {

using engine::math::Vec3;

struct Ray
{
    Vec3 origin{};
    Vec3 direction{0.f, 0.f, -1.f};
};

struct AABB
{
    Vec3 min{};
    Vec3 max{};
};

struct Sphere
{
    Vec3 center{};
    float radius = 0.f;
};

struct Triangle
{
    Vec3 a{}, b{}, c{};
};

struct RaycastHit
{
    EntityID entity = NULL_ENTITY;
    float distance = 0.f;
    Vec3 position{};
    uint32_t submeshIndex = UINT32_MAX; // Only a triangle hit identifies a material slot.
    Vec3 normal{};
};

struct RaycastCandidate
{
    EntityID entity = NULL_ENTITY;
    AABB aabb{};
    Sphere sphere{};
    float sphereDistance = 0.f;
    float boundsDistance = 0.f;
};

// Welt-AABB einer OBBComponent — umschliesst die (gedrehte, skalierte) Box konservativ.
[[nodiscard]] AABB ComputeWorldAABB(const OBBComponent& obb, const WorldTransformComponent& transform) noexcept;
// Welt-AABB aller Formen einer ColliderComponent (Kapsel als umschliessende Box).
// false, wenn sie keine Form hat.
[[nodiscard]] bool ComputeWorldAABB(const ColliderComponent& collider, const WorldTransformComponent& transform,
                                    AABB& out) noexcept;

class SceneQueries
{
public:
    // Alle Entities mit BoundsComponent (Mesh-Bounds) — z.B. fuer Editor-Picking.
    void Build(const ecs::World& world);
    // Kollisions-Sicht fuer Gameplay: ColliderComponent bzw. OBBComponent (ohne
    // Trigger) haben Vorrang vor den Mesh-Bounds; Entities nur mit Trigger-OBB
    // werden ignoriert.
    void BuildColliders(const ecs::World& world);

    bool Raycast(const Ray& ray, float maxDistance, RaycastHit& outHit) const;
    std::vector<RaycastCandidate> CollectRaycastCandidates(const Ray& ray, float maxDistance) const;
    std::vector<EntityID> OverlapSphere(const Sphere& sphere) const;
    std::vector<EntityID> OverlapAABB(const AABB& aabb) const;
    bool SweepSphere(const Sphere& sphere, const Vec3& delta, RaycastHit& outHit) const;

    static bool Intersects(const AABB& a, const AABB& b) noexcept;
    static bool Intersects(const Sphere& a, const Sphere& b) noexcept;
    static bool Intersects(const Sphere& s, const AABB& b) noexcept;
    static bool IntersectRayAABB(const Ray& ray, const AABB& box, float maxDistance, float& outT) noexcept;
    static bool IntersectRaySphere(const Ray& ray, const Sphere& sphere, float maxDistance, float& outT) noexcept;
    static bool IntersectRayTriangle(const Ray& ray, const Triangle& tri, float maxDistance, float& outT, Vec3& outNormal) noexcept;

private:
    struct Entry
    {
        EntityID entity = NULL_ENTITY;
        AABB aabb{};
        Sphere sphere{};
    };

    std::vector<Entry> m_entries;
};

} // namespace engine::collision
