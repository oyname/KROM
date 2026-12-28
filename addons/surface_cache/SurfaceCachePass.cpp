#include "addons/surface_cache/Bindings.hpp"
#include "SurfaceCachePass.hpp"
#include "SurfaceCacheGather.hpp"

#include "renderer/StandardFrameResources.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "addons/scene_bvh/MaterialParameters.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "renderer/SceneBindings.hpp"
#include "renderer/Environment.hpp"
#include "renderer/MaterialGraphOpacity.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "renderer/RenderRuntimeFrameBindings.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/ShaderRuntime.hpp"
#include "rendergraph/CompiledFrame.hpp"
#include "rendergraph/RenderGraph.hpp"
#include <algorithm>
#include <bit>
#include <array>
#include <cstring>
#include <cstdlib>
#include <string>

namespace engine::renderer::addons::surface_cache {

// ─── Shaders ─────────────────────────────────────────────────────────────────

const char* const kFullscreenVsHlsl = R"(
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

// Ray kinds (SurfaceCacheRayKind): 0 primary, 1 diffuse closest, 2 diffuse any,
// 3 a 16 x 16 grid of camera rays written out for the CPU check.
const char* const kTraceCsHlsl = R"(#include "scene_bvh_trace.hlsl"

// Prefix of the PerFrame block (FrameConstants, RenderFrameConstants.hpp).
cbuffer PerFrame : register(b0)
{
    float4x4 viewMatrix;
    float4x4 projMatrix;
    float4x4 viewProjMatrix;
    float4x4 invViewProjMatrix;
    float4   cameraPositionWS;
};

cbuffer SurfaceCacheDispatch : register(b3)
{
    uint  scWidth;
    uint  scHeight;
    uint  scTlasNodeCount;
    uint  scMode;
    float scTMax;
    uint  scFrame;
    uint  scPrimaryBase;
    uint  scStatsSlot;
};

RWStructuredBuffer<uint4> gPrimary  : register(u0);
RWStructuredBuffer<uint>  gBench    : register(u1);
RWStructuredBuffer<uint>  gStats    : register(u2);
RWStructuredBuffer<uint>  gValidate : register(u3);

groupshared uint gsMaxStack;
groupshared uint gsOverflows;
groupshared uint gsHits;

static const uint kMiss = 0xFFFFFFFFu;

// Same mapping as the screen-space passes: uv from the top left, NDC y up.
float3 CameraRayDirection(float2 uv)
{
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    const float4 h = mul(invViewProjMatrix, float4(ndc, 0.5f, 1.0f));
    return normalize(h.xyz / h.w - cameraPositionWS.xyz);
}

uint OctEncode(float3 n)
{
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6f);
    float2 e = n.z >= 0.0f ? n.xy : (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    const uint2 q = (uint2)round(saturate(e * 0.5f + 0.5f) * 65535.0f);
    return q.x | (q.y << 16u);
}

float3 OctDecode(uint packed)
{
    const float2 e = float2(packed & 0xFFFFu, packed >> 16u) / 65535.0f * 2.0f - 1.0f;
    float3 n = float3(e, 1.0f - abs(e.x) - abs(e.y));
    if (n.z < 0.0f)
        n.xy = (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    return normalize(n);
}

uint PcgHash(uint v)
{
    const uint state = v * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float3 CosineDirection(float3 n, uint seed)
{
    const uint a = PcgHash(seed);
    const uint b = PcgHash(a);
    const float u1 = (a & 0xFFFFFFu) / 16777216.0f;
    const float u2 = (b & 0xFFFFFFu) / 16777216.0f;
    const float r = sqrt(u1);
    const float phi = 6.28318530718f * u2;
    const float3 t = normalize(abs(n.x) > 0.5f ? cross(n, float3(0.0f, 1.0f, 0.0f)) : cross(n, float3(1.0f, 0.0f, 0.0f)));
    const float3 bt = cross(n, t);
    return normalize(t * (r * cos(phi)) + bt * (r * sin(phi)) + n * sqrt(max(0.0f, 1.0f - u1)));
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID, uint gi : SV_GroupIndex)
{
    if (gi == 0u)
    {
        gsMaxStack = 0u;
        gsOverflows = 0u;
        gsHits = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    TraceStats stats = TraceStatsZero();
    bool hitAny = false;
    const float tMax = scTMax > 0.0f ? scTMax : 1e30f;
    const float3 origin = cameraPositionWS.xyz;

    if (scMode == 3u)
    {
        if (dtid.x < 16u && dtid.y < 16u)
        {
            const float2 uv = (float2(dtid.xy) + 0.5f) / 16.0f;
            const float3 dir = CameraRayDirection(uv);
            TraceHit hit;
            const bool found = TraceClosest(origin, dir, 0.0f, tMax, scTlasNodeCount, hit, stats);
            const uint base = (dtid.y * 16u + dtid.x) * 12u;
            gValidate[base + 0u] = asuint(origin.x);
            gValidate[base + 1u] = asuint(origin.y);
            gValidate[base + 2u] = asuint(origin.z);
            gValidate[base + 3u] = asuint(dir.x);
            gValidate[base + 4u] = asuint(dir.y);
            gValidate[base + 5u] = asuint(dir.z);
            gValidate[base + 6u] = found ? asuint(hit.t) : kMiss;
            gValidate[base + 7u] = found ? hit.instance : kMiss;
            gValidate[base + 8u] = found ? gBlasTriangles[hit.triangleIndex].primitive : kMiss;
            gValidate[base + 9u] = found ? gInstances[hit.instance].entity : kMiss;
            gValidate[base + 10u] = stats.nodesVisited;
            gValidate[base + 11u] = stats.overflows;
            hitAny = found;
        }
    }
    else if (dtid.x < scWidth && dtid.y < scHeight)
    {
        const uint index = dtid.y * scWidth + dtid.x;
        const float2 uv = (float2(dtid.xy) + 0.5f) / float2(scWidth, scHeight);
        const float3 dir = CameraRayDirection(uv);
        if (scMode == 0u)
        {
            TraceHit hit;
            const bool found = TraceClosest(origin, dir, 0.0f, tMax, scTlasNodeCount, hit, stats);
            const uint heat = min(stats.nodesVisited, 65535u) | (min(stats.maxStack, 65535u) << 16u);
            gPrimary[scPrimaryBase + index] = found
                ? uint4(asuint(hit.t), OctEncode(hit.normalWS), hit.instance, heat)
                : uint4(kMiss, 0u, kMiss, heat);
            hitAny = found;
        }
        else
        {
            const uint4 primary = gPrimary[scPrimaryBase + index];
            uint result = kMiss - 1u;   // no primary hit: no secondary ray
            if (primary.x != kMiss)
            {
                const float t = asfloat(primary.x);
                float3 n = OctDecode(primary.y);
                if (dot(n, dir) > 0.0f)
                    n = -n;
                const float3 p = origin + dir * t + n * (1e-3f + 1e-4f * t);
                const float3 d = CosineDirection(n, index ^ PcgHash(scFrame + 0x9E3779B9u));
                if (scMode == 1u)
                {
                    TraceHit hit;
                    const bool found = TraceClosest(p, d, 0.0f, tMax, scTlasNodeCount, hit, stats);
                    result = found ? asuint(hit.t) : kMiss;
                    hitAny = found;
                }
                else
                {
                    const bool found = TraceAny(p, d, 0.0f, tMax, scTlasNodeCount, stats);
                    result = found ? 1u : 0u;
                    hitAny = found;
                }
            }
            gBench[index] = result;
        }
    }

    InterlockedMax(gsMaxStack, stats.maxStack);
    InterlockedAdd(gsOverflows, stats.overflows);
    if (hitAny)
        InterlockedAdd(gsHits, 1u);
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0u)
    {
        uint previous;
        InterlockedMax(gStats[0], gsMaxStack, previous);
        InterlockedAdd(gStats[1], gsOverflows, previous);
        InterlockedAdd(gStats[2u + 2u * scStatsSlot], gsHits, previous);
        if (all(dtid == uint3(0u, 0u, 0u)))
            InterlockedAdd(gStats[3u + 2u * scStatsSlot], 1u, previous);
    }
}
)";

// Debug view over the finished image. Results come from the primary trace of
// this view (one uint4 per pixel, see kTraceCsHlsl); the cache views look the
// primary hit up in the hash grid of the radiance cache.
const char* const kOverlayPsHlsl = R"(#include "surface_cache_common.hlsl"

KROM_BUFFER_SRV(StructuredBuffer<uint4>, gPrimaryResults, 4);
KROM_BUFFER_SRV(StructuredBuffer<uint>,  gOverlayKeys,    12);
KROM_BUFFER_SRV(StructuredBuffer<uint4>, gOverlayCellA,   13);

SC_DEFINE_FIND(ScFindOverlay, gOverlayKeys)

float3 HeatColor(float x)
{
    x = saturate(x);
    return saturate(float3(1.5f - abs(4.0f * x - 3.0f), 1.5f - abs(4.0f * x - 2.0f), 1.5f - abs(4.0f * x - 1.0f)));
}

float3 InstanceColor(uint id)
{
    uint h = id * 2654435761u;
    h ^= h >> 15u;
    h *= 2246822519u;
    h ^= h >> 13u;
    return float3((h & 0xFFu) / 255.0f, ((h >> 8u) & 0xFFu) / 255.0f, ((h >> 16u) & 0xFFu) / 255.0f) * 0.8f + 0.2f;
}

float4 main(float4 pos : SV_POSITION) : SV_Target
{
    const uint2 p = uint2(pos.xy);
    if (p.x >= scViewportWidth || p.y >= scViewportHeight)
        discard;
    const uint4 r = gPrimaryResults[p.y * scViewportWidth + p.x];
    const bool hit = r.x != 0xFFFFFFFFu;
    float3 color = float3(0.05f, 0.05f, 0.09f);
    if (scView == 4u)   // nodes visited
        color = HeatColor((r.w & 0xFFFFu) / 160.0f);
    else if (hit && scView == 1u)
        color = ScOctDecode(r.y) * 0.5f + 0.5f;
    else if (hit && scView == 2u)
        color = saturate(asfloat(r.x) / max(scViewScale, 1e-3f)).xxx;
    else if (hit && scView == 3u)
        color = InstanceColor(r.z);
    else if (hit && scView >= 5u)
    {
        // Same cell as the registration: primary hit, normal towards the camera.
        const float2 uv = (float2(p) + 0.5f) / float2(scViewportWidth, scViewportHeight);
        const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
        const float4 h = mul(invViewProjMatrix, float4(ndc, 0.5f, 1.0f));
        const float3 dir = normalize(h.xyz / h.w - cameraPositionWS.xyz);
        const float3 hitPos = cameraPositionWS.xyz + dir * asfloat(r.x);
        float3 n = ScOctDecode(r.y);
        if (dot(n, dir) > 0.0f)
            n = -n;
        const ScKey key = ScMakeKey(hitPos, n);
        const uint slot = ScFindOverlay(key);
        if (scView == 5u)
            color = InstanceColor(key.key) * (slot != SC_NONE ? 1.0f : 0.25f);
        else if (slot == SC_NONE)
            color = float3(0.35f, 0.0f, 0.35f);   // no cell (not registered yet or table full)
        else if (scView == 6u)
        {
            // Exposed so the mean of the visible cells shows as mid grey.
            const float3 radiance = asfloat(gOverlayCellA[slot].xyz) / SC_PI * scViewScale;
            color = radiance / (1.0f + radiance);
        }
        else
            color = HeatColor((float)gOverlayCellA[slot].w / (float)max(scMaxSamples, 1u));
    }
    return float4(color, scOverlayAlpha);
}
)";

// Radiance cache kernels: one source file, one kernel per define
// (SurfaceCacheGpuResources::CacheKernel order).
#if defined(KROM_EXPERIMENT_RAY_OFFSET)
#define KROM_SC_ORIGIN "#define KROM_EXPERIMENT_RAY_OFFSET 1\n"
#else
#define KROM_SC_ORIGIN ""
#endif
const char* const kCacheKernelHlsl[SurfaceCacheGpuResources::kCacheKernelCount] = {
    "#define SC_KERNEL_BEGIN 1\n#include \"surface_cache_update.hlsl\"\n",
    "#define SC_KERNEL_REGISTER 1\n#include \"surface_cache_update.hlsl\"\n",
    KROM_SC_ORIGIN "#define SC_KERNEL_TRACE 1\n#include \"surface_cache_update.hlsl\"\n",
    KROM_SC_ORIGIN "#define SC_KERNEL_RESOLVE 1\n#include \"surface_cache_update.hlsl\"\n",
    "#define SC_KERNEL_AGE 1\n#include \"surface_cache_update.hlsl\"\n",
    "#define SC_KERNEL_MATERIAL 1\n#include \"surface_cache_update.hlsl\"\n",
    "#define SC_KERNEL_PENDING 1\n#include \"surface_cache_update.hlsl\"\n",
    "#define KROM_SCENE_BVH_NO_ALPHA_TEST 1\n#define SC_KERNEL_REGISTER 1\n#include \"surface_cache_update.hlsl\"\n",
    KROM_SC_ORIGIN "#define KROM_SCENE_BVH_NO_ALPHA_TEST 1\n#define SC_KERNEL_TRACE 1\n#include \"surface_cache_update.hlsl\"\n",
    "#define SC_KERNEL_PENDING 1\n#define SC_RELIGHT 1\n#include \"surface_cache_update.hlsl\"\n",
    KROM_SC_ORIGIN "#define SC_KERNEL_RESOLVE 1\n#define SC_UNLIT 1\n#include \"surface_cache_update.hlsl\"\n",
};
#undef KROM_SC_ORIGIN
// Resolve for shading (package 4): [0] depth, [1] MSAA depth (sample 0).
const char* const kApplyPsHlsl[2] = {
    "#include \"surface_cache_apply.hlsl\"\n",
    "#define SC_APPLY_MSAA 1\n#include \"surface_cache_apply.hlsl\"\n",
};
// Far shadows of the sun beyond the cascades: [0] depth, [1] MSAA depth.
const char* const kFarShadowPsHlsl[2] = {
    "#include \"surface_cache_far_shadow.hlsl\"\n",
    "#define SC_APPLY_MSAA 1\n#include \"surface_cache_far_shadow.hlsl\"\n",
};
// Final gather (package 5, screen probes): rays, composite, ray filter, probe
// integrate, temporal, filter, output; each for plain and MSAA depth.
#define KROM_SC_GATHER(pass) \
    "#define " pass " 1\n#include \"surface_cache_gather.hlsl\"\n", \
    "#define " pass " 1\n#define SC_APPLY_MSAA 1\n#include \"surface_cache_gather.hlsl\"\n"
const char* const kGatherPsHlsl[SurfaceCacheGpuResources::kGatherPassCount * 2u] = {
    KROM_SC_GATHER("SC_GATHER_RAYS"),
    KROM_SC_GATHER("SC_GATHER_COMPOSITE"),
    KROM_SC_GATHER("SC_GATHER_RAY_FILTER"),
    KROM_SC_GATHER("SC_GATHER_PROBE_INTEGRATE"),
    KROM_SC_GATHER("SC_GATHER_TEMPORAL"),
    KROM_SC_GATHER("SC_GATHER_FILTER"),
    KROM_SC_GATHER("SC_GATHER_OUTPUT"),
};
const char* const kGatherGenerateHlsl[2] = { KROM_SC_GATHER("SC_GATHER_GENERATE") };
const char* const kGatherGenerateNames[2] = { "surface_cache_gather_generate.cs", "surface_cache_gather_generate_ms.cs" };
const char* const kGatherPlaceHlsl[2] = { KROM_SC_GATHER("SC_GATHER_PLACE") };
const char* const kGatherPlaceNames[2] = { "surface_cache_gather_place.cs", "surface_cache_gather_place_ms.cs" };
#undef KROM_SC_GATHER
const char* const kGatherNames[SurfaceCacheGpuResources::kGatherPassCount * 2u] = {
    "surface_cache_gather_rays.ps", "surface_cache_gather_rays_ms.ps",
    "surface_cache_gather_composite.ps", "surface_cache_gather_composite_ms.ps",
    "surface_cache_gather_ray_filter.ps", "surface_cache_gather_ray_filter_ms.ps",
    "surface_cache_gather_probe_integrate.ps", "surface_cache_gather_probe_integrate_ms.ps",
    "surface_cache_gather_temporal.ps", "surface_cache_gather_temporal_ms.ps",
    "surface_cache_gather_filter.ps", "surface_cache_gather_filter_ms.ps",
    "surface_cache_gather_output.ps", "surface_cache_gather_output_ms.ps" };
const char* const kCacheKernelNames[SurfaceCacheGpuResources::kCacheKernelCount] = {
    "surface_cache_begin.cs", "surface_cache_register.cs", "surface_cache_raytrace.cs",
    "surface_cache_resolve.cs", "surface_cache_age.cs", "surface_cache_material.cs", "surface_cache_pending.cs",
    "surface_cache_register_opaque.cs", "surface_cache_raytrace_opaque.cs",
    "surface_cache_pending_relight.cs", "surface_cache_resolve_unlit.cs",
};

// ─── Helpers ─────────────────────────────────────────────────────────────────

namespace {

constexpr std::string_view kDoneResource   = "SurfaceCacheDone";
constexpr const char*      kTokenPrefix    = "SurfaceCacheToken";
constexpr const char*      kExecPrefix     = "frame.surface_cache.";
constexpr uint32_t         kGroupSize      = 8u;
constexpr uint32_t         kLinearGroup    = 64u;
constexpr uint32_t         kConstantCopies = 128u;  // round-robin per dispatch
constexpr uint32_t         kPrimaryBufferSlot = 4u; // BufSRV slots of the overlay
constexpr uint32_t         kOverlayKeysSlot   = 12u;
constexpr uint32_t         kOverlayCellASlot  = 13u;
constexpr uint32_t         kMaterialsSlot     = 10u; // BufSRV slots of the cache kernels
constexpr uint32_t         kDirtyBoxesSlot    = 11u;
constexpr uint32_t         kGridUavCount      = 8u;
constexpr std::string_view kShadowMapResource = "ShadowMap";
constexpr uint32_t         kApplyKeysSlot     = 12u; // BufSRV slots of the resolve for shading
constexpr uint32_t         kApplyCellASlot    = 13u;
constexpr uint32_t         kApplyCellBSlot    = 14u;
constexpr uint32_t         kApplyAccumSlot    = 15u; // the cells' display values (SC_ACCUM_WORDS)

struct float4Value { float v[4]; };

ShaderHandle CompileShader(IDevice& device, assets::ShaderTargetProfile target, assets::ShaderStage stage,
                           const char* source, const char* debugName)
{
    assets::ShaderAsset asset{};
    asset.debugName      = debugName;
    asset.stage          = stage;
    asset.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    asset.entryPoint     = "main";
    asset.sourceCode     = source;
    const auto option = [](const char* key) {
        const char* v = std::getenv(key);
        return v && std::strcmp(v, "1") == 0;
    };
    // An explicit environment value overrides the local build preference.
    bool groupRays = option("KROM_SC_GROUP_RAYS");
#ifdef KROM_VULKAN_GROUP_CELL_RAYS
    if (!std::getenv("KROM_SC_GROUP_RAYS"))
        groupRays = target == assets::ShaderTargetProfile::Vulkan_SPIRV;
#endif
    if (groupRays && std::strstr(source, "SC_KERNEL_TRACE"))
        asset.sourceCode.insert(0, "#define SC_GROUP_CELL_RAYS 1\n");
    if (option("KROM_PROBE_SOBOL") && (std::strstr(source, "SC_GATHER_RAYS") || std::strstr(source, "ddgi_screen.hlsl")))
        asset.sourceCode.insert(0, "#define SC_PROBE_SOBOL 1\n");
    if (option("KROM_MOVING_SHADOWS") && std::strstr(source, "SC_KERNEL_RESOLVE"))
        asset.sourceCode.insert(0, "#define SC_MOVING_SHADOWS 1\n");
    if (option("KROM_SEPARATE_FILTERS") && std::strstr(source, "SC_GATHER_FILTER"))
        asset.sourceCode.insert(0, "#define SC_DIFFUSE_FILTER 1\n");
    const ShaderStageMask mask = stage == assets::ShaderStage::Vertex ? ShaderStageMask::Vertex
                               : stage == assets::ShaderStage::Compute ? ShaderStageMask::Compute
                               : ShaderStageMask::Fragment;
    assets::CompiledShaderArtifact compiled{};
    std::string error;
    if (!ShaderCompiler::CompileForTarget(asset, target, compiled, &error))
    {
        Debug::LogError("SurfaceCachePass.cpp: shader '%s' failed to compile: %s", debugName, error.c_str());
        return ShaderHandle::Invalid();
    }
    if (!compiled.bytecode.empty())
        return device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(), mask, debugName);
    return device.CreateShaderFromSource(compiled.sourceText.empty() ? asset.sourceCode : compiled.sourceText, mask,
                                         compiled.entryPoint.empty() ? "main" : compiled.entryPoint.c_str(), debugName);
}

PipelineHandle CreateComputePipeline(IDevice& device, ShaderHandle shader, const char* debugName)
{
    if (!shader.IsValid())
        return PipelineHandle::Invalid();
    PipelineDesc desc{};
    desc.pipelineClass = PipelineClass::Compute;
    desc.debugName = debugName;
    desc.shaderStages.push_back(ShaderStageDesc{ shader, ShaderStageMask::Compute, "main" });
    return device.CreatePipeline(desc);
}

PipelineHandle OverlayPipeline(IDevice& device, SurfaceCacheGpuResources& res, Format format)
{
    const uint32_t key = static_cast<uint32_t>(format);
    if (const auto it = res.overlayPipelines.find(key); it != res.overlayPipelines.end())
        return it->second;
    PipelineDesc desc{};
    desc.shaderStages.push_back({ res.vsFullscreen, ShaderStageMask::Vertex });
    desc.shaderStages.push_back({ res.psOverlay, ShaderStageMask::Fragment });
    desc.topology                     = PrimitiveTopology::TriangleList;
    desc.colorFormat                  = format;
    desc.depthFormat                  = Format::Unknown;
    desc.sampleCount                  = 1u;
    desc.rasterizer.cullMode          = CullMode::None;
    desc.depthStencil.depthEnable     = false;
    desc.depthStencil.depthWrite      = false;
    desc.blendStates[0].blendEnable   = true;
    desc.blendStates[0].srcBlend      = BlendFactor::SrcAlpha;
    desc.blendStates[0].dstBlend      = BlendFactor::InvSrcAlpha;
    desc.blendStates[0].blendOp       = BlendOp::Add;
    desc.blendStates[0].srcBlendAlpha = BlendFactor::Zero;
    desc.blendStates[0].dstBlendAlpha = BlendFactor::One;
    desc.blendStates[0].blendOpAlpha  = BlendOp::Add;
    desc.debugName                    = "SurfaceCacheOverlay";
    const PipelineHandle pipeline = device.CreatePipeline(desc);
    res.overlayPipelines.emplace(key, pipeline);
    return pipeline;
}

// Fullscreen pass into a colour target without depth (resolve for shading, final gather).
PipelineHandle ApplyPipeline(IDevice& device, ShaderHandle vs, ShaderHandle ps, const char* debugName,
                             Format format = Format::RGBA16_FLOAT, Format secondFormat = Format::Unknown)
{
    if (!vs.IsValid() || !ps.IsValid())
        return PipelineHandle::Invalid();
    PipelineDesc desc{};
    desc.shaderStages.push_back({ vs, ShaderStageMask::Vertex });
    desc.shaderStages.push_back({ ps, ShaderStageMask::Fragment });
    desc.topology                 = PrimitiveTopology::TriangleList;
    desc.colorFormat              = format;
    if (secondFormat != Format::Unknown)
    {
        desc.extraColorFormats[0] = secondFormat;
        desc.extraColorCount      = 1u;
    }
    desc.depthFormat              = Format::Unknown;
    desc.sampleCount              = 1u;
    desc.rasterizer.cullMode      = CullMode::None;
    desc.depthStencil.depthEnable = false;
    desc.depthStencil.depthWrite  = false;
    desc.debugName                = debugName;
    return device.CreatePipeline(desc);
}

BufferHandle NextConstants(IDevice& device, SurfaceCacheGpuResources& res, const void* data, size_t size)
{
    if (res.constants.empty())
    {
        res.constants.resize(kConstantCopies);
        for (BufferHandle& cb : res.constants)
        {
            BufferDesc desc{};
            desc.byteSize     = 3u * kConstantBufferAlignment;   // SurfaceCacheMaterialConstants is 720 bytes
            desc.type         = BufferType::Constant;
            desc.usage        = ResourceUsage::ConstantBuffer | ResourceUsage::CopyDest;
            desc.access       = MemoryAccess::CpuWrite;
            desc.initialState = ResourceState::ConstantBuffer;
            desc.debugName    = "SurfaceCache_DispatchCB";
            cb = device.CreateBuffer(desc);
        }
    }
    res.constantIndex = (res.constantIndex + 1u) % kConstantCopies;
    const BufferHandle cb = res.constants[res.constantIndex];
    if (cb.IsValid() && !device.UploadBufferData(cb, data, size))
        return {};
    return cb;
}

uint32_t Groups(uint32_t n) { return (std::max(n, 1u) + kGroupSize - 1u) / kGroupSize; }
uint32_t LinearGroups(uint32_t n) { return (std::max(n, 1u) + kLinearGroup - 1u) / kLinearGroup; }

rendergraph::RGResourceID FindResourceId(const rendergraph::RGExecContext& ec, std::string_view name)
{
    if (!ec.resources)
        return rendergraph::RG_INVALID_RESOURCE;
    for (const auto& snapshot : *ec.resources)
        if (snapshot.debugName == name)
            return snapshot.id;
    return rendergraph::RG_INVALID_RESOURCE;
}

// One compute dispatch of the trace kernel with every buffer bound.
bool DispatchTrace(const rendergraph::RGExecContext& ec, SurfaceCacheGpuResources& res,
                   const FrameGraphRuntimeBindings& bindings, const scene_bvh::SceneBvhGpu& scene,
                   SurfaceCacheRayKind kind, uint32_t width, uint32_t height, float tMax, uint32_t primaryBase,
                   uint32_t statsSlot)
{
    IDevice& device = *ec.device;
    ICommandList& cmd = *ec.cmd;
    TraceDispatchConstants constants{};
    constants.width = width;
    constants.height = height;
    constants.tlasNodeCount = scene.tlasNodeCount;
    constants.mode = static_cast<uint32_t>(kind);
    constants.tMax = tMax;
    constants.frame = res.frameCounter;
    constants.primaryBase = primaryBase;
    constants.statsSlot = statsSlot;
    const BufferHandle cb = NextConstants(device, res, &constants, sizeof(constants));
    if (!cb.IsValid())
        return false;

    const BufferHandle uavs[4] = { res.primary, res.benchOut, res.stats, res.validate };
    for (const BufferHandle uav : uavs)
        cmd.TransitionResource(uav, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
    cmd.SetPipeline(res.traceCompute);
    cmd.SetConstantBuffer(CBSlots::PerFrame, bindings.resources.perFrameCB, ShaderStageMask::Compute);
    cmd.SetConstantBuffer(CBSlots::PerPass, cb, ShaderStageMask::Compute);
    scene_bvh::BindSceneBvh(cmd, scene, ShaderStageMask::Compute);
    for (uint32_t i = 0u; i < 4u; ++i)
        cmd.SetUnorderedAccess(i, uavs[i], ShaderStageMask::Compute);
    if (kind == SurfaceCacheRayKind::Validate)
        cmd.Dispatch(2u, 2u, 1u);
    else
        cmd.Dispatch(Groups(width), Groups(height), 1u);
    for (uint32_t i = 0u; i < 4u; ++i)
        cmd.SetUnorderedAccess(i, BufferHandle::Invalid(), ShaderStageMask::Compute);
    for (uint32_t i = 0u; i < 4u; ++i)
        cmd.SetShaderResource(i, BufferHandle::Invalid(), ShaderStageMask::Compute);
    for (const BufferHandle uav : uavs)
        cmd.TransitionResource(uav, ResourceState::UnorderedAccess, ResourceState::ShaderRead);
    return true;
}

bool BenchDispatching(const SurfaceCacheBench& bench) noexcept
{
    return bench.state == SurfaceCacheBench::State::Warmup || bench.state == SurfaceCacheBench::State::Measuring;
}

bool DebugTraceWanted(const SurfaceCacheGpuResources& res) noexcept
{
    return res.settings.debugView != SurfaceCacheDebugView::None && !IsShadedDebugView(res.settings.debugView) &&
           res.settings.overlay > 0.0f;
}

// ─── Radiance cache: grid buffers ───────────────────────────────────────────

bool CreateGridBuffer(IDevice& device, BufferHandle& buffer, uint64_t count, uint32_t stride, const char* debugName)
{
    BufferDesc desc{};
    desc.byteSize = count * stride;
    desc.stride = stride;
    desc.type = BufferType::Structured;
    desc.usage = ResourceUsage::ShaderResource | ResourceUsage::UnorderedAccess | ResourceUsage::CopyDest |
                 ResourceUsage::CopySource;
    desc.access = MemoryAccess::GpuOnly;
    desc.initialState = ResourceState::ShaderRead;
    desc.debugName = debugName;
    buffer = device.CreateBuffer(desc);
    if (!buffer.IsValid())
        Debug::LogError("SurfaceCachePass.cpp: buffer '%s' (%llu bytes) could not be created", debugName,
                        static_cast<unsigned long long>(desc.byteSize));
    return buffer.IsValid();
}

bool ClearGrid(IDevice& device, SurfaceCacheGrid& g)
{
    const uint64_t n = SurfaceCacheGrid::kCapacity;
    const uint64_t accumBytes = n * SurfaceCacheGrid::kAccumWords * 4u;
    const std::vector<uint8_t> zeros(accumBytes, 0u);
    if (!device.UploadBufferData(g.keys, zeros.data(), n * 4u) ||
        !device.UploadBufferData(g.cellA, zeros.data(), n * 16u) ||
        !device.UploadBufferData(g.cellB, zeros.data(), n * 16u) ||
        !device.UploadBufferData(g.cellFrame, zeros.data(), n * 4u) ||
        !device.UploadBufferData(g.accum, zeros.data(), accumBytes) ||
        !device.UploadBufferData(g.activeList, zeros.data(), n * 4u) ||
        !device.UploadBufferData(g.pending, zeros.data(), n * 4u) ||
        !device.UploadBufferData(g.counters, zeros.data(), SurfaceCacheGrid::kCounterWords * 4u))
        return false;
    g.frame = 0u;
    g.previousLights = {};
    g.frameDirtyBoxes = {};
    g.frameDirtyBoxCount = 0u;
    g.pendingBoxes.clear();
    g.readbackPending = false;
    g.readbackWait = 0u;
    g.readbackFrameOfCopy = 0u;
    g.lastCounters = {};
    g.lastCountersFrame = 0u;
    return true;
}

bool EnsureGrid(IDevice& device, SurfaceCacheGrid& g)
{
    if (g.ready)
        return true;
    const uint64_t n = SurfaceCacheGrid::kCapacity;
    bool ok = CreateGridBuffer(device, g.keys, n, 4u, "SurfaceCache_CellKeys") &&
              CreateGridBuffer(device, g.cellA, n, 16u, "SurfaceCache_CellA") &&
              CreateGridBuffer(device, g.cellB, n, 16u, "SurfaceCache_CellB") &&
              CreateGridBuffer(device, g.cellFrame, n, 4u, "SurfaceCache_CellFrame") &&
              CreateGridBuffer(device, g.accum, n * SurfaceCacheGrid::kAccumWords, 4u, "SurfaceCache_Accum") &&
              CreateGridBuffer(device, g.activeList, n, 4u, "SurfaceCache_ActiveList") &&
              CreateGridBuffer(device, g.pending, n, 4u, "SurfaceCache_Pending") &&
              CreateGridBuffer(device, g.counters, SurfaceCacheGrid::kCounterWords, 4u, "SurfaceCache_Counters");
    if (ok)
    {
        BufferDesc desc{};
        desc.byteSize = SurfaceCacheGrid::kCounterWords * sizeof(uint32_t);
        desc.stride = sizeof(uint32_t);
        desc.type = BufferType::Structured;
        desc.usage = ResourceUsage::CopyDest;
        desc.access = MemoryAccess::CpuRead;
        desc.initialState = ResourceState::CopyDest;
        desc.debugName = "SurfaceCache_CountersReadback";
        g.readback = device.CreateBuffer(desc);
        ok = g.readback.IsValid();
    }
    if (!ok || !ClearGrid(device, g))
    {
        ReleaseSurfaceCacheGrid(device, g);
        return false;
    }
    g.ready = true;
    Debug::Log("SurfaceCachePass.cpp: radiance cache created (%u cells, %.1f MB)", SurfaceCacheGrid::kCapacity,
               static_cast<double>(n * (4u + 16u + 16u + 4u + 16u + 4u + 4u)) / (1024.0 * 1024.0));
    return true;
}

// Far field of ScFarFieldIrradiance (surface_cache_common.hlsl): IBL irradiance
// (needs the sampler) and the local probes. Returns kSurfaceCacheFlag* bits.
// transition false: inside a render pass, after a first call has made the transition.
uint32_t BindFarField(ICommandList& cmd, const FrameGraphRuntimeBindings& bindings, ShaderStageMask stage,
                      bool transition = true)
{
    uint32_t flags = 0u;
    if (bindings.material.shaderRuntime)
    {
        const EnvironmentRuntimeState& env = bindings.material.shaderRuntime->GetEnvironmentState();
        if (env.active && env.irradiance.IsValid())
        {
            cmd.SetShaderResource(TexSlots::IBLIrradiance, env.irradiance, stage);
            flags |= kSurfaceCacheFlagIbl;
        }
    }
    cmd.SetSampler(SamplerSlots::LinearClamp, SamplerSlots::LinearClamp, stage);
    if (const auto* scene = bindings.scene.frameData.GetFrameData<SceneBindings>())
        for (uint32_t i = 0u; i < scene->textureCount; ++i)
            if (scene->textures[i].slot == TexSlots::FeatureTexture && scene->textures[i].texture.IsValid())
            {
                if (transition)
                    cmd.TransitionResource(scene->textures[i].texture, ResourceState::Unknown, ResourceState::ShaderRead);
                cmd.SetShaderResource(TexSlots::FeatureTexture, scene->textures[i].texture, stage);
                flags |= kSurfaceCacheFlagProbes;
            }
    return flags;
}

// Everything the cache kernels read and write, bound for one executor.
struct CacheBinding
{
    uint32_t flags = 0u;
};

CacheBinding BindCache(const rendergraph::RGExecContext& ec, SurfaceCacheGpuResources& res,
                       const FrameGraphRuntimeBindings& bindings, SurfaceCacheWorldState& world, bool withShadowMap)
{
    ICommandList& cmd = *ec.cmd;
    SurfaceCacheGrid& g = world.grid;
    CacheBinding b{};
    const BufferHandle uavs[kGridUavCount] = { g.keys, g.cellA, g.cellB, g.cellFrame, g.accum, g.activeList, g.counters, g.pending };
    for (const BufferHandle uav : uavs)
        cmd.TransitionResource(uav, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
    for (uint32_t i = 0u; i < kGridUavCount; ++i)
        cmd.SetUnorderedAccess(i, uavs[i], ShaderStageMask::Compute);
    cmd.SetConstantBuffer(CBSlots::PerFrame, bindings.resources.perFrameCB, ShaderStageMask::Compute);
    scene_bvh::BindSceneBvh(cmd, world.scene->GiGpu(), ShaderStageMask::Compute);
    cmd.SetShaderResource(kMaterialsSlot, res.materials.buffer, ShaderStageMask::Compute);
    b.flags |= BindFarField(cmd, bindings, ShaderStageMask::Compute);
    if (withShadowMap && res.settings.useCascades)
    {
        const TextureHandle shadow = ec.GetTexture(FindResourceId(ec, kShadowMapResource));
        if (shadow.IsValid())
        {
            cmd.SetShaderResource(TexSlots::ShadowMap, shadow, ShaderStageMask::Compute);
            b.flags |= kSurfaceCacheFlagShadowMap;
        }
    }
    return b;
}

void UnbindCache(const rendergraph::RGExecContext& ec, SurfaceCacheWorldState& world)
{
    ICommandList& cmd = *ec.cmd;
    SurfaceCacheGrid& g = world.grid;
    for (uint32_t i = 0u; i < kGridUavCount; ++i)
        cmd.SetUnorderedAccess(i, BufferHandle::Invalid(), ShaderStageMask::Compute);
    for (uint32_t slot : { 0u, 1u, 2u, 3u, kMaterialsSlot, kDirtyBoxesSlot })
        cmd.SetShaderResource(slot, BufferHandle::Invalid(), ShaderStageMask::Compute);
    for (uint32_t slot : { TexSlots::ShadowMap, TexSlots::IBLIrradiance, TexSlots::FeatureTexture })
        cmd.SetShaderResource(slot, TextureHandle::Invalid(), ShaderStageMask::Compute);
    const BufferHandle uavs[kGridUavCount] = { g.keys, g.cellA, g.cellB, g.cellFrame, g.accum, g.activeList, g.counters, g.pending };
    for (const BufferHandle uav : uavs)
        cmd.TransitionResource(uav, ResourceState::UnorderedAccess, ResourceState::ShaderRead);
}

// Lumen bounds every screen probe ray (LumenScreenProbeFiltering.usf,
// r.Lumen.ScreenProbeGather.MaxRayIntensity = 40) in pre-exposed units:
// radiance * exposure <= 40.
float MaxRayRadiance(const SurfaceCacheSettings& settings)
{
    return 40.0f / std::exp2(std::clamp(settings.exposureEv, -20.0f, 20.0f));
}

SurfaceCacheConstants MakeCacheConstants(const SurfaceCacheGpuResources& res, const SurfaceCacheWorldState& world,
                                         uint32_t width, uint32_t height, uint32_t flags)
{
    const SurfaceCacheSettings& s = res.settings;
    SurfaceCacheConstants c{};
    c.capacityMask = SurfaceCacheGrid::kCapacity - 1u;
    c.frame = world.grid.frame;
    c.rayBudget = s.FrameRays();
    c.tlasNodeCount = world.scene->GiGpu().tlasNodeCount;
    c.cellSize = std::max(s.cellSize, 0.01f);
    c.levelDistance = std::max(s.levelDistance, 0.1f);
    c.rayLength = std::max(s.rayLength, 0.0f);
    if (s.apply && ExternalGatherActive(res))
    {
        const auto* gather = res.SelectedGather();
        c.probeReach = gather->ProbeReach();
        // Keep at least two thirds for the surface cache, including on low presets.
        c.rayBudget -= std::min(c.rayBudget / 3u, gather->AuxiliaryCacheRays());
    }
    c.maxRaysPerCell = std::max(s.maxRaysPerCell, 1u);
    c.viewportWidth = width;
    c.viewportHeight = height;
    c.registerStep = std::clamp(s.registerStep, 1u, 16u);
    c.maxAge = std::max(s.maxAge, 1u);
    c.flags = flags | (s.apply && (s.finalGather || ExternalGatherActive(res)) ? kSurfaceCacheFlagFinalGather : 0u);
    c.maxSamples = std::max(s.maxSamples, 1u);
    c.gatherProbeSpacing = s.probeSpacing <= 8u ? 8u : 16u;
    c.materialCount = static_cast<uint32_t>(std::min<uint64_t>(res.materials.entries.size(), res.materials.capacity / 2u));
    return c;
}

template<class Constants>
bool DispatchCache(const rendergraph::RGExecContext& ec, SurfaceCacheGpuResources& res, uint32_t kernel,
                   const Constants& constants, uint32_t groupsX, uint32_t groupsY = 1u)
{
    const BufferHandle cb = NextConstants(*ec.device, res, &constants, sizeof(constants));
    if (!cb.IsValid() || !res.cachePipelines[kernel].IsValid())
        return false;
    ec.cmd->SetPipeline(res.cachePipelines[kernel]);
    ec.cmd->SetConstantBuffer(CBSlots::PerPass, cb, ShaderStageMask::Compute);
    ec.cmd->Dispatch(groupsX, groupsY, 1u);
    return true;
}

// ─── Radiance cache: material table ─────────────────────────────────────────

using scene_bvh::FindParameter;
using scene_bvh::kGraphTextureSlots;
using scene_bvh::MaterialTexture;
using scene_bvh::ReadFloat;

float4Value ReadVec4(const MaterialInstance& inst, std::string_view name, float4Value fallback)
{
    const MaterialParam* param = FindParameter(inst, name);
    if (!param)
        return fallback;
    float4Value v = fallback;
    std::memcpy(v.v, param->value.f, sizeof(float) * 4u);
    return v;
}

// Mean albedo and emission of new or changed materials (at most
// SurfaceCacheMaterialTable::kUpdatesPerFrame per frame).
void UpdateMaterialTable(const rendergraph::RGExecContext& ec, SurfaceCacheGpuResources& res,
                         const FrameGraphRuntimeBindings& bindings)
{
    SurfaceCacheMaterialTable& table = res.materials;
    if (table.entries.empty())
        return;
    const uint64_t needed = table.entries.size() * 2u;
    if (!table.buffer.IsValid() || table.capacity < needed)
    {
        if (table.buffer.IsValid())
            ec.device->DestroyBuffer(table.buffer);
        table.buffer = {};
        const uint64_t grown = std::max<uint64_t>(needed * 2u, 128u);
        if (!CreateGridBuffer(*ec.device, table.buffer, grown, 16u, "SurfaceCache_Materials"))
        {
            table.capacity = 0u;
            return;
        }
        table.capacity = grown;
        for (SurfaceCacheMaterialTable::Entry& e : table.entries)
            e.dirty = true;
    }
    const MaterialSystem* materials = bindings.material.materials;
    ICommandList& cmd = *ec.cmd;
    uint32_t updates = 0u;
    bool bound = false;
    const auto update = [&](uint32_t i, bool animated) -> bool
    {
        SurfaceCacheMaterialTable::Entry& entry = table.entries[i];
        const MaterialHandle handle(entry.materialId);
        const uint64_t revision = materials && handle.IsValid() ? materials->GetRevision(handle) : 0u;
        if (animated ? !entry.animated : !entry.dirty && revision == entry.revision)
            return true;
        SurfaceCacheMaterialConstants c{};
        c.materialIndex = i;
        // Unknown material: mid grey, no emission.
        float4Value albedo{ { 0.5f, 0.5f, 0.5f, 0.0f } };
        float4Value emission{ { 0.0f, 0.0f, 0.0f, 0.0f } };
        TextureHandle albedoTex, emissionTex;
        std::array<TextureHandle, assets::kMaterialGraphMaxTextures> graphTex{};
        entry.animated = false;
        const MaterialInstance* inst = materials && handle.IsValid() ? materials->GetInstance(handle) : nullptr;
        const MaterialParameterLayout* layout = materials && handle.IsValid() ? materials->GetParameterLayout(handle) : nullptr;
        if (inst && layout)
        {
            albedo = ReadVec4(*inst, "baseColorFactor", float4Value{ { 1.0f, 1.0f, 1.0f, 1.0f } });
            c.materialMetallic = ReadFloat(*inst, "metallicFactor", 0.0f);
            c.materialSpecular = ReadFloat(*inst, "specularFactor", 0.5f);
            emission = ReadVec4(*inst, "emissiveFactor", float4Value{ { 0.0f, 0.0f, 0.0f, 0.0f } });
            albedoTex = MaterialTexture(*layout, *inst, TexSlots::Albedo);
            emissionTex = MaterialTexture(*layout, *inst, TexSlots::Emissive);
            const MaterialGraphValues graph = ReadMaterialGraphValues(*inst);
            if (graph.NodeCount() > 0)
            {
                static_assert(sizeof(graph.nodes) == sizeof(c.graphNodes) && sizeof(graph.uv) == sizeof(c.graphUV));
                std::memcpy(c.graphOutputs, &graph.outputs, sizeof(c.graphOutputs));
                std::memcpy(c.graphNodes, graph.nodes.data(), sizeof(c.graphNodes));
                std::memcpy(c.graphUV, graph.uv.data(), sizeof(c.graphUV));
                for (size_t k = 0u; k < graphTex.size(); ++k)
                    graphTex[k] = MaterialTexture(*layout, *inst, kGraphTextureSlots[k]);
                entry.animated = MaterialGraphLightAnimated(graph);
            }
        }
        for (int k = 0; k < 3; ++k)
        {
            c.albedoFactor[k] = albedo.v[k];
            c.emissionFactor[k] = emission.v[k];
        }
        c.albedoFactor[3] = albedoTex.IsValid() ? 1.0f : 0.0f;
        c.emissionFactor[3] = emissionTex.IsValid() ? 1.0f : 0.0f;
        if (!bound)
        {
            cmd.TransitionResource(table.buffer, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
            cmd.SetUnorderedAccess(0u, table.buffer, ShaderStageMask::Compute);
            cmd.SetConstantBuffer(CBSlots::PerFrame, bindings.resources.perFrameCB, ShaderStageMask::Compute);
            cmd.SetSampler(SamplerSlots::LinearWrap, SamplerSlots::LinearWrap, ShaderStageMask::Compute);
            bound = true;
        }
        cmd.SetShaderResource(TexSlots::PassSRV0, albedoTex, ShaderStageMask::Compute);
        cmd.SetShaderResource(TexSlots::PassSRV2, emissionTex, ShaderStageMask::Compute);
        for (size_t k = 0u; k < graphTex.size(); ++k)
            cmd.SetShaderResource(kGraphTextureSlots[k], graphTex[k], ShaderStageMask::Compute);
        ++table.revision;
        if (!DispatchCache(ec, res, SurfaceCacheGpuResources::kMaterial, c, 1u))
            return false;   // leave this entry dirty for the next update
        entry.revision = revision;
        entry.dirty = false;
        ++updates;
        return true;
    };
    const auto count = static_cast<uint32_t>(table.entries.size());
    bool ok = true;
    for (uint32_t i = 0u; i < count && ok && updates < SurfaceCacheMaterialTable::kUpdatesPerFrame; ++i)
        ok = update(i, false);
    const uint32_t end = std::min(updates + SurfaceCacheMaterialTable::kAnimatedUpdatesPerFrame,
                                  SurfaceCacheMaterialTable::kUpdatesPerFrame);
    const uint32_t first = table.nextAnimated;
    for (uint32_t n = 0u; n < count && ok && updates < end; ++n)
    {
        const uint32_t i = (first + n) % count;
        ok = update(i, true);
        table.nextAnimated = i + 1u;
    }
    if (bound)
    {
        cmd.SetShaderResource(TexSlots::PassSRV0, TextureHandle::Invalid(), ShaderStageMask::Compute);
        cmd.SetShaderResource(TexSlots::PassSRV2, TextureHandle::Invalid(), ShaderStageMask::Compute);
        for (const uint32_t slot : kGraphTextureSlots)
            cmd.SetShaderResource(slot, TextureHandle::Invalid(), ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(0u, BufferHandle::Invalid(), ShaderStageMask::Compute);
        cmd.TransitionResource(table.buffer, ResourceState::UnorderedAccess, ResourceState::ShaderRead);
    }
}

// ─── Radiance cache: the three steps of a frame ─────────────────────────────

enum class CacheStep : uint8_t { Register, Trace, Resolve };

void PlanCacheUpdate(const SurfaceCacheGpuResources& res, const FrameGraphRuntimeBindings& bindings,
                     SurfaceCacheWorldState& world, uint32_t width, uint32_t height, uint32_t samples, uint32_t shadowSize)
{
    const auto* frame = bindings.scene.frameData.GetFrameData<SurfaceCacheFrameData>();
    const auto& g = world.grid;
    const auto& scene = *world.scene;
    const auto* fc = bindings.scene.perFrameConstantsData;
    const float smoothing = ExternalGatherActive(res) ? res.SelectedGather()->ReuseSmoothing() : 0.f;
    // Wait for measured convergence. Local probes (scProbeCount in
    // surface_cache_common.hlsl) can be rebaked in place, without a new handle.
    if (!fc || !frame || !frame->view || !frame->view->currentKnown || !frame->view->historyValid ||
        g.lastCounters.resolved == 0u || g.lastCounters.change > SurfaceCacheReuse::kMaxRelativeChange ||
        fc->timeData[1] > smoothing ||
        std::bit_cast<uint32_t>(fc->featureParams[1][0]) != 0u ||
        !res.settings.apply || smoothing <= 0.f || res.settings.debugView != SurfaceCacheDebugView::None ||
        res.bench.state != SurfaceCacheBench::State::Idle || res.validation.state != SurfaceCacheValidation::State::Idle ||
        g.frame == 0u || !g.pendingBoxes.empty() || !scene.gpu.opaqueOnly || scene.bvh.PendingBlasBuilds() != 0u ||
        (scene.skinned && !scene.skinned->entries.empty()))
    {
        world.reuse = {};
        return;
    }
    SurfaceCacheReuse::Inputs inputs{};
    inputs.camera = frame->view->camera;
    inputs.settings = res.settings;
    inputs.width = width;
    inputs.height = height;
    inputs.samples = samples;
    inputs.shadowSize = shadowSize;
    inputs.geometry = scene.gpu.uploadedGeometryVersion;
    inputs.instances = scene.gpu.uploadedVersion;
    inputs.materials = res.materials.revision;
    inputs.reach = res.SelectedGather()->ProbeReach();
    inputs.smoothing = smoothing;
    if (bindings.material.shaderRuntime)
    {
        const auto& env = bindings.material.shaderRuntime->GetEnvironmentState();
        if (env.active)
        {
            inputs.irradiance = env.irradiance.value;
            inputs.intensity = env.intensity;
        }
    }
    if (const auto* resources = bindings.scene.frameData.GetFrameData<SceneBindings>())
        for (uint32_t i = 0u; i < resources->textureCount; ++i)
            if (resources->textures[i].slot == TexSlots::FeatureTexture)
                inputs.probes = resources->textures[i].texture.value;

    // Compare the actual packed lights, including order and shadow settings.
    std::copy_n(fc->featurePayload, inputs.lights.size(), inputs.lights.begin());
    inputs.lightCount = fc->featureCount0;
    inputs.shadowCount = fc->shadowViewCount;
    inputs.shadowStrength = fc->shadowStrength;
    inputs.shadowFilter = fc->shadowFilterMode;
    inputs.shadowBias = fc->shadowBias;
    inputs.shadowNormalBias = fc->shadowNormalBias;
    inputs.debug = fc->debugFlags;
    const float* eye = frame->view->current.camera;
    const float radius = std::min(res.settings.cellSize * 0.25f, res.SelectedGather()->ReuseRadius());
    world.reuse.Plan(inputs, res.frameCounter, radius > 0.f, { eye[0], eye[1], eye[2] }, radius);
}

void ExecuteCacheStep(const rendergraph::RGExecContext& ec, SurfaceCacheGpuResources& res,
                      const FrameGraphRuntimeBindings& bindings, SurfaceCacheWorldState& world, CacheStep step,
                      uint32_t width, uint32_t height, uint32_t samples, uint32_t shadowSize)
{
    IDevice& device = *ec.device;
    SurfaceCacheGrid& g = world.grid;
    if (step == CacheStep::Register)
    {
        if (!EnsureGrid(device, g))
            return;
        if (world.resetRequested)
        {
            if (g.frame != 0u && !ClearGrid(device, g))
            {
                ReleaseSurfaceCacheGrid(device, g);
                return;
            }
            world.resetRequested = false;
            Debug::Log("SurfaceCachePass.cpp: radiance cache cleared");
        }
        UpdateMaterialTable(ec, res, bindings);
        PlanCacheUpdate(res, bindings, world, width, height, samples, shadowSize);
        if (world.reuse.updateGrid)
            g.frame = g.frame + 1u == 0u ? 1u : g.frame + 1u;
    }
    if (!world.reuse.updateGrid || !g.ready || g.frame == 0u)
        return;

    const CacheBinding binding = BindCache(ec, res, bindings, world, step == CacheStep::Trace);
    SurfaceCacheConstants c = MakeCacheConstants(res, world, width, height, binding.flags);
    using Kernels = SurfaceCacheGpuResources;
    const auto selectKernel = [&](uint32_t general, uint32_t opaque) {
        return world.scene->gpu.opaqueOnly && res.cachePipelines[opaque].IsValid() ? opaque : general;
    };
    switch (step)
    {
    case CacheStep::Register:
    {
        DispatchCache(ec, res, SurfaceCacheGpuResources::kBegin, c, 1u);
        const uint32_t gridW = (width + c.registerStep - 1u) / c.registerStep;
        const uint32_t gridH = (height + c.registerStep - 1u) / c.registerStep;
        DispatchCache(ec, res, selectKernel(Kernels::kRegister, Kernels::kRegisterOpaque), c, Groups(gridW), Groups(gridH));
        // Cells last frame's cache rays hit outside the view.
        // The pending dispatch already covers the entire grid before tracing.
        // Leave the normal kernel untouched on frames with unchanged lighting.
        const auto* lights = bindings.scene.frameData.GetFrameData<engine::addons::lighting::LightingFrameData>();
        const CacheLights current = CacheLights::Capture(lights);
        const auto change = g.frame == 1u ? CacheLightChange{} : CacheLightChange::Compare(g.previousLights, current);
        const bool changed = change.mode != CacheLightChange::None;
        if (changed)
        {
            // The material fields are unused by Pending. Reuse the same 320-byte layout.
            c.materialIndex = change.mode;
            std::copy_n(change.oldArea.xyzr, 4, c.albedoFactor);
            std::copy_n(change.newArea.xyzr, 4, c.emissionFactor);
        }
        if (DispatchCache(ec, res, changed ? Kernels::kPendingRelight : Kernels::kPending,
                          c, LinearGroups(SurfaceCacheGrid::kCapacity)))
            g.previousLights = current;
        break;
    }
    case CacheStep::Trace:
        DispatchCache(ec, res, selectKernel(Kernels::kTrace, Kernels::kTraceOpaque), c, LinearGroups(c.rayBudget));
        break;
    case CacheStep::Resolve:
    {
        const auto resolve = g.previousLights.count ? Kernels::kResolve : Kernels::kResolveUnlit;
        DispatchCache(ec, res, resolve, c, LinearGroups(SurfaceCacheGrid::kCapacity));
        // Changed regions of the scene BVH since the last update.
        const uint32_t boxes = std::min<uint32_t>(static_cast<uint32_t>(g.pendingBoxes.size() / SurfaceCacheGrid::kDirtyBoxFloats),
                                                  SurfaceCacheGrid::kMaxDirtyBoxes);
        g.frameDirtyBoxes = {};
        g.frameDirtyBoxCount = 0u;
        if (boxes > 0u)
        {
            BufferDesc desc{};
            desc.byteSize = SurfaceCacheGrid::kMaxDirtyBoxes * SurfaceCacheGrid::kDirtyBoxFloats * 4u;
            desc.stride = 16u;
            desc.type = BufferType::Structured;
            desc.usage = ResourceUsage::ShaderResource;
            desc.access = MemoryAccess::CpuWrite;
            desc.initialState = ResourceState::ShaderRead;
            desc.debugName = "SurfaceCache_DirtyBoxes";
            const BufferHandle buffer = g.dirtyBoxes.Next(device, desc);
            if (buffer.IsValid() && device.UploadBufferData(buffer, g.pendingBoxes.data(),
                    boxes * SurfaceCacheGrid::kDirtyBoxFloats * sizeof(float)))
            {
                ec.cmd->SetShaderResource(kDirtyBoxesSlot, buffer, ShaderStageMask::Compute);
                c.dirtyBoxCount = boxes;
                g.frameDirtyBoxes = buffer;
                g.frameDirtyBoxCount = boxes;
            }
        }
        if (DispatchCache(ec, res, SurfaceCacheGpuResources::kAge, c, LinearGroups(SurfaceCacheGrid::kCapacity)) &&
            g.frameDirtyBoxCount == boxes)
            g.pendingBoxes.clear();
        break;
    }
    }
    UnbindCache(ec, world);

    // Counters for the editor and the measuring run, every few frames.
    if (step == CacheStep::Resolve && !g.readbackPending &&
        (g.frame % SurfaceCacheGrid::kReadbackInterval == 0u || BenchDispatching(res.bench)) &&
        (g.frame % 4u == 0u))
    {
        ec.cmd->TransitionResource(g.counters, ResourceState::ShaderRead, ResourceState::CopySource);
        ec.cmd->CopyBuffer(g.readback, 0u, g.counters, 0u, SurfaceCacheGrid::kCounterWords * sizeof(uint32_t));
        ec.cmd->TransitionResource(g.counters, ResourceState::CopySource, ResourceState::ShaderRead);
        g.readbackPending = true;
        g.readbackWait = SurfaceCacheGrid::kReadbackFrames;
        g.readbackFrameOfCopy = g.frame;
    }
}

} // namespace

// ─── For another add-on that gathers (SurfaceCacheGather.hpp) ───────────────

bool ExternalGatherActive(const SurfaceCacheGpuResources& res) noexcept
{
    const auto* gather = res.SelectedGather();
    return gather && gather->IsActive();
}

bool PrepareTraceMaterials(const rendergraph::RGExecContext& ec, SurfaceCacheGpuResources& res,
                           const FrameGraphRuntimeBindings& bindings, const std::vector<uint32_t>& ids)
{
    constexpr auto k = SurfaceCacheGpuResources::kMaterial;
    if (ids.empty() || res.programsFailed)
        return false;
    if (!res.cachePipelines[k].IsValid())
    {
        res.cacheShaders[k] = CompileSurfaceCacheShader(*ec.device, assets::ShaderStage::Compute,
                                                       kCacheKernelHlsl[k], kCacheKernelNames[k]);
        res.cachePipelines[k] = CreateSurfaceCacheCompute(*ec.device, res.cacheShaders[k], kCacheKernelNames[k]);
        if (!res.cachePipelines[k].IsValid())
        {
            res.programsFailed = true;
            return false;
        }
    }
    // A BVH released while reflections were off can reuse the same indices.
    auto& entries = res.materials.entries;
    entries.resize(ids.size());
    for (size_t i = 0; i < ids.size(); ++i)
        if (entries[i].materialId != ids[i])
            entries[i] = SurfaceCacheMaterialTable::Entry{ids[i]};
    UpdateMaterialTable(ec, res, bindings);
    return res.materials.buffer.IsValid();
}

static void BindTraceBuffers(ICommandList& cmd, const SurfaceCacheGpuResources& res, const SurfaceCacheWorldState& world,
                             ShaderStageMask stage, TracePurpose purpose)
{
    scene_bvh::BindSceneBvh(cmd, purpose == TracePurpose::Reflections ? world.scene->gpu : world.scene->GiGpu(), stage);
    cmd.SetShaderResource(kMaterialsSlot, res.materials.buffer, stage);
    cmd.SetShaderResource(kApplyKeysSlot, world.grid.keys, stage);
    cmd.SetShaderResource(kApplyCellASlot, world.grid.cellA, stage);
    cmd.SetShaderResource(kApplyCellBSlot, world.grid.cellB, stage);
    cmd.SetShaderResource(kApplyAccumSlot, world.grid.accum, stage);
}

void RebindSurfaceCacheForTracing(const rendergraph::RGExecContext& ec, const SurfaceCacheGpuResources& res,
                                  const FrameGraphRuntimeBindings& bindings, const SurfaceCacheWorldState& world,
                                  ShaderStageMask stage, bool withFarField, TracePurpose purpose)
{
    if (withFarField)
        BindFarField(*ec.cmd, bindings, stage, false);
    BindTraceBuffers(*ec.cmd, res, world, stage, purpose);
}

bool BindSurfaceCacheForTracing(const rendergraph::RGExecContext& ec, SurfaceCacheGpuResources& res,
                                const FrameGraphRuntimeBindings& bindings, const SurfaceCacheWorldState& world,
                                ShaderStageMask stage, uint32_t width, uint32_t height, bool withFarField,
                                TracePurpose purpose, const FrameConstants* previousMirror)
{
    ICommandList& cmd = *ec.cmd;
    const auto scene = purpose == TracePurpose::Reflections ? world.scene->gpu : world.scene->GiGpu();
    const uint32_t flags = withFarField ? BindFarField(cmd, bindings, stage) : 0u;
    SurfaceCacheConstants c = MakeCacheConstants(res, world, width, height, flags);
    if (purpose == TracePurpose::Reflections && stage == ShaderStageMask::Compute)
    {
        // Reflection rays do not use final gather. Reuse its view fields.
        c.gatherFrame = scene.instanceCount;
        c.prevCamera[3] = previousMirror ? 1.f : 0.f;
        if (previousMirror)
            std::copy_n(previousMirror->viewProjMatrix, 16u, c.prevViewProj);
    }
    c.tlasNodeCount = scene.tlasNodeCount;
    c.gatherMaxRayRadiance = MaxRayRadiance(res.settings);
    const BufferHandle cb = NextConstants(*ec.device, res, &c, sizeof(c));
    if (!cb.IsValid())
        return false;
    cmd.SetConstantBuffer(CBSlots::PerFrame, bindings.resources.perFrameCB, stage);
    cmd.SetConstantBuffer(CBSlots::PerPass, cb, stage);
    BindTraceBuffers(cmd, res, world, stage, purpose);
    return true;
}

void UnbindSurfaceCacheForTracing(const rendergraph::RGExecContext& ec, ShaderStageMask stage, bool withFarField)
{
    for (uint32_t slot : { 0u, 1u, 2u, 3u, kMaterialsSlot, kApplyKeysSlot, kApplyCellASlot, kApplyCellBSlot, kApplyAccumSlot })
        ec.cmd->SetShaderResource(slot, BufferHandle::Invalid(), stage);
    if (withFarField)
        for (uint32_t slot : { TexSlots::IBLIrradiance, TexSlots::FeatureTexture })
            ec.cmd->SetShaderResource(slot, TextureHandle::Invalid(), stage);
}

ShaderHandle CompileSurfaceCacheShader(IDevice& device, assets::ShaderStage stage, const char* source, const char* debugName)
{
    return CompileShader(device, ShaderCompiler::ResolveTargetProfile(device), stage, source, debugName);
}

PipelineHandle CreateSurfaceCacheCompute(IDevice& device, ShaderHandle shader, const char* debugName)
{
    return CreateComputePipeline(device, shader, debugName);
}

PipelineHandle CreateSurfaceCacheFullscreen(IDevice& device, ShaderHandle vs, ShaderHandle ps, const char* debugName, Format format)
{
    return ApplyPipeline(device, vs, ps, debugName, format);
}

TextureHandle SurfaceCacheFrameTexture(const rendergraph::RGExecContext& ec, std::string_view name)
{
    return ec.GetTexture(FindResourceId(ec, name));
}

std::vector<SurfaceCacheBenchPass> MakeBenchPasses()
{
    std::vector<SurfaceCacheBenchPass> passes;
    const struct { const char* name; uint32_t w, h; } resolutions[] = { { "1080p", 1920u, 1080u }, { "540p", 960u, 540u } };
    const struct { const char* name; float tMax; } lengths[] = { { "inf", 0.0f }, { "15m", 15.0f }, { "5m", 5.0f } };
    for (const auto& r : resolutions)
    {
        passes.push_back({ std::string("SurfaceCacheBench_") + r.name + "_primary", SurfaceCacheRayKind::Primary, r.w, r.h, 0.0f });
        for (const auto& l : lengths)
            passes.push_back({ std::string("SurfaceCacheBench_") + r.name + "_diffuse_" + l.name,
                               SurfaceCacheRayKind::Diffuse, r.w, r.h, l.tMax });
        for (const auto& l : lengths)
            passes.push_back({ std::string("SurfaceCacheBench_") + r.name + "_occlusion_" + l.name,
                               SurfaceCacheRayKind::Occlusion, r.w, r.h, l.tMax });
    }
    return passes;
}

bool EnsureSurfaceCachePrograms(IDevice& device, SurfaceCacheGpuResources& res)
{
    if (res.programsReady)
        return true;
    if (res.programsFailed)
        return false;
    const ComputeRuntimeDesc compute = device.GetComputeRuntime();
    if (!compute.computePipelinesSupported || !compute.computeDispatchSupported)
    {
        Debug::LogWarning("SurfaceCachePass.cpp: backend has no compute, surface cache not available");
        res.programsFailed = true;
        return false;
    }
    const assets::ShaderTargetProfile target = ShaderCompiler::ResolveTargetProfile(device);
    res.csTrace      = CompileShader(device, target, assets::ShaderStage::Compute,  kTraceCsHlsl,      "surface_cache_trace.cs");
    res.vsFullscreen = CompileShader(device, target, assets::ShaderStage::Vertex,   kFullscreenVsHlsl, "surface_cache_fullscreen.vs");
    res.psOverlay    = CompileShader(device, target, assets::ShaderStage::Fragment, kOverlayPsHlsl,    "surface_cache_overlay.ps");
    res.traceCompute = CreateComputePipeline(device, res.csTrace, "SurfaceCacheTrace_Pipeline");
    static const char* const kApplyNames[2] = { "surface_cache_apply.ps", "surface_cache_apply_ms.ps" };
    for (uint32_t i = 0u; i < 2u; ++i)
    {
        res.psApply[i] = CompileShader(device, target, assets::ShaderStage::Fragment, kApplyPsHlsl[i], kApplyNames[i]);
        res.applyPipelines[i] = ApplyPipeline(device, res.vsFullscreen, res.psApply[i], kApplyNames[i]);
    }
    bool cacheReady = res.applyPipelines[0].IsValid() && res.applyPipelines[1].IsValid();
    // Far shadows: without them the cascades just end, as before (no reason to
    // switch the GI off).
    static const char* const kFarShadowNames[2] = { "surface_cache_far_shadow.ps", "surface_cache_far_shadow_ms.ps" };
    for (uint32_t i = 0u; i < 2u; ++i)
    {
        res.psFarShadow[i] = CompileShader(device, target, assets::ShaderStage::Fragment, kFarShadowPsHlsl[i], kFarShadowNames[i]);
        res.farShadowPipelines[i] = ApplyPipeline(device, res.vsFullscreen, res.psFarShadow[i], kFarShadowNames[i], Format::RG16_FLOAT);
        if (!res.farShadowPipelines[i].IsValid())
            Debug::LogError("SurfaceCachePass.cpp: '%s' could not be created, no far shadows", kFarShadowNames[i]);
    }
    for (uint32_t i = 0u; i < SurfaceCacheGpuResources::kGatherPassCount * 2u; ++i)
    {
        res.psGather[i] = CompileShader(device, target, assets::ShaderStage::Fragment, kGatherPsHlsl[i], kGatherNames[i]);
        // The rays of the probes (traced and filtered) go to RGBA16F targets,
        // everything else to RGBA32F (the alpha holds whole numbers of up to 24 bits).
        const bool rays = i / 2u == SurfaceCacheGpuResources::kGatherRays || i / 2u == SurfaceCacheGpuResources::kGatherComposite ||
                          i / 2u == SurfaceCacheGpuResources::kGatherRayFilter;
        res.gatherPipelines[i] = ApplyPipeline(device, res.vsFullscreen, res.psGather[i], kGatherNames[i],
            rays ? Format::RGBA16_FLOAT : Format::RGBA32_FLOAT,
            // The temporal pass also writes the fast history.
            i / 2u == SurfaceCacheGpuResources::kGatherTemporal ? Format::RGBA16_FLOAT : Format::Unknown);
        cacheReady = cacheReady && res.gatherPipelines[i].IsValid();
    }
    for (uint32_t i = 0u; i < 2u; ++i)
    {
        res.csGatherGenerate[i] = CompileShader(device, target, assets::ShaderStage::Compute, kGatherGenerateHlsl[i], kGatherGenerateNames[i]);
        res.gatherGeneratePipelines[i] = CreateComputePipeline(device, res.csGatherGenerate[i], kGatherGenerateNames[i]);
        res.csGatherPlace[i] = CompileShader(device, target, assets::ShaderStage::Compute, kGatherPlaceHlsl[i], kGatherPlaceNames[i]);
        res.gatherPlacePipelines[i] = CreateComputePipeline(device, res.csGatherPlace[i], kGatherPlaceNames[i]);
        cacheReady = cacheReady && res.gatherGeneratePipelines[i].IsValid() && res.gatherPlacePipelines[i].IsValid();
    }
    for (uint32_t k = 0u; k < SurfaceCacheGpuResources::kCacheKernelCount; ++k)
    {
        res.cacheShaders[k] = CompileShader(device, target, assets::ShaderStage::Compute, kCacheKernelHlsl[k], kCacheKernelNames[k]);
        res.cachePipelines[k] = CreateComputePipeline(device, res.cacheShaders[k], kCacheKernelNames[k]);
        if (k != SurfaceCacheGpuResources::kRegisterOpaque && k != SurfaceCacheGpuResources::kTraceOpaque)
            cacheReady = cacheReady && res.cachePipelines[k].IsValid();
    }
    // Statistics, check results and their CPU copies.
    uint64_t statsCapacity = 0u, validateCapacity = 0u;
    scene_bvh::EnsureStructuredBuffer(device, res.stats, statsCapacity, SurfaceCacheGpuResources::kStatsWords, sizeof(uint32_t), true, "SurfaceCache_Stats");
    scene_bvh::EnsureStructuredBuffer(device, res.validate, validateCapacity,
                           SurfaceCacheValidation::kRays * SurfaceCacheValidation::kWordsPerRay,
                           sizeof(uint32_t), true, "SurfaceCache_Validate");
    for (uint32_t i = 0u; i < 2u; ++i)
    {
        BufferDesc desc{};
        desc.byteSize = i == 0u ? SurfaceCacheGpuResources::kStatsWords * sizeof(uint32_t)
                                : SurfaceCacheValidation::kRays * SurfaceCacheValidation::kWordsPerRay * sizeof(uint32_t);
        desc.stride = sizeof(uint32_t);
        desc.type = BufferType::Structured;
        desc.usage = ResourceUsage::CopyDest;
        desc.access = MemoryAccess::CpuRead;
        desc.initialState = ResourceState::CopyDest;
        desc.debugName = i == 0u ? "SurfaceCache_StatsReadback" : "SurfaceCache_ValidateReadback";
        res.readback[i] = device.CreateBuffer(desc);
    }

    res.programsReady = res.csTrace.IsValid() && res.vsFullscreen.IsValid() && res.psOverlay.IsValid() &&
                        res.traceCompute.IsValid() && cacheReady && res.stats.IsValid() && res.validate.IsValid() &&
                        res.readback[0].IsValid() && res.readback[1].IsValid();
    if (!res.programsReady)
    {
        Debug::LogError("SurfaceCachePass.cpp: programs could not be created, surface cache stays off");
        ReleaseSurfaceCacheGpu(device, res);
        res.programsFailed = true;
        return false;
    }
    const std::array<uint32_t, SurfaceCacheGpuResources::kStatsWords> zeros{};
    if (!device.UploadBufferData(res.stats, zeros.data(), sizeof(zeros)))
    {
        ReleaseSurfaceCacheGpu(device, res);
        return false;
    }
    return true;
}

void ReleaseSurfaceCacheGrid(IDevice& device, SurfaceCacheGrid& g)
{
    for (BufferHandle* b : { &g.keys, &g.cellA, &g.cellB, &g.cellFrame, &g.accum, &g.activeList, &g.pending, &g.counters, &g.readback })
        if (b->IsValid())
        {
            device.DestroyBuffer(*b);
            *b = {};
        }
    g.dirtyBoxes.Release(&device);
    g.ready = false;
    g.frame = 0u;
    g.pendingBoxes.clear();
    g.readbackPending = false;
    g.readbackWait = 0u;
    g.lastCounters = {};
    g.lastCountersFrame = 0u;
}

void ReleaseSurfaceCacheView(IDevice& device, SurfaceCacheViewState& view)
{
    for (BufferHandle* buffer : { &view.probeRayInfo, &view.probeAdaptive, &view.probeTileLists })
        if (buffer->IsValid())
        {
            device.DestroyBuffer(*buffer);
            *buffer = {};
        }
    for (RenderTargetHandle* rt : { &view.probeTraces, &view.probeRays, &view.probeRaysB, &view.probes,
                                    &view.temporal,
                                    &view.history[0], &view.history[1], &view.fastHistory[0], &view.fastHistory[1] })
        if (rt->IsValid())
        {
            device.DestroyRenderTarget(*rt);
            *rt = {};
        }
    view.width = view.height = 0u;
    view.historyValid = false;
}

void ReleaseSurfaceCacheGpu(IDevice& device, SurfaceCacheGpuResources& res)
{
    const auto destroyBuffer = [&](BufferHandle& b) { if (b.IsValid()) device.DestroyBuffer(b); b = {}; };
    for (auto& [key, view] : res.views)
        if (view)
            ReleaseSurfaceCacheView(device, *view);
    res.views.clear();
    for (uint32_t i = 0u; i < SurfaceCacheGpuResources::kGatherPassCount * 2u; ++i)
    {
        if (res.gatherPipelines[i].IsValid()) { device.DestroyPipeline(res.gatherPipelines[i]); res.gatherPipelines[i] = {}; }
        if (res.psGather[i].IsValid())        { device.DestroyShader(res.psGather[i]);          res.psGather[i] = {}; }
    }
    for (uint32_t i = 0u; i < 2u; ++i)
    {
        if (res.gatherGeneratePipelines[i].IsValid()) { device.DestroyPipeline(res.gatherGeneratePipelines[i]); res.gatherGeneratePipelines[i] = {}; }
        if (res.csGatherGenerate[i].IsValid())        { device.DestroyShader(res.csGatherGenerate[i]);          res.csGatherGenerate[i] = {}; }
        if (res.gatherPlacePipelines[i].IsValid())    { device.DestroyPipeline(res.gatherPlacePipelines[i]);    res.gatherPlacePipelines[i] = {}; }
        if (res.csGatherPlace[i].IsValid())           { device.DestroyShader(res.csGatherPlace[i]);             res.csGatherPlace[i] = {}; }
    }
    for (auto& [world, state] : res.worlds)
    {
        if (!state)
            continue;
        ReleaseSurfaceCacheGrid(device, state->grid);
    }
    res.worlds.clear();
    for (auto& [format, pipeline] : res.overlayPipelines)
        if (pipeline.IsValid())
            device.DestroyPipeline(pipeline);
    res.overlayPipelines.clear();
    for (uint32_t k = 0u; k < SurfaceCacheGpuResources::kCacheKernelCount; ++k)
    {
        if (res.cachePipelines[k].IsValid()) { device.DestroyPipeline(res.cachePipelines[k]); res.cachePipelines[k] = {}; }
        if (res.cacheShaders[k].IsValid())   { device.DestroyShader(res.cacheShaders[k]);     res.cacheShaders[k] = {}; }
    }
    destroyBuffer(res.materials.buffer);
    res.materials = SurfaceCacheMaterialTable{};
    for (uint32_t i = 0u; i < 2u; ++i)
    {
        if (res.applyPipelines[i].IsValid()) { device.DestroyPipeline(res.applyPipelines[i]); res.applyPipelines[i] = {}; }
        if (res.psApply[i].IsValid())        { device.DestroyShader(res.psApply[i]);          res.psApply[i] = {}; }
        if (res.farShadowPipelines[i].IsValid()) { device.DestroyPipeline(res.farShadowPipelines[i]); res.farShadowPipelines[i] = {}; }
        if (res.psFarShadow[i].IsValid())    { device.DestroyShader(res.psFarShadow[i]);      res.psFarShadow[i] = {}; }
    }
    if (res.traceCompute.IsValid()) { device.DestroyPipeline(res.traceCompute); res.traceCompute = {}; }
    if (res.csTrace.IsValid())      { device.DestroyShader(res.csTrace);        res.csTrace = {}; }
    if (res.vsFullscreen.IsValid()) { device.DestroyShader(res.vsFullscreen);   res.vsFullscreen = {}; }
    if (res.psOverlay.IsValid())    { device.DestroyShader(res.psOverlay);      res.psOverlay = {}; }
    destroyBuffer(res.primary);
    destroyBuffer(res.benchOut);
    destroyBuffer(res.stats);
    destroyBuffer(res.validate);
    for (BufferHandle& b : res.readback)
        destroyBuffer(b);
    for (BufferHandle& b : res.constants)
        destroyBuffer(b);
    res.constants.clear();
    res.primaryCapacity = 0u;
    res.benchCapacity = 0u;
    res.programsReady = false;
}

uint64_t SurfaceCacheStructureRevision(const SurfaceCacheGpuResources& res) noexcept
{
    if (!res.settings.enabled || !res.supported)
        return 0u;
    uint64_t revision = 1u;
    if (BenchDispatching(res.bench))
        revision |= 2u;
    if (res.validation.state == SurfaceCacheValidation::State::Requested)
        revision |= 4u;
    if (DebugTraceWanted(res))
        revision |= 8u;
    if (res.settings.apply)
        revision |= 16u;
    if (res.settings.finalGather)
        revision |= 32u;
    if (res.settings.farShadows)
        revision |= 64u;
    if (ExternalGatherActive(res))
        revision |= 128u | (res.GatherRevision() << 8u);
    return revision;
}

// ─── SurfaceCacheComputePass ─────────────────────────────────────────────────

bool SurfaceCacheComputePass::DeclaresResource(std::string_view name) const noexcept
{
    return m_resources && SurfaceCacheStructureRevision(*m_resources) != 0u &&
           (name == kDoneResource || name == kSurfaceCacheGiResource || name == kSurfaceCacheFarShadowResource ||
            name.substr(0, std::string_view(kTokenPrefix).size()) == kTokenPrefix);
}

uint64_t SurfaceCacheComputePass::GetStructureRevision() const noexcept
{
    return m_resources ? SurfaceCacheStructureRevision(*m_resources) : 0u;
}

void SurfaceCacheComputePass::BuildPass(const PassBuildContext& ctx) const
{
    if (!m_resources || SurfaceCacheStructureRevision(*m_resources) == 0u)
        return;

    enum class JobKind : uint8_t { Cache, Trace };
    struct Job
    {
        std::string         name;
        JobKind             jobKind;
        CacheStep           step;
        SurfaceCacheRayKind kind;
        uint32_t            width;
        uint32_t            height;
        float               tMax;
        uint32_t            primaryBase;
        uint32_t            statsSlot;
    };
    // The cache steps first, then the debug trace of this view (it owns
    // primary[0, w*h)); the measuring passes put their primary results behind it.
    const uint32_t w = std::max(ctx.frame.viewportWidth, 1u);
    const uint32_t h = std::max(ctx.frame.viewportHeight, 1u);
    const bool shadows = ctx.frame.ActiveShadowResolution() > 0u;
    std::vector<Job> jobs;
    jobs.push_back({ "SurfaceCacheRegister", JobKind::Cache, CacheStep::Register, SurfaceCacheRayKind::Primary, w, h, 0.0f, 0u, 0u });
    jobs.push_back({ "SurfaceCacheRayTrace", JobKind::Cache, CacheStep::Trace, SurfaceCacheRayKind::Primary, w, h, 0.0f, 0u, 0u });
    jobs.push_back({ "SurfaceCacheResolve", JobKind::Cache, CacheStep::Resolve, SurfaceCacheRayKind::Primary, w, h, 0.0f, 0u, 0u });
    if (DebugTraceWanted(*m_resources))
        jobs.push_back({ "SurfaceCacheDebugTrace", JobKind::Trace, CacheStep::Register, SurfaceCacheRayKind::Primary, w, h, 0.0f, 0u,
                         SurfaceCacheGpuResources::kDebugTraceSlot });
    if (BenchDispatching(m_resources->bench))
        for (size_t k = 0u; k < m_resources->bench.passes.size(); ++k)
        {
            const SurfaceCacheBenchPass& p = m_resources->bench.passes[k];
            jobs.push_back({ p.name, JobKind::Trace, CacheStep::Register, p.kind, p.width, p.height, p.tMax, w * h,
                             static_cast<uint32_t>(k) });
        }
    if (m_resources->validation.state == SurfaceCacheValidation::State::Requested)
        jobs.push_back({ "SurfaceCacheValidate", JobKind::Trace, CacheStep::Register, SurfaceCacheRayKind::Validate, 16u, 16u, 0.0f, 0u,
                         SurfaceCacheGpuResources::kValidateSlot });

    auto res = m_resources;
    auto bindings = ctx.frame.runtimeBindings;
    std::string previous;
    for (size_t i = 0u; i < jobs.size(); ++i)
    {
        const Job job = jobs[i];
        const std::string token = i + 1u == jobs.size() ? std::string(kDoneResource)
                                                        : std::string(kTokenPrefix) + std::to_string(i);
        ctx.recipe.resources.push_back(FrameRecipeResourceDesc{ token, false, 1u, 1u, Format::R8_UNORM,
                                                                RGResourceKind::ColorTexture });
        FrameRecipePassDesc pass{};
        pass.name = job.name;
        pass.executorName = std::string(kExecPrefix) + job.name;
        if (!previous.empty())
            pass.accesses.push_back({ previous, FrameRecipeAccessKind::ReadTexture });
        // The cache rays shade their hits with this frame's cascades.
        if (job.jobKind == JobKind::Cache && job.step == CacheStep::Trace && shadows)
            pass.accesses.push_back({ std::string(kShadowMapResource), FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ token, FrameRecipeAccessKind::WriteRenderTarget });
        pass.renderPass.enabled = false;   // compute only
        ctx.recipe.passes.push_back(std::move(pass));
        previous = token;

        ctx.callbacks.Register(std::string(kExecPrefix) + job.name,
            [res, bindings, job, samples = ctx.frame.msaaSamples,
             shadowSize = ctx.frame.ActiveShadowResolution()](const rendergraph::RGExecContext& ec)
            {
                if (!ec.cmd || !ec.device || !res || !res->programsReady || !bindings)
                    return;
                const auto* frame = bindings->scene.frameData.GetFrameData<SurfaceCacheFrameData>();
                if (!frame || !frame->world || !bindings->resources.perFrameCB.IsValid())
                    return;
                IDevice& device = *ec.device;
                // After a measuring run: copy the statistics once; the feature reads
                // them a few frames later (SurfaceCacheBench::kReadbackFrames). The
                // resolve step runs every frame, the trace passes only on demand.
                const auto copyStats = [&]
                {
                    if (!res->statsReadbackPending || res->statsCopied || !res->stats.IsValid())
                        return;
                    ec.cmd->TransitionResource(res->stats, ResourceState::ShaderRead, ResourceState::CopySource);
                    ec.cmd->CopyBuffer(res->readback[0], 0u, res->stats, 0u, SurfaceCacheGpuResources::kStatsWords * sizeof(uint32_t));
                    ec.cmd->TransitionResource(res->stats, ResourceState::CopySource, ResourceState::ShaderRead);
                    res->statsCopied = true;
                    res->statsReadbackWait = SurfaceCacheBench::kReadbackFrames;
                };
                if (job.jobKind == JobKind::Cache)
                {
                    ExecuteCacheStep(ec, *res, *bindings, *frame->world, job.step, job.width, job.height, samples, shadowSize);
                    if (job.step == CacheStep::Resolve)
                        copyStats();
                    return;
                }
                const uint64_t pixels = static_cast<uint64_t>(job.primaryBase == 0u ? job.width * job.height : job.primaryBase);
                uint64_t benchPixels = 0u;
                if (BenchDispatching(res->bench))
                    for (const SurfaceCacheBenchPass& p : res->bench.passes)
                        benchPixels = std::max<uint64_t>(benchPixels, static_cast<uint64_t>(p.width) * p.height);
                if (!scene_bvh::EnsureStructuredBuffer(device, res->primary, res->primaryCapacity, pixels + benchPixels,
                                            4u * sizeof(uint32_t), true, "SurfaceCache_Primary") ||
                    !scene_bvh::EnsureStructuredBuffer(device, res->benchOut, res->benchCapacity, std::max<uint64_t>(benchPixels, 1u),
                                            sizeof(uint32_t), true, "SurfaceCache_BenchOut"))
                    return;
                if (!DispatchTrace(ec, *res, *bindings, frame->world->scene->gpu, job.kind, job.width, job.height,
                                  job.tMax, job.primaryBase, job.statsSlot))
                    return;
                if (job.kind == SurfaceCacheRayKind::Validate)
                {
                    ec.cmd->TransitionResource(res->validate, ResourceState::ShaderRead, ResourceState::CopySource);
                    ec.cmd->CopyBuffer(res->readback[1], 0u, res->validate, 0u,
                        SurfaceCacheValidation::kRays * SurfaceCacheValidation::kWordsPerRay * sizeof(uint32_t));
                    ec.cmd->TransitionResource(res->validate, ResourceState::CopySource, ResourceState::ShaderRead);
                    res->validation.state = SurfaceCacheValidation::State::Dispatched;
                    res->validation.waitFrames = SurfaceCacheValidation::kReadbackFrames;
                    res->validation.world = frame->world;
                    res->validation.Capture(frame->world->scene->bvh.Scene());
                }
            });
    }

    if (m_resources->settings.apply && ctx.frame.enableDepthPrepass)
    {
        const std::string resolveToken = jobs.size() == 3u ? std::string(kDoneResource) : std::string(kTokenPrefix) + "2";
        if (ExternalGatherActive(*m_resources))
            m_resources->SelectedGather()->BuildGather(ctx, resolveToken);
        else if (m_resources->settings.finalGather)
            BuildScreenProbeGather(ctx, resolveToken, m_resources);
        else
            BuildApplyPass(ctx, resolveToken);
    }
    if (m_resources->settings.farShadows && ctx.frame.enableDepthPrepass)
        BuildFarShadowPass(ctx);
}

namespace {

// Pixels per screen probe tile (SC_PROBE_SPACING, surface_cache_gather.hlsl): 16 or 8.
uint32_t ProbeSpacingOf(const SurfaceCacheSettings& s)
{
    return s.probeSpacing <= 8u ? 8u : 16u;
}
constexpr uint32_t kProbeRaysSide = 8u;  // SC_PROBE_RAYS_SIDE
constexpr uint32_t kProbeShSide = 3u;    // SC_PROBE_SH_SIDE: SH3 of a probe in 3 x 3 texels
// Passes of the filter per direction (Lumen: r.Lumen.ScreenProbeGather.SpatialFilterNumPasses).
constexpr uint32_t kRayFilterPasses = 3u;
// Slots of the ray info buffer (surface_cache_gather.hlsl): t9 in the ray pass
// (free there; t10 holds the materials), t11 in the composite pass.
constexpr uint32_t kRayInfoRaysSlot = 9u;
constexpr uint32_t kRayInfoCompositeSlot = 11u;
// Adaptive probes (SC_GATHER_PLACE): buffer slots t6/t7 in the probe passes.
constexpr uint32_t kAdaptiveSlot = 6u;
constexpr uint32_t kTileListsSlot = 7u;
constexpr uint32_t kAdaptivePerTile = 16u;   // SC_PROBE_ADAPTIVE_PER_TILE

// The final gather targets of a view in the size of its image.
bool EnsureViewTargets(IDevice& device, SurfaceCacheViewState& view, uint32_t width, uint32_t height, uint32_t probeSpacing)
{
    if (view.width == width && view.height == height && view.probeSpacing == probeSpacing && view.probeTraces.IsValid() && view.probeRayInfo.IsValid() &&
        view.probeAdaptive.IsValid() && view.probeTileLists.IsValid() &&
        view.probeRays.IsValid() && view.probeRaysB.IsValid() &&
        view.probes.IsValid() && view.temporal.IsValid() && view.history[0].IsValid() && view.history[1].IsValid() &&
        view.fastHistory[0].IsValid() && view.fastHistory[1].IsValid())
        return true;
    ReleaseSurfaceCacheView(device, view);
    const auto create = [&](uint32_t w, uint32_t h, Format format, const char* name)
    {
        RenderTargetDesc desc{};
        desc.width = w;
        desc.height = h;
        desc.colorFormat = format;
        desc.hasDepth = false;
        desc.hasColor = true;
        desc.debugName = name;
        return device.CreateRenderTarget(desc);
    };
    const uint32_t probesX = (width + probeSpacing - 1u) / probeSpacing;
    const uint32_t uniformY = (height + probeSpacing - 1u) / probeSpacing;
    // Rows of adaptive probes below the uniform ones (ScAdaptiveCapacity).
    const uint32_t probesY = uniformY + (uniformY + 1u) / 2u;
    CreateGridBuffer(device, view.probeAdaptive, 1u + static_cast<uint64_t>(probesX) * ((uniformY + 1u) / 2u),
                     sizeof(uint32_t), "SurfaceCache_GatherAdaptiveProbes");
    CreateGridBuffer(device, view.probeTileLists, static_cast<uint64_t>(probesX) * uniformY * (1u + kAdaptivePerTile),
                     sizeof(uint32_t), "SurfaceCache_GatherAdaptiveTileLists");
    view.probeRays = create(probesX * kProbeRaysSide, probesY * kProbeRaysSide, Format::RGBA16_FLOAT,
                            "SurfaceCache_GatherProbeRays");
    view.probeRaysB = create(probesX * kProbeRaysSide, probesY * kProbeRaysSide, Format::RGBA16_FLOAT,
                             "SurfaceCache_GatherProbeRaysB");
    view.probeTraces = create(probesX * kProbeRaysSide, probesY * kProbeRaysSide, Format::RGBA16_FLOAT,
                              "SurfaceCache_GatherProbeTraces");
    CreateGridBuffer(device, view.probeRayInfo, static_cast<uint64_t>(probesX) * kProbeRaysSide * probesY * kProbeRaysSide,
                     sizeof(uint32_t), "SurfaceCache_GatherProbeRayInfo");
    view.probes = create(probesX * kProbeShSide, probesY * kProbeShSide, Format::RGBA32_FLOAT, "SurfaceCache_GatherProbes");
    view.temporal = create(width, height, Format::RGBA32_FLOAT, "SurfaceCache_GatherTemporal");
    view.history[0] = create(width, height, Format::RGBA32_FLOAT, "SurfaceCache_GatherHistory0");
    view.history[1] = create(width, height, Format::RGBA32_FLOAT, "SurfaceCache_GatherHistory1");
    view.fastHistory[0] = create(width, height, Format::RGBA16_FLOAT, "SurfaceCache_GatherFastHistory0");
    view.fastHistory[1] = create(width, height, Format::RGBA16_FLOAT, "SurfaceCache_GatherFastHistory1");
    if (!view.probeTraces.IsValid() || !view.probeRayInfo.IsValid() || !view.probeAdaptive.IsValid() || !view.probeTileLists.IsValid() ||
        !view.probeRays.IsValid() || !view.probeRaysB.IsValid() || !view.probes.IsValid() || !view.temporal.IsValid() ||
        !view.history[0].IsValid() || !view.history[1].IsValid() ||
        !view.fastHistory[0].IsValid() || !view.fastHistory[1].IsValid())
    {
        Debug::LogError("SurfaceCachePass.cpp: final gather targets (%u x %u) could not be created", width, height);
        ReleaseSurfaceCacheView(device, view);
        return false;
    }
    view.width = width;
    view.height = height;
    view.probeSpacing = probeSpacing;
    view.parity = 0u;
    view.historyValid = false;
    return true;
}

} // namespace

// Final gather (package 5): the image's indirect light from screen probes.
// The three passes that need textures of the last frame run before the render
// pass of the graph opens, into targets of the add-on; the graph pass itself
// writes the GI texture of the opaque pass from the result.
void BuildScreenProbeGather(const PassBuildContext& ctx, const std::string& resolveToken,
                            std::shared_ptr<SurfaceCacheGpuResources> res, PrepareRayCache prepare)
{
    const uint32_t w = std::max(ctx.frame.viewportWidth, 1u);
    const uint32_t h = std::max(ctx.frame.viewportHeight, 1u);
    const bool msaa = ctx.frame.msaaSamples > 1u;
    ctx.recipe.resources.push_back(FrameRecipeResourceDesc{ std::string(kSurfaceCacheGiResource), false, w, h,
                                                            Format::RGBA32_FLOAT, RGResourceKind::ColorTexture });
    FrameRecipePassDesc pass{};
    pass.name = "SurfaceCacheApply";
    pass.executorName = std::string(kExecPrefix) + "gather_output";
    pass.preRenderPassExecutorName = std::string(kExecPrefix) + "gather";
    pass.accesses.push_back({ resolveToken, FrameRecipeAccessKind::ReadTexture });
    pass.accesses.push_back({ StandardFrameResources::OpaqueDepth, FrameRecipeAccessKind::ReadDepthStencil });
    pass.accesses.push_back({ std::string(kSurfaceCacheGiResource), FrameRecipeAccessKind::WriteRenderTarget });
    pass.renderPass.enabled = true;
    pass.renderPass.targetResourceName = std::string(kSurfaceCacheGiResource);
    pass.renderPass.viewportWidth = w;
    pass.renderPass.viewportHeight = h;
    // Cleared to 0 (= sky, not applied) in case the executor has nothing to draw.
    pass.renderPass.clearColor = true;
    ctx.recipe.passes.push_back(std::move(pass));
    ctx.recipe.opaqueInputs.push_back({ std::string(kSurfaceCacheGiResource), engine::renderer::bindings::surface_cache::kIrradianceTexture });

    auto bindings = ctx.frame.runtimeBindings;
    ctx.callbacks.Register(std::string(kExecPrefix) + "gather",
        [res, bindings, w, h, msaa, prepare](const rendergraph::RGExecContext& ec)
        {
            if (!ec.cmd || !ec.device || !res || !res->programsReady || !bindings ||
                !bindings->resources.perFrameCB.IsValid())
                return;
            const auto* frame = bindings->scene.frameData.GetFrameData<SurfaceCacheFrameData>();
            if (!frame || !frame->world || !frame->world->grid.ready || !frame->view || !frame->view->currentKnown)
                return;
            SurfaceCacheViewState& view = *frame->view;
            SurfaceCacheWorldState& world = *frame->world;
            IDevice& device = *ec.device;
            ICommandList& cmd = *ec.cmd;
            const TextureHandle depth = ec.GetTexture(FindResourceId(ec, StandardFrameResources::OpaqueDepth));
            if (!depth.IsValid() || !EnsureViewTargets(device, view, w, h, ProbeSpacingOf(res->settings)))
                return;
            const uint32_t variant = msaa ? 1u : 0u;
            const auto rayCache = prepare ? prepare(ec) : ScreenProbeRayCache{};
            const PipelineHandle raysPipeline = rayCache.Valid() ? rayCache.pipeline :
                res->gatherPipelines[SurfaceCacheGpuResources::kGatherRays * 2u + variant];
            const PipelineHandle compositePipeline = res->gatherPipelines[SurfaceCacheGpuResources::kGatherComposite * 2u + variant];
            const PipelineHandle generatePipeline = res->gatherGeneratePipelines[variant];
            const PipelineHandle placePipeline = res->gatherPlacePipelines[variant];
            const PipelineHandle rayFilterPipeline = res->gatherPipelines[SurfaceCacheGpuResources::kGatherRayFilter * 2u + variant];
            const PipelineHandle integratePipeline =
                res->gatherPipelines[SurfaceCacheGpuResources::kGatherProbeIntegrate * 2u + variant];
            const PipelineHandle temporalPipeline = res->gatherPipelines[SurfaceCacheGpuResources::kGatherTemporal * 2u + variant];
            const PipelineHandle filterPipeline = res->gatherPipelines[SurfaceCacheGpuResources::kGatherFilter * 2u + variant];

            const uint32_t last = view.parity;
            const uint32_t next = view.parity ^ 1u;
            const uint32_t flags = BindFarField(cmd, *bindings, ShaderStageMask::Fragment);
            SurfaceCacheConstants c = MakeCacheConstants(*res, world, w, h, flags);
            std::memcpy(c.prevViewProj, view.previous.viewProj, sizeof(c.prevViewProj));
            std::memcpy(c.prevInvViewProj, view.previous.invViewProj, sizeof(c.prevInvViewProj));
            std::memcpy(c.prevCamera, view.previous.camera, sizeof(float) * 3u);
            std::memcpy(c.prevForward, view.previous.forward, sizeof(float) * 3u);
            c.prevCamera[3] = view.historyValid ? 1.0f : 0.0f;
            c.gatherFrame = ++view.frame;
            // What moved this frame (the temporal pass keeps less history around it).
            c.dirtyBoxCount = world.grid.frameDirtyBoxes.IsValid() ? world.grid.frameDirtyBoxCount : 0u;
            c.gatherMaxHistory = std::clamp(res->settings.gatherMaxHistory, 1u, 63u);
            c.gatherMaxRayRadiance = MaxRayRadiance(res->settings);
            const BufferHandle cb = NextConstants(device, *res, &c, sizeof(c));
            if (!cb.IsValid())
                return;

            const TextureHandle probeTracesTex = device.GetRenderTargetColorTexture(view.probeTraces);
            const TextureHandle probeRaysTex = device.GetRenderTargetColorTexture(view.probeRays);
            const TextureHandle probeRaysBTex = device.GetRenderTargetColorTexture(view.probeRaysB);
            const TextureHandle probesTex = device.GetRenderTargetColorTexture(view.probes);
            const TextureHandle temporalTex = device.GetRenderTargetColorTexture(view.temporal);
            const TextureHandle lastTex = device.GetRenderTargetColorTexture(view.history[last]);
            const TextureHandle lastFastTex = device.GetRenderTargetColorTexture(view.fastHistory[last]);
            const TextureHandle nextFastTex = device.GetRenderTargetColorTexture(view.fastHistory[next]);

            // One fullscreen pass into a target of the add-on. Textures are bound
            // before the pass opens (Vulkan brings them into a layout to sample
            // there, not inside the pass) and again inside it (DX11 unbinds every
            // texture when a pass opens).
            const auto drawPass = [&](RenderTargetHandle target, uint32_t width, uint32_t height, PipelineHandle pipeline,
                                      TextureHandle input0, TextureHandle input1, bool trace, bool movers,
                                      BufferHandle buffer = BufferHandle::Invalid(), uint32_t bufferSlot = 0u,
                                      TextureHandle fast = TextureHandle::Invalid(),
                                      RenderTargetHandle secondTarget = RenderTargetHandle::Invalid())
            {
                const auto bind = [&]
                {
                    cmd.SetShaderResource(TexSlots::PassSRV0, depth, ShaderStageMask::Fragment);
                    if (input0.IsValid())
                        cmd.SetShaderResource(TexSlots::PassSRV1, input0, ShaderStageMask::Fragment);
                    if (input1.IsValid())
                        cmd.SetShaderResource(TexSlots::PassSRV2, input1, ShaderStageMask::Fragment);
                    if (fast.IsValid())
                        cmd.SetShaderResource(TexSlots::FeatureTexture, fast, ShaderStageMask::Fragment);
                    if (trace)
                        BindFarField(cmd, *bindings, ShaderStageMask::Fragment);
                };
                bind();
                ICommandList::RenderPassBeginInfo rp{};
                rp.renderTarget = target;
                rp.clearColor = true;
                rp.clearDepth = false;
                if (secondTarget.IsValid())
                {
                    rp.extraColorTargets[0] = secondTarget;
                    rp.extraColorTargetCount = 1u;
                }
                cmd.BeginRenderPass(rp);
                cmd.SetViewport(0.f, 0.f, static_cast<float>(width), static_cast<float>(height), 0.f, 1.f);
                cmd.SetScissor(0, 0, width, height);
                cmd.SetPipeline(pipeline);
                cmd.SetConstantBuffer(CBSlots::PerFrame, bindings->resources.perFrameCB, ShaderStageMask::Vertex | ShaderStageMask::Fragment);
                cmd.SetConstantBuffer(CBSlots::PerPass, cb, ShaderStageMask::Fragment);
                bind();
                if (movers && c.dirtyBoxCount > 0u)
                    cmd.SetShaderResource(kDirtyBoxesSlot, world.grid.frameDirtyBoxes, ShaderStageMask::Fragment);
                if (buffer.IsValid())
                    cmd.SetShaderResource(bufferSlot, buffer, ShaderStageMask::Fragment);
                cmd.SetShaderResource(kAdaptiveSlot, view.probeAdaptive, ShaderStageMask::Fragment);
                cmd.SetShaderResource(kTileListsSlot, view.probeTileLists, ShaderStageMask::Fragment);
                if (trace)
                {
                    if (rayCache.Valid())
                        cmd.SetShaderResource(4u, rayCache.field, ShaderStageMask::Fragment);
                    const SurfaceCacheGrid& g = world.grid;
                    scene_bvh::BindSceneBvh(cmd, world.scene->GiGpu(), ShaderStageMask::Fragment);
                    cmd.SetShaderResource(kMaterialsSlot, res->materials.buffer, ShaderStageMask::Fragment);
                    cmd.SetShaderResource(kApplyKeysSlot, g.keys, ShaderStageMask::Fragment);
                    cmd.SetShaderResource(kApplyCellASlot, g.cellA, ShaderStageMask::Fragment);
                    cmd.SetShaderResource(kApplyCellBSlot, g.cellB, ShaderStageMask::Fragment);
                    cmd.SetShaderResource(kApplyAccumSlot, g.accum, ShaderStageMask::Fragment);
                }
                cmd.Draw(3u, 1u, 0u, 0u);
                if (movers)
                    cmd.SetShaderResource(kDirtyBoxesSlot, BufferHandle::Invalid(), ShaderStageMask::Fragment);
                if (buffer.IsValid())
                    cmd.SetShaderResource(bufferSlot, BufferHandle::Invalid(), ShaderStageMask::Fragment);
                cmd.SetShaderResource(kAdaptiveSlot, BufferHandle::Invalid(), ShaderStageMask::Fragment);
                cmd.SetShaderResource(kTileListsSlot, BufferHandle::Invalid(), ShaderStageMask::Fragment);
                if (trace && rayCache.Valid())
                    cmd.SetShaderResource(4u, BufferHandle::Invalid(), ShaderStageMask::Fragment);
                if (trace)
                    for (uint32_t slot : { 0u, 1u, 2u, 3u, kMaterialsSlot, kApplyKeysSlot, kApplyCellASlot, kApplyCellBSlot, kApplyAccumSlot })
                        cmd.SetShaderResource(slot, BufferHandle::Invalid(), ShaderStageMask::Fragment);
                for (uint32_t slot : { TexSlots::PassSRV0, TexSlots::PassSRV1, TexSlots::PassSRV2, TexSlots::IBLIrradiance,
                                       TexSlots::FeatureTexture })
                    cmd.SetShaderResource(slot, TextureHandle::Invalid(), ShaderStageMask::Fragment);
                cmd.EndRenderPass();
                cmd.TransitionResource(device.GetRenderTargetColorTexture(target), ResourceState::Unknown, ResourceState::ShaderRead);
                if (secondTarget.IsValid())
                    cmd.TransitionResource(device.GetRenderTargetColorTexture(secondTarget), ResourceState::Unknown, ResourceState::ShaderRead);
            };
            // The ray pass binds the materials buffer on t10 under DX11 (buffers
            // and textures share the t registers), so it takes no texture there.
            const uint32_t probeSpacing = ProbeSpacingOf(res->settings);
            const uint32_t probesX = (w + probeSpacing - 1u) / probeSpacing;
            const uint32_t uniformY = (h + probeSpacing - 1u) / probeSpacing;
            const uint32_t probesY = uniformY + (uniformY + 1u) / 2u;   // incl. the rows of adaptive probes
            // Each step is timed as a part of the pass (GPU profiler, frame_stats).
            uint32_t part = ec.BeginGpuPart();
            const auto nextPart = [&](const char* finished)
            {
                ec.EndGpuPart(finished, part);
                part = ec.BeginGpuPart();
            };
            // Adaptive probes (Lumen: ScreenProbeAdaptivePlacementCS): clear the
            // lists, then place them on the grids of 8 and 4 pixels.
            {
                cmd.TransitionResource(view.probeAdaptive, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
                cmd.TransitionResource(view.probeTileLists, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
                cmd.SetPipeline(placePipeline);
                cmd.SetConstantBuffer(CBSlots::PerFrame, bindings->resources.perFrameCB, ShaderStageMask::Compute);
                cmd.SetShaderResource(TexSlots::PassSRV0, depth, ShaderStageMask::Compute);
                cmd.SetUnorderedAccess(0u, view.probeAdaptive, ShaderStageMask::Compute);
                cmd.SetUnorderedAccess(1u, view.probeTileLists, ShaderStageMask::Compute);
                // Lumen places from half the probe spacing down to 4 pixels
                // (AdaptiveProbeMinDownsampleFactor 4).
                for (const uint32_t spacing : { 0u, probeSpacing / 2u, probeSpacing / 4u })
                {
                    if (spacing != 0u && spacing < 4u)
                        continue;
                    SurfaceCacheConstants pc = c;
                    pc.gatherPlaceSpacing = static_cast<float>(spacing);
                    const BufferHandle placeCb = NextConstants(device, *res, &pc, sizeof(pc));
                    if (!placeCb.IsValid())
                        continue;
                    cmd.SetConstantBuffer(CBSlots::PerPass, placeCb, ShaderStageMask::Compute);
                    if (spacing == 0u)
                        cmd.Dispatch(32u, (probesX * uniformY + 2047u) / 2048u, 1u);   // i = y * 256 + x
                    else
                    {
                        const uint32_t gx = (w + spacing - 1u) / spacing;
                        const uint32_t gy = (h + spacing - 1u) / spacing;
                        cmd.Dispatch((gx + 7u) / 8u, (gy + 7u) / 8u, 1u);
                    }
                    // The next spacing sees the probes this one placed (the
                    // backends put a UAV barrier after every dispatch).
                }
                cmd.SetUnorderedAccess(0u, BufferHandle::Invalid(), ShaderStageMask::Compute);
                cmd.SetUnorderedAccess(1u, BufferHandle::Invalid(), ShaderStageMask::Compute);
                cmd.SetShaderResource(TexSlots::PassSRV0, TextureHandle::Invalid(), ShaderStageMask::Compute);
                cmd.TransitionResource(view.probeAdaptive, ResourceState::UnorderedAccess, ResourceState::ShaderRead);
                cmd.TransitionResource(view.probeTileLists, ResourceState::UnorderedAccess, ResourceState::ShaderRead);
            }
            nextPart("Place");
            // Ray generation (Lumen's structured importance sampling): reads the
            // last frame's filtered radiance (probeRaysB) and probes before this
            // frame's passes write them.
            {
                const TextureHandle lastRadiance = device.GetRenderTargetColorTexture(view.probeRaysB);
                const TextureHandle lastProbes = device.GetRenderTargetColorTexture(view.probes);
                cmd.TransitionResource(lastRadiance, ResourceState::Unknown, ResourceState::ShaderRead);
                cmd.TransitionResource(lastProbes, ResourceState::Unknown, ResourceState::ShaderRead);
                cmd.TransitionResource(view.probeRayInfo, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
                cmd.SetPipeline(generatePipeline);
                cmd.SetConstantBuffer(CBSlots::PerFrame, bindings->resources.perFrameCB, ShaderStageMask::Compute);
                cmd.SetConstantBuffer(CBSlots::PerPass, cb, ShaderStageMask::Compute);
                cmd.SetShaderResource(TexSlots::PassSRV0, depth, ShaderStageMask::Compute);
                cmd.SetShaderResource(TexSlots::PassSRV1, lastRadiance, ShaderStageMask::Compute);
                cmd.SetShaderResource(TexSlots::PassSRV2, lastProbes, ShaderStageMask::Compute);
                cmd.SetUnorderedAccess(0u, view.probeRayInfo, ShaderStageMask::Compute);
                cmd.SetShaderResource(kAdaptiveSlot, view.probeAdaptive, ShaderStageMask::Compute);
                cmd.SetShaderResource(kTileListsSlot, view.probeTileLists, ShaderStageMask::Compute);
                cmd.Dispatch(probesX, probesY, 1u);
                cmd.SetShaderResource(kAdaptiveSlot, BufferHandle::Invalid(), ShaderStageMask::Compute);
                cmd.SetShaderResource(kTileListsSlot, BufferHandle::Invalid(), ShaderStageMask::Compute);
                cmd.SetUnorderedAccess(0u, BufferHandle::Invalid(), ShaderStageMask::Compute);
                for (uint32_t slot : { TexSlots::PassSRV0, TexSlots::PassSRV1, TexSlots::PassSRV2 })
                    cmd.SetShaderResource(slot, TextureHandle::Invalid(), ShaderStageMask::Compute);
                cmd.TransitionResource(view.probeRayInfo, ResourceState::UnorderedAccess, ResourceState::ShaderRead);
            }
            nextPart("Generate");
            drawPass(view.probeTraces, probesX * kProbeRaysSide, probesY * kProbeRaysSide, raysPipeline,
                     TextureHandle::Invalid(), TextureHandle::Invalid(), true, true, view.probeRayInfo, kRayInfoRaysSlot);
            nextPart("Trace");
            drawPass(view.probeRays, probesX * kProbeRaysSide, probesY * kProbeRaysSide, compositePipeline,
                     probeTracesTex, TextureHandle::Invalid(), false, false, view.probeRayInfo, kRayInfoCompositeSlot);
            nextPart("Composite");
            // The filter per direction, ping-pong between the two ray targets.
            bool inB = false;
            for (uint32_t pass = 0u; pass < kRayFilterPasses; ++pass)
            {
                drawPass(inB ? view.probeRays : view.probeRaysB, probesX * kProbeRaysSide, probesY * kProbeRaysSide,
                         rayFilterPipeline, inB ? probeRaysBTex : probeRaysTex, TextureHandle::Invalid(), false, false);
                inB = !inB;
            }
            nextPart("RayFilter");
            drawPass(view.probes, probesX * kProbeShSide, probesY * kProbeShSide, integratePipeline, inB ? probeRaysBTex : probeRaysTex,
                     probeTracesTex, false, false);
            nextPart("Integrate");
            drawPass(view.temporal, w, h, temporalPipeline, probesTex, lastTex, false, true,
                     BufferHandle::Invalid(), 0u, lastFastTex, view.fastHistory[next]);
            nextPart("Temporal");
            drawPass(view.history[next], w, h, filterPipeline, temporalTex, TextureHandle::Invalid(), false, false,
                     BufferHandle::Invalid(), 0u, nextFastTex);
            ec.EndGpuPart("Filter", part);

            view.parity = next;
            view.previous = view.current;
            view.historyValid = true;
        });
    ctx.callbacks.Register(std::string(kExecPrefix) + "gather_output",
        [res, bindings, w, h, msaa](const rendergraph::RGExecContext& ec)
        {
            if (!ec.cmd || !ec.device || !res || !res->programsReady || !bindings ||
                !bindings->resources.perFrameCB.IsValid())
                return;
            const auto* frame = bindings->scene.frameData.GetFrameData<SurfaceCacheFrameData>();
            if (!frame || !frame->world || !frame->view || !frame->view->historyValid ||
                frame->view->width != w || frame->view->height != h)
                return;
            const SurfaceCacheViewState& view = *frame->view;
            const TextureHandle depth = ec.GetTexture(FindResourceId(ec, StandardFrameResources::OpaqueDepth));
            const PipelineHandle pipeline = res->gatherPipelines[SurfaceCacheGpuResources::kGatherOutput * 2u + (msaa ? 1u : 0u)];
            const TextureHandle result = ec.device->GetRenderTargetColorTexture(view.history[view.parity]);
            if (!depth.IsValid() || !pipeline.IsValid() || !result.IsValid())
                return;
            ICommandList& cmd = *ec.cmd;
            const SurfaceCacheConstants c = MakeCacheConstants(*res, *frame->world, w, h, 0u);
            const BufferHandle cb = NextConstants(*ec.device, *res, &c, sizeof(c));
            if (!cb.IsValid())
                return;
            cmd.SetPipeline(pipeline);
            cmd.SetConstantBuffer(CBSlots::PerFrame, bindings->resources.perFrameCB, ShaderStageMask::Vertex | ShaderStageMask::Fragment);
            cmd.SetConstantBuffer(CBSlots::PerPass, cb, ShaderStageMask::Fragment);
            cmd.SetShaderResource(TexSlots::PassSRV0, depth, ShaderStageMask::Fragment);
            cmd.SetShaderResource(TexSlots::PassSRV1, result, ShaderStageMask::Fragment);
            const uint32_t part = ec.BeginGpuPart();
            cmd.Draw(3u, 1u, 0u, 0u);
            ec.EndGpuPart("Output", part);
            for (uint32_t slot : { TexSlots::PassSRV0, TexSlots::PassSRV1 })
                cmd.SetShaderResource(slot, TextureHandle::Invalid(), ShaderStageMask::Fragment);
        });
}

// Resolve for shading (package 4): after the cache steps of this frame, before
// the opaque pass, which reads the result on engine::renderer::bindings::surface_cache::kIrradianceTexture.
void SurfaceCacheComputePass::BuildApplyPass(const PassBuildContext& ctx, const std::string& resolveToken) const
{
    const uint32_t w = std::max(ctx.frame.viewportWidth, 1u);
    const uint32_t h = std::max(ctx.frame.viewportHeight, 1u);
    const bool half = m_resources->settings.applyHalfResolution;
    const uint32_t halfW = half ? (w + 1u) / 2u : w;
    const uint32_t halfH = half ? (h + 1u) / 2u : h;
    const bool msaa = ctx.frame.msaaSamples > 1u;
    ctx.recipe.resources.push_back(FrameRecipeResourceDesc{ std::string(kSurfaceCacheGiResource), false, halfW, halfH,
                                                            Format::RGBA32_FLOAT, RGResourceKind::ColorTexture });
    FrameRecipePassDesc pass{};
    pass.name = "SurfaceCacheApply";
    pass.executorName = std::string(kExecPrefix) + "apply";
    pass.accesses.push_back({ resolveToken, FrameRecipeAccessKind::ReadTexture });
    pass.accesses.push_back({ StandardFrameResources::OpaqueDepth, FrameRecipeAccessKind::ReadDepthStencil });
    pass.accesses.push_back({ std::string(kSurfaceCacheGiResource), FrameRecipeAccessKind::WriteRenderTarget });
    pass.renderPass.enabled = true;
    pass.renderPass.targetResourceName = std::string(kSurfaceCacheGiResource);
    pass.renderPass.viewportWidth = halfW;
    pass.renderPass.viewportHeight = halfH;
    // Cleared to 0 (= sky, not applied) in case the executor has nothing to draw.
    pass.renderPass.clearColor = true;
    ctx.recipe.passes.push_back(std::move(pass));
    ctx.recipe.opaqueInputs.push_back({ std::string(kSurfaceCacheGiResource), engine::renderer::bindings::surface_cache::kIrradianceTexture });

    auto res = m_resources;
    auto bindings = ctx.frame.runtimeBindings;
    ctx.callbacks.Register(std::string(kExecPrefix) + "apply",
        [res, bindings, w, h, msaa, half](const rendergraph::RGExecContext& ec)
        {
            if (!ec.cmd || !ec.device || !res || !res->programsReady || !bindings ||
                !bindings->resources.perFrameCB.IsValid())
                return;
            const auto* frame = bindings->scene.frameData.GetFrameData<SurfaceCacheFrameData>();
            if (!frame || !frame->world || !frame->world->grid.ready)
                return;
            const TextureHandle depth = ec.GetTexture(FindResourceId(ec, StandardFrameResources::OpaqueDepth));
            const PipelineHandle pipeline = res->applyPipelines[msaa ? 1u : 0u];
            if (!depth.IsValid() || !pipeline.IsValid())
                return;
            ICommandList& cmd = *ec.cmd;
            const SurfaceCacheGrid& g = frame->world->grid;
            const uint32_t flags = BindFarField(cmd, *bindings, ShaderStageMask::Fragment) |
                                   (half ? kSurfaceCacheFlagApplyHalf : 0u);
            const SurfaceCacheConstants c = MakeCacheConstants(*res, *frame->world, w, h, flags);
            const BufferHandle cb = NextConstants(*ec.device, *res, &c, sizeof(c));
            if (!cb.IsValid())
                return;
            cmd.SetPipeline(pipeline);
            cmd.SetConstantBuffer(CBSlots::PerFrame, bindings->resources.perFrameCB, ShaderStageMask::Vertex | ShaderStageMask::Fragment);
            cmd.SetConstantBuffer(CBSlots::PerPass, cb, ShaderStageMask::Fragment);
            cmd.SetShaderResource(TexSlots::PassSRV0, depth, ShaderStageMask::Fragment);
            cmd.SetShaderResource(kApplyKeysSlot, g.keys, ShaderStageMask::Fragment);
            cmd.SetShaderResource(kApplyCellASlot, g.cellA, ShaderStageMask::Fragment);
            cmd.SetShaderResource(kApplyCellBSlot, g.cellB, ShaderStageMask::Fragment);
            cmd.SetShaderResource(kApplyAccumSlot, g.accum, ShaderStageMask::Fragment);
            cmd.Draw(3u, 1u, 0u, 0u);
            for (uint32_t slot : { kApplyKeysSlot, kApplyCellASlot, kApplyCellBSlot, kApplyAccumSlot })
                cmd.SetShaderResource(slot, BufferHandle::Invalid(), ShaderStageMask::Fragment);
            for (uint32_t slot : { TexSlots::PassSRV0, TexSlots::IBLIrradiance, TexSlots::FeatureTexture })
                cmd.SetShaderResource(slot, TextureHandle::Invalid(), ShaderStageMask::Fragment);
        });
}

// Far shadows of the sun (shaders/surface_cache_far_shadow.hlsl): after the
// depth prepass, before the opaque pass, which reads them on
// engine::renderer::bindings::surface_cache::kFarShadowTexture. Needs only the scene BVH, not the cache steps of this
// frame. Cleared to visibility 1 and depth 0 (= lit, no surface) in case the
// executor has nothing to draw.
void SurfaceCacheComputePass::BuildFarShadowPass(const PassBuildContext& ctx) const
{
    const uint32_t w = std::max(ctx.frame.viewportWidth, 1u);
    const uint32_t h = std::max(ctx.frame.viewportHeight, 1u);
    const bool msaa = ctx.frame.msaaSamples > 1u;
    ctx.recipe.resources.push_back(FrameRecipeResourceDesc{ std::string(kSurfaceCacheFarShadowResource), false, w, h,
                                                            Format::RG16_FLOAT, RGResourceKind::ColorTexture });
    FrameRecipePassDesc pass{};
    pass.name = "SurfaceCacheFarShadow";
    pass.executorName = std::string(kExecPrefix) + "far_shadow";
    pass.accesses.push_back({ StandardFrameResources::OpaqueDepth, FrameRecipeAccessKind::ReadDepthStencil });
    pass.accesses.push_back({ std::string(kSurfaceCacheFarShadowResource), FrameRecipeAccessKind::WriteRenderTarget });
    pass.renderPass.enabled = true;
    pass.renderPass.targetResourceName = std::string(kSurfaceCacheFarShadowResource);
    pass.renderPass.viewportWidth = w;
    pass.renderPass.viewportHeight = h;
    pass.renderPass.clearColor = true;
    pass.renderPass.clearColorValue = { 1.0f, 0.0f, 0.0f, 0.0f };
    ctx.recipe.passes.push_back(std::move(pass));
    ctx.recipe.opaqueInputs.push_back({ std::string(kSurfaceCacheFarShadowResource), engine::renderer::bindings::surface_cache::kFarShadowTexture });

    auto res = m_resources;
    auto bindings = ctx.frame.runtimeBindings;
    ctx.callbacks.Register(std::string(kExecPrefix) + "far_shadow",
        [res, bindings, w, h, msaa](const rendergraph::RGExecContext& ec)
        {
            if (!ec.cmd || !ec.device || !res || !res->programsReady || !bindings ||
                !bindings->resources.perFrameCB.IsValid())
                return;
            const auto* frame = bindings->scene.frameData.GetFrameData<SurfaceCacheFrameData>();
            if (!frame || !frame->world || frame->world->scene->gpu.tlasNodeCount == 0u)
                return;
            const TextureHandle depth = ec.GetTexture(FindResourceId(ec, StandardFrameResources::OpaqueDepth));
            const PipelineHandle pipeline = res->farShadowPipelines[msaa ? 1u : 0u];
            if (!depth.IsValid() || !pipeline.IsValid())
                return;
            ICommandList& cmd = *ec.cmd;
            const SurfaceCacheWorldState& world = *frame->world;
            const auto* lighting = bindings->scene.frameData.GetFrameData<engine::addons::lighting::LightingFrameData>();
            const int light = lighting ? SelectFarShadowLight(lighting->lights) : -1;
            if (light < 0)
                return;
            SurfaceCacheConstants c = MakeCacheConstants(*res, world, w, h, 0u);
            c.tlasNodeCount = world.scene->gpu.tlasNodeCount;
            c.farShadowDistance = lighting->lights[static_cast<size_t>(light)].shadowMaxDistance;
            c.farShadowStrength = lighting->lights[static_cast<size_t>(light)].shadowStrength;
            const BufferHandle cb = NextConstants(*ec.device, *res, &c, sizeof(c));
            if (!cb.IsValid())
                return;
            cmd.SetPipeline(pipeline);
            cmd.SetConstantBuffer(CBSlots::PerFrame, bindings->resources.perFrameCB, ShaderStageMask::Vertex | ShaderStageMask::Fragment);
            cmd.SetConstantBuffer(CBSlots::PerPass, cb, ShaderStageMask::Fragment);
            cmd.SetShaderResource(TexSlots::PassSRV0, depth, ShaderStageMask::Fragment);
            scene_bvh::BindSceneBvh(cmd, world.scene->gpu, ShaderStageMask::Fragment);
            cmd.Draw(3u, 1u, 0u, 0u);
            for (uint32_t slot : { 0u, 1u, 2u, 3u })
                cmd.SetShaderResource(slot, BufferHandle::Invalid(), ShaderStageMask::Fragment);
            cmd.SetShaderResource(TexSlots::PassSRV0, TextureHandle::Invalid(), ShaderStageMask::Fragment);
        });
}

//─── SurfaceCacheOverlayPass ─────────────────────────────────────────────────

uint64_t SurfaceCacheOverlayPass::GetStructureRevision() const noexcept
{
    return m_resources ? SurfaceCacheStructureRevision(*m_resources) : 0u;
}

void SurfaceCacheOverlayPass::BuildPass(const PassBuildContext& ctx) const
{
    if (!m_resources || SurfaceCacheStructureRevision(*m_resources) == 0u)
        return;
    // Always in the graph while enabled: it reads the token chain, which keeps
    // the compute passes from being culled. Draws only with a debug view.
    const uint32_t w = std::max(ctx.frame.viewportWidth, 1u);
    const uint32_t h = std::max(ctx.frame.viewportHeight, 1u);
    // Display overlay like the editor gizmos: on the finished image, after tonemapping.
    const std::string target = ctx.frame.hasSceneOutput ? "EditorSceneView" : "Backbuffer";
    const Format format = ctx.frame.outputColorFormat;

    FrameRecipePassDesc pass{};
    pass.name = "SurfaceCacheOverlay";
    pass.executorName = std::string(kExecPrefix) + "overlay";
    pass.accesses.push_back({ std::string(kDoneResource), FrameRecipeAccessKind::ReadTexture });
    pass.accesses.push_back({ target, FrameRecipeAccessKind::WriteRenderTarget });
    pass.renderPass.enabled = true;
    pass.renderPass.targetResourceName = target;
    pass.renderPass.viewportWidth = w;
    pass.renderPass.viewportHeight = h;
    pass.renderPass.clearColor = false;
    pass.renderPass.clearDepth = false;
    ctx.recipe.passes.push_back(std::move(pass));

    auto res = m_resources;
    auto bindings = ctx.frame.runtimeBindings;
    ctx.callbacks.Register(std::string(kExecPrefix) + "overlay",
        [res, bindings, w, h, format](const rendergraph::RGExecContext& ec)
        {
            if (!ec.cmd || !ec.device || !res || !res->programsReady || !bindings || !res->primary.IsValid())
                return;
            const SurfaceCacheSettings& s = res->settings;
            if (s.debugView == SurfaceCacheDebugView::None || IsShadedDebugView(s.debugView) || s.overlay <= 0.0f)
                return;
            const auto* frame = bindings->scene.frameData.GetFrameData<SurfaceCacheFrameData>();
            if (!frame || !frame->world || !bindings->resources.perFrameCB.IsValid())
                return;
            SurfaceCacheConstants constants = MakeCacheConstants(*res, *frame->world, w, h, 0u);
            constants.view = static_cast<uint32_t>(s.debugView);
            constants.overlayAlpha = std::clamp(s.overlay, 0.0f, 1.0f);
            constants.viewScale = std::max(s.distanceRange, 0.01f);
            if (s.debugView == SurfaceCacheDebugView::CacheIrradiance)
            {
                const float mean = frame->world->grid.lastCounters.meanRadiance;
                constants.viewScale = mean > 1e-5f ? 1.0f / mean : 1.0f;
            }
            const BufferHandle cb = NextConstants(*ec.device, *res, &constants, sizeof(constants));
            const PipelineHandle pipeline = OverlayPipeline(*ec.device, *res, format);
            if (!cb.IsValid() || !pipeline.IsValid())
                return;
            const SurfaceCacheGrid& g = frame->world->grid;
            const bool cacheView = static_cast<uint32_t>(s.debugView) >= static_cast<uint32_t>(SurfaceCacheDebugView::CacheCells);
            if (cacheView && !g.ready)
                return;
            ec.cmd->SetPipeline(pipeline);
            ec.cmd->SetConstantBuffer(CBSlots::PerFrame, bindings->resources.perFrameCB, ShaderStageMask::Fragment);
            ec.cmd->SetConstantBuffer(CBSlots::PerPass, cb, ShaderStageMask::Vertex | ShaderStageMask::Fragment);
            ec.cmd->SetShaderResource(kPrimaryBufferSlot, res->primary, ShaderStageMask::Fragment);
            if (g.ready)
            {
                ec.cmd->SetShaderResource(kOverlayKeysSlot, g.keys, ShaderStageMask::Fragment);
                ec.cmd->SetShaderResource(kOverlayCellASlot, g.cellA, ShaderStageMask::Fragment);
            }
            ec.cmd->Draw(3u, 1u, 0u, 0u);
            for (uint32_t slot : { kPrimaryBufferSlot, kOverlayKeysSlot, kOverlayCellASlot })
                ec.cmd->SetShaderResource(slot, BufferHandle::Invalid(), ShaderStageMask::Fragment);
        });
}

} // namespace engine::renderer::addons::surface_cache
