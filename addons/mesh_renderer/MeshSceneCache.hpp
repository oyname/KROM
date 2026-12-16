#pragma once
// =============================================================================
// KROM Engine - addons/mesh_renderer/MeshSceneCache.hpp
//
// Static caching of the mesh entities of a world for the per-frame readers
// (mesh extraction, the GI scene BVH, shadow extraction). Without it each of
// them walked every mesh entity every frame and every view: component lookups,
// the parent chain for active/visible, the material of each submesh.
//
// The cache keeps, per ECS chunk that holds MeshComponents, one entry per
// entity and the render proxies the extraction would build. Update() compares
// the change versions the World stamps on every write access
// (World::ChangeVersion, Archetype::ChunkComponentVersion):
// - nothing written since the last update: nothing to do (other views of the
//   same frame, static scenes);
// - only TransformComponent, WorldTransformComponent or BoundsComponent of a
//   chunk written: its matrices and boxes are copied again;
// - anything else of a chunk written, or entities added, removed or moved:
//   that chunk is built again;
// - a hierarchy-relevant type written anywhere (Active, Visibility, Parent,
//   MeshComponent), an entity destroyed, or a mesh asset changed (load state,
//   geometry, materials): every chunk (or every chunk using that mesh) is built
//   again, because ancestors and assets live outside the chunk.
//
// The result is the same as walking the world: same entries, same proxies,
// same order (archetype map order, chunk, slot).
// One cache per World (World::InstanceId), owned here; caches of worlds that
// were not updated for a while are dropped.
// =============================================================================
#include "core/Math.hpp"
#include "core/Types.hpp"
#include "renderer/RenderWorldViews.hpp"
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace engine::ecs { class World; class Archetype; }
namespace engine::assets { class AssetRegistry; }

namespace engine::mesh_renderer {

struct MeshSceneEntry
{
    EntityID     entity;
    MeshHandle   mesh;
    uint32_t     layerMask = 0u;
    bool         hasWorldTransform = false;
    bool         hasBounds = false;
    bool         hasTransform = false;   // TransformComponent (worldVersion below is valid)
    bool         activeVisible = false;  // this entity and all ancestors active and visible
                                         // (ActiveComponent, VisibilityComponent)
    bool         shown = false;          // activeVisible, and no hidden mesh on the parent chain
    bool         visible = true;         // MeshComponent::visible of this entity
    bool         castShadows = true;
    bool         receiveShadows = true;
    bool         skinned = false;        // has a SkinComponent
    bool         assetLoaded = false;    // mesh asset present and AssetState::Loaded
    bool         assetSkinned = false;   // mesh asset has skinning data
    uint64_t     transformVersion = 0u;  // TransformComponent::worldVersion
    math::Mat4   worldMatrix = math::Mat4::Identity();
    math::Vec3   boundsCenter{};         // BoundsComponent world box, or the translation
    math::Vec3   boundsExtents{1.f, 1.f, 1.f};
    float        boundsRadius = 0.f;
    bool         realBounds = false;     // boundsCenter/Extents come from a BoundsComponent with extent
    BufferHandle boneBuffer;
    uint32_t     firstSubmesh = 0u;      // into SubmeshMaterials()
    uint32_t     submeshCount = 0u;      // submeshes of the mesh asset (0: not loaded / none)
    uint32_t     firstProxy = 0u;        // into Proxies()
    uint32_t     proxyCount = 0u;
};

struct MeshSceneCacheStats
{
    uint32_t chunks = 0u;
    uint32_t entries = 0u;
    uint32_t proxies = 0u;
    // Totals since the cache was created.
    uint64_t updates = 0u;
    uint64_t skippedUpdates = 0u;     // nothing written since the update before
    uint64_t fullRebuilds = 0u;       // every chunk built again
    uint64_t chunksRebuilt = 0u;
    uint64_t chunksRefreshed = 0u;    // transforms copied only
};

class MeshSceneCache
{
public:
    // The cache of this world (created on first use). Render thread only.
    [[nodiscard]] static MeshSceneCache& For(const ecs::World& world);
    // The cache of this world if it exists (statistics; does not count as a use).
    [[nodiscard]] static const MeshSceneCache* Find(const ecs::World& world);
    // Drops caches of worlds not updated for kEvictAfterIdleUpdates updates of others.
    static constexpr uint32_t kEvictAfterIdleUpdates = 600u;

    // Brings the cache up to date with the world. Cheap when nothing changed;
    // call it once per view before reading (later calls of the frame return at once).
    void Update(const ecs::World& world, const assets::AssetRegistry* registry);

    [[nodiscard]] const std::vector<MeshSceneEntry>& Entries() const noexcept { return m_entries; }
    [[nodiscard]] std::span<const MaterialHandle> SubmeshMaterials(const MeshSceneEntry& entry) const noexcept
    {
        return {m_submeshMaterials.data() + entry.firstSubmesh, entry.submeshCount};
    }
    // The proxies CollectProxies() would build: every shown entity with a world
    // transform and a valid mesh, one per submesh.
    [[nodiscard]] const std::vector<renderer::RenderProxy>& Proxies() const noexcept { return m_proxies; }
    // Changes whenever an entry or proxy changed (for readers that derive data).
    [[nodiscard]] uint64_t ContentVersion() const noexcept { return m_contentVersion; }
    [[nodiscard]] const MeshSceneCacheStats& Stats() const noexcept { return m_stats; }
    // The registry of the last Update (for readers that update without one at hand).
    [[nodiscard]] const assets::AssetRegistry* Registry() const noexcept { return m_registry; }

    void Clear();

private:
    struct ChunkRange
    {
        const ecs::Archetype* archetype = nullptr;
        uint32_t chunk = 0u;
        uint64_t structureVersion = 0u;
        uint64_t contentVersion = 0u;     // max over the components that need a rebuild
        uint64_t transformVersion = 0u;   // max over Transform, WorldTransform, Bounds
        uint32_t firstEntry = 0u, entryCount = 0u;
        uint32_t firstSubmesh = 0u, submeshCount = 0u;
        uint32_t firstProxy = 0u, proxyCount = 0u;
    };
    struct ChunkBuild
    {
        std::vector<MeshSceneEntry> entries;
        std::vector<MaterialHandle> submeshMaterials;
        std::vector<renderer::RenderProxy> proxies;
    };

    void BuildChunk(const ecs::World& world, const assets::AssetRegistry* registry,
                    const ecs::Archetype& archetype, uint32_t chunk, ChunkBuild& out) const;
    void RefreshTransforms(const ChunkRange& range);
    [[nodiscard]] static uint64_t HierarchyVersion(const ecs::World& world) noexcept;
    [[nodiscard]] static uint64_t MeshSignature(const assets::AssetRegistry* registry, MeshHandle mesh) noexcept;

    std::vector<ChunkRange>              m_chunks;
    std::vector<MeshSceneEntry>          m_entries;
    std::vector<MaterialHandle>          m_submeshMaterials;
    std::vector<renderer::RenderProxy>   m_proxies;
    std::unordered_map<uint32_t, uint64_t> m_meshSignatures;   // mesh handle value -> signature
    const assets::AssetRegistry*         m_registry = nullptr;
    uint64_t                             m_worldInstance = 0u;
    uint64_t                             m_seenChangeVersion = 0u;
    uint64_t                             m_seenStructureVersion = 0u;
    uint64_t                             m_seenHierarchyVersion = 0u;
    uint64_t                             m_contentVersion = 0u;
    bool                                 m_valid = false;
    MeshSceneCacheStats                  m_stats{};
};

} // namespace engine::mesh_renderer
