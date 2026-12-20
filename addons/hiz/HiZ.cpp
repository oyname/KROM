#include "HiZ.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"
#include <algorithm>
#include <cstring>
#include <string>

namespace engine::renderer::addons::hiz {

// ─── Shaders ─────────────────────────────────────────────────────────────────

// Plain literals with line continuations: GCC does not accept a raw string
// that spans several lines inside a #define.
#define KROM_HIZ_BUILD_CB \
    "cbuffer HiZBuild : register(b3)\n" \
    "{\n" \
    "    uint4 gDims;    // x, y = source size, z, w = destination size\n" \
    "    uint4 gFirst;   // x = first source element, y = first destination element\n" \
    "};\n" \
    "\n"

// Mip 0 from the depth texture. Each texel takes the 2x2 depth pixels it covers;
// an odd last column or row takes the one pixel left (min clamps the second to it).
const char* const kHiZFromDepthCsHlsl = KROM_HIZ_BUILD_CB R"(
#ifdef KROM_HIZ_MSAA
Texture2DMS<float> uDepth : register(t8);
#else
Texture2D<float> uDepth : register(t8);
#endif
RWStructuredBuffer<float2> outPyramid : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gDims.z || id.y >= gDims.w)
        return;
    const uint2 p0 = id.xy * 2u;
    const uint2 p1 = min(p0 + 1u, gDims.xy - 1u);
#ifdef KROM_HIZ_MSAA
    uint width, height, samples;
    uDepth.GetDimensions(width, height, samples);
#endif
    // Reversed depth: nearest = MAX, farthest = MIN.
    float nearDepth = 0.0f;
    float farDepth = 1.0f;
    for (uint y = p0.y; y <= p1.y; ++y)
    {
        for (uint x = p0.x; x <= p1.x; ++x)
        {
#ifdef KROM_HIZ_MSAA
            for (uint s = 0u; s < samples; ++s)
            {
                const float d = uDepth.Load(int2(x, y), s);
                nearDepth = max(nearDepth, d);
                farDepth = min(farDepth, d);
            }
#else
            const float d = uDepth.Load(int3(x, y, 0));
            nearDepth = max(nearDepth, d);
            farDepth = min(farDepth, d);
#endif
        }
    }
    outPyramid[gFirst.y + id.y * gDims.z + id.x] = float2(nearDepth, farDepth);
}
)";

// Mip n from mip n - 1 of the same buffer (other elements than it writes).
const char* const kHiZDownsampleCsHlsl = KROM_HIZ_BUILD_CB R"(
RWStructuredBuffer<float2> ioPyramid : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gDims.z || id.y >= gDims.w)
        return;
    const uint2 p0 = id.xy * 2u;
    const uint2 p1 = min(p0 + 1u, gDims.xy - 1u);
    float nearDepth = 0.0f;
    float farDepth = 1.0f;
    for (uint y = p0.y; y <= p1.y; ++y)
    {
        for (uint x = p0.x; x <= p1.x; ++x)
        {
            const float2 v = ioPyramid[gFirst.x + y * gDims.x + x];
            nearDepth = max(nearDepth, v.x);
            farDepth = min(farDepth, v.y);
        }
    }
    ioPyramid[gFirst.y + id.y * gDims.z + id.x] = float2(nearDepth, farDepth);
}
)";

// Debug view: the chosen mip and channel as distance (grey, log of the distance
// over the far plane; nothing drawn = white).
const char* const kHiZDebugPsHlsl = R"(#include "krom_platform.hlsl"
#include "hiz_common.hlsl"

cbuffer PerFrame : register(b0)
{
    float4x4 viewMatrix;
    float4x4 projMatrix;
    float4x4 viewProjMatrix;
    float4x4 invViewProjMatrix;
    float4   cameraPositionWS;
    float4   cameraForwardWS;
    float4   screenSize;
    float4   timeData;
    float4   ambientColor;
    uint     lightCount;
    uint     shadowCascadeCount;
    float    nearPlane;
    float    farPlane;
};

cbuffer HiZDebug : register(b3)
{
    HiZLayout gLayout;
    uint4 gDebug;   // x = mip, y = channel (0 near, 1 far)
};

KROM_BUFFER_SRV(StructuredBuffer<float2>, gPyramid, 10);

struct PSInput { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };

