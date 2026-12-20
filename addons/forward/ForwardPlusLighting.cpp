#include "addons/forward/ForwardPlusLighting.hpp"
#include "addons/lighting/LightingFrameData.hpp"
#include "core/Debug.hpp"
#include "core/Math.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderFeatureDataViews.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace engine::renderer::addons::forward {
namespace {

[[nodiscard]] math::Mat4 BuildMat4FromArray(const float* raw) noexcept
{
    math::Mat4 matrix = math::Mat4::Zero();
    if (raw)
        std::memcpy(matrix.Data(), raw, sizeof(float) * 16u);
    return matrix;
}

[[nodiscard]] uint32_t NextCapacity(uint32_t required) noexcept
{
    uint32_t capacity = 1u;
    while (capacity < required)
        capacity <<= 1u;
    return capacity;
}

struct alignas(16) ForwardPlusComputeParamsGpu
{
    uint32_t lightCount      = 0u;
    uint32_t tileCountX      = 0u;
    uint32_t tileCountY      = 0u;
    uint32_t maxLightsPerTile = 0u;
    uint32_t viewportWidth   = 0u;
    uint32_t viewportHeight  = 0u;
    uint32_t _pad0           = 0u;
    uint32_t _pad1           = 0u;
};

constexpr uint32_t kForwardPlusComputeGroupSize = 64u;

constexpr const char* kForwardPlusCullCsHlsl = R"(#include "krom_platform.hlsl"

struct GpuLightData
{
    float4 positionWS;
    float4 directionWS;
    float4 colorIntensity;
    float4 params;
};

struct TileHeaderRw
{
    uint offset;
    uint count;
    uint reserved0;
    uint reserved1;
};

KROM_BUFFER_SRV(StructuredBuffer<GpuLightData>, forwardPlusLights, 10);
RWStructuredBuffer<TileHeaderRw> outTileHeaders  : register(u0);
RWStructuredBuffer<uint> outLightIndices         : register(u1);

cbuffer PerFrame : register(b0)
{
    float4x4     viewMatrix;
    float4x4     projMatrix;
    float4x4     viewProjMatrix;
    float4x4     invViewProjMatrix;
    float4       cameraPositionWS;
    float4       cameraForwardWS;
    float4       screenSize;
    float4       timeData;
    float4       ambientColor;
    uint         lightCount;
    uint         shadowCascadeCount;
    float        nearPlane;
    float        farPlane;
    GpuLightData lights[7];
    float4x4     shadowViewProj;
    float        iblPrefilterLevels;
    float        shadowBias;
    float        shadowNormalBias;
    float        shadowStrength;
    float        shadowTexelSize;
    uint         debugFlags;
    uint         shadowFilterMode;
    float        _shadowPad;
    float4       shadowLightMeta[4];
    float4       shadowLightExtra[4];
    float4       shadowViewRect[16];
    float4x4     shadowViewProjArray[16];
    uint         shadowLightCount;
    uint         shadowViewCount;
    float2       _shadowArrayPad;
    float4       featureParams[9]; // add-on parameter blocks (FrameConstants::featureParams)
};

cbuffer ForwardPlusParams : register(b3)
{
    uint fpLightCount;
    uint fpTileCountX;
    uint fpTileCountY;
    uint fpMaxLightsPerTile;
    uint fpViewportWidth;
    uint fpViewportHeight;
    uint fpPad0;
    uint fpPad1;
};

// Project the two tangent rays of the circle in the axis/depth plane.
// A tangent before the near plane is replaced by the corresponding end
// of the near-plane chord. This also handles a camera inside the sphere.
float2 SphereAxis(float c, float depth, float r, float nearZ, float halfChord)
{
    const float d2 = c*c + depth*depth;
    const float s = sqrt(max(d2 - r*r, 0.0f));
    const float2 rayZ = depth*s + float2(c*r, -c*r);
    const float2 rayX = c*s + float2(-depth*r, depth*r);
    const float2 chord = (c + float2(-halfChord, halfChord)) / nearZ;
    const float2 slope = rayX / max(rayZ, 1e-20f);
    return float2(rayZ.x*s > nearZ*d2 ? slope.x : chord.x,
                  rayZ.y*s > nearZ*d2 ? slope.y : chord.y);
}

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint lightIndex = dispatchThreadID.x;
    if (lightIndex >= fpLightCount)
        return;

