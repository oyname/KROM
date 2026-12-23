// =============================================================================
// KROM Engine - src/renderer/RenderWorld.cpp
// Extract-Phase, Frustum-Culling, DrawList-Aufbau, Radix-Sort.
// =============================================================================
#include "renderer/RenderWorld.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"
#include "renderer/runtime/MaterialRuntimeDesc.hpp"
#include "renderer/RenderWorldStorage.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/RenderLayers.hpp"
#include "renderer/RenderPassRegistry.hpp"
#include "core/Debug.hpp"
#include "jobs/JobSystem.hpp"
#include <cstring>
#include <algorithm>
#include <cmath>
#include <mutex>

namespace engine::renderer {

RenderFeatureDataSlot RenderFeatureDataRegistry::Register(std::type_index type, std::string name)
{
    for (RenderFeatureDataSlot slot = 0u; slot < m_entries.size(); ++slot)
    {
        if (m_entries[slot].type == type)
        {
            if (m_entries[slot].name.empty() && !name.empty())
                m_entries[slot].name = std::move(name);
            return slot;
        }
    }

    m_entries.push_back(Entry{type, std::move(name)});
    return static_cast<RenderFeatureDataSlot>(m_entries.size() - 1u);
}

const RenderFeatureDataRegistry::Entry* RenderFeatureDataRegistry::Get(RenderFeatureDataSlot slot) const noexcept
{
    return slot < m_entries.size() ? &m_entries[slot] : nullptr;
}

RenderFeatureDataSlot RenderFeatureDataRegistry::Find(std::type_index type) const noexcept
{
    for (RenderFeatureDataSlot slot = 0u; slot < m_entries.size(); ++slot)
    {
        if (m_entries[slot].type == type)
            return slot;
    }
    return static_cast<RenderFeatureDataSlot>(-1);
}

// =============================================================================
// DrawList::Sort - stable LSD radix sort by the 64-bit SortKey
// Sorts (key, index) pairs, 8 bits per pass, and moves every DrawItem once at
// the end: a DrawItem is about 100 bytes, a pair 16. A pass whose byte is the same
// for all items changes nothing and is skipped (the pass id byte, mostly).
// Same order as a stable sort by key; std::sort below 33 items as before.
// =============================================================================
static void RadixSort64(std::vector<DrawItem>& items)
{
    const size_t n = items.size();
    if (n <= 32u) { std::sort(items.begin(), items.end()); return; }

    struct KeyIndex { uint64_t key; uint32_t index; };
    std::vector<KeyIndex> keys(n), tmp(n);
    uint32_t counts[8][256] = {};
    for (size_t i = 0u; i < n; ++i)
    {
        const uint64_t key = items[i].sortKey.value;
        keys[i] = KeyIndex{ key, static_cast<uint32_t>(i) };
        for (uint32_t b = 0u; b < 8u; ++b)
            ++counts[b][(key >> (8u * b)) & 0xFFu];
    }
    for (uint32_t b = 0u; b < 8u; ++b)
    {
        const uint32_t shift = 8u * b;
        if (counts[b][(keys[0].key >> shift) & 0xFFu] == n)
            continue;
        uint32_t offsets[256];
        uint32_t sum = 0u;
        for (uint32_t v = 0u; v < 256u; ++v)
        {
            offsets[v] = sum;
            sum += counts[b][v];
        }
        for (const KeyIndex& k : keys)
            tmp[offsets[(k.key >> shift) & 0xFFu]++] = k;
        keys.swap(tmp);
    }
    std::vector<DrawItem> sorted;
    sorted.reserve(n);
    for (const KeyIndex& k : keys)
        sorted.push_back(std::move(items[k.index]));
    items.swap(sorted);
}

void DrawList::Sort()
{
    if (sorted || items.empty()) return;
    RadixSort64(items);
    sorted = true;
}

namespace {

[[nodiscard]] bool UsesInstancedShader(const DrawItem& item,
                                       const MaterialSystem& materials) noexcept
{
    const ShaderVariantFlag flags =
        MaterialRuntimeBridge::BuildShaderVariantFlags(materials, item.material);
    return HasFlag(flags, ShaderVariantFlag::Instanced);
}

[[nodiscard]] bool SameInstancedDrawState(const DrawItem& a,
                                          const DrawItem& b) noexcept
{
    return a.mesh == b.mesh
        && a.material == b.material
        && a.submeshIndex == b.submeshIndex
        && a.gpuVertexBuffer == b.gpuVertexBuffer
        && a.geometryLod == b.geometryLod
        && a.flipFrontFace == b.flipFrontFace
        && a.gpuIndexBuffer == b.gpuIndexBuffer
        && a.gpuIndexCount == b.gpuIndexCount
        && a.gpuVertexStride == b.gpuVertexStride
        && a.boneBuffer == b.boneBuffer;
}

// CanMergeInstancedDraw for an item that uses the instanced shader (checked by
// the caller); passSortMode: RenderPassSort of its list.
[[nodiscard]] bool CanMergeInstancedDraw(const DrawItem& item,
                                         RenderPassSortMode passSortMode,
                                         bool structuredPerObjectEnabled) noexcept
{
    if (!structuredPerObjectEnabled)
        return false;
    if (!item.hasGpuData())
        return false;
    if (item.boneBuffer.IsValid())
        return false;
    return passSortMode != RenderPassSortMode::BackToFront;
}

// Grows target's AABB so it also encloses source. Without bounds on either side
// the merged draw has no bounds and is never culled.
void MergeDrawItemBounds(DrawItem& target, const DrawItem& source) noexcept
{
    if (!target.hasBounds || !source.hasBounds)
    {
        target.hasBounds = false;
        return;
    }

    const math::Vec3 aMin = target.boundsCenter - target.boundsExtents;
    const math::Vec3 aMax = target.boundsCenter + target.boundsExtents;
    const math::Vec3 bMin = source.boundsCenter - source.boundsExtents;
    const math::Vec3 bMax = source.boundsCenter + source.boundsExtents;
    const math::Vec3 mergedMin(std::min(aMin.x, bMin.x), std::min(aMin.y, bMin.y), std::min(aMin.z, bMin.z));
    const math::Vec3 mergedMax(std::max(aMax.x, bMax.x), std::max(aMax.y, bMax.y), std::max(aMax.z, bMax.z));
    target.boundsCenter  = (mergedMin + mergedMax) * 0.5f;
    target.boundsExtents = (mergedMax - mergedMin) * 0.5f;
}

} // namespace

void OptimizeRenderQueueForInstancing(RenderQueue& queue,
                                      const MaterialSystem& materials,
                                      const RenderPassRegistry& renderPassRegistry,
                                      bool structuredPerObjectEnabled)
{
    queue.instanceObjectConstants.clear();
    queue.instanceEntities.clear();
    queue.instanceBounds.clear();
    if (!structuredPerObjectEnabled || queue.objectConstants.empty())
        return;

    size_t instanceCountUpperBound = 0u;
    for (const DrawList& list : queue.lists)
        instanceCountUpperBound += list.items.size();
    queue.instanceObjectConstants.reserve(instanceCountUpperBound);
    queue.instanceEntities.reserve(instanceCountUpperBound);
    queue.instanceBounds.reserve(instanceCountUpperBound);

    for (DrawList& list : queue.lists)
    {
        if (list.items.empty())
            continue;

        // Each source contributes at most one draw. Compact into the consumed
        // prefix, retaining list capacity and avoiding a second draw array.
        size_t drawCount = 0u;
        // Per list: the sort mode of its pass; per material (sorted lists keep a
        // material together): whether it uses the instanced shader.
        const RenderPassSortMode passSortMode = RenderPassSort(renderPassRegistry, list.passId);
        MaterialHandle lastMaterial = MaterialHandle::Invalid();
        bool lastInstanced = false;

        // Preserve the order of materials and of equal-LOD instances. Only
        // regroup an otherwise mergeable opaque run, never transparent draws.
        if (list.passId == StandardRenderPasses::Opaque() && passSortMode == RenderPassSortMode::FrontToBack)
        {
            for (auto begin = list.items.begin(); begin != list.items.end(); )
            {
                auto end = begin + 1;
                bool mixed = false;
                while (end != list.items.end() && end->mesh == begin->mesh && end->material == begin->material &&
                       end->submeshIndex == begin->submeshIndex && end->flipFrontFace == begin->flipFrontFace &&
                       end->gpuVertexBuffer == begin->gpuVertexBuffer &&
                       !end->boneBuffer.IsValid() && end->hasGpuData())
                {
                    mixed |= begin->geometryLod != end->geometryLod;
                    ++end;
                }
                if (mixed && CanMergeInstancedDraw(*begin, passSortMode, structuredPerObjectEnabled) &&
                    UsesInstancedShader(*begin, materials))
                    std::stable_sort(begin, end, [](const DrawItem& a, const DrawItem& b) {
                        return a.geometryLod < b.geometryLod;
                    });
                begin = end;
            }
        }

        for (DrawItem item : list.items)
        {
            item.instanceCount = 1u;

            if (item.material != lastMaterial)
            {
                lastMaterial = item.material;
                lastInstanced = UsesInstancedShader(item, materials);
            }
            const bool usesStructuredPerObject =
                item.hasGpuData() &&
                lastInstanced &&
                item.cbOffset < queue.objectConstants.size();
            if (usesStructuredPerObject)
            {
                item.firstInstance = static_cast<uint32_t>(queue.instanceObjectConstants.size());
                queue.instanceObjectConstants.push_back(queue.objectConstants[item.cbOffset]);
                queue.instanceEntities.push_back(item.entity);
                queue.instanceBounds.push_back(
                    RenderQueue::InstanceBounds{ item.boundsCenter, item.boundsExtents, item.submeshIndex, item.realBounds });
            }
            else
            {
                item.firstInstance = 0u;
            }

            const bool canMerge = usesStructuredPerObject &&
                CanMergeInstancedDraw(item, passSortMode, structuredPerObjectEnabled);
            if (canMerge && drawCount != 0u)
            {
                DrawItem& previous = list.items[drawCount - 1u];
                const uint32_t expectedNext = previous.firstInstance + previous.instanceCount;
                if (previous.instanceCount > 0u &&
                    expectedNext == item.firstInstance &&
                    SameInstancedDrawState(previous, item))
                {
                    ++previous.instanceCount;
                    MergeDrawItemBounds(previous, item);
                    continue;
                }
            }

            if (usesStructuredPerObject)
            {
                PerObjectConstants instanceDrawMeta{};
                instanceDrawMeta.worldMatrix[0] = static_cast<float>(item.firstInstance);
                item.instanceDrawOffset = static_cast<uint32_t>(queue.objectConstants.size());
                queue.objectConstants.push_back(instanceDrawMeta);
            }

            list.items[drawCount++] = item;
        }

        list.items.resize(drawCount);
        list.sorted = true;
    }
}

// =============================================================================
// RenderWorld - AddRenderable
// =============================================================================

void RenderSceneStorage::AddRenderable(EntityID entity, MeshHandle mesh, MaterialHandle material,
                                 const math::Mat4& worldMatrix, const math::Mat4& worldMatrixInvT,
                                 const math::Vec3& boundsCenter, const math::Vec3& boundsExtents,
                                 float boundsRadius, uint32_t layerMask, bool castShadows)
{
    RenderProxy proxy;
    proxy.entity          = entity;
    proxy.mesh            = mesh;
    proxy.material        = material;
    proxy.worldMatrix     = worldMatrix;
    proxy.worldMatrixInvT = worldMatrixInvT;
    proxy.boundsCenter    = boundsCenter;
    proxy.boundsExtents   = boundsExtents;
    proxy.boundsRadius    = boundsRadius;
    proxy.realBounds      = true;   // given by the caller
    proxy.layerMask       = layerMask;
    proxy.castShadows     = castShadows;
    proxy.visible         = true;
    m_proxies.push_back(proxy);
}

void RenderSceneStorage::AddRenderablesBulk(std::vector<RenderProxy> proxies)
{
    m_proxies.insert(m_proxies.end(),
        std::make_move_iterator(proxies.begin()),
        std::make_move_iterator(proxies.end()));
}

// =============================================================================
// Frustum-Culling
// =============================================================================

void RenderSceneStorage::ExtractFrustumPlanes(const math::Mat4& vp, math::Vec4 planes[6]) noexcept
{
    // Gribb-Hartmann: Planes aus ViewProj-Zeilen
    // vp ist column-major: vp.m[col][row]
    // Plane i: kombiniere Zeilen der Matrix
    auto row = [&](int r) -> math::Vec4 {
        return { vp.m[0][r], vp.m[1][r], vp.m[2][r], vp.m[3][r] };
    };
    const math::Vec4 r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3);