float4 main(PSInput IN) : SV_TARGET
{
    const uint mip = min(gDebug.x, gLayout.size.z - 1u);
    const int2 texel = int2(HiZTexelOf(uint2(IN.pos.xy), mip));
    const float2 v = HiZLoad(gPyramid, gLayout, mip, texel);
    const float d = gDebug.y == 0u ? v.x : v.y;
    if (d <= 0.0f)
        return float4(1.0f, 1.0f, 1.0f, 1.0f);
    // Reversed depth of a finite projection: d = n (f - z) / (z (f - n)).
    const float n = max(nearPlane, 1e-4f);
    const float f = max(farPlane, n + 1e-3f);
    const float z = n * f / (n + d * (f - n));
    const float g = saturate(log2(1.0f + z) / log2(1.0f + f));
    return float4(g, g, g, 1.0f);
}
)";

static constexpr const char* kFullscreenVsHlsl = R"(
struct VSOutput { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
VSOutput main(uint id : SV_VertexID)
{
    VSOutput o;
    if      (id == 0u) { o.pos = float4(-1.0f,  1.0f, 0.0f, 1.0f); o.uv = float2(0.0f, 0.0f); }
    else if (id == 1u) { o.pos = float4(-1.0f, -3.0f, 0.0f, 1.0f); o.uv = float2(0.0f, 2.0f); }
    else               { o.pos = float4( 3.0f,  1.0f, 0.0f, 1.0f); o.uv = float2(2.0f, 0.0f); }
    return o;
}
)";

// ─── Layout and CPU reference ────────────────────────────────────────────────

HiZLayout ComputeHiZLayout(uint32_t depthWidth, uint32_t depthHeight) noexcept
{
    HiZLayout layout{};
    layout.depthWidth = depthWidth;
    layout.depthHeight = depthHeight;
    if (depthWidth == 0u || depthHeight == 0u)
        return layout;
    uint32_t w = depthWidth;
    uint32_t h = depthHeight;
    uint32_t first = 0u;
    while (layout.mipCount < kHiZMaxMips)
    {
        w = (w + 1u) / 2u;
        h = (h + 1u) / 2u;
        layout.mips[layout.mipCount] = HiZMip{ w, h, first };
        first += w * h;
        ++layout.mipCount;
        if (w == 1u && h == 1u)
            break;
    }
    layout.elementCount = first;
    return layout;
}

HiZLayoutConstants MakeHiZLayoutConstants(const HiZLayout& layout) noexcept
{
    HiZLayoutConstants c{};
    c.size[0] = layout.depthWidth;
    c.size[1] = layout.depthHeight;
    c.size[2] = layout.mipCount;
    for (uint32_t i = 0u; i < layout.mipCount; ++i)
    {
        c.mips[i][0] = layout.mips[i].width;
        c.mips[i][1] = layout.mips[i].height;
        c.mips[i][2] = layout.mips[i].firstElement;
    }
    return c;
}

std::vector<HiZTexel> BuildHiZCpu(const float* depth, uint32_t width, uint32_t height, uint32_t sampleCount)
{
    const HiZLayout layout = ComputeHiZLayout(width, height);
    std::vector<HiZTexel> out(layout.elementCount);
    if (!depth || layout.mipCount == 0u)
        return out;
    sampleCount = std::max(sampleCount, 1u);
    const size_t pixels = static_cast<size_t>(width) * height;
    for (uint32_t mip = 0u; mip < layout.mipCount; ++mip)
    {
        const HiZMip& dst = layout.mips[mip];
        const uint32_t srcW = mip == 0u ? width : layout.mips[mip - 1u].width;
        const uint32_t srcH = mip == 0u ? height : layout.mips[mip - 1u].height;
        for (uint32_t y = 0u; y < dst.height; ++y)
        {
            for (uint32_t x = 0u; x < dst.width; ++x)
            {
                HiZTexel t{ 0.0f, 1.0f };
                for (uint32_t sy = 2u * y; sy <= std::min(2u * y + 1u, srcH - 1u); ++sy)
                {
                    for (uint32_t sx = 2u * x; sx <= std::min(2u * x + 1u, srcW - 1u); ++sx)
                    {
                        if (mip == 0u)
                        {
                            for (uint32_t s = 0u; s < sampleCount; ++s)
                            {
                                const float d = depth[s * pixels + static_cast<size_t>(sy) * width + sx];
                                t.nearDepth = std::max(t.nearDepth, d);
                                t.farDepth = std::min(t.farDepth, d);
                            }
                        }
                        else
                        {
                            const HiZTexel& v = out[layout.mips[mip - 1u].firstElement + sy * srcW + sx];
                            t.nearDepth = std::max(t.nearDepth, v.nearDepth);
                            t.farDepth = std::min(t.farDepth, v.farDepth);
                        }
                    }
                }
                out[dst.firstElement + y * dst.width + x] = t;
            }
        }
    }
    return out;
}