    const GpuLightData light = forwardPlusLights[lightIndex];
    uint2 tileLo = 0u;
    uint2 tileHi = uint2(fpTileCountX, fpTileCountY) - 1u;
    if (light.params.w >= 0.5f)
    {
        const float3 center = mul(viewMatrix, float4(light.positionWS.xyz, 1.0f)).xyz;
        const float depth = -center.z;
        const float r = max(light.params.z, 0.001f);
        if (depth + r < nearPlane || depth - r > farPlane)
            return;

        float2 x, y;
        if (projMatrix[3][3] == 0.0f)
        {
            const float nearZ = max(nearPlane, 1e-6f);
            const float dz = nearZ - depth;
            const float h = sqrt(max(r*r - dz*dz, 0.0f));
            x = SphereAxis(center.x, depth, r, nearZ, h) * projMatrix[0][0] - projMatrix[0][2];
            y = SphereAxis(center.y, depth, r, nearZ, h) * projMatrix[1][1] - projMatrix[1][2];
        }
        else
        {
            x = (center.x + float2(-r, r)) * projMatrix[0][0] + projMatrix[0][3];
            y = (center.y + float2(-r, r)) * projMatrix[1][1] + projMatrix[1][3];
        }

        const float2 size = float2(fpViewportWidth, fpViewportHeight);
        const float2 a = (float2(x.x, -y.x) * 0.5f + 0.5f) * size;
        const float2 b = (float2(x.y, -y.y) * 0.5f + 0.5f) * size;
        const float2 lo = min(a, b) - 1.0f;
        const float2 hi = max(a, b) + 1.0f;
        if (any(hi < 0.0f) || any(lo > size))
            return;
        tileLo = min(tileHi, uint2(max(lo, 0.0f) / 16.0f));
        tileHi = min(tileHi, uint2(min(hi, size) / 16.0f));
    }

    for (uint tileY = tileLo.y; tileY <= tileHi.y; ++tileY)
    {
        for (uint tileX = tileLo.x; tileX <= tileHi.x; ++tileX)
        {
            const uint tileLinearIndex = tileY * fpTileCountX + tileX;
            uint writeIndex = 0u;
            InterlockedAdd(outTileHeaders[tileLinearIndex].count, 1u, writeIndex);
            if (writeIndex < fpMaxLightsPerTile)
            {
                outLightIndices[outTileHeaders[tileLinearIndex].offset + writeIndex] = lightIndex;
                InterlockedMax(outTileHeaders[tileLinearIndex].reserved0, writeIndex + 1u);
            }
        }
    }
})";

void EnsureForwardPlusBuffer(IDevice& device,
                             BufferHandle& buffer,
                             uint32_t& capacity,
                             uint32_t requiredCount,
                             uint32_t stride,
                             const char* debugName,
                             ResourceUsage usage = ResourceUsage::ShaderResource,
                             MemoryAccess access = MemoryAccess::CpuWrite,
                             ResourceState initialState = ResourceState::ShaderRead)
{
    if (requiredCount == 0u)
        requiredCount = 1u;
    if (buffer.IsValid() && capacity >= requiredCount)
        return;

    if (buffer.IsValid())
        device.DestroyBuffer(buffer);

    BufferDesc desc{};
    desc.byteSize     = static_cast<uint64_t>(NextCapacity(requiredCount)) * stride;
    desc.stride       = stride;
    desc.type         = BufferType::Structured;
    desc.usage        = usage;
    desc.access       = access;
    desc.initialState = initialState;
    desc.debugName    = debugName;
    buffer   = device.CreateBuffer(desc);
    capacity = buffer.IsValid() ? NextCapacity(requiredCount) : 0u;
}

