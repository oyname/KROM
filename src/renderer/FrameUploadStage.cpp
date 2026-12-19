#include "renderer/FrameUploadStage.hpp"
#include "renderer/MeshLod.hpp"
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
    uint32_t materialValue = 0u;
    uint32_t submeshIndex  = 0u;

    [[nodiscard]] bool operator==(const FrameMeshCacheKey& other) const noexcept
    {
        return meshValue == other.meshValue
            && materialValue == other.materialValue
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
        mix(key.materialValue);
        mix(key.submeshIndex);
        return std::hash<uint64_t>{}(h);
    }
};

} // namespace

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
        };
        std::unordered_map<FrameMeshCacheKey, Binding, FrameMeshCacheKeyHash> frameLocalMeshCache;
        frameLocalMeshCache.reserve(64);

        auto& q = context.snapshot.GetQueue();
        const auto& screen = context.frameData.frameConstants.screenSize;
        const bool lodEnabled = context.view.meshLodErrorPixels > 0.f &&
            !context.gpuRuntime.GetMeshletDebugOrder();
        auto bindGpuBuffers = [&](DrawList& list)
        {
            for (auto& item : list.items)
            {
                if (!item.mesh.IsValid())
                    continue;

                const FrameMeshCacheKey cacheKey{item.mesh.value, item.material.value, item.submeshIndex};
                auto [it, added] = frameLocalMeshCache.try_emplace(cacheKey);
                auto& binding = it->second;
                if (added)
                {
                    const auto* mat = MaterialRuntimeBridge::GetRuntimeDesc(context.materials, item.material);
                    binding.gpu = (mat && !mat->vertexLayout.attributes.empty())
                        ? context.gpuRuntime.GetOrUploadMesh(item.mesh, item.submeshIndex, mat->vertexLayout, *assetReg)
                        : context.gpuRuntime.GetOrUploadMesh(item.mesh, item.submeshIndex, *assetReg);
                    const auto* asset = assetReg->meshes.Get(item.mesh);
                    if (lodEnabled && asset && item.submeshIndex < asset->submeshes.size() &&
                        mat && mat->topology == PrimitiveTopology::TriangleList &&
                        !HasFlag(MaterialRuntimeBridge::BuildShaderVariantFlags(context.materials, item.material),
                                 ShaderVariantFlag::AlphaTest))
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
                    const auto ib = context.gpuRuntime.GetOrUploadLodIndices(item.mesh, item.submeshIndex, level, *assetReg);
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