    planes[0] = { r3.x+r0.x, r3.y+r0.y, r3.z+r0.z, r3.w+r0.w }; // Left
    planes[1] = { r3.x-r0.x, r3.y-r0.y, r3.z-r0.z, r3.w-r0.w }; // Right
    planes[2] = { r3.x+r1.x, r3.y+r1.y, r3.z+r1.z, r3.w+r1.w }; // Bottom
    planes[3] = { r3.x-r1.x, r3.y-r1.y, r3.z-r1.z, r3.w-r1.w }; // Top
    planes[4] = { r2.x,      r2.y,      r2.z,      r2.w      }; // Near
    planes[5] = { r3.x-r2.x, r3.y-r2.y, r3.z-r2.z, r3.w-r2.w }; // Far

    // Normalisieren
    for (int i = 0; i < 6; ++i)
    {
        const float len = std::sqrt(planes[i].x*planes[i].x
                                  + planes[i].y*planes[i].y
                                  + planes[i].z*planes[i].z);
        if (len > 1e-6f) planes[i] = planes[i] * (1.f / len);
    }
}

bool RenderSceneStorage::FrustumTest(const math::Vec3& center,
                               const math::Vec3& extents,
                               const math::Vec4  planes[6]) noexcept
{
    for (int i = 0; i < 6; ++i)
    {
        const math::Vec3 n{ planes[i].x, planes[i].y, planes[i].z };
        // Radius der AABB in Richtung der Plane-Normale
        const float r = std::abs(extents.x * n.x)
                       + std::abs(extents.y * n.y)
                       + std::abs(extents.z * n.z);
        const float d = math::Vec3::Dot(n, center) + planes[i].w;
        if (d + r < 0.f) return false; // komplett hinter Plane
    }
    return true;
}

