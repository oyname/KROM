#include "renderer/FrameUploadStage.hpp"
#include "renderer/MeshLod.hpp"
#include "renderer/PbrInstanceBatch.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"
#include "renderer/runtime/MaterialRuntimeDesc.hpp"
#include "renderer/RenderFrameConstants.hpp"
#include "core/Debug.hpp"
#include <cstring>
#include <functional>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace engine::renderer {
namespace {

struct FrameMeshCacheKey
{
    uint32_t meshValue     = 0u;
    const MaterialRuntimeDesc* runtime = nullptr;
    bool alphaTest = false;
    uint32_t submeshIndex  = 0u;

    [[nodiscard]] bool operator==(const FrameMeshCacheKey& other) const noexcept
    {
        return meshValue == other.meshValue
            && runtime == other.runtime && alphaTest == other.alphaTest
            && submeshIndex == other.submeshIndex;
    }
};

struct FrameMeshCacheKeyHash
{
    [[nodiscard]] size_t operator()(const FrameMeshCacheKey& key) const noexcept
    {
        uint64_t h = 1469598103934665603ull;
        const auto mix = [&h](uint32_t value)
        {
            h ^= static_cast<uint64_t>(value);
            h *= 1099511628211ull;
        };
        mix(key.meshValue);
        h ^= std::hash<const MaterialRuntimeDesc*>{}(key.runtime);
        mix(key.alphaTest);
        mix(key.submeshIndex);
        return std::hash<uint64_t>{}(h);
    }
};

struct PbrInstanceBinding
{
    MaterialHandle shared;
    float scale[2]{};
    float offset[2]{};
    float tint[3]{};

    void Pack(PerObjectConstants& object) const noexcept
    {
        // Only the upper 3x3 transforms normals. Reuse the last column and row
        // of the column-major inverse transpose without changing the GPU stride.
        auto& m = object.worldMatrixInvT;
        m[12] = scale[0]; m[13] = scale[1];
        m[14] = offset[0]; m[15] = offset[1];
        m[3] = tint[0]; m[7] = tint[1]; m[11] = tint[2];
        object.entityId[3] = 1.f; // pbr_lit.vs.hlsl
    }
};

} // namespace

// Cache only the parameter comparison. Eligibility (including shader reloads,
// render policy and layout) is checked every frame before looking here.
struct PbrParameterCache
{
    using Entry = MaterialSystem::InstanceDerivedData::PbrParameters;
    static bool Compare(const MaterialInstance* child, const MaterialInstance* parent, Entry& binding)
    {
        bool scale = false, offset = false, tint = false;
        for (size_t i = 0; i < child->parameterOverrides.size(); ++i)
        {
            const auto& a = child->parameterOverrides[i];
            const auto& b = parent->parameterOverrides[i];
            if (a.type != b.type || a.name != b.name || a.texture != b.texture ||
                a.buffer != b.buffer || a.samplerIdx != b.samplerIdx)
                return false;
            if (a.type == MaterialValueType::Vec2 && a.name == "uvScale")
            {
                std::memcpy(binding.scale, a.value.f, sizeof(binding.scale));
                scale = true;
            }
            else if (a.type == MaterialValueType::Vec2 && a.name == "uvOffset")
            {
                std::memcpy(binding.offset, a.value.f, sizeof(binding.offset));
                offset = true;
            }
            else if (a.type == MaterialValueType::Vec4 && a.name == "baseColorFactor")
            {
                if (a.value.f[3] != b.value.f[3])
                    return false;
                std::memcpy(binding.tint, a.value.f, sizeof(binding.tint));
                tint = true;
            }
            else if (std::memcmp(&a.value, &b.value, sizeof(a.value)) != 0)
                return false;
            // Linked graph inputs may reapply the material UV in the pixel shader.
            if (a.name == "graphUV1" && (a.value.f[2] != 0.f || a.value.f[3] != 0.f))
                return false;
        }
        return scale && offset && tint;
    }

    static PbrInstanceBinding Resolve(const MaterialSystem& materials, MaterialHandle handle,
                                      const MaterialInstance& child, const MaterialInstance& parent)
    {
        auto& entry = materials.m_instanceDerived[handle.Index()].pbr;
        if (entry.parent != child.materialDefinition || entry.revision != child.revision ||
            entry.parentRevision != parent.revision)
        {
            entry.parent = child.materialDefinition;
            entry.revision = child.revision;
            entry.parentRevision = parent.revision;
            entry.compatible = Compare(&child, &parent, entry);
        }
        PbrInstanceBinding result{};
        if (entry.compatible)
        {
            result.shared = entry.parent;
            std::memcpy(result.scale, entry.scale, sizeof(entry.scale));
            std::memcpy(result.offset, entry.offset, sizeof(entry.offset));
            std::memcpy(result.tint, entry.tint, sizeof(entry.tint));
        }
        return result;
    }
};