// ─── GPU resources ───────────────────────────────────────────────────────────

namespace {

ShaderHandle CompileShader(IDevice& device, const std::string& source, assets::ShaderStage stage, ShaderStageMask mask,
                           const char* debugName)
{
    assets::ShaderAsset shader{};
    shader.debugName = debugName;
    shader.stage = stage;
    shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    shader.entryPoint = "main";
    shader.sourceCode = source;
    assets::CompiledShaderArtifact compiled{};
    std::string error;
    if (!ShaderCompiler::CompileForTarget(shader, ShaderCompiler::ResolveTargetProfile(device), compiled, &error))
    {
        Debug::LogError("HiZ.cpp: failed to compile '%s': %s", debugName, error.c_str());
        return ShaderHandle::Invalid();
    }
    return compiled.bytecode.empty()
        ? device.CreateShaderFromSource(compiled.sourceText, mask,
                                        compiled.entryPoint.empty() ? "main" : compiled.entryPoint, debugName)
        : device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(), mask, debugName);
}

PipelineHandle MakeComputePipeline(IDevice& device, ShaderHandle shader, const char* debugName)
{
    if (!shader.IsValid())
        return PipelineHandle::Invalid();
    PipelineDesc desc{};
    desc.pipelineClass = PipelineClass::Compute;
    desc.debugName = debugName;
    desc.shaderStages.push_back(ShaderStageDesc{ shader, ShaderStageMask::Compute, "main" });
    return device.CreatePipeline(desc);
}

BufferHandle MakeConstants(IDevice& device, const void* data, size_t size, const char* debugName)
{
    BufferDesc desc{};
    desc.byteSize = (size + kConstantBufferAlignment - 1u) / kConstantBufferAlignment * kConstantBufferAlignment;
    desc.type = BufferType::Constant;
    desc.usage = ResourceUsage::ConstantBuffer | ResourceUsage::CopyDest;
    desc.access = MemoryAccess::CpuWrite;
    desc.initialState = ResourceState::ConstantBuffer;
    desc.debugName = debugName;
    const BufferHandle buffer = device.CreateBuffer(desc);
    if (buffer.IsValid())
        device.UploadBufferData(buffer, data, size);
    return buffer;
}

} // namespace

bool EnsureHiZGpuResources(IDevice& device, HiZGpuResources& gpu)
{
    if (gpu.attempted)
        return gpu.ready;
    gpu.attempted = true;
    const ComputeRuntimeDesc compute = device.GetComputeRuntime();
    if (!compute.computePipelinesSupported || !compute.computeDispatchSupported)
        return false;
    gpu.csFromDepth = CompileShader(device, kHiZFromDepthCsHlsl, assets::ShaderStage::Compute,
                                    ShaderStageMask::Compute, "HiZFromDepthCS");
    gpu.csFromDepthMS = CompileShader(device, std::string("#define KROM_HIZ_MSAA 1\n") + kHiZFromDepthCsHlsl,
                                      assets::ShaderStage::Compute, ShaderStageMask::Compute, "HiZFromDepthMsCS");
    gpu.csDownsample = CompileShader(device, kHiZDownsampleCsHlsl, assets::ShaderStage::Compute,
                                     ShaderStageMask::Compute, "HiZDownsampleCS");
    gpu.pipeFromDepth = MakeComputePipeline(device, gpu.csFromDepth, "HiZFromDepth");
    gpu.pipeFromDepthMS = MakeComputePipeline(device, gpu.csFromDepthMS, "HiZFromDepthMS");
    gpu.pipeDownsample = MakeComputePipeline(device, gpu.csDownsample, "HiZDownsample");
    gpu.vsFullscreen = CompileShader(device, kFullscreenVsHlsl, assets::ShaderStage::Vertex,
                                     ShaderStageMask::Vertex, "HiZFullscreenVS");
    gpu.psDebug = CompileShader(device, kHiZDebugPsHlsl, assets::ShaderStage::Fragment,
                                ShaderStageMask::Fragment, "HiZDebugPS");
    gpu.ready = gpu.pipeFromDepth.IsValid() && gpu.pipeFromDepthMS.IsValid() && gpu.pipeDownsample.IsValid();
    if (!gpu.ready)
        Debug::LogError("HiZ.cpp: Hi-Z pipelines failed, no Hi-Z pyramid is built");
    return gpu.ready;
}