float RenderSceneStorage::ComputeLinearDepth(const math::Vec3& worldPos,
                                       const math::Mat4& view,
                                       float nearZ, float farZ) noexcept
{
    // view ist column-major (m[col][row]).
    // p_view.z = view[0][2]*x + view[1][2]*y + view[2][2]*z + view[3][2]
    // In right-handed space: Kamera schaut in -Z.
    // Tiefe vor Kamera = -p_view.z (positiv für sichtbare Objekte).
    const float viewZ = view.m[0][2] * worldPos.x
                      + view.m[1][2] * worldPos.y
                      + view.m[2][2] * worldPos.z
                      + view.m[3][2];
    const float depth = -viewZ; // positiv vor der Kamera
    const float span  = farZ - nearZ;
    if (span < 1e-6f) return 0.f;
    return std::max(0.f, std::min(1.f, (depth - nearZ) / span));
}

// =============================================================================
// RenderWorld - BuildDrawLists
// =============================================================================

namespace {

// What a draw item needs from its material, the same for all its proxies in a frame.
// BuildPipelineKey builds a PipelineDesc (with heap vectors) and hashes it: once
// per material instead of once per proxy and pass.
struct MaterialDrawInfo
{
    MaterialHandle     material;
    bool               castShadows = true;   // MaterialDesc::renderPolicy, true without a desc
    RenderPassID       opaquePass = StandardRenderPasses::Opaque();
    RenderPassSortMode opaqueSort = RenderPassSortMode::FrontToBack;
    RenderPassSortMode shadowSort = RenderPassSortMode::FrontToBack;
    uint32_t           pipeHash = 0u;
    bool               culled = false;       // culls faces: mirrored objects need the other front face
};

struct DrawPipelineCache
{
    const MaterialRuntimeDesc* runtime = nullptr;
    uint64_t layout = 0;
    uint32_t hash = 0;
};

MaterialDrawInfo MakeMaterialDrawInfo(MaterialHandle material, const MaterialSystem& materials,
                                      const RenderPassRegistry& renderPassRegistry,
                                      DrawPipelineCache* pipelines = nullptr) noexcept
{
    MaterialDrawInfo info;
    info.material = material;
    if (const MaterialDesc* desc = materials.GetDesc(material))
        info.castShadows = desc->renderPolicy.castShadows;
    const MaterialRuntimeDesc* runtime = MaterialRuntimeBridge::GetRuntimeDesc(materials, material);
    info.culled = runtime && runtime->rasterizer.cullMode != CullMode::None;
    info.opaquePass = runtime ? runtime->renderPass : StandardRenderPasses::Opaque();
    info.opaqueSort = RenderPassSort(renderPassRegistry, info.opaquePass);
    info.shadowSort = RenderPassSort(renderPassRegistry, StandardRenderPasses::Shadow());
    // BuildPipelineKey depends only on the resolved runtime and layout hash.
    // Reuse it across siblings within this worker's immutable extraction batch.
    const auto* layout = materials.GetParameterLayout(material);
    if (pipelines && runtime && layout)
    {
        auto& entry = pipelines[std::hash<const MaterialRuntimeDesc*>{}(runtime) % 17u];
        if (entry.runtime != runtime || entry.layout != layout->layoutHash)
        {
            entry = {runtime, layout->layoutHash,
                     static_cast<uint32_t>(MaterialRuntimeBridge::BuildPipelineKey(materials, material).Hash())};
        }
        info.pipeHash = entry.hash;
    }
    else if (material.IsValid())
        info.pipeHash = static_cast<uint32_t>(MaterialRuntimeBridge::BuildPipelineKey(materials, material).Hash());
    return info;
}

// Direct-mapped by material index; one per thread (not shared).
class MaterialDrawCache
{
public:
    MaterialDrawCache(const MaterialSystem& materials, const RenderPassRegistry& renderPassRegistry) noexcept
        : m_materials(materials), m_registry(renderPassRegistry) {}