[[nodiscard]] BufferDesc MakeForwardPlusCpuBufferDesc(uint32_t requiredCount,
                                                     uint32_t stride,
                                                     const char* debugName,
                                                     ResourceUsage usage = ResourceUsage::ShaderResource,
                                                     ResourceState initialState = ResourceState::ShaderRead)
{
    BufferDesc desc{};
    desc.byteSize     = static_cast<uint64_t>(NextCapacity(std::max(1u, requiredCount))) * stride;
    desc.stride       = stride;
    desc.type         = BufferType::Structured;
    desc.usage        = usage;
    desc.access       = MemoryAccess::CpuWrite;
    desc.initialState = initialState;
    desc.debugName    = debugName;
    return desc;
}

[[nodiscard]] BufferDesc MakeForwardPlusConstantBufferDesc(const char* debugName)
{
    BufferDesc desc{};
    desc.byteSize = sizeof(ForwardPlusComputeParamsGpu);
    desc.stride = sizeof(uint32_t);
    desc.type = BufferType::Constant;
    desc.usage = ResourceUsage::ConstantBuffer;
    desc.access = MemoryAccess::CpuWrite;
    desc.initialState = ResourceState::ConstantBuffer;
    desc.debugName = debugName;
    return desc;
}

void BuildFixedOffsetTileHeaders(uint32_t tileCount,
                                 uint32_t maxLightsPerTile,
                                 std::vector<ForwardPlusTileHeaderGpu>& outHeaders) 
{
    outHeaders.assign(tileCount, {});
    for (uint32_t tileIndex = 0u; tileIndex < tileCount; ++tileIndex)
        outHeaders[tileIndex].offset = tileIndex * maxLightsPerTile;
}

// Keep in sync with SphereAxis in the compute shader. The unnormalised
// tangent direction is (c*s +/- depth*r, depth*s -/+ c*r), where s is the
// tangent length. The point of contact is at rayZ*s/d2 along the depth axis.
struct AxisBounds { float lo, hi; };

[[nodiscard]] AxisBounds ProjectSphereAxis(float c, float depth, float r, float nearZ,
                                            float halfChord, const math::Mat4& proj,
                                            int axis, float extent)
{
    float lo = c - r, hi = c + r;
    float offset = proj.m[3][axis];
    if (proj.m[3][3] == 0.0f)
    {
        const float d2 = c*c + depth*depth;
        const float s = std::sqrt(std::max(d2 - r*r, 0.0f));
        const float z0 = depth*s + c*r;
        const float z1 = depth*s - c*r;
        lo = z0*s > nearZ*d2 ? (c*s - depth*r) / z0 : (c - halfChord) / nearZ;
        hi = z1*s > nearZ*d2 ? (c*s + depth*r) / z1 : (c + halfChord) / nearZ;
        offset = -proj.m[2][axis];
    }

    const float scale = axis == 0 ? 0.5f : -0.5f;
    const float a = ((lo * proj.m[axis][axis] + offset) * scale + 0.5f) * extent;
    const float b = ((hi * proj.m[axis][axis] + offset) * scale + 0.5f) * extent;
    // One pixel of numerical guard, independent of light size and tile size.
    return {std::min(a, b) - 1.0f, std::max(a, b) + 1.0f};
}

