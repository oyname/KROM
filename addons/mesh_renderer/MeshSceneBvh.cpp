#include "addons/mesh_renderer/MeshSceneBvh.hpp"

#include "addons/animation/AnimationComponents.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "addons/mesh_renderer/MeshSceneCache.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include "jobs/JobSystem.hpp"
#include "renderer/MaterialSystem.hpp"
#include <algorithm>

namespace engine::mesh_renderer {

namespace {

// Texture coordinates in the triangle order of the BLAS; null when the mesh has none.
std::shared_ptr<const std::vector<collision::BvhTriangleUv>> MakeAlphaUvs(const collision::MeshBvh& bvh,
                                                                         const assets::SubMeshData& data)
{
    const size_t vertices = data.positions.size() / 3u;
    if (vertices == 0u || data.uvs.size() < vertices * 2u)
        return nullptr;
    auto uvs = std::make_shared<std::vector<collision::BvhTriangleUv>>(bvh.Triangles().size());
    for (size_t i = 0u; i < uvs->size(); ++i)
    {
        const size_t first = static_cast<size_t>(bvh.Triangles()[i].primitive) * 3u;
        if (first + 2u >= data.indices.size())
            return nullptr;
        collision::BvhTriangleUv& out = (*uvs)[i];
        float* corners[3] = { out.uv0, out.uv1, out.uv2 };
        for (size_t k = 0u; k < 3u; ++k)
        {
            const size_t vertex = data.indices[first + k];
            if (vertex >= vertices)
                return nullptr;
            corners[k][0] = data.uvs[vertex * 2u];
            corners[k][1] = data.uvs[vertex * 2u + 1u];
        }
    }
    return uvs;
}

// Within 0..1, give or take what rounding in an exporter leaves: 0.05 texels of
// an opacity layer, where the filter wraps around anyway.
bool StaysInUnitSquare(const std::vector<collision::BvhTriangleUv>& uvs)
{
    const auto inside = [](const float uv[2]) {
        return uv[0] >= -1e-4f && uv[0] <= 1.0001f && uv[1] >= -1e-4f && uv[1] <= 1.0001f;
    };
    return std::all_of(uvs.begin(), uvs.end(), [&](const collision::BvhTriangleUv& t) {
        return inside(t.uv0) && inside(t.uv1) && inside(t.uv2);
    });
}

} // namespace

MeshSceneBvh::MeshSceneBvh(jobs::JobSystem* jobs)
    : m_jobs(jobs)
    , m_shared(std::make_shared<SharedState>())
{}

MeshSceneBvh::~MeshSceneBvh() = default;   // running jobs keep m_shared alive

uint32_t MeshSceneBvh::PendingBlasBuilds() const
{
    std::lock_guard<std::mutex> lock(m_shared->mutex);
    return m_shared->pending;
}

void MeshSceneBvh::WaitForBlasBuilds()
{
    std::unique_lock<std::mutex> lock(m_shared->mutex);
    m_shared->idle.wait(lock, [&] { return m_shared->pending == 0u; });
}

void MeshSceneBvh::Clear()
{
    m_blas.clear();
    m_descs.clear();
    m_missingCasters.clear();
    m_alphaMaterialsUsed.clear();
    m_animatedAlpha.clear();
    m_skinnedInstances.clear();
    m_bones.clear();
    m_skinnedBlas.clear();
    m_skinnedCastersSeen = false;
    m_buildingShadowCasters = 0u;
    m_scene.Clear();
    m_hasLastUpdate = false;
    std::lock_guard<std::mutex> lock(m_shared->mutex);
    m_shared->done.clear();
}

void MeshSceneBvh::RequestBlas(uint64_t key, uint64_t revision, const std::vector<float>& positions,
                               const std::vector<uint32_t>& indices)
{
    BlasEntry& entry = m_blas[key];
    entry.revision = revision;
    entry.bvh.reset();
    entry.alphaUvs.reset();
    entry.skin.reset();
    entry.skinChecked = false;
    entry.building = true;
    entry.empty = false;
    entry.unusedUpdates = 0u;

    if (m_jobs)
    {
        // Copies: the asset may change or go away while the job runs.
        auto task = [shared = m_shared, key, revision, positions, indices]()
        {
            auto bvh = std::make_shared<collision::MeshBvh>();
            bvh->Build(positions, indices);
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->done.push_back(BuildResult{ key, revision, std::move(bvh) });
            --shared->pending;
            shared->idle.notify_all();
        };
        {
            std::lock_guard<std::mutex> lock(m_shared->mutex);
            ++m_shared->pending;
        }
        if (m_jobs->Dispatch(task, jobs::JobPriority::Background))
            return;
        std::lock_guard<std::mutex> lock(m_shared->mutex);   // shutting down: build here
        --m_shared->pending;
    }

    auto bvh = std::make_shared<collision::MeshBvh>();
    bvh->Build(positions, indices);
    ApplyBuild(BuildResult{ key, revision, std::move(bvh) });
}

void MeshSceneBvh::ApplyBuild(BuildResult result)
{
    auto it = m_blas.find(result.key);
    if (it == m_blas.end() || it->second.revision != result.revision)
        return;   // evicted or superseded by a newer revision
    BlasEntry& entry = it->second;
    entry.building = false;
    const collision::MeshBvhBuildStats& stats = result.bvh->BuildStats();
    if (result.bvh->Empty())
    {
        entry.empty = true;
        Debug::LogVerbose("MeshSceneBvh.cpp: BLAS %llx has no usable triangle (%u input, %u degenerate)",
                          static_cast<unsigned long long>(result.key), stats.inputTriangles,
                          stats.degenerateTriangles);
        return;
    }
    Debug::LogVerbose("MeshSceneBvh.cpp: BLAS %llx built: %u triangles (%u degenerate dropped), %u nodes, "
                      "depth %u, %.2f ms",
                      static_cast<unsigned long long>(result.key),
                      stats.inputTriangles - stats.degenerateTriangles, stats.degenerateTriangles,
                      stats.nodes, stats.maxDepth, stats.buildMs);
    entry.bvh = std::move(result.bvh);
}

bool MeshSceneBvh::CollectFinishedBuilds()
{
    std::vector<BuildResult> done;
    {
        std::lock_guard<std::mutex> lock(m_shared->mutex);
        done.swap(m_shared->done);
    }
    for (BuildResult& result : done)
        ApplyBuild(std::move(result));
    return !done.empty();
}

// Every update, also while the scene rests: holes that move are not a change of
// the scene (SceneBvh::MoveAlpha).
void MeshSceneBvh::MoveAnimatedAlpha(IAlphaMaterials* alphaMaterials)
{
    if (!alphaMaterials || m_animatedAlpha.empty())
        return;
    m_alphaMoves.clear();
    for (const AnimatedAlpha& animated : m_animatedAlpha)
        m_alphaMoves.push_back({ animated.key, alphaMaterials->Resolve(animated.material) });
    m_scene.MoveAlpha(m_alphaMoves);
}

void MeshSceneBvh::Update(const ecs::World& world, const assets::AssetRegistry& registry,
                          const renderer::MaterialSystem* materialSystem, IAlphaMaterials* alphaMaterials,
                          SkinnedSupport skinnedSupport)
{
    MeshSceneCache& cache = MeshSceneCache::For(world);
    cache.Update(world, &registry);
    const bool buildsFinished = CollectFinishedBuilds();
    // Nothing moved, changed or finished building since the last update and the
    // scene BVH has settled (no change list left, every instance resting): the
    // instance list and the BVH are still right (static scenes). Until it settles
    // the BVH needs its updates: they clear the change list and count instances
    // towards resting.
    const uint64_t alphaVersion = alphaMaterials ? alphaMaterials->Version() : 0u;
    if (!buildsFinished && m_hasLastUpdate && m_lastSkinned == skinnedSupport && m_lastAlphaVersion == alphaVersion && m_scene.Settled() && cache.ContentVersion() == m_lastContentVersion &&
        m_lastRegistry == &registry && m_lastMaterials == materialSystem && m_lastWorldInstance == world.InstanceId())
    {
        if (alphaMaterials)
            alphaMaterials->Touch(m_alphaMaterialsUsed);
        MoveAnimatedAlpha(alphaMaterials);
        return;
    }
    m_hasLastUpdate = true;
    m_lastContentVersion = cache.ContentVersion();
    m_lastRegistry = &registry;
    m_lastMaterials = materialSystem;
    m_lastWorldInstance = world.InstanceId();
    m_lastAlphaVersion = alphaVersion;
    m_lastSkinned = skinnedSupport;

    ++m_updateCounter;
    for (auto& [key, entry] : m_blas)
        ++entry.unusedUpdates;

    m_descs.clear();
    m_missingCasters.clear();
    m_alphaMaterialsUsed.clear();
    m_animatedAlpha.clear();
    m_skinnedInstances.clear();
    m_bones.clear();
    m_skinnedCastersSeen = false;
    m_buildingShadowCasters = 0u;
    // Drawn and casting shadows, but not in the BVH (or not yet).
    const auto missing = [&](const MeshSceneEntry& mesh)
    {
        if (!mesh.castShadows)
            return;
        MissingCaster& box = m_missingCasters.emplace_back();
        box.center = mesh.boundsCenter;
        if (mesh.realBounds)
            box.extents = mesh.boundsExtents;
        else
        {
            const float r = mesh.boundsRadius > 0.f ? mesh.boundsRadius : 1.f;
            box.extents = math::Vec3{ r, r, r };
        }
    };
    for (const MeshSceneEntry& mesh : cache.Entries())
    {
        if (!mesh.hasWorldTransform || !mesh.mesh.IsValid() || (mesh.layerMask & kExcludedLayers) != 0u ||
            mesh.layerMask == 0u || !mesh.shown)
            continue;
        // Posed by its skeleton: follows the palette the GPU draws with.
        const SkinComponent* skin = nullptr;
        if (mesh.skinned && mesh.assetSkinned && mesh.assetLoaded)
            if (const auto* component = world.Get<SkinComponent>(mesh.entity); component && !component->bonePalette.empty())
                skin = component;
        if (skin && mesh.castShadows)
            m_skinnedCastersSeen = true;
        if (!mesh.assetLoaded ||
            ((mesh.skinned || mesh.assetSkinned) && !(skin && skinnedSupport == SkinnedSupport::Ready)))
        {
            missing(mesh);
            if (skin && mesh.castShadows && skinnedSupport == SkinnedSupport::Pending)
                ++m_buildingShadowCasters;
            continue;
        }
        if (skin && !mesh.castShadows)
            continue;   // only shadow queries would see it
        // The palette of the entity, shared by its submeshes; added on demand.
        uint32_t firstBone = UINT32_MAX;
        bool listed = false;

        // Without a TransformComponent nothing tracks changes: compare the matrix every update.
        const uint64_t transformVersion = mesh.hasTransform ? mesh.transformVersion : m_updateCounter;
        const std::span<const MaterialHandle> materials = cache.SubmeshMaterials(mesh);
        const assets::MeshAsset* asset = nullptr;

        for (uint32_t sub = 0u; sub < mesh.submeshCount; ++sub)
        {
            const uint64_t blasKey = BlasKey(mesh.mesh, sub);
            auto it = m_blas.find(blasKey);
            if (!asset)
                asset = registry.meshes.Get(mesh.mesh);
            if (!asset || sub >= asset->submeshes.size())
            {
                if (!asset && !listed)
                {
                    missing(mesh);
                    listed = true;
                }
                break;
            }
            if (it == m_blas.end() || it->second.revision != asset->geometryRevision)
            {
                const assets::SubMeshData& data = asset->submeshes[sub];
                RequestBlas(blasKey, asset->geometryRevision, data.positions, data.indices);
                it = m_blas.find(blasKey);
            }
            BlasEntry& entry = it->second;
            entry.unusedUpdates = 0u;
            if (!entry.bvh)
            {
                if (entry.building && !listed)
                {
                    missing(mesh);
                    listed = true;
                    if (mesh.castShadows)
                        ++m_buildingShadowCasters;
                }
                continue;   // building, or empty
            }

            if (skin && !entry.skinChecked)
            {
                const assets::SubMeshData& data = asset->submeshes[sub];
                entry.skin = collision::MakeSkinnedBvhSource(*entry.bvh, data.positions, data.indices,
                                                             data.boneWeights, data.boneIndices);
                entry.skinChecked = true;
            }

            collision::SceneBvhInstanceDesc& desc = m_descs.emplace_back();
            desc.key = InstanceKey(mesh.entity, sub);
            desc.entity = mesh.entity.value;
            desc.submesh = sub;
            desc.materialId = materials[sub].value;
            desc.flags = mesh.castShadows ? 0u : collision::kSceneBvhInstanceNoShadow;
            // Resolved submesh handles are in the runtime MaterialSystem.
            const auto* compiled = materialSystem ? materialSystem->GetCompiledDesc(materials[sub]) : nullptr;
            if (compiled)
            {
                const auto& policy = compiled->renderState.renderPolicy;
                if (!policy.castShadows)
                    desc.flags |= collision::kSceneBvhInstanceNoShadow;
                if (policy.cull.doubleSided || policy.cull.mode == renderer::MaterialCullMode::None)
                    desc.flags |= collision::kSceneBvhInstanceDoubleSided;
                if (policy.alphaTest)
                {
                    desc.flags |= collision::kSceneBvhInstanceAlphaTest;
                    if (alphaMaterials)
                    {
                        desc.alpha = alphaMaterials->Resolve(materials[sub]);
                        m_alphaMaterialsUsed.push_back(materials[sub]);
                    }
                    if (desc.alpha.mode == collision::SceneBvhAlphaMode::MeshUv)
                    {
                        // A mesh without coordinates stays opaque (SceneBvh::Update).
                        if (!entry.alphaUvs)
                        {
                            entry.alphaUvs = MakeAlphaUvs(*entry.bvh, asset->submeshes[sub]);
                            entry.unitUvs = entry.alphaUvs && StaysInUnitSquare(*entry.alphaUvs);
                        }
                        desc.alphaUvs = entry.alphaUvs;
                        if (desc.alpha.unitUv && entry.alphaUvs && !entry.unitUvs)
                        {
                            alphaMaterials->ReportNoRepeat(materials[sub]);
                            desc.alpha = {};
                        }
                    }
                }
            }
            desc.blas = entry.bvh;
            desc.objectToWorld = mesh.worldMatrix;
            desc.transformVersion = transformVersion;
            if (!skin)
                continue;
            desc.flags |= collision::kSceneBvhInstanceShadowOnly;
            if (desc.flags & collision::kSceneBvhInstanceNoShadow)
            {
                m_descs.pop_back();   // seen by no query at all
                continue;
            }
            if (!entry.skin)
                continue;   // submesh without weights: drawn rigid
            if (firstBone == UINT32_MAX)
            {
                firstBone = static_cast<uint32_t>(m_bones.size());
                for (const math::Mat4& bone : skin->bonePalette)
                    m_bones.push_back(collision::MakeBoneMatrix(skin->skeletonToMesh * bone));
            }
            SkinnedBlas& own = m_skinnedBlas[desc.key];
            if (own.source != entry.bvh)
            {
                own.source = entry.bvh;
                own.copy = std::make_shared<collision::MeshBvh>(*entry.bvh);
            }
            own.lastUpdate = m_updateCounter;
            desc.blas = own.copy;
            desc.hasPoseBounds = true;
            desc.poseBounds = collision::PosedBounds(*entry.skin, std::span(m_bones).subspan(firstBone));
            m_skinnedInstances.push_back({ desc.key, entry.skin, own.copy, firstBone,
                                           static_cast<uint32_t>(skin->bonePalette.size()) });
        }
    }

    for (auto it = m_blas.begin(); it != m_blas.end();)
    {
        if (!it->second.building && it->second.unusedUpdates > kBlasEvictAfterUpdates)
            it = m_blas.erase(it);
        else
            ++it;
    }

    std::erase_if(m_skinnedBlas, [&](const auto& item) { return item.second.lastUpdate != m_updateCounter; });

    for (const collision::SceneBvhInstanceDesc& desc : m_descs)
        if (desc.alpha.animation != 0u)
            m_animatedAlpha.push_back({ desc.key, MaterialHandle(desc.materialId) });

    m_scene.Update(m_descs);
    MoveAnimatedAlpha(alphaMaterials);
}

} // namespace engine::mesh_renderer