    const MaterialDrawInfo& Get(MaterialHandle material) noexcept
    {
        Entry& e = m_entries[material.Index() & (kEntries - 1u)];
        if (!e.used || e.info.material != material)
        {
            e.info = MakeMaterialDrawInfo(material, m_materials, m_registry, m_pipelines);
            e.used = true;
        }
        return e.info;
    }

private:
    static constexpr uint32_t kEntries = 32u;
    struct Entry { MaterialDrawInfo info; bool used = false; };
    const MaterialSystem& m_materials;
    const RenderPassRegistry& m_registry;
    Entry m_entries[kEntries];
    DrawPipelineCache m_pipelines[17];
};

[[nodiscard]] bool IsMirrored(const math::Mat4& world) noexcept
{
    const float* m = world.Data(); // column-major
    return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[4] * (m[1] * m[10] - m[2] * m[9]) +
           m[8] * (m[1] * m[6] - m[2] * m[5]) < 0.f;
}

DrawItem MakeDrawItem(const RenderProxy& proxy, const MaterialDrawInfo& info, float linearDepth,
                      bool isShadow, uint32_t submissionOrder) noexcept
{
    DrawItem item;
    item.mesh         = proxy.mesh;
    item.material     = proxy.material;
    item.entity       = proxy.entity;
    item.layerMask    = proxy.layerMask;
    item.boneBuffer   = proxy.boneBuffer;
    item.submeshIndex = proxy.submeshIndex;
    item.boundsCenter  = proxy.boundsCenter;
    item.boundsExtents = proxy.boundsExtents;
    item.hasBounds     = true;
    item.realBounds    = proxy.realBounds;
    // The shadow pass never culls: no split of its instanced draws there.
    item.flipFrontFace = !isShadow && info.culled && IsMirrored(proxy.worldMatrix);

    const RenderPassID pass = isShadow ? StandardRenderPasses::Shadow() : info.opaquePass;
    const uint32_t materialKey = proxy.material.IsValid() ? proxy.material.Index() : 0u;
    const uint8_t  layer    = 0u;
    switch (isShadow ? info.shadowSort : info.opaqueSort)
    {
    case RenderPassSortMode::BackToFront:
        item.sortKey = SortKey::ForBackToFront(pass, layer, linearDepth);
        break;
    case RenderPassSortMode::SubmissionOrder:
        item.sortKey = SortKey::ForSubmissionOrder(pass, layer, submissionOrder);
        break;
    case RenderPassSortMode::FrontToBack:
    default:
        item.sortKey = SortKey::ForFrontToBack(pass, layer,
            info.pipeHash ^ (item.flipFrontFace ? 1u : 0u), // its own pipeline: keeps instances together
            materialKey, linearDepth);
        break;
    }

    // Per-Object CB: Index in objectConstants-Array
    // (wird von BuildDrawLists befüllt, hier nur Slot reservieren)
    item.cbOffset = 0u;
    item.cbSize   = sizeof(PerObjectConstants);
    return item;
}

PerObjectConstants MakeObjectConstants(const RenderProxy& proxy) noexcept
{
    PerObjectConstants objCb;
    std::memcpy(objCb.worldMatrix,     proxy.worldMatrix.Data(),     64u);
    std::memcpy(objCb.worldMatrixInvT, proxy.worldMatrixInvT.Data(), 64u);
    objCb.entityId[0] = static_cast<float>(proxy.entity.Index());
    objCb.entityId[1] = objCb.entityId[2] = objCb.entityId[3] = 0.f;
    return objCb;
}

} // namespace