namespace {
PbrInstanceBinding ResolvePbrBinding(MaterialHandle handle, const MaterialSystem& materials,
                                     const assets::AssetRegistry& assets)
{
    const auto* child = materials.GetInstance(handle);
    if (!child || child->materialDefinition == handle)
        return {};
    const MaterialHandle base = child->materialDefinition;
    const auto* parent = materials.GetInstance(base);
    if (!parent || parent->parameterOverrides.size() != child->parameterOverrides.size())
        return {};
    const auto flags = MaterialRuntimeBridge::BuildShaderVariantFlags(materials, handle);
    if (!HasFlag(flags, ShaderVariantFlag::Instanced) || !HasFlag(flags, ShaderVariantFlag::PBRMetalRough) ||
        HasFlag(flags, ShaderVariantFlag::AlphaTest) || HasFlag(flags, ShaderVariantFlag::Skinned) ||
        flags != MaterialRuntimeBridge::BuildShaderVariantFlags(materials, base))
        return {};
    const auto* runtime = MaterialRuntimeBridge::GetRuntimeDesc(materials, handle);
    if (!runtime || runtime->renderPass != StandardRenderPasses::Opaque() || runtime->blend.blendEnable ||
        runtime != MaterialRuntimeBridge::GetRuntimeDesc(materials, base))
        return {};
    const auto* layout = materials.GetParameterLayout(handle);
    const auto* baseLayout = materials.GetParameterLayout(base);
    if (!layout || !baseLayout || layout->layoutHash != baseLayout->layoutHash)
        return {};
    const auto supportsOverrides = [&](ShaderHandle shader) {
        const auto* asset = assets.shaders.Get(shader);
        return asset && std::string_view(asset->sourceCode).substr(0, 128).find("// KROM_PBR_INSTANCE_PARAMS")
                            != std::string_view::npos;
    };
    if (!supportsOverrides(runtime->vertexShader) || !supportsOverrides(runtime->fragmentShader))
        return {};

    return PbrParameterCache::Resolve(materials, handle, *child, *parent);
}

} // namespace

void BatchPbrMaterialInstances(RenderQueue& queue, const MaterialSystem& materials,
                               const assets::AssetRegistry& assets, const RenderPassRegistry& passes)
{
    // Per frame, so edits, animated parameters and shader reloads take effect immediately.
    std::unordered_map<uint32_t, PbrInstanceBinding> bindings;
    for (auto& list : queue.GetLists())
    {
        if ((list.passId != StandardRenderPasses::Opaque() && list.passId != StandardRenderPasses::Shadow()) ||
            RenderPassSort(passes, list.passId) != RenderPassSortMode::FrontToBack)
            continue;
        bool changed = false;
        for (auto& item : list.items)
        {
            if (!item.hasGpuData() || item.boneBuffer.IsValid() || item.cbOffset >= queue.objectConstants.size())
                continue;
            auto [it, inserted] = bindings.try_emplace(item.material.value);
            if (inserted)
                it->second = ResolvePbrBinding(item.material, materials, assets);
            const auto& binding = it->second;
            if (!binding.shared.IsValid())
                continue;
            binding.Pack(queue.objectConstants[item.cbOffset]);
            item.material = binding.shared;
            // Replace just the material field of SortKey::ForFrontToBack.
            item.sortKey.value = (item.sortKey.value & ~(0xffffull << 8u)) |
                                 (uint64_t(item.material.Index() & 0xffffu) << 8u);
            changed = true;
        }
        if (changed)
        {
            list.sorted = false;
            list.Sort();
        }
    }
}

bool FrameUploadStage::BuildRenderQueues(const FrameUploadStageContext& context) const
{
    const math::Mat4 cullingViewProj = context.view.projection * context.view.view;
    context.snapshot.BuildDrawLists(context.view.view,
                                    cullingViewProj,
                                    context.view.nearPlane,
                                    context.view.farPlane,
                                    context.materials,
                                    context.renderPassRegistry,
                                    context.view.visibilityLayerMask,
                                    context.jobSystem);
    return true;
}

bool FrameUploadStage::CollectUploadRequests(const FrameUploadStageContext& context,
                                             FrameUploadResult& result) const
{
    result.meshUploadRequests.clear();
    return context.gpuRuntime.CollectUploadRequests(context.snapshot.GetQueue(), result.meshUploadRequests);
}