[[nodiscard]] bool BuildForwardPlusTileList(
    const engine::addons::lighting::LightingFrameData& lighting,
    const FrameConstants& frameConstants,
    uint32_t viewportWidth,
    uint32_t viewportHeight,
    uint32_t tileCountX,
    uint32_t tileCountY,
    std::vector<ForwardPlusTileHeaderGpu>& outHeaders,
    std::vector<uint32_t>&                outIndices,
    ForwardPlusTileMetrics&               outMetrics,
    bool fullCoverageOnly)
{
    outIndices.clear();
    outMetrics             = {};
    outMetrics.tileCount   = tileCountX * tileCountY;

    if (lighting.lights.empty() || tileCountX == 0u || tileCountY == 0u)
    {
        outHeaders.assign(outMetrics.tileCount, {});
        return !fullCoverageOnly;
    }

    const math::Mat4 viewMatrix     = BuildMat4FromArray(frameConstants.viewMatrix);
    const math::Mat4 projMatrix = BuildMat4FromArray(frameConstants.projMatrix);
    const float nearZ = std::max(frameConstants.nearPlane, 1e-6f);
    const float width = static_cast<float>(viewportWidth);
    const float height = static_cast<float>(viewportHeight);
    const auto tile = [](float pixel, uint32_t count) {
        return std::min(count - 1u, static_cast<uint32_t>(std::max(pixel, 0.0f) / kForwardPlusTileSize));
    };
    bool allFull = true;

    // Keep one rectangle per visible light instead of allocating a vector for
    // every tile. Count first, then fill a single compact index array.
    struct LightTileRange
    {
        uint32_t lightIndex, minX, maxX, minY, maxY;
    };
    std::vector<LightTileRange> ranges;
    ranges.reserve(lighting.lights.size());
    for (uint32_t lightIndex = 0u;
         lightIndex < static_cast<uint32_t>(lighting.lights.size());
         ++lightIndex)
    {
        const auto& light = lighting.lights[lightIndex];
        if (light.type == engine::addons::lighting::ExtractedLightType::Directional)
        {
            ranges.push_back({lightIndex, 0u, tileCountX - 1u, 0u, tileCountY - 1u});
            continue;
        }

        const math::Vec4 center = viewMatrix * math::Vec4(light.positionWorld, 1.0f);
        const float depth = -center.z;
        const float r = std::max(light.range, 0.001f);
        if (depth + r < frameConstants.nearPlane || depth - r > frameConstants.farPlane)
        {
            if (fullCoverageOnly) return false;
            continue;
        }

        const float dz = nearZ - depth;
        const float h = std::sqrt(std::max(r*r - dz*dz, 0.0f));
        const auto x = ProjectSphereAxis(center.x, depth, r, nearZ, h, projMatrix, 0, width);
        const auto y = ProjectSphereAxis(center.y, depth, r, nearZ, h, projMatrix, 1, height);
        if (x.hi < 0.0f || y.hi < 0.0f || x.lo > width || y.lo > height)
        {
            if (fullCoverageOnly) return false;
            continue;
        }

        const LightTileRange range{lightIndex, tile(x.lo, tileCountX), tile(std::min(x.hi, width), tileCountX),
                                   tile(y.lo, tileCountY), tile(std::min(y.hi, height), tileCountY)};
        allFull &= range.minX == 0u && range.maxX == tileCountX - 1u &&
                   range.minY == 0u && range.maxY == tileCountY - 1u;
        if (fullCoverageOnly && !allFull) return false;
        ranges.push_back(range);
    }

    // With identical lists the existing pixel shader can read offset zero
    // everywhere. Avoid the header reset, compute dispatch and per-tile atomics.
    if (allFull && ranges.size() == lighting.lights.size())
    {
        const auto count = static_cast<uint32_t>(ranges.size());
        outHeaders.assign(outMetrics.tileCount, ForwardPlusTileHeaderGpu{0u, count, count, 0u});
        outIndices.reserve(count);
        for (const auto& range : ranges)
            outIndices.push_back(range.lightIndex);
        outMetrics.minLightsPerTile = outMetrics.maxLightsPerTile = count;
        outMetrics.avgLightsPerTile = static_cast<float>(count);
        outMetrics.totalLightAssignments = static_cast<uint32_t>(
            std::min<uint64_t>(static_cast<uint64_t>(count) * outMetrics.tileCount, UINT32_MAX));
        return true;
    }

    outHeaders.assign(outMetrics.tileCount, {});
    for (const auto& range : ranges)
        for (uint32_t y = range.minY; y <= range.maxY; ++y)
            for (uint32_t x = range.minX; x <= range.maxX; ++x)
                ++outHeaders[y * tileCountX + x].count;

    uint32_t runningOffset = 0u;
    uint32_t minCount      = std::numeric_limits<uint32_t>::max();
    uint32_t maxCount      = 0u;
    uint64_t totalAssign   = 0u;

    for (size_t tileIdx = 0u; tileIdx < outHeaders.size(); ++tileIdx)
    {
        const uint32_t count       = outHeaders[tileIdx].count;
        outHeaders[tileIdx].offset = runningOffset;
        outHeaders[tileIdx].count  = count;
        // Der Pixel-Shader liest reserved0 als "tatsächlich gespeicherte Einträge".
        // Im CPU-Pfad ist das identisch zur exakten Tile-Länge.
        outHeaders[tileIdx].reserved0 = count;
        runningOffset += count;
        minCount       = std::min(minCount, count);
        maxCount       = std::max(maxCount, count);
        totalAssign   += count;
    }

    outIndices.resize(runningOffset);
    // reserved1 is a temporary write cursor; restore its GPU-visible value below.
    // Visiting ranges in light order preserves the old per-tile index ordering.
    for (const auto& range : ranges)
        for (uint32_t y = range.minY; y <= range.maxY; ++y)
            for (uint32_t x = range.minX; x <= range.maxX; ++x)
            {
                auto& header = outHeaders[y * tileCountX + x];
                outIndices[header.offset + header.reserved1++] = range.lightIndex;
            }
    for (auto& header : outHeaders)
        header.reserved1 = 0u;

    const uint32_t totalTiles          = tileCountX * tileCountY;
    outMetrics.minLightsPerTile        = outHeaders.empty() ? 0u : minCount;
    outMetrics.maxLightsPerTile        = maxCount;
    outMetrics.totalLightAssignments   = static_cast<uint32_t>(
        std::min<uint64_t>(totalAssign, UINT32_MAX));
    outMetrics.avgLightsPerTile        = totalTiles > 0u
        ? static_cast<float>(totalAssign) / static_cast<float>(totalTiles)
        : 0.0f;

    return true;
}

} // namespace