void DestroyHiZPyramid(IDevice& device, HiZPyramid& pyramid)
{
    if (pyramid.buffer.IsValid())
        device.DestroyBuffer(pyramid.buffer);
    for (BufferHandle& cb : pyramid.mipConstants)
        if (cb.IsValid())
            device.DestroyBuffer(cb);
    if (pyramid.layoutConstants.IsValid())
        device.DestroyBuffer(pyramid.layoutConstants);
    pyramid = HiZPyramid{};
}

void DestroyHiZGpuResources(IDevice& device, HiZResources& res)
{
    {
        std::lock_guard<std::mutex> lock(res.pyramidsMutex);
        for (auto& [key, pyramid] : res.pyramids)
            if (pyramid)
                DestroyHiZPyramid(device, *pyramid);
        res.pyramids.clear();
    }
    HiZGpuResources& gpu = res.gpu;
    for (auto& [format, pipeline] : gpu.debugPipelines)
        if (pipeline.IsValid())
            device.DestroyPipeline(pipeline);
    gpu.debugPipelines.clear();
    gpu.debugConstants.Release(&device);
    for (PipelineHandle* p : { &gpu.pipeFromDepth, &gpu.pipeFromDepthMS, &gpu.pipeDownsample })
        if (p->IsValid())
            device.DestroyPipeline(*p);
    for (ShaderHandle* s : { &gpu.csFromDepth, &gpu.csFromDepthMS, &gpu.csDownsample, &gpu.vsFullscreen, &gpu.psDebug })
        if (s->IsValid())
            device.DestroyShader(*s);
    gpu = HiZGpuResources{};
}

std::shared_ptr<HiZPyramid> HiZResources::FindPyramid(uint64_t viewKey)
{
    std::lock_guard<std::mutex> lock(pyramidsMutex);
    const auto it = pyramids.find(viewKey);
    if (it == pyramids.end() || !it->second || !it->second->valid)
        return nullptr;
    return it->second;
}

std::shared_ptr<HiZPyramid> HiZResources::PyramidFor(uint64_t viewKey)
{
    std::lock_guard<std::mutex> lock(pyramidsMutex);
    std::shared_ptr<HiZPyramid>& slot = pyramids[viewKey];
    if (!slot)
        slot = std::make_shared<HiZPyramid>();
    return slot;
}

