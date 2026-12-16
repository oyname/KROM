#include "scene/BoundsSystem.hpp"
#include <utility>
#include "ecs/Components.hpp"
#include "jobs/JobSystem.hpp"
#include "scene/TransformSystem.hpp"
#include <cmath>
#include <vector>

namespace engine {

void BoundsSystem::TransformAABB(const math::Vec3& localCenter,
                                 const math::Vec3& localExtents,
                                 const math::Mat4& worldMatrix,
                                 math::Vec3& outWorldCenter,
                                 math::Vec3& outWorldExtents) noexcept
{
    outWorldCenter = worldMatrix.TransformPoint(localCenter);

    const math::Mat4& m = worldMatrix;
    outWorldExtents.x =
        std::abs(m.m[0][0]) * localExtents.x +
        std::abs(m.m[1][0]) * localExtents.y +
        std::abs(m.m[2][0]) * localExtents.z;
    outWorldExtents.y =
        std::abs(m.m[0][1]) * localExtents.x +
        std::abs(m.m[1][1]) * localExtents.y +
        std::abs(m.m[2][1]) * localExtents.z;
    outWorldExtents.z =
        std::abs(m.m[0][2]) * localExtents.x +
        std::abs(m.m[1][2]) * localExtents.y +
        std::abs(m.m[2][2]) * localExtents.z;
}

namespace {

// World transform of the local box: the entity's world matrix after meshToLocal.
math::Mat4 BoxToWorld(const BoundsComponent& bounds, const math::Mat4& world) noexcept
{
    return world * bounds.meshToLocal;
}

} // namespace

void BoundsSystem::Update(ecs::World& world)
{
    // Find the stale boxes through a const World (reads stamp no change
    // version, see World::ChangeVersion), then write only those.
    std::vector<EntityID> stale;
    const ecs::World& readWorld = world;
    readWorld.View<WorldTransformComponent, BoundsComponent, TransformComponent>(
        [&](EntityID id, const WorldTransformComponent&, const BoundsComponent& bounds,
            const TransformComponent& transform)
        {
            if (transform.worldVersion != bounds.lastTransformVersion || bounds.localDirty)
                stale.push_back(id);
        });
    for (const EntityID id : stale)
    {
        const WorldTransformComponent& worldTransform = *readWorld.Get<WorldTransformComponent>(id);
        const TransformComponent& transform = *readWorld.Get<TransformComponent>(id);
        BoundsComponent& bounds = *world.Get<BoundsComponent>(id);
        {
            TransformAABB(bounds.centerLocal,
                          bounds.extentsLocal,
                          BoxToWorld(bounds, worldTransform.matrix),
                          bounds.centerWorld,
                          bounds.extentsWorld);

            bounds.boundingSphere = bounds.extentsWorld.Length();
            bounds.lastTransformVersion = transform.worldVersion;
            bounds.localDirty = false;
        }
    }
}

void BoundsSystem::Update(ecs::World& world, jobs::JobSystem& js)
{
    // Only the stale boxes (reads through a const World stamp no change version).
    std::vector<EntityID> entities;
    const ecs::World& readWorld = world;
    readWorld.View<WorldTransformComponent, BoundsComponent, TransformComponent>(
        [&](EntityID id, const WorldTransformComponent&, const BoundsComponent& bounds,
            const TransformComponent& transform)
        {
            if (transform.worldVersion != bounds.lastTransformVersion || bounds.localDirty)
                entities.push_back(id);
        });

    if (entities.empty())
        return;

    const auto result = js.ParallelFor(entities.size(), [&](size_t begin, size_t end)
    {
        for (size_t i = begin; i < end; ++i)
        {
            const EntityID id = entities[i];
            const auto* wt     = readWorld.Get<WorldTransformComponent>(id);
            const auto* tc     = readWorld.Get<TransformComponent>(id);
            auto*       bounds = world.Get<BoundsComponent>(id);
            if (!wt || !bounds || !tc) continue;

            TransformAABB(bounds->centerLocal, bounds->extentsLocal, BoxToWorld(*bounds, wt->matrix),
                          bounds->centerWorld, bounds->extentsWorld);

            bounds->boundingSphere      = bounds->extentsWorld.Length();
            bounds->lastTransformVersion = tc->worldVersion;
            bounds->localDirty          = false;
        }
    });
    if (!result.Succeeded())
        Debug::LogError("BoundsSystem::Update parallel pass failed");
}

namespace {

// True when the stored WorldTransformComponent of `entity` is exactly what
// TransformSystem::ComputeCurrentWorldTransform() would compute now: no entity
// in the parent chain is dirty or behind its parent's world version (the
// conditions under which TransformSystem::Update() would recompute it), and
// every link follows the parent rules of ComputeCurrentWorldTransform().
// Anything unusual (self-parent, parent without transform components, a
// cycle, a never-updated entity) answers false and takes the full path.
bool StoredWorldTransformIsCurrent(const ecs::World& world, EntityID entity) noexcept
{
    EntityID cursor = entity;
    for (uint32_t depth = 0u; depth < 1024u; ++depth)
    {
        const TransformComponent* local = std::as_const(world).Get<TransformComponent>(cursor);
        if (!local || !world.Has<WorldTransformComponent>(cursor) ||
            local->dirty || local->worldVersion == 0u)
            return false;

        EntityID parent = NULL_ENTITY;
        if (const auto* link = std::as_const(world).Get<ParentComponent>(cursor);
            link && world.IsAlive(link->parent))
        {
            // Update() and ComputeCurrentWorldTransform() treat these differently.
            if (link->parent == cursor ||
                !world.Has<TransformComponent>(link->parent) ||
                !world.Has<WorldTransformComponent>(link->parent))
                return false;
            parent = link->parent;
        }

        if (!parent.IsValid())
            // Root now. A non-zero parent version means it was last computed as a
            // child (detached without dirty): stored value is not the root value.
            return local->parentWorldVersion == 0u;

        if (local->parentWorldVersion != world.Get<TransformComponent>(parent)->worldVersion)
            return false;
        cursor = parent;
    }
    return false;   // parent cycle
}

} // namespace

bool BoundsSystem::ComputeCurrentWorldBounds(const ecs::World& world, EntityID id,
                                             math::Vec3& outCenter, math::Vec3& outExtents) noexcept
{
    const BoundsComponent* bounds = std::as_const(world).Get<BoundsComponent>(id);   // null when dead
    if (!bounds)
        return false;

    const TransformComponent* transform = std::as_const(world).Get<TransformComponent>(id);
    const WorldTransformComponent* worldTransform = std::as_const(world).Get<WorldTransformComponent>(id);
    if (transform && worldTransform)
    {
        if (!bounds->localDirty && bounds->lastTransformVersion == transform->worldVersion &&
            StoredWorldTransformIsCurrent(world, id))
        {
            outCenter = bounds->centerWorld;
            outExtents = bounds->extentsWorld;
            return true;
        }
        const WorldTransformComponent current = TransformSystem::ComputeCurrentWorldTransform(world, id);
        TransformAABB(bounds->centerLocal, bounds->extentsLocal, BoxToWorld(*bounds, current.matrix), outCenter, outExtents);
        return true;
    }
    if (worldTransform)
    {
        TransformAABB(bounds->centerLocal, bounds->extentsLocal, BoxToWorld(*bounds, worldTransform->matrix), outCenter, outExtents);
        return true;
    }
    outCenter = bounds->centerWorld;
    outExtents = bounds->extentsWorld;
    return true;
}

void BoundsSystem::ComputeBoundsForEntity(ecs::World& world,
                                          EntityID id) noexcept
{
    if (!world.IsAlive(id))
        return;

    const auto* worldTransform = std::as_const(world).Get<WorldTransformComponent>(id);
    auto* bounds = world.Get<BoundsComponent>(id);
    const auto* transform = std::as_const(world).Get<TransformComponent>(id);
    if (!worldTransform || !bounds || !transform)
        return;

    TransformAABB(bounds->centerLocal,
                  bounds->extentsLocal,
                  BoxToWorld(*bounds, worldTransform->matrix),
                  bounds->centerWorld,
                  bounds->extentsWorld);

    bounds->boundingSphere = bounds->extentsWorld.Length();
    bounds->lastTransformVersion = transform->worldVersion;
    bounds->localDirty = false;
}

} // namespace engine