// -----------------------------------------------------------------------------

void DestroyForwardPlusGpuResources(IDevice& device, ForwardPlusGpuResources& resources)
{
    resources.cpuTileHeaders.Release(&device);
    resources.cpuTileIndices.Release(&device);
    resources.computeParams.Release(&device);
    resources.resetStaging.Release(&device);
    if (resources.computeTileHeaderBuffer.IsValid())
        device.DestroyBuffer(resources.computeTileHeaderBuffer);
    if (resources.computeTileIndexBuffer.IsValid())
        device.DestroyBuffer(resources.computeTileIndexBuffer);
    if (resources.computePipeline.IsValid())
        device.DestroyPipeline(resources.computePipeline);
    if (resources.computeShader.IsValid())
        device.DestroyShader(resources.computeShader);
    resources = {};
}

bool UpdateForwardPlusResources(IDevice& device,
                                RenderFrameDataView frameData,
                                const FrameConstants& frameConstants,
                                uint32_t viewportWidth,
                                uint32_t viewportHeight,
                                ForwardPlusGpuResources& resources,
                                bool fullCoverageOnly)
{
    const auto* lighting =
        frameData.GetFrameData<engine::addons::lighting::LightingFrameData>();
    if (!lighting || (fullCoverageOnly && lighting->gpu.lightCount != lighting->lights.size()))
        return false;

    resources.tileCountX = std::max(1u,
        (viewportWidth  + kForwardPlusTileSize - 1u) / kForwardPlusTileSize);
    resources.tileCountY = std::max(1u,
        (viewportHeight + kForwardPlusTileSize - 1u) / kForwardPlusTileSize);

    std::vector<ForwardPlusTileHeaderGpu> tileHeaders;
    std::vector<uint32_t>                 tileIndices;
    if (!BuildForwardPlusTileList(*lighting,
                                  frameConstants,
                                  viewportWidth, viewportHeight,
                                  resources.tileCountX, resources.tileCountY,
                                  tileHeaders, tileIndices,
                                  resources.metrics, fullCoverageOnly))
        return false;

    resources.tileHeaderBuffer = resources.cpuTileHeaders.Next(
        device,
        MakeForwardPlusCpuBufferDesc(static_cast<uint32_t>(tileHeaders.size()),
                                     sizeof(ForwardPlusTileHeaderGpu),
                                     "ForwardPlus_TileHeaders"));
    resources.tileIndexBuffer = resources.cpuTileIndices.Next(
        device,
        MakeForwardPlusCpuBufferDesc(static_cast<uint32_t>(tileIndices.size()),
                                     sizeof(uint32_t),
                                     "ForwardPlus_TileIndices"));

    if (!resources.tileHeaderBuffer.IsValid() || !resources.tileIndexBuffer.IsValid())
        return false;

    device.UploadBufferData(resources.tileHeaderBuffer,
                            tileHeaders.data(),
                            tileHeaders.size() * sizeof(ForwardPlusTileHeaderGpu));
    if (!tileIndices.empty())
    {
        device.UploadBufferData(resources.tileIndexBuffer,
                                tileIndices.data(),
                                tileIndices.size() * sizeof(uint32_t));
    }

    resources.initialized = true;
    return true;
}

