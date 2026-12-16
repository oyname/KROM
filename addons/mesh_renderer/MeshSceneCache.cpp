#include "addons/mesh_renderer/MeshSceneCache.hpp"
#include <utility>

#include "addons/animation/AnimationComponents.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "assets/AssetRegistry.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include <algorithm>
#include <memory>
#include <atomic>
#include <mutex>
#include <unordered_set>

namespace engine::mesh_renderer {
namespace {

// Components whose writes only move a mesh: matrices and boxes are copied
// again, nothing else of the chunk is rebuilt.
[[nodiscard]] bool IsTransformType(uint32_t typeId) noexcept
{
    return typeId == ComponentTypeID<TransformComponent>::Get() ||
           typeId == ComponentTypeID<WorldTransformComponent>::Get() ||
           typeId == ComponentTypeID<BoundsComponent>::Get();
}

// Material the renderer uses for a submesh: slot override, entity override,
// then the asset's material (same rule as the mesh extraction).
[[nodiscard]] MaterialHandle ResolveSubmeshMaterial(const assets::MeshAsset& asset, uint32_t submesh,
                                                    const MaterialComponent* component) noexcept
{
    MaterialHandle mat = MaterialHandle::Invalid();
    if (component)
    {
        if (const MaterialComponent::SlotOverride* slot = component->FindSlotOverride(submesh))
            mat = slot->material;
        if (!mat.IsValid())
            mat = component->material;
    }
    if (!mat.IsValid())
    {
        const uint32_t index = asset.submeshes[submesh].materialIndex;
        if (index < asset.materialHandles.size() && asset.materialHandles[index].IsValid())
            mat = asset.materialHandles[index];
    }
    return mat;
}

// The parent chain once for both flags (AllHierarchyAncestors rules: a chain
// longer than 1024 links counts as hidden, a dead parent ends the chain).
void EvaluateHierarchy(const ecs::World& world, EntityID entity, bool& activeVisible, bool& shown) noexcept
{
    activeVisible = true;
    shown = true;
    EntityID cursor = entity;
    for (uint32_t depth = 0u; depth < 1024u && world.IsAlive(cursor); ++depth)
    {
        const auto* active = std::as_const(world).Get<ActiveComponent>(cursor);
        const auto* visible = std::as_const(world).Get<VisibilityComponent>(cursor);
        if ((active && !active->active) || (visible && !visible->visible))
        {
            activeVisible = false;
            shown = false;
            return;
        }
        if (shown)
        {
            const auto* mesh = std::as_const(world).Get<MeshComponent>(cursor);
            if (mesh && !mesh->visible)
                shown = false;
        }
        const auto* parent = std::as_const(world).Get<ParentComponent>(cursor);
        if (!parent || !world.IsAlive(parent->parent))
            return;
        cursor = parent->parent;
    }
    if (world.IsAlive(cursor))
    {
        activeVisible = false;   // more than 1024 links: malformed chain
        shown = false;
    }
}

void SetTransform(MeshSceneEntry& entry, const WorldTransformComponent* wt, const BoundsComponent* bounds,
                  const TransformComponent* transform) noexcept
{
    entry.transformVersion = transform ? transform->worldVersion : 0u;
    if (wt)
        entry.worldMatrix = wt->matrix;
    entry.boundsCenter = wt ? math::Vec3(wt->matrix.m[3][0], wt->matrix.m[3][1], wt->matrix.m[3][2])
                            : math::Vec3{};
    entry.boundsExtents = math::Vec3(1.f, 1.f, 1.f);
    entry.boundsRadius = 0.f;
    entry.realBounds = false;
    if (bounds)
    {
        entry.boundsCenter = bounds->centerWorld;
        entry.boundsExtents = bounds->extentsWorld;
        entry.boundsRadius = bounds->boundingSphere;
        entry.realBounds = bounds->extentsWorld.x > 0.f || bounds->extentsWorld.y > 0.f || bounds->extentsWorld.z > 0.f;
    }
}

void SetProxyTransform(renderer::RenderProxy& p, const MeshSceneEntry& entry, const WorldTransformComponent& wt) noexcept
{
    p.worldMatrix = wt.matrix;
    p.worldMatrixInvT = wt.inverse.Transposed();
    p.boundsCenter = entry.boundsCenter;
    p.boundsExtents = entry.boundsExtents;
    p.boundsRadius = entry.boundsRadius;
    p.realBounds = entry.realBounds;
}

template<typename T>
[[nodiscard]] const T* Column(const ecs::Archetype& archetype, uint32_t chunk) noexcept
{
    return reinterpret_cast<const T*>(archetype.GetComponentPtr(chunk, 0u, ComponentTypeID<T>::Get()));
}

struct CacheSlot
{
    std::unique_ptr<MeshSceneCache> cache;
    uint64_t lastUse = 0u;
};

std::mutex g_cachesMutex;
// Content versions are unique over all caches: a cache made new (another world,
// or after eviction) never repeats a version a reader saw from an earlier one.
std::atomic<uint64_t> g_contentVersions{0u};
std::unordered_map<uint64_t, CacheSlot> g_caches;
uint64_t g_cacheUses = 0u;

} // namespace

MeshSceneCache& MeshSceneCache::For(const ecs::World& world)
{
    std::lock_guard<std::mutex> lock(g_cachesMutex);
    ++g_cacheUses;
    for (auto it = g_caches.begin(); it != g_caches.end();)
    {
        if (it->first != world.InstanceId() && g_cacheUses - it->second.lastUse > kEvictAfterIdleUpdates)
            it = g_caches.erase(it);
        else
            ++it;
    }
    CacheSlot& slot = g_caches[world.InstanceId()];
    if (!slot.cache)
        slot.cache = std::make_unique<MeshSceneCache>();
    slot.lastUse = g_cacheUses;
    return *slot.cache;
}

const MeshSceneCache* MeshSceneCache::Find(const ecs::World& world)
{
    std::lock_guard<std::mutex> lock(g_cachesMutex);
    const auto it = g_caches.find(world.InstanceId());
    return it == g_caches.end() ? nullptr : it->second.cache.get();
}

void MeshSceneCache::Clear()
{
    m_chunks.clear();
    m_entries.clear();
    m_submeshMaterials.clear();
    m_proxies.clear();
    m_meshSignatures.clear();
    m_registry = nullptr;
    m_worldInstance = 0u;
    m_valid = false;
    m_contentVersion = g_contentVersions.fetch_add(1u, std::memory_order_relaxed) + 1u;
}

uint64_t MeshSceneCache::HierarchyVersion(const ecs::World& world) noexcept
{
    return std::max({world.TypeChangeVersion(ComponentTypeID<ActiveComponent>::Get()),
                     world.TypeChangeVersion(ComponentTypeID<VisibilityComponent>::Get()),
                     world.TypeChangeVersion(ComponentTypeID<ParentComponent>::Get()),
                     world.TypeChangeVersion(ComponentTypeID<MeshComponent>::Get()),
                     world.DestroyVersion()});
}

uint64_t MeshSceneCache::MeshSignature(const assets::AssetRegistry* registry, MeshHandle mesh) noexcept
{
    const assets::MeshAsset* asset = registry ? registry->meshes.Get(mesh) : nullptr;
    if (!asset)
        return 0u;
    uint64_t h = 1469598103934665603ull;
    const auto mix = [&h](uint64_t value) {
        h ^= value;
        h *= 1099511628211ull;
    };
    mix(reinterpret_cast<uintptr_t>(asset));
    mix(static_cast<uint64_t>(asset->state));
    mix(asset->geometryRevision);
    mix(asset->submeshes.size());
    for (const assets::SubMeshData& sub : asset->submeshes)
        mix((static_cast<uint64_t>(sub.materialIndex) << 1u) |
            ((!sub.boneWeights.empty() && !sub.boneIndices.empty()) ? 1u : 0u));
    mix(asset->materialHandles.size());
    for (const MaterialHandle material : asset->materialHandles)
        mix(material.value);
    return h | 1u;   // never 0 (0: no asset)
}

void MeshSceneCache::BuildChunk(const ecs::World& world, const assets::AssetRegistry* registry,
                                const ecs::Archetype& archetype, uint32_t chunk, ChunkBuild& out) const
{
    out.entries.clear();
    out.submeshMaterials.clear();
    out.proxies.clear();
    const ecs::Chunk* data = archetype.GetChunk(chunk);
    const EntityID* ids = data->EntityIDs(archetype.GetLayout().entityIdOffset);
    const MeshComponent* meshes = Column<MeshComponent>(archetype, chunk);
    const WorldTransformComponent* wts = Column<WorldTransformComponent>(archetype, chunk);
    const BoundsComponent* bounds = Column<BoundsComponent>(archetype, chunk);
    const TransformComponent* transforms = Column<TransformComponent>(archetype, chunk);
    const MaterialComponent* materials = Column<MaterialComponent>(archetype, chunk);
    const SkinComponent* skins = Column<SkinComponent>(archetype, chunk);
    out.entries.reserve(data->count);

    for (uint32_t slot = 0u; slot < data->count; ++slot)
    {
        const EntityID id = ids[slot];
        const MeshComponent& mesh = meshes[slot];
        const WorldTransformComponent* wt = wts ? &wts[slot] : nullptr;
        const MaterialComponent* material = materials ? &materials[slot] : nullptr;

        MeshSceneEntry& entry = out.entries.emplace_back();
        entry.entity = id;
        entry.mesh = mesh.mesh;
        entry.layerMask = mesh.layerMask;
        entry.hasWorldTransform = wt != nullptr;
        entry.hasBounds = bounds != nullptr;
        entry.hasTransform = transforms != nullptr;
        entry.visible = mesh.visible;
        entry.castShadows = mesh.castShadows;
        entry.receiveShadows = mesh.receiveShadows;
        entry.skinned = skins != nullptr;
        if (skins)
            entry.boneBuffer = skins[slot].gpuBuffer;
        EvaluateHierarchy(world, id, entry.activeVisible, entry.shown);
        SetTransform(entry, wt, bounds ? &bounds[slot] : nullptr, transforms ? &transforms[slot] : nullptr);

        const assets::MeshAsset* asset =
            (registry && mesh.mesh.IsValid()) ? registry->meshes.Get(mesh.mesh) : nullptr;
        entry.assetLoaded = asset && asset->state == assets::AssetState::Loaded;
        entry.assetSkinned = asset && asset->HasSkinning();
        entry.firstSubmesh = static_cast<uint32_t>(out.submeshMaterials.size());
        entry.submeshCount = asset ? static_cast<uint32_t>(asset->submeshes.size()) : 0u;
        for (uint32_t sub = 0u; sub < entry.submeshCount; ++sub)
            out.submeshMaterials.push_back(ResolveSubmeshMaterial(*asset, sub, material));

        // The proxies of MeshRendererExtraction (CollectProxies): shown, with a
        // world transform and a valid mesh; one per submesh of a known asset,
        // otherwise one with the entity material.
        entry.firstProxy = static_cast<uint32_t>(out.proxies.size());
        if (!wt || !mesh.mesh.IsValid() || !entry.shown)
            continue;
        const auto addProxy = [&](uint32_t submesh, MaterialHandle mat) {
            renderer::RenderProxy& p = out.proxies.emplace_back();
            p.entity = id;
            p.mesh = mesh.mesh;
            p.layerMask = mesh.layerMask;
            p.castShadows = mesh.castShadows;
            p.visible = true;
            p.boneBuffer = entry.boneBuffer;
            p.submeshIndex = submesh;
            p.material = mat;
            SetProxyTransform(p, entry, *wt);
        };
        if (registry && asset && !asset->submeshes.empty())
        {
            for (uint32_t sub = 0u; sub < entry.submeshCount; ++sub)
                addProxy(sub, out.submeshMaterials[entry.firstSubmesh + sub]);
        }
        else
        {
            addProxy(0u, material ? material->material : MaterialHandle{});
        }
        entry.proxyCount = static_cast<uint32_t>(out.proxies.size()) - entry.firstProxy;
    }
}

void MeshSceneCache::RefreshTransforms(const ChunkRange& range)
{
    const ecs::Archetype& archetype = *range.archetype;
    const WorldTransformComponent* wts = Column<WorldTransformComponent>(archetype, range.chunk);
    const BoundsComponent* bounds = Column<BoundsComponent>(archetype, range.chunk);
    const TransformComponent* transforms = Column<TransformComponent>(archetype, range.chunk);
    for (uint32_t slot = 0u; slot < range.entryCount; ++slot)
    {
        MeshSceneEntry& entry = m_entries[range.firstEntry + slot];
        const WorldTransformComponent* wt = wts ? &wts[slot] : nullptr;
        SetTransform(entry, wt, bounds ? &bounds[slot] : nullptr, transforms ? &transforms[slot] : nullptr);
        if (!wt)
            continue;
        for (uint32_t i = 0u; i < entry.proxyCount; ++i)
            SetProxyTransform(m_proxies[entry.firstProxy + i], entry, *wt);
    }
}

void MeshSceneCache::Update(const ecs::World& world, const assets::AssetRegistry* registry)
{
    ++m_stats.updates;
    if (m_worldInstance != world.InstanceId() || m_registry != registry)
    {
        Clear();
        m_worldInstance = world.InstanceId();
        m_registry = registry;
    }

    // Assets load and change without touching the world.
    std::vector<uint32_t> changedMeshes;
    for (auto& [meshValue, signature] : m_meshSignatures)
    {
        const uint64_t now = MeshSignature(registry, MeshHandle(meshValue));
        if (now != signature)
        {
            signature = now;
            changedMeshes.push_back(meshValue);
        }
    }

    const uint64_t changeVersion = world.ChangeVersion();
    const uint64_t structureVersion = world.StructureVersion();
    if (m_valid && changeVersion == m_seenChangeVersion && structureVersion == m_seenStructureVersion &&
        changedMeshes.empty())
    {
        ++m_stats.skippedUpdates;
        return;
    }

    const uint64_t hierarchyVersion = HierarchyVersion(world);
    const bool rebuildAll = !m_valid || hierarchyVersion != m_seenHierarchyVersion;
    if (rebuildAll)
        ++m_stats.fullRebuilds;

    // Old chunk ranges by (archetype, chunk).
    std::unordered_map<const ecs::Archetype*, std::vector<uint32_t>> oldByArchetype;
    for (uint32_t i = 0u; i < m_chunks.size(); ++i)
    {
        std::vector<uint32_t>& slots = oldByArchetype[m_chunks[i].archetype];
        if (slots.size() <= m_chunks[i].chunk)
            slots.resize(m_chunks[i].chunk + 1u, UINT32_MAX);
        slots[m_chunks[i].chunk] = i;
    }
    const auto findOld = [&](const ecs::Archetype* archetype, uint32_t chunk) -> const ChunkRange* {
        const auto it = oldByArchetype.find(archetype);
        if (it == oldByArchetype.end() || chunk >= it->second.size() || it->second[chunk] == UINT32_MAX)
            return nullptr;
        return &m_chunks[it->second[chunk]];
    };
    const auto usesChangedMesh = [&](const ChunkRange& range) {
        if (changedMeshes.empty())
            return false;
        for (uint32_t i = 0u; i < range.entryCount; ++i)
        {
            const uint32_t mesh = m_entries[range.firstEntry + i].mesh.value;
            if (std::find(changedMeshes.begin(), changedMeshes.end(), mesh) != changedMeshes.end())
                return true;
        }
        return false;
    };

    struct Plan
    {
        ChunkRange range;
        const ChunkRange* old = nullptr;
        int32_t build = -1;      // index into builds
        bool refresh = false;
    };
    std::vector<Plan> plans;
    plans.reserve(m_chunks.size() + 8u);
    std::vector<ChunkBuild> builds;
    bool relayout = false;

    ComponentSignature query{};
    query.Set(ComponentTypeID<MeshComponent>::Get());
    world.ForEachMatchingArchetypeRead(query, [&](const ecs::Archetype& archetype) {
        const std::vector<uint32_t>& typeIds = archetype.GetTypeIds();
        for (uint32_t chunk = 0u; chunk < archetype.ChunkCount(); ++chunk)
        {
            if (archetype.GetChunk(chunk)->count == 0u)
                continue;
            Plan plan{};
            plan.range.archetype = &archetype;
            plan.range.chunk = chunk;
            plan.range.structureVersion = archetype.ChunkStructureVersion(chunk);
            for (const uint32_t typeId : typeIds)
            {
                const uint64_t version = archetype.ChunkComponentVersion(chunk, archetype.ComponentIndex(typeId));
                uint64_t& target = IsTransformType(typeId) ? plan.range.transformVersion : plan.range.contentVersion;
                target = std::max(target, version);
            }
            plan.old = findOld(&archetype, chunk);
            const bool rebuild = rebuildAll || !plan.old ||
                                 plan.old->structureVersion != plan.range.structureVersion ||
                                 plan.old->contentVersion != plan.range.contentVersion ||
                                 usesChangedMesh(*plan.old);
            if (rebuild)
            {
                plan.build = static_cast<int32_t>(builds.size());
                BuildChunk(world, registry, archetype, chunk, builds.emplace_back());
                const ChunkBuild& b = builds.back();
                if (!plan.old || plan.old->entryCount != b.entries.size() ||
                    plan.old->submeshCount != b.submeshMaterials.size() || plan.old->proxyCount != b.proxies.size())
                    relayout = true;
            }
            else
            {
                plan.refresh = plan.old->transformVersion != plan.range.transformVersion;
            }
            if (plans.size() >= m_chunks.size() || plan.old != &m_chunks[plans.size()])
                relayout = true;   // chunk order differs from last time
            plans.push_back(plan);
        }
    });
    if (plans.size() != m_chunks.size())
        relayout = true;

    // Place the ranges: in place when every size and the order are the same,
    // otherwise into new arrays.
    std::vector<MeshSceneEntry> entries;
    std::vector<MaterialHandle> submeshMaterials;
    std::vector<renderer::RenderProxy> proxies;
    if (relayout)
    {
        entries.reserve(m_entries.size() + 64u);
        submeshMaterials.reserve(m_submeshMaterials.size() + 64u);
        proxies.reserve(m_proxies.size() + 64u);
    }
    uint32_t entryCursor = 0u, submeshCursor = 0u, proxyCursor = 0u;
    for (Plan& plan : plans)
    {
        ChunkRange& range = plan.range;
        const ChunkBuild* build = plan.build >= 0 ? &builds[static_cast<size_t>(plan.build)] : nullptr;
        range.entryCount = build ? static_cast<uint32_t>(build->entries.size()) : plan.old->entryCount;
        range.submeshCount = build ? static_cast<uint32_t>(build->submeshMaterials.size()) : plan.old->submeshCount;
        range.proxyCount = build ? static_cast<uint32_t>(build->proxies.size()) : plan.old->proxyCount;
        range.firstEntry = relayout ? entryCursor : plan.old->firstEntry;
        range.firstSubmesh = relayout ? submeshCursor : plan.old->firstSubmesh;
        range.firstProxy = relayout ? proxyCursor : plan.old->firstProxy;
        entryCursor += range.entryCount;
        submeshCursor += range.submeshCount;
        proxyCursor += range.proxyCount;

        if (build)
        {
            if (relayout)
            {
                entries.insert(entries.end(), build->entries.begin(), build->entries.end());
                submeshMaterials.insert(submeshMaterials.end(), build->submeshMaterials.begin(),
                                        build->submeshMaterials.end());
                proxies.insert(proxies.end(), build->proxies.begin(), build->proxies.end());
            }
            else
            {
                std::copy(build->entries.begin(), build->entries.end(), m_entries.begin() + range.firstEntry);
                std::copy(build->submeshMaterials.begin(), build->submeshMaterials.end(),
                          m_submeshMaterials.begin() + range.firstSubmesh);
                std::copy(build->proxies.begin(), build->proxies.end(), m_proxies.begin() + range.firstProxy);
            }
            MeshSceneEntry* placed = (relayout ? entries.data() : m_entries.data()) + range.firstEntry;
            for (uint32_t i = 0u; i < range.entryCount; ++i)
            {
                placed[i].firstSubmesh += range.firstSubmesh;
                placed[i].firstProxy += range.firstProxy;
                if (placed[i].mesh.IsValid() && !m_meshSignatures.contains(placed[i].mesh.value))
                    m_meshSignatures.emplace(placed[i].mesh.value, MeshSignature(registry, placed[i].mesh));
            }
            ++m_stats.chunksRebuilt;
        }
        else if (relayout)
        {
            const ChunkRange& old = *plan.old;
            const size_t entryStart = entries.size();
            entries.insert(entries.end(), m_entries.begin() + old.firstEntry,
                           m_entries.begin() + old.firstEntry + old.entryCount);
            submeshMaterials.insert(submeshMaterials.end(), m_submeshMaterials.begin() + old.firstSubmesh,
                                    m_submeshMaterials.begin() + old.firstSubmesh + old.submeshCount);
            proxies.insert(proxies.end(), m_proxies.begin() + old.firstProxy,
                           m_proxies.begin() + old.firstProxy + old.proxyCount);
            for (size_t i = entryStart; i < entries.size(); ++i)
            {
                entries[i].firstSubmesh = entries[i].firstSubmesh - old.firstSubmesh + range.firstSubmesh;
                entries[i].firstProxy = entries[i].firstProxy - old.firstProxy + range.firstProxy;
            }
        }
    }
    // The first update after Clear always takes a new version (even for an empty world).
    const bool changed = !m_valid || relayout || !builds.empty() ||
                         std::any_of(plans.begin(), plans.end(), [](const Plan& p) { return p.refresh; });
    if (relayout)
    {
        m_entries = std::move(entries);
        m_submeshMaterials = std::move(submeshMaterials);
        m_proxies = std::move(proxies);
    }
    m_chunks.clear();
    m_chunks.reserve(plans.size());
    for (const Plan& plan : plans)
        m_chunks.push_back(plan.range);
    for (size_t i = 0u; i < plans.size(); ++i)
    {
        if (!plans[i].refresh)
            continue;
        RefreshTransforms(m_chunks[i]);
        ++m_stats.chunksRefreshed;
    }

    if (rebuildAll)
    {
        // Forget meshes no entry uses any more.
        std::unordered_set<uint32_t> used;
        used.reserve(m_meshSignatures.size());
        for (const MeshSceneEntry& entry : m_entries)
            used.insert(entry.mesh.value);
        for (auto it = m_meshSignatures.begin(); it != m_meshSignatures.end();)
            it = used.contains(it->first) ? std::next(it) : m_meshSignatures.erase(it);
    }

    if (changed)
        m_contentVersion = g_contentVersions.fetch_add(1u, std::memory_order_relaxed) + 1u;
    m_valid = true;
    m_seenChangeVersion = changeVersion;
    m_seenStructureVersion = structureVersion;
    m_seenHierarchyVersion = hierarchyVersion;
    m_stats.chunks = static_cast<uint32_t>(m_chunks.size());
    m_stats.entries = static_cast<uint32_t>(m_entries.size());
    m_stats.proxies = static_cast<uint32_t>(m_proxies.size());
}

} // namespace engine::mesh_renderer