bool FrameUploadStage::CommitUploads(const FrameUploadStageContext& context,
                                     FrameUploadResult& result) const
{
    result.perFrameCB = {};
    result.perObjectArena = {};
    result.perObjectStructured = {};
    result.perObjectStride = 0u;

    result.perFrameCB = context.gpuRuntime.AllocateUploadBuffer(
        sizeof(FrameConstants), BufferType::Constant, "PerFrameCB");
    // Without this frame's camera or object constants the passes would draw with
    // whatever the buffers held before: no frame then.
    const auto uploadFailed = [&result](const char* what)
    {
        Debug::LogError("FrameUploadStage: upload of the %s constants failed", what);
        result.perFrameCB = {};
        result.perObjectArena = {};
        result.perObjectStructured = {};
        result.perObjectStride = 0u;
        return false;
    };
    // UploadBuffer also fails for a buffer that could not be allocated.
    if (!context.gpuRuntime.UploadBuffer(result.perFrameCB, &context.frameData.frameConstants, sizeof(FrameConstants)))
        return uploadFailed("frame");

    const IDevice* device = context.shaderRuntime.GetDevice();
    const bool supportsStructuredPerObject = device &&
        device->GetShaderTargetProfile() != assets::ShaderTargetProfile::Null;

    assets::AssetRegistry* assetReg = context.shaderRuntime.GetAssetRegistry();
    context.gpuRuntime.SetMeshletDebugOrder((context.view.debugFlags & DBG_VIEW_MESHLETS) != 0u);
    if (assetReg)
    {
        // Frame-lokaler Cache: vermeidet doppelte GetOrUploadMesh-Aufrufe für
        // dasselbe (Mesh, Material)-Paar über opaque- und shadow-Listen hinweg.
        struct Binding
        {
            const GpuResourceRuntime::GpuMeshEntry* gpu = nullptr;
            const assets::SubMeshData* lodSource = nullptr;
            // Each level shares one immutable index buffer for this frame.
            std::vector<GpuResourceRuntime::LodIndexBuffer> levels;
        };
        std::unordered_map<FrameMeshCacheKey, Binding, FrameMeshCacheKeyHash> frameLocalMeshCache;
        frameLocalMeshCache.reserve(64);

        auto& q = context.snapshot.GetQueue();
        const auto& screen = context.frameData.frameConstants.screenSize;
        const bool lodEnabled = context.view.meshLodErrorPixels > 0.f &&
            !context.gpuRuntime.GetMeshletDebugOrder();
        auto bindGpuBuffers = [&](DrawList& list)
        {
            MaterialHandle lastMaterial{};
            const MaterialRuntimeDesc* mat = nullptr;
            bool alphaTest = false;
            for (auto& item : list.items)
            {
                if (!item.mesh.IsValid())
                    continue;

                // Material instances sharing their runtime use the same vertex
                // layout. Alpha testing independently rules out automatic LOD.
                if (item.material != lastMaterial)
                {
                    lastMaterial = item.material;
                    mat = MaterialRuntimeBridge::GetRuntimeDesc(context.materials, item.material);
                    alphaTest = HasFlag(MaterialRuntimeBridge::BuildShaderVariantFlags(context.materials, item.material),
                                        ShaderVariantFlag::AlphaTest);
                }
                const FrameMeshCacheKey cacheKey{item.mesh.value, mat, alphaTest, item.submeshIndex};
                auto [it, added] = frameLocalMeshCache.try_emplace(cacheKey);
                auto& binding = it->second;
                if (added)
                {
                    binding.gpu = (mat && !mat->vertexLayout.attributes.empty())
                        ? context.gpuRuntime.GetOrUploadMesh(item.mesh, item.submeshIndex, mat->vertexLayout, *assetReg)
                        : context.gpuRuntime.GetOrUploadMesh(item.mesh, item.submeshIndex, *assetReg);
                    const auto* asset = assetReg->meshes.Get(item.mesh);
                    if (lodEnabled && asset && item.submeshIndex < asset->submeshes.size() &&
                        mat && mat->topology == PrimitiveTopology::TriangleList &&
                        !alphaTest)
                    {
                        const auto& sub = asset->submeshes[item.submeshIndex];
                        const auto* shader = assetReg->shaders.Get(mat->vertexShader);
                        if (!sub.lods.empty() && sub.boneIndices.empty() && sub.boneWeights.empty() && shader)
                        {
                            const auto source = std::string_view(shader->sourceCode).substr(0, 128);
                            if (source.find("// KROM_MESH_VARIANT_PBR") != source.npos ||
                                source.find("// KROM_MESH_VARIANT_LIT") != source.npos ||
                                source.find("// KROM_MESH_VARIANT_UNLIT") != source.npos)
                                binding.lodSource = &sub;
                        }
                    }
                }
                const auto* gpuMesh = binding.gpu;
                if (!gpuMesh)
                    continue;
                item.gpuVertexBuffer = gpuMesh->vertexBuffer;
                item.gpuIndexBuffer  = gpuMesh->indexBuffer;
                item.gpuIndexCount   = gpuMesh->indexCount;
                item.fullIndexCount  = gpuMesh->indexCount;
                item.gpuVertexStride = gpuMesh->vertexStride;
                item.geometryLod = 0u;
                item.lodTolerance = 0.f;

                // Only static opaque draws. Shadow projections and custom
                // displacement need different error bounds.
                if (!binding.lodSource || list.passId != StandardRenderPasses::Opaque() ||
                    item.boneBuffer.IsValid() || item.cbOffset >= q.objectConstants.size())
                    continue;

                const float tolerance = MeshLodTolerance(context.view, screen[0], screen[1], item,
                                                         q.objectConstants[item.cbOffset].worldMatrix);
                const uint8_t level = SelectMeshLod(*binding.lodSource, tolerance);
                if (level != 0u)
                {
                    if (binding.levels.size() < level)
                        binding.levels.resize(level);
                    auto& ib = binding.levels[level - 1u];
                    if (!ib.buffer.IsValid())
                        ib = context.gpuRuntime.GetOrUploadLodIndices(item.mesh, item.submeshIndex, level, *assetReg);
                    if (!ib.buffer.IsValid() || !ib.count)
                        continue; // full detail if the optional index buffer is unavailable
                    item.geometryLod = level;
                    item.gpuIndexBuffer = ib.buffer;
                    item.gpuIndexCount = ib.count;
                }
                item.lodTolerance = tolerance;
            }
        };

        for (DrawList& list : q.GetLists())
            bindGpuBuffers(list);

        // Meshlet culling asked for meshlet data in the last frame (any view, the
        // requests name the submeshes): upload it now, before the passes. Also for
        // a view that shows the meshlet debug view (no culling there): the requests
        // may be another view's.
        for (const GpuResourceRuntime::MeshletUploadRequest& request :
             context.gpuRuntime.ConsumeMeshletUploadRequests())
            (void)context.gpuRuntime.GetOrUploadMeshlets(request.mesh, request.submeshIndex, *assetReg, request.lod);
        if (supportsStructuredPerObject)
            BatchPbrMaterialInstances(q, context.materials, *assetReg, context.renderPassRegistry);
        OptimizeRenderQueueForInstancing(q,
                                         context.materials,
                                         context.renderPassRegistry,
                                         supportsStructuredPerObject);
    }

    // Auf Vulkan werden per-Object-Daten via Push Constants übertragen —
    // der Arena-Buffer wird vom Shader nie gelesen, Upload wäre reiner Waste.
    const bool needsPerObjectArena = !device ||
        device->GetShaderTargetProfile() != assets::ShaderTargetProfile::Vulkan_SPIRV;

    const auto& objectConstants = context.snapshot.GetQueue().objectConstants;
    const auto& instanceObjectConstants = context.snapshot.GetQueue().instanceObjectConstants;

    if (supportsStructuredPerObject && !instanceObjectConstants.empty())
    {
        // entityId.y: the entry's index + 1. GPU culling compacts the entries; TAA
        // finds an entry's last world matrix by it (pbr_lit.vs.hlsl, KROM_MOTION_VECTORS).
        auto& entries = context.snapshot.GetQueue().instanceObjectConstants;
        for (size_t i = 0u; i < entries.size(); ++i)
            entries[i].entityId[1] = static_cast<float>(i + 1u);
        result.perObjectStructured = context.gpuRuntime.AllocateFrameBuffer(
            static_cast<uint64_t>(sizeof(PerObjectConstants)) * instanceObjectConstants.size(),
            static_cast<uint32_t>(sizeof(PerObjectConstants)),
            BufferType::Structured,
            ResourceUsage::ShaderResource,
            ResourceState::ShaderRead,
            "PerObjectStructured");
        if (!context.gpuRuntime.UploadBuffer(result.perObjectStructured,
                                             instanceObjectConstants.data(),
                                             sizeof(PerObjectConstants) * instanceObjectConstants.size(),
                                             0u))
            return uploadFailed("instance");
    }

    if (needsPerObjectArena && !objectConstants.empty())
    {
        const auto arena = context.gpuRuntime.AllocateConstantArena(
            static_cast<uint32_t>(sizeof(PerObjectConstants)),
            static_cast<uint32_t>(objectConstants.size()),
            "PerObjectCBArena");

        if (!arena.buffer.IsValid())
            return uploadFailed("object");
        std::vector<uint8_t> staging(
            static_cast<size_t>(arena.alignedStride) * objectConstants.size(), 0u);
        for (size_t i = 0u; i < objectConstants.size(); ++i)
        {
            std::memcpy(staging.data() + i * arena.alignedStride,
                        &objectConstants[i],
                        sizeof(PerObjectConstants));
        }
        if (!context.gpuRuntime.UploadBuffer(arena.buffer, staging.data(), staging.size(), 0u))
            return uploadFailed("object");
        result.perObjectArena = arena.buffer;
        result.perObjectStride = arena.alignedStride;
    }

    return true;
}

} // namespace engine::renderer