bool EnsureForwardPlusComputePipeline(IDevice& device,
                                      ForwardPlusGpuResources& resources)
{
    if (resources.computePipeline.IsValid() && resources.computeShader.IsValid())
        return true;

    if (!resources.computeShader.IsValid())
    {
        assets::ShaderAsset shader{};
        shader.debugName = "ForwardPlus_CullCS";
        shader.stage = assets::ShaderStage::Compute;
        shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        shader.sourceCode = kForwardPlusCullCsHlsl;
        assets::CompiledShaderArtifact compiled{};
        std::string error;
        if (!ShaderCompiler::CompileForTarget(shader, ShaderCompiler::ResolveTargetProfile(device), compiled, &error))
        {
            Debug::LogError("ForwardPlus: failed to compile tile culling shader: %s", error.c_str());
            return false;
        }
        resources.computeShader = compiled.bytecode.empty()
            ? device.CreateShaderFromSource(compiled.sourceText, ShaderStageMask::Compute,
                                            compiled.entryPoint, shader.debugName)
            : device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(),
                                              ShaderStageMask::Compute, shader.debugName);
        if (!resources.computeShader.IsValid())
            return false;
    }

    PipelineDesc pipelineDesc{};
    pipelineDesc.pipelineClass = PipelineClass::Compute;
    pipelineDesc.debugName = "ForwardPlus_CullPipeline";
    pipelineDesc.shaderStages.push_back(ShaderStageDesc{
        resources.computeShader,
        ShaderStageMask::Compute,
        "main"
    });
    resources.computePipeline = device.CreatePipeline(pipelineDesc);
    return resources.computePipeline.IsValid();
}