DrawItem RenderSceneStorage::BuildDrawItem(const RenderProxy& proxy,
                                     const MaterialSystem& materials,
                                     const RenderPassRegistry& renderPassRegistry,
                                     float linearDepth,
                                     bool  isShadow,
                                     uint32_t submissionOrder) const noexcept
{
    return MakeDrawItem(proxy, MakeMaterialDrawInfo(proxy.material, materials, renderPassRegistry),
                        linearDepth, isShadow, submissionOrder);
}

void RenderSceneStorage::BuildDrawLists(const math::Mat4& view,
                                  const math::Mat4& viewProj,
                                  float              nearZ,
                                  float              farZ,
                                  const MaterialSystem& materials,
                                  const RenderPassRegistry& renderPassRegistry,
                                  uint32_t           layerMask,
                                  jobs::JobSystem*   jobSystem)
{
    const uint32_t activeShadowResolution = m_queue.activeShadowResolution;
    m_queue.Clear();
    m_queue.activeShadowResolution = activeShadowResolution;
    m_visibleCount = 0u;

    if (m_proxies.empty())
        return;

    math::Vec4 frustumPlanes[6];
    ExtractFrustumPlanes(viewProj, frustumPlanes);

    const size_t n = m_proxies.size();
    constexpr size_t kMinBatch = 64u;
    const bool useParallel = jobSystem && jobSystem->IsParallel() && n >= 256u;

    if (!useParallel)
    {
        m_queue.objectConstants.reserve(n);
        MaterialDrawCache cache(materials, renderPassRegistry);
        for (size_t i = 0u; i < n; ++i)
        {
            RenderProxy& proxy = m_proxies[i];
            proxy.visible = false;

            // Proxies ohne gültiges Material können weder korrekt gerendert noch als
            // Schatten-Caster ausgeführt werden (BindMaterialWithRange würde false
            // zurückgeben). Sie werden hier vollständig übersprungen, um zu verhindern
            // dass DrawItems mit Invalid-Material in die Draw-Listen gelangen —
            // was andernfalls im Draw-Loop zu DrawIndexed ohne gebundene Pipeline führen
            // kann und einen VK_ERROR_DEVICE_LOST auslöst.
            if (!proxy.material.IsValid())
                continue;
            const MaterialDrawInfo& info = cache.Get(proxy.material);
            const bool wouldCastShadow = proxy.castShadows &&
                MatchesShadowCasterLayers(proxy.layerMask, layerMask) &&
                info.castShadows;
            const bool cameraLayerVisible = (proxy.layerMask & layerMask) != 0u;
            const bool cameraVisible = cameraLayerVisible && FrustumTest(proxy.boundsCenter, proxy.boundsExtents, frustumPlanes);
            if (!cameraVisible && !wouldCastShadow) continue;

            const float depth = ComputeLinearDepth(proxy.boundsCenter, view, nearZ, farZ);

            const uint32_t cbIdx = static_cast<uint32_t>(m_queue.objectConstants.size());
            m_queue.objectConstants.push_back(MakeObjectConstants(proxy));

            if (cameraVisible)
            {
                proxy.visible = true;
                ++m_visibleCount;

                DrawItem item = MakeDrawItem(proxy, info, depth, false, cbIdx);
                item.cbOffset = cbIdx;
                m_queue.GetOrCreateList(info.opaquePass).Add(std::move(item));
            }

            if (wouldCastShadow)
            {
                DrawItem shadowItem = MakeDrawItem(proxy, info, depth, true, cbIdx);
                shadowItem.cbOffset = cbIdx;
                m_queue.GetOrCreateList(StandardRenderPasses::Shadow()).Add(std::move(shadowItem));
            }
        }
        m_queue.SortAll();
        return;
    }

    // Parallel path
    // Each invocation collects into its own chunk and hands it over tagged with the
    // first proxy index of its range. The merge below orders chunks by that index, so
    // this code does not depend on how ParallelFor splits the range. A chunk keeps
    // its object constants and items in arrays of their own (cbOffset local to the
    // chunk), so the merge copies them as blocks; passOrder: the lists in the order
    // their first item came, so the lists are created in the same order as entry by entry.
    for (auto& proxy : m_proxies)
        proxy.visible = false;

    struct BatchChunk {
        size_t                          begin = 0u;
        std::vector<PerObjectConstants> objCbs;
        std::vector<uint32_t>           visibleProxies;
        std::vector<RenderPassID>       opaquePasses;   // per opaque item
        std::vector<DrawItem>           opaqueItems;
        std::vector<DrawItem>           shadowItems;
        std::vector<RenderPassID>       passOrder;
    };
    std::vector<BatchChunk> batchResults;
    std::mutex              batchResultsMutex;

    const jobs::TaskResult parallelResult = jobSystem->ParallelFor(n,
        [&](size_t begin, size_t end)
        {
            BatchChunk chunk;
            chunk.begin = begin;
            chunk.objCbs.reserve(end - begin);
            chunk.opaqueItems.reserve(end - begin);
            chunk.opaquePasses.reserve(end - begin);
            chunk.shadowItems.reserve(end - begin);
            MaterialDrawCache cache(materials, renderPassRegistry);
            const auto notePass = [&](RenderPassID pass)
            {
                if (std::find(chunk.passOrder.begin(), chunk.passOrder.end(), pass) == chunk.passOrder.end())
                    chunk.passOrder.push_back(pass);
            };

            for (size_t i = begin; i < end; ++i)
            {
                const RenderProxy& proxy = m_proxies[i];

                // Proxies ohne gültiges Material überspringen (analog zum seriellen Pfad).
                if (!proxy.material.IsValid())
                    continue;
                const MaterialDrawInfo& info = cache.Get(proxy.material);
                const bool hasShadow = proxy.castShadows &&
                    MatchesShadowCasterLayers(proxy.layerMask, layerMask) &&
                    info.castShadows;
                const bool cameraLayerVisible = (proxy.layerMask & layerMask) != 0u;
                const bool cameraVisible     = cameraLayerVisible && FrustumTest(proxy.boundsCenter, proxy.boundsExtents, frustumPlanes);
                if (!cameraVisible && !hasShadow) continue;

                const float depth = ComputeLinearDepth(proxy.boundsCenter, view, nearZ, farZ);
                const uint32_t local = static_cast<uint32_t>(chunk.objCbs.size());
                chunk.objCbs.push_back(MakeObjectConstants(proxy));

                if (cameraVisible)
                {
                    chunk.visibleProxies.push_back(static_cast<uint32_t>(i));
                    notePass(info.opaquePass);
                    // Proxy-Index als submissionOrder → stabiler Sort auch ohne cbIdx
                    DrawItem item = MakeDrawItem(proxy, info, depth, false, static_cast<uint32_t>(i));
                    item.cbOffset = local;
                    chunk.opaquePasses.push_back(info.opaquePass);
                    chunk.opaqueItems.push_back(std::move(item));
                }

                if (hasShadow)
                {
                    notePass(StandardRenderPasses::Shadow());
                    DrawItem item = MakeDrawItem(proxy, info, depth, true, static_cast<uint32_t>(i));
                    item.cbOffset = local;
                    chunk.shadowItems.push_back(std::move(item));
                }
            }

            std::lock_guard<std::mutex> lock(batchResultsMutex);
            batchResults.push_back(std::move(chunk));
        },
        kMinBatch);

    if (parallelResult.Failed())
    {
        Debug::LogError("RenderWorld: BuildDrawLists parallel path failed: %s",
                        parallelResult.errorMessage ? parallelResult.errorMessage : "unknown error");
        BuildDrawLists(view, viewProj, nearZ, farZ, materials, renderPassRegistry, layerMask, nullptr);
        return;
    }

    // Serieller Merge: stabile cbOffset-Zuweisung in Proxy-Reihenfolge
    std::sort(batchResults.begin(), batchResults.end(),
              [](const BatchChunk& a, const BatchChunk& b) { return a.begin < b.begin; });

    size_t totalEntries = 0u, totalShadow = 0u;
    for (const auto& batch : batchResults)
    {
        totalEntries += batch.objCbs.size();
        totalShadow += batch.shadowItems.size();
    }
    m_queue.objectConstants.reserve(totalEntries);

    uint32_t visibleCount = 0u;
    for (auto& batch : batchResults)
    {
        const uint32_t base = static_cast<uint32_t>(m_queue.objectConstants.size());
        m_queue.objectConstants.insert(m_queue.objectConstants.end(), batch.objCbs.begin(), batch.objCbs.end());
        for (const RenderPassID pass : batch.passOrder)
            (void)m_queue.GetOrCreateList(pass);
        for (const uint32_t proxyIdx : batch.visibleProxies)
            m_proxies[proxyIdx].visible = true;
        visibleCount += static_cast<uint32_t>(batch.visibleProxies.size());

        // Lists by index: GetOrCreateList may grow m_queue.lists.
        RenderPassID lastPass = RenderPassID::Invalid();
        size_t lastList = 0u;
        for (size_t k = 0u; k < batch.opaqueItems.size(); ++k)
        {
            if (k == 0u || batch.opaquePasses[k] != lastPass)
            {
                lastPass = batch.opaquePasses[k];
                lastList = m_queue.indices.at(lastPass);
            }
            DrawItem& item = batch.opaqueItems[k];
            item.cbOffset += base;
            m_queue.lists[lastList].Add(std::move(item));
        }
        if (!batch.shadowItems.empty())
        {
            DrawList& shadowList = m_queue.lists[m_queue.indices.at(StandardRenderPasses::Shadow())];
            shadowList.items.reserve(totalShadow);
            for (DrawItem& item : batch.shadowItems)
            {
                item.cbOffset += base;
                shadowList.Add(std::move(item));
            }
        }
    }
    m_visibleCount = visibleCount;

    m_queue.SortAll();
}


void RenderWorld::AddRenderable(EntityID entity, MeshHandle mesh, MaterialHandle material,
                                const math::Mat4& worldMatrix, const math::Mat4& worldMatrixInvT,
                                const math::Vec3& boundsCenter, const math::Vec3& boundsExtents,
                                float boundsRadius, uint32_t layerMask, bool castShadows)
{
    m_storage.AddRenderable(entity, mesh, material, worldMatrix, worldMatrixInvT, boundsCenter, boundsExtents, boundsRadius, layerMask, castShadows);
}

void RenderWorld::AddRenderablesBulk(std::vector<RenderProxy> proxies)
{
    m_storage.AddRenderablesBulk(std::move(proxies));
}

void RenderWorld::BuildDrawLists(const math::Mat4& view,
                                 const math::Mat4& viewProj,
                                 float nearZ,
                                 float farZ,
                                 const MaterialSystem& materials,
                                 const RenderPassRegistry& renderPassRegistry,
                                 uint32_t layerMask,
                                 jobs::JobSystem* jobSystem)
{
    m_storage.BuildDrawLists(view, viewProj, nearZ, farZ, materials, renderPassRegistry, layerMask, jobSystem);
}

} // namespace engine::renderer