void ReleaseUnusedPyramids(IDevice& device, HiZResources& res, uint64_t frames)
{
    const uint64_t now = res.frame.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(res.pyramidsMutex);
    for (auto it = res.pyramids.begin(); it != res.pyramids.end();)
    {
        // A pyramid still held elsewhere (a user in flight) stays.
        if (it->second && it->second.use_count() == 1 && now > it->second->lastBuildFrame + frames)
        {
            DestroyHiZPyramid(device, *it->second);
            it = res.pyramids.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

bool EnsureHiZPyramid(IDevice& device, HiZPyramid& pyramid, uint32_t depthWidth, uint32_t depthHeight)
{
    // Complete only with the buffer and every constant buffer; a failed attempt
    // clears the layout, so the next call tries again instead of passing here.
    if (pyramid.buffer.IsValid() && pyramid.layoutConstants.IsValid() && pyramid.layout.mipCount > 0u &&
        pyramid.layout.depthWidth == depthWidth && pyramid.layout.depthHeight == depthHeight)
        return true;
    const HiZLayout layout = ComputeHiZLayout(depthWidth, depthHeight);
    if (layout.mipCount == 0u)
        return false;
    // Per-mip constants depend on the size only: written once here.
    for (BufferHandle& cb : pyramid.mipConstants)
        if (cb.IsValid())
        {
            device.DestroyBuffer(cb);
            cb = BufferHandle::Invalid();
        }
    if (pyramid.layoutConstants.IsValid())
        device.DestroyBuffer(pyramid.layoutConstants);
    pyramid.layoutConstants = BufferHandle::Invalid();
    if (!pyramid.buffer.IsValid() || pyramid.capacityElements < layout.elementCount)
    {
        if (pyramid.buffer.IsValid())
            device.DestroyBuffer(pyramid.buffer);
        BufferDesc desc{};
        desc.byteSize = static_cast<uint64_t>(layout.elementCount) * 2u * sizeof(float);
        desc.stride = 2u * sizeof(float);
        desc.type = BufferType::Structured;
        desc.usage = ResourceUsage::ShaderResource | ResourceUsage::UnorderedAccess | ResourceUsage::CopySource;
        desc.access = MemoryAccess::GpuOnly;
        desc.initialState = ResourceState::ShaderRead;
        desc.debugName = "HiZ_Pyramid";
        pyramid.buffer = device.CreateBuffer(desc);
        pyramid.capacityElements = pyramid.buffer.IsValid() ? layout.elementCount : 0u;
    }
    pyramid.layout = HiZLayout{};
    pyramid.valid = false;
    if (!pyramid.buffer.IsValid())
        return false;
    for (uint32_t mip = 0u; mip < layout.mipCount; ++mip)
    {
        HiZBuildConstants c{};
        c.srcWidth = mip == 0u ? depthWidth : layout.mips[mip - 1u].width;
        c.srcHeight = mip == 0u ? depthHeight : layout.mips[mip - 1u].height;
        c.dstWidth = layout.mips[mip].width;
        c.dstHeight = layout.mips[mip].height;
        c.srcFirst = mip == 0u ? 0u : layout.mips[mip - 1u].firstElement;
        c.dstFirst = layout.mips[mip].firstElement;
        pyramid.mipConstants[mip] = MakeConstants(device, &c, sizeof(c), "HiZ_BuildCB");
        if (!pyramid.mipConstants[mip].IsValid())
            return false;
    }
    const HiZLayoutConstants lc = MakeHiZLayoutConstants(layout);
    pyramid.layoutConstants = MakeConstants(device, &lc, sizeof(lc), "HiZ_LayoutCB");
    if (!pyramid.layoutConstants.IsValid())
        return false;
    pyramid.layout = layout;
    return true;
}

bool RecordHiZBuild(IDevice& device, ICommandList& cmd, HiZGpuResources& gpu, HiZPyramid& pyramid,
                    TextureHandle depth, uint32_t width, uint32_t height, uint32_t sampleCount)
{
    if (!depth.IsValid() || !EnsureHiZGpuResources(device, gpu) ||
        !EnsureHiZPyramid(device, pyramid, width, height))
        return false;
    const HiZLayout& layout = pyramid.layout;
    cmd.TransitionResource(pyramid.buffer, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
    for (uint32_t mip = 0u; mip < layout.mipCount; ++mip)
    {
        const HiZMip& m = layout.mips[mip];
        if (mip == 0u)
        {
            cmd.SetPipeline(sampleCount > 1u ? gpu.pipeFromDepthMS : gpu.pipeFromDepth);
            cmd.SetShaderResource(TexSlots::PassSRV0, depth, ShaderStageMask::Compute);
        }
        else if (mip == 1u)
        {
            cmd.SetShaderResource(TexSlots::PassSRV0, TextureHandle::Invalid(), ShaderStageMask::Compute);
            cmd.SetPipeline(gpu.pipeDownsample);
        }
        cmd.SetConstantBuffer(CBSlots::PerPass, pyramid.mipConstants[mip], ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(UAVSlots::Output0, pyramid.buffer, ShaderStageMask::Compute);
        cmd.Dispatch((m.width + kHiZGroupSize - 1u) / kHiZGroupSize, (m.height + kHiZGroupSize - 1u) / kHiZGroupSize, 1u);
    }
    if (layout.mipCount == 1u)
        cmd.SetShaderResource(TexSlots::PassSRV0, TextureHandle::Invalid(), ShaderStageMask::Compute);
    cmd.SetUnorderedAccess(UAVSlots::Output0, BufferHandle::Invalid(), ShaderStageMask::Compute);
    cmd.TransitionResource(pyramid.buffer, ResourceState::UnorderedAccess, ResourceState::ShaderRead);
    pyramid.valid = true;
    ++pyramid.builds;
    return true;
}

} // namespace engine::renderer::addons::hiz
