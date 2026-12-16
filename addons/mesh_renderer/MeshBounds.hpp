#pragma once
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "assets/AssetRegistry.hpp"
#include "ecs/Components.hpp"
#include <vector>

namespace engine::mesh_renderer {

inline void UpdateLocalBoundsFromMeshes(ecs::World& world,
                                        const assets::AssetRegistry& registry)
{
    // Read through a const World and write only the boxes that change: a write
    // access stamps the change versions render caches compare (World::ChangeVersion).
    struct Change
    {
        EntityID id;
        math::Vec3 center;
        math::Vec3 extents;
    };
    std::vector<Change> changes;
    const ecs::World& readWorld = world;
    readWorld.View<MeshComponent, BoundsComponent>([&](EntityID id,
                                                       const MeshComponent& mesh,
                                                       const BoundsComponent& bounds)
    {
        if (!mesh.mesh.IsValid())
            return;

        const assets::MeshAsset* asset = registry.meshes.Get(mesh.mesh);
        if (!asset || asset->state != assets::AssetState::Loaded || asset->submeshes.empty())
            return;

        math::Vec3 minPos{};
        math::Vec3 maxPos{};
        asset->ComputeBounds(minPos, maxPos);

        const math::Vec3 newCenter  = (minPos + maxPos) * 0.5f;
        const math::Vec3 newExtents = (maxPos - minPos) * 0.5f;

        if (!bounds.localDirty &&
            bounds.centerLocal  == newCenter &&
            bounds.extentsLocal == newExtents)
            return;
        changes.push_back({id, newCenter, newExtents});
    });
    for (const Change& change : changes)
    {
        BoundsComponent& bounds = *world.Get<BoundsComponent>(change.id);
        bounds.centerLocal  = change.center;
        bounds.extentsLocal = change.extents;
        bounds.localDirty   = true;
    }
}

inline void UpdateLocalBoundsForEntity(ecs::World& world,
                                       EntityID id,
                                       const assets::AssetRegistry& registry) noexcept
{
    if (!world.IsAlive(id))
        return;

    const ecs::World& readWorld = world;
    const auto* mesh = readWorld.Get<MeshComponent>(id);
    const auto* current = readWorld.Get<BoundsComponent>(id);
    if (!mesh || !current || !mesh->mesh.IsValid())
        return;

    const assets::MeshAsset* asset = registry.meshes.Get(mesh->mesh);
    if (!asset || asset->state != assets::AssetState::Loaded || asset->submeshes.empty())
        return;

    math::Vec3 minPos{};
    math::Vec3 maxPos{};
    asset->ComputeBounds(minPos, maxPos);

    const math::Vec3 newCenter  = (minPos + maxPos) * 0.5f;
    const math::Vec3 newExtents = (maxPos - minPos) * 0.5f;

    if (!current->localDirty &&
        current->centerLocal  == newCenter &&
        current->extentsLocal == newExtents)
        return;

    auto* bounds = world.Get<BoundsComponent>(id);
    bounds->centerLocal  = newCenter;
    bounds->extentsLocal = newExtents;
    bounds->localDirty   = true;
}

} // namespace engine::mesh_renderer