bool PrepareForwardPlusComputeResources(IDevice& device,
                                        RenderFrameDataView frameData,
                                        const FrameConstants& frameConstants,
                                        uint32_t viewportWidth,
                                        uint32_t viewportHeight,
                                        ForwardPlusGpuResources& resources)
{
    const auto* lighting =
        frameData.GetFrameData<engine::addons::lighting::LightingFrameData>();
    if (!lighting)
        return false;

    const uint32_t lightCount = lighting->gpu.lightCount;
    if (!EnsureForwardPlusComputePipeline(device, resources))
        return false;

    resources.tileCountX = std::max(1u,
        (viewportWidth + kForwardPlusTileSize - 1u) / kForwardPlusTileSize);
    resources.tileCountY = std::max(1u,
        (viewportHeight + kForwardPlusTileSize - 1u) / kForwardPlusTileSize);
    resources.maxLightsPerTile = std::max(1u, lightCount);

    const uint32_t tileCount = resources.tileCountX * resources.tileCountY;
    EnsureForwardPlusBuffer(device,
                            resources.computeTileHeaderBuffer,
                            resources.computeTileHeaderCapacity,
                            tileCount,
                            sizeof(ForwardPlusTileHeaderGpu),
                            "ForwardPlus_TileHeaders",
                            ResourceUsage::ShaderResource | ResourceUsage::UnorderedAccess | ResourceUsage::CopyDest,
                            MemoryAccess::GpuOnly,
                            ResourceState::ShaderRead);
    EnsureForwardPlusBuffer(device,
                            resources.computeTileIndexBuffer,
                            resources.computeTileIndexCapacity,
                            tileCount * resources.maxLightsPerTile,
                            sizeof(uint32_t),
                            "ForwardPlus_TileIndices",
                            ResourceUsage::ShaderResource | ResourceUsage::UnorderedAccess,
                            MemoryAccess::GpuOnly,
                            ResourceState::ShaderRead);
    resources.tileHeaderBuffer = resources.computeTileHeaderBuffer;
    resources.tileIndexBuffer = resources.computeTileIndexBuffer;
    resources.computeParamsBuffer = resources.computeParams.Next(
        device, MakeForwardPlusConstantBufferDesc("ForwardPlus_ComputeParams"));
    resources.resetStagingBuffer = resources.resetStaging.Next(
        device,
        MakeForwardPlusCpuBufferDesc(tileCount,
                                     sizeof(ForwardPlusTileHeaderGpu),
                                     "ForwardPlus_ResetStaging",
                                     ResourceUsage::CopySource,
                                     ResourceState::CopySource));

    if (!resources.tileHeaderBuffer.IsValid() ||
        !resources.tileIndexBuffer.IsValid() ||
        !resources.computeParamsBuffer.IsValid() ||
        !resources.resetStagingBuffer.IsValid())
    {
        return false;
    }

    // Reset-Staging-Buffer mit count=0, reserved0=0 und festen Offsets befüllen.
    // CpuWrite-Buffer: reines memcpy, kein ImmediateSubmit + vkQueueWaitIdle.
    // ForwardFeature führt CopyBuffer + Barrier im main Command Buffer aus.
    std::vector<ForwardPlusTileHeaderGpu> tileHeaders;
    BuildFixedOffsetTileHeaders(tileCount, resources.maxLightsPerTile, tileHeaders);
    device.UploadBufferData(resources.resetStagingBuffer,
                            tileHeaders.data(),
                            tileHeaders.size() * sizeof(ForwardPlusTileHeaderGpu));

    ForwardPlusComputeParamsGpu params{};
    params.lightCount = lightCount;
    params.tileCountX = resources.tileCountX;
    params.tileCountY = resources.tileCountY;
    params.maxLightsPerTile = resources.maxLightsPerTile;
    params.viewportWidth = viewportWidth;
    params.viewportHeight = viewportHeight;
    device.UploadBufferData(resources.computeParamsBuffer, &params, sizeof(params));

    resources.metrics = {};
    resources.metrics.tileCount = tileCount;
    resources.metrics.maxLightsPerTile = lightCount;
    resources.initialized = true;
    (void)frameConstants;
    (void)lighting;
    return true;
}

} // namespace engine::renderer::addons::forward
