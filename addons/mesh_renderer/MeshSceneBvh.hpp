#pragma once
// =============================================================================
// KROM Engine - addons/mesh_renderer/MeshSceneBvh.hpp
//
// Feeds collision::SceneBvh from the scene: one instance per visible submesh of
// every active entity with a MeshComponent, except skinned meshes. The BLAS of
// each (mesh asset, submesh, geometry revision) is built once, in the
// background when a job system is set, and shared by all instances; an instance
// whose BLAS is not ready yet is left out of the TLAS until it is.
//
// Nothing runs unless Update() is called: a project without BVH users pays nothing.
// Editor gizmos and previews (kExcludedLayers) are left out: they are not part
// of the scene, and gizmos rescale with the camera every frame.
// Instance keys are (EntityID::value << 32) | submesh; the material id is the
// MaterialHandle value the renderer would use for that submesh.
// MissingCasters() lists the shadow casters that are drawn but not in the BVH
// (skinned, asset not loaded, BLAS still building): ray-traced effects that need
// them fall back to screen-space methods inside these boxes.
// =============================================================================
#include "collision/SceneBvh.hpp"
#include "core/Types.hpp"
#include "core/Math.hpp"
#include "renderer/RenderLayers.hpp"
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace engine::ecs { class World; }
namespace engine::assets { class AssetRegistry; }
namespace engine::renderer { class MaterialSystem; }
namespace engine::jobs { class JobSystem; }

namespace engine::mesh_renderer {

// Opacity of the alpha-tested materials (addons/scene_bvh/AlphaMaterials).
class IAlphaMaterials
{
public:
    virtual ~IAlphaMaterials() = default;
    [[nodiscard]] virtual collision::SceneBvhAlpha Resolve(MaterialHandle material) = 0;
    // The materials an update without changes still uses.
    virtual void Touch(const std::vector<MaterialHandle>& used) = 0;
    // Changes whenever Resolve() may give something else for a material.
    [[nodiscard]] virtual uint64_t Version() const noexcept = 0;
};

class MeshSceneBvh
{
public:
    // A cached BLAS no instance used for this many updates is dropped.
    static constexpr uint32_t kBlasEvictAfterUpdates = 600u;
    // Meshes with any of these layer bits are not scene geometry.
    static constexpr uint32_t kExcludedLayers = renderer::LAYER_EDITOR_GIZMO | renderer::LAYER_EDITOR_GIZMO_DEPTH |
                                                renderer::LAYER_EDITOR_ANIMATION_GIZMO |
                                                renderer::LAYER_EDITOR_PREVIEW_MASK;

    explicit MeshSceneBvh(jobs::JobSystem* jobs = nullptr);
    ~MeshSceneBvh();
    MeshSceneBvh(const MeshSceneBvh&) = delete;
    MeshSceneBvh& operator=(const MeshSceneBvh&) = delete;

    // Worker jobs build BLAS on the CPU only (no device calls).
    void SetJobSystem(jobs::JobSystem* jobs) noexcept { m_jobs = jobs; }

    // Collects the instances and updates the scene BVH. Call once per frame,
    // after TransformSystem and BoundsSystem. Without alphaMaterials every
    // instance is opaque.
    void Update(const ecs::World& world, const assets::AssetRegistry& registry,
                const renderer::MaterialSystem* materials = nullptr,
                IAlphaMaterials* alphaMaterials = nullptr);

    [[nodiscard]] const collision::SceneBvh& Scene() const noexcept { return m_scene; }

    // World box of a shadow caster that is drawn but not in the BVH.
    struct MissingCaster
    {
        math::Vec3 center{};
        math::Vec3 extents{};
    };
    // From the last Update(); one entry per entity, not per submesh.
    [[nodiscard]] const std::vector<MissingCaster>& MissingCasters() const noexcept { return m_missingCasters; }
    [[nodiscard]] uint32_t PendingBlasBuilds() const;
    // From the last Update(): shadow-casting meshes left out because a BLAS of
    // theirs is still building (part of MissingCasters). Ray-traced shadows
    // wait for 0, or those meshes would cast no shadow.
    [[nodiscard]] uint32_t BuildingShadowCasters() const noexcept { return m_buildingShadowCasters; }
    [[nodiscard]] size_t CachedBlasCount() const noexcept { return m_blas.size(); }
    // Blocks until all background BLAS builds have finished (tests, tools).
    void WaitForBlasBuilds();
    void Clear();

    // Key of a cached BLAS: mesh handle and submesh.
    [[nodiscard]] static uint64_t BlasKey(MeshHandle mesh, uint32_t submesh) noexcept
    {
        return (static_cast<uint64_t>(mesh.value) << 32u) | submesh;
    }
    [[nodiscard]] static uint64_t InstanceKey(EntityID entity, uint32_t submesh) noexcept
    {
        return (static_cast<uint64_t>(entity.value) << 32u) | submesh;
    }

private:
    struct BuildResult
    {
        uint64_t key = 0u;
        uint64_t revision = 0u;
        std::shared_ptr<collision::MeshBvh> bvh;
    };
    // Shared with the worker jobs; outlives this object while jobs run.
    struct SharedState
    {
        mutable std::mutex      mutex;
        std::condition_variable idle;
        std::vector<BuildResult> done;
        uint32_t                pending = 0u;
    };
    struct BlasEntry
    {
        uint64_t revision = 0u;
        std::shared_ptr<const collision::MeshBvh> bvh;   // null while building or empty
        bool     building = false;
        bool     empty = false;                          // no usable triangle
        uint32_t unusedUpdates = 0u;
        // For alpha-tested instances, made when the first one asks.
        std::shared_ptr<const std::vector<collision::BvhTriangleUv>> alphaUvs;
    };

    bool CollectFinishedBuilds();   // true when a build was applied
    void ApplyBuild(BuildResult result);
    void RequestBlas(uint64_t key, uint64_t revision, const std::vector<float>& positions,
                     const std::vector<uint32_t>& indices);

    jobs::JobSystem*                         m_jobs = nullptr;
    uint32_t                                 m_buildingShadowCasters = 0u;
    std::shared_ptr<SharedState>             m_shared;
    std::unordered_map<uint64_t, BlasEntry>  m_blas;
    std::vector<collision::SceneBvhInstanceDesc> m_descs;
    std::vector<MissingCaster>               m_missingCasters;
    std::vector<MaterialHandle>              m_alphaMaterialsUsed;
    uint64_t                                 m_lastAlphaVersion = 0u;
    collision::SceneBvh                      m_scene;
    uint64_t                                 m_updateCounter = 0u;
    // What the last full update saw (MeshSceneCache::ContentVersion and its inputs).
    bool                                     m_hasLastUpdate = false;
    uint64_t                                 m_lastContentVersion = 0u;
    const assets::AssetRegistry*             m_lastRegistry = nullptr;
    const renderer::MaterialSystem*          m_lastMaterials = nullptr;
    uint64_t                                 m_lastWorldInstance = 0u;
};

} // namespace engine::mesh_renderer
