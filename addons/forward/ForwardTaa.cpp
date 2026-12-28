// =============================================================================
// KROM Engine - addons/forward/ForwardTaa.cpp
// Temporal anti-aliasing: sub-pixel offset of the projection, history per view,
// resolve pass before bloom. See ForwardTaa.hpp.
// =============================================================================
#include "ForwardTaa.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "core/Math.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderExtractionContext.hpp"
#include "renderer/RenderFrameConstants.hpp"
#include "renderer/RenderFrameTypes.hpp"
#include "renderer/RenderPassRegistry.hpp"
#include "renderer/RenderRuntimeFrameBindings.hpp"
#include "renderer/RenderWorldViews.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/ShaderRuntime.hpp"
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <string>

namespace engine::renderer::addons::forward {

namespace {

constexpr const char* kTaaFrameDataName = "forward.taa";
// g_kromPreviousWorld in pbr_lit.vs.hlsl (KROM_MOTION_VECTORS).
constexpr uint32_t kPreviousWorldSlot = 8u;
// Skinned vertices end with BoneWeight (RGBA32F) and BoneIndex (RGBA32U).
constexpr uint32_t kSkinStreamBytes = 32u;
// Views nobody extracted for this many extraction calls give their history back.
constexpr uint32_t kViewIdleExtractions = 600u;
constexpr uint32_t kConstantCopies = 4u;   // several views per frame, none waits for the last frame's copy
// Offsets repeat after 8 frames (Halton 2/3), like Unreal's TemporalAASamples default.
constexpr uint32_t kJitterSamples = 8u;

// Fixed at startup: the shader signatures and render targets must agree.
int MotionDebug()
{
    static const int mode = [] {
        const char* v = std::getenv("KROM_TAA_DEBUG");
        return v && v[0] >= '1' && v[0] <= '3' && !v[1] ? v[0] - '0' : 0;
    }();
    return mode;
}

bool DepthHistory()
{
    static const bool enabled = [] {
        const char* v = std::getenv("KROM_TAA_DEPTH");
        return (v && std::strcmp(v, "1") == 0) || MotionDebug() != 0;
    }();
    return enabled;
}
// Share of the new frame in the result while the history is valid (Unreal's
// TAA uses 0.04; a little more converges faster after the history was clipped).
constexpr float kCurrentWeight = 0.05f;
// Width of the colour box the history is clipped to, in standard deviations
// of the 3 x 3 pixels around the pixel.
constexpr float kVarianceGamma = 1.25f;

// PerPass block of the resolve shader (TaaParams).
struct TaaConstants
{
    float currentViewProj[16] = {};
    float previousViewProj[16] = {};
    float historyValid = 0.0f;
    float currentWeight = kCurrentWeight;
    float varianceGamma = kVarianceGamma;
    float motionWritten = 0.0f;
};
static_assert(sizeof(TaaConstants) == 144u, "TaaConstants must match TaaParams in the resolve shader");

constexpr const char* kFullscreenVsHlsl = R"(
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

// Resolve: this frame's colour blended into the reprojected history.
//  - Motion comes from the scene depth and the two cameras, for moved objects
//    from the motion target; the depth nearest to the camera in 3 x 3 is used,
//    so edges keep the motion of the object in front.
//  - The history is read with a Catmull-Rom filter (bilinear would blur a
//    little more every frame) and clipped to the colours around the pixel
//    (mean +- gamma * deviation, inside min/max), which removes what no longer
//    belongs there: uncovered background, deformed meshes, changed light.
//  - All colour maths runs in YCoCg scaled by 1 / (1 + luma), so one very
//    bright pixel does not dominate the box or the blend.
constexpr const char* kResolvePsHlsl = R"(
#ifdef TAA_DEPTH_HISTORY
Texture2D<float> tPreviousDepth : register(t12);
#endif
Texture2D    tDepth   : register(t8);
Texture2D    tColor   : register(t9);
Texture2D    tHistory : register(t10);
Texture2D    tMotion  : register(t11);   // moved objects, > 100 = none
// Motion the depth prepass wrote (sample 0, like the resolved depth), > 100 = none.
#if defined(TAA_PREPASS_MOTION_MS)
Texture2DMS<float2> tPrepassMotion : register(t12);
#elif defined(TAA_PREPASS_MOTION)
Texture2D<float2>   tPrepassMotion : register(t12);
#endif
SamplerState sLinear  : register(s1);

cbuffer PerFrame : register(b0)
{
    float4x4 viewMatrix;
    float4x4 projMatrix;
    float4x4 viewProjMatrix;
    float4x4 invViewProjMatrix;   // includes this frame's sub-pixel offset, like the depth
};

cbuffer TaaParams : register(b3)
{
    float4x4 taaCurrentViewProj;    // without the sub-pixel offset
    float4x4 taaPreviousViewProj;   // without the sub-pixel offset
    float4   taaParams;             // x: history valid, y: weight of this frame, z: box width, w: motion target written
};

struct PSInput { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };

float3 ToYCoCg(float3 c)
{
    return float3(0.25f * c.r + 0.5f * c.g + 0.25f * c.b,
                  0.5f * c.r - 0.5f * c.b,
                  -0.25f * c.r + 0.5f * c.g - 0.25f * c.b);
}

float3 FromYCoCg(float3 c)
{
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

float3 Compress(float3 rgb)
{
    const float3 y = ToYCoCg(max(rgb, 0.0f));
    return y / (1.0f + y.x);
}

float3 Expand(float3 y)
{
    return max(FromYCoCg(y / max(1.0f - y.x, 1e-4f)), 0.0f);
}

float2 UvOfClip(float4 clip)
{
    return float2(clip.x / clip.w * 0.5f + 0.5f, 0.5f - clip.y / clip.w * 0.5f);
}

// Catmull-Rom in 5 bilinear taps (the 4 corner taps of the 9-tap form carry
// almost no weight and are left out).
float3 SampleHistory(float2 uv, float2 size, float2 texel)
{
    const float2 position = uv * size;
    const float2 tc1 = floor(position - 0.5f) + 0.5f;
    const float2 f = position - tc1;
    const float2 w0 = f * (-0.5f + f * (1.0f - 0.5f * f));
    const float2 w1 = 1.0f + f * f * (-2.5f + 1.5f * f);
    const float2 w2 = f * (0.5f + f * (2.0f - 1.5f * f));
    const float2 w3 = f * f * (-0.5f + 0.5f * f);
    const float2 w12 = w1 + w2;
    const float2 tc0 = (tc1 - 1.0f) * texel;
    const float2 tc3 = (tc1 + 2.0f) * texel;
    const float2 tc12 = (tc1 + w2 / w12) * texel;

    const float wTop = w12.x * w0.y;
    const float wLeft = w0.x * w12.y;
    const float wMid = w12.x * w12.y;
    const float wRight = w3.x * w12.y;
    const float wBottom = w12.x * w3.y;
    float3 sum = tHistory.SampleLevel(sLinear, float2(tc12.x, tc0.y), 0.0f).rgb * wTop;
    sum += tHistory.SampleLevel(sLinear, float2(tc0.x, tc12.y), 0.0f).rgb * wLeft;
    sum += tHistory.SampleLevel(sLinear, float2(tc12.x, tc12.y), 0.0f).rgb * wMid;
    sum += tHistory.SampleLevel(sLinear, float2(tc3.x, tc12.y), 0.0f).rgb * wRight;
    sum += tHistory.SampleLevel(sLinear, float2(tc12.x, tc3.y), 0.0f).rgb * wBottom;
    return max(sum / (wTop + wLeft + wMid + wRight + wBottom), 0.0f);
}

#ifdef TAA_DEPTH_HISTORY
float4 main(PSInput IN, out float savedDepth : SV_Target1) : SV_Target0
#else
float4 main(PSInput IN) : SV_TARGET
#endif
{
    uint width, height;
    tColor.GetDimensions(width, height);
    const float2 size = float2(width, height);
    const float2 texel = 1.0f / size;
    const int2 pixel = int2(IN.pos.xy);
    const int2 maxPixel = int2(width, height) - 1;
    // Pixel position instead of the interpolated uv: same on every backend.
    const float2 uv = IN.pos.xy * texel;

    const float4 current = tColor.Load(int3(pixel, 0));
#ifdef TAA_DEPTH_HISTORY
    savedDepth = tDepth.Load(int3(pixel, 0)).r;
#endif
    if (taaParams.x < 0.5f)
        return current;

    float3 m1 = 0.0f;
    float3 m2 = 0.0f;
    float3 boxMin = 1e30f;
    float3 boxMax = -1e30f;
    float  nearest = 0.0f;   // reversed depth: near = 1, far/sky = 0
    int2   nearestOffset = int2(0, 0);
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const int2 p = clamp(pixel + int2(x, y), int2(0, 0), maxPixel);
            const float3 c = Compress(tColor.Load(int3(p, 0)).rgb);
            m1 += c;
            m2 += c * c;
            boxMin = min(boxMin, c);
            boxMax = max(boxMax, c);
            const float d = tDepth.Load(int3(p, 0)).r;
            if (d > nearest)
            {
                nearest = d;
                nearestOffset = int2(x, y);
            }
        }
    }

    // Where the surface in this pixel was in the last frame.
    const float2 nearestUv = (float2(pixel + nearestOffset) + 0.5f) * texel;
    const float2 ndc = float2(nearestUv.x * 2.0f - 1.0f, 1.0f - nearestUv.y * 2.0f);
    const float4 world = mul(invViewProjMatrix, float4(ndc, nearest, 1.0f));
    const float3 positionWS = world.xyz / max(abs(world.w), 1e-6f);
    const float4 clipNow = mul(taaCurrentViewProj, float4(positionWS, 1.0f));
    const float4 clipLast = mul(taaPreviousViewProj, float4(positionWS, 1.0f));
    if (clipNow.w <= 1e-4f || clipLast.w <= 1e-4f)
        return current;
    float2 motion = UvOfClip(clipNow) - UvOfClip(clipLast);
    const int2 motionPixel = clamp(pixel + nearestOffset, int2(0, 0), maxPixel);
#if defined(TAA_PREPASS_MOTION_MS)
    float2 objectMotion = tPrepassMotion.Load(motionPixel, 0);
#elif defined(TAA_PREPASS_MOTION)
    float2 objectMotion = tPrepassMotion.Load(int3(motionPixel, 0));
#else
    float2 objectMotion = float2(1000.0f, 1000.0f);
#endif
#ifdef TAA_DEPTH_HISTORY
    float expected = nearest == 0.0f ? 0.0f : clipLast.z / clipLast.w;
#endif
    if (taaParams.w > 0.5f)
    {
#ifdef TAA_DEPTH_HISTORY
        const float4 record = tMotion.Load(int3(motionPixel, 0));
        if (record.x < 100.0f && nearest > 0.0f && abs(record.w - nearest) < max(1e-6f, nearest * 0.02f))
        {
            objectMotion = record.xy;
            expected = record.z;
        }
#else
        const float2 drawn = tMotion.Load(int3(motionPixel, 0)).rg;
        if (drawn.x < 100.0f)
            objectMotion = drawn;
#endif
    }
    if (objectMotion.x < 100.0f)
        motion = objectMotion;
    const float2 historyUv = uv - motion;
    if (any(historyUv < 0.0f) || any(historyUv > 1.0f))
        return current;

#ifdef TAA_DEPTH_HISTORY
    const int2 oldPixel = clamp(int2(historyUv * size), 0, maxPixel);
    // The dilated motion belongs to the nearest tap. Test that same
    // surface at its previous position. Jitter and MSAA can move a thin
    // silhouette by a texel even when the object stands still.
    const int2 oldTap = clamp(oldPixel + nearestOffset, 0, maxPixel);
    const float oldDepth = tPreviousDepth.Load(int3(oldTap, 0));
    float delta = abs(expected - oldDepth) / max(max(expected, oldDepth), 1e-6f);
    [branch] if (delta > 0.015f)
    {
        [unroll] for (int j = 0; j < 9; ++j)
        {
            if (j == 4) continue;
            const int2 tap = clamp(oldTap + int2(j % 3 - 1, j / 3 - 1), 0, maxPixel);
            const float d = tPreviousDepth.Load(int3(tap, 0));
            delta = min(delta, abs(expected - d) / max(max(expected, d), 1e-6f));
        }
    }
    const float travel = length(motion * size);
    const float reject = expected < 0.0f || expected > 1.0f ? 1.0f :
        smoothstep(0.015f, 0.09f, delta) * smoothstep(0.1f, 1.5f, travel);
#if TAA_DEBUG == 1
    return float4(saturate(0.5f + motion * size / 40.0f), objectMotion.x < 100.0f ? 1.0f : 0.0f, 1);
#elif TAA_DEBUG == 2
    return float4(saturate(delta * 20.0f), saturate(abs(expected - nearest) / max(nearest, 1e-6f) * 20.0f), 0, 1);
#elif TAA_DEBUG == 3
    return float4(reject, 0, reject, 1);
#endif
    if (reject >= 1.0f) return current;
#endif
    const float3 mean = m1 / 9.0f;
    const float3 deviation = sqrt(max(m2 / 9.0f - mean * mean, 0.0f));
    const float3 lo = max(mean - taaParams.z * deviation, boxMin);
    const float3 hi = min(mean + taaParams.z * deviation, boxMax);

    // Clip towards the middle of the box instead of clamping each channel
    // (keeps the hue of the history).
    float3 history = Compress(SampleHistory(historyUv, size, texel));
    const float3 middle = 0.5f * (hi + lo);
    const float3 extent = 0.5f * (hi - lo) + 1e-5f;
    const float3 offset = history - middle;
    const float3 scaled = abs(offset / extent);
    const float furthest = max(scaled.x, max(scaled.y, scaled.z));
    if (furthest > 1.0f)
        history = middle + offset / furthest;

    float currentWeight = saturate(taaParams.y);
#ifdef TAA_DEPTH_HISTORY
    currentWeight = lerp(currentWeight, 1.0f, reject);
#endif
    const float3 resolved = lerp(history, Compress(current.rgb), currentWeight);
    return float4(Expand(resolved), current.a);
}
)";

// Moved objects once more: from where this frame's camera sees the surface to where
// the last frame's camera saw it. Tested against the scene depth, which stays as it is.
constexpr const char* kMotionVsHlsl = R"(
#include "krom_platform.hlsl"

cbuffer PerFrame : register(b0)
{
    float4x4 viewMatrix;
    float4x4 projMatrix;
    float4x4 viewProjMatrix;        // with this frame's sub-pixel offset, like the scene
    float4x4 invViewProjMatrix;
    float4   cameraPositionWS;
};

cbuffer TaaParams : register(b3)
{
    float4x4 taaCurrentViewProj;
    float4x4 taaPreviousViewProj;
    float4   taaParams;
};

struct MotionInstance
{
    float4x4 world;
    float4x4 previousWorld;
};
KROM_BUFFER_SRV(StructuredBuffer<MotionInstance>, gMotion, 9);

#ifndef __spirv__
cbuffer MotionDraw : register(b1)   // SV_InstanceID counts from 0 on DX11
{
    uint4 motionFirstInstance;
};
#endif

struct VSOutput
{
    float4 pos      : SV_POSITION;
    float4 clipNow  : TEXCOORD0;
    float4 clipLast : TEXCOORD1;
};

VSOutput Motion(float3 position, uint instanceId)
{
#ifdef __spirv__
    const MotionInstance data = gMotion[instanceId];
#else
    const MotionInstance data = gMotion[motionFirstInstance.x + instanceId];
#endif
    const float4 now = mul(data.world, float4(position, 1.0f));
    const float4 last = mul(data.previousWorld, float4(position, 1.0f));
    VSOutput o;
    o.pos = mul(viewProjMatrix, now);
    // Depth of a point slightly nearer to the camera: the scene may show a finer or
    // coarser level of the mesh (GPU-driven levels) than the one drawn here.
    const float4 nearer = mul(viewProjMatrix, float4(lerp(now.xyz, cameraPositionWS.xyz, 0.004f), 1.0f));
    if (nearer.w > 1e-4f && o.pos.w > 1e-4f)
        o.pos.z = nearer.z / max(nearer.w, 1e-4f) * o.pos.w;
    o.clipNow = mul(taaCurrentViewProj, now);
    o.clipLast = mul(taaPreviousViewProj, last);
    return o;
}

#ifdef KROM_SKINNED
// Same palette and rules as skinned_shadow.vs.hlsl. This frame's pose for both ends:
// only the movement of the whole object counts.
KROM_BUFFER_SRV(StructuredBuffer<float4x4>, g_bonePalette, 13);

float3 SkinPosition(float3 pos, uint4 idx, float4 w)
{
    uint count = 0u;
    uint stride = 0u;
    g_bonePalette.GetDimensions(count, stride);
    if (!all(idx < uint4(count, count, count, count)))
        return pos;
    const float4 p = float4(pos, 1.0f);
    return (w.x * mul(g_bonePalette[idx.x], p)
          + w.y * mul(g_bonePalette[idx.y], p)
          + w.z * mul(g_bonePalette[idx.z], p)
          + w.w * mul(g_bonePalette[idx.w], p)).xyz;
}

VSOutput main(VK_LOC(0) float3 position : POSITION,
              VK_LOC(7) float4 boneWeight : BLENDWEIGHT,
              VK_LOC(8) uint4  boneIndex  : BLENDINDICES,
              uint instanceId : SV_InstanceID)
{
    return Motion(SkinPosition(position, boneIndex, boneWeight), instanceId);
}
#else
VSOutput main(VK_LOC(0) float3 position : POSITION, uint instanceId : SV_InstanceID)
{
    return Motion(position, instanceId);
}
#endif
)";

constexpr const char* kMotionPsHlsl = R"(
struct PSInput
{
    float4 pos      : SV_POSITION;
    float4 clipNow  : TEXCOORD0;
    float4 clipLast : TEXCOORD1;
};

#ifdef TAA_DEPTH_HISTORY
float4 main(PSInput IN) : SV_TARGET
#else
float2 main(PSInput IN) : SV_TARGET
#endif
{
#ifdef TAA_DEPTH_HISTORY
    if (IN.clipNow.w <= 1e-4f || IN.clipLast.w <= 1e-4f)
        return float4(0, 0, -1, IN.pos.z);
    const float3 now = IN.clipNow.xyz / IN.clipNow.w;
    const float3 last = IN.clipLast.xyz / IN.clipLast.w;
    return float4((now.xy - last.xy) * float2(0.5f, -0.5f), last.z, now.z);
#else
    if (IN.clipNow.w <= 1e-4f || IN.clipLast.w <= 1e-4f)
        return float2(1000.0f, 1000.0f);   // not in the last picture: no object motion
    const float2 now = IN.clipNow.xy / max(IN.clipNow.w, 1e-4f);
    const float2 last = IN.clipLast.xy / max(IN.clipLast.w, 1e-4f);
    return float2(now.x - last.x, last.y - now.y) * 0.5f;   // clip to texture coordinates
#endif
}
)";

// Late depth prepass: draws without motion of their own mark their pixels as
// "no object motion" (a surface drawn there before may have written some).
constexpr const char* kNoMotionPsHlsl = R"(
float2 main(float4 pos : SV_POSITION) : SV_TARGET
{
    return float2(1000.0f, 1000.0f);
}
)";

constexpr const char* kCopyPsHlsl = R"(
Texture2D tResolved : register(t8);
struct PSInput { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(PSInput IN) : SV_TARGET
{
    return tResolved.Load(int3(int2(IN.pos.xy), 0));
}
)";

ShaderHandle CompileTaaShader(IDevice& device, assets::ShaderTargetProfile target,
                              assets::ShaderStage stage, const char* source, const char* debugName,
                              const char* define = nullptr)
{
    assets::ShaderAsset asset{};
    asset.debugName      = debugName;
    asset.stage          = stage;
    asset.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    asset.entryPoint     = "main";
    asset.sourceCode     = source;
    if (define)
        asset.sourceCode = std::string("#define ") + define + "\n" + source;

    if (DepthHistory() && (source == kMotionPsHlsl || (source == kResolvePsHlsl && !define)))
        asset.sourceCode = "#define TAA_DEPTH_HISTORY 1\n#define TAA_DEBUG " + std::to_string(MotionDebug()) + "\n" + asset.sourceCode;

    const ShaderStageMask stageMask = stage == assets::ShaderStage::Vertex
        ? ShaderStageMask::Vertex : ShaderStageMask::Fragment;

    assets::CompiledShaderArtifact compiled{};
    std::string error;
    if (!ShaderCompiler::CompileForTarget(asset, target, compiled, &error))
    {
        Debug::LogError("ForwardTaa.cpp: shader compile failed '%s': %s", debugName, error.c_str());
        return ShaderHandle::Invalid();
    }
    if (!compiled.bytecode.empty())
        return device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(), stageMask, debugName);
    return device.CreateShaderFromSource(compiled.sourceText.empty() ? asset.sourceCode : compiled.sourceText,
                                         stageMask,
                                         compiled.entryPoint.empty() ? "main" : compiled.entryPoint.c_str(),
                                         debugName);
}

PipelineHandle CreateFullscreenPipeline(IDevice& device, ShaderHandle vs, ShaderHandle ps,
                                        Format depthFormat, const char* debugName)
{
    PipelineDesc desc{};
    desc.shaderStages.push_back({ vs, ShaderStageMask::Vertex });
    desc.shaderStages.push_back({ ps, ShaderStageMask::Fragment });
    desc.topology                 = PrimitiveTopology::TriangleList;
    desc.colorFormat              = Format::RGBA16_FLOAT;
    if (DepthHistory() && depthFormat == Format::Unknown)
    {
        desc.extraColorCount = 1u;
        desc.extraColorFormats[0] = Format::R32_FLOAT;
    }
    desc.depthFormat              = depthFormat;
    desc.sampleCount              = 1u;
    desc.rasterizer.cullMode      = CullMode::None;
    desc.depthStencil.depthEnable = false;
    desc.depthStencil.depthWrite  = false;
    desc.debugName                = debugName;
    return device.CreatePipeline(desc);
}

void ReleaseView(IDevice& device, TaaViewState& view)
{
    for (auto& target : view.depthHistory)
    {
        if (target.IsValid()) device.DestroyRenderTarget(target);
        target = {};
    }
    for (RenderTargetHandle& target : view.history)
    {
        if (target.IsValid())
            device.DestroyRenderTarget(target);
        target = RenderTargetHandle{};
    }
    if (view.motion.IsValid())
        device.DestroyRenderTarget(view.motion);
    view.motion = RenderTargetHandle{};
    for (TaaViewState::MotionBuffers& buffers : view.motionBuffers)
    {
        for (BufferHandle buffer : { buffers.instances, buffers.draws })
            if (buffer.IsValid())
                device.DestroyBuffer(buffer);
        buffers = {};
    }
    if (view.prepassMotion.IsValid())
        device.DestroyRenderTarget(view.prepassMotion);
    view.prepassMotion = RenderTargetHandle{};
    view.prepassMotionWidth = view.prepassMotionHeight = view.prepassMotionSamples = 0u;
    for (uint32_t i = 0u; i < TaaViewState::kMotionBufferFrames; ++i)
    {
        if (view.previousWorld[i].IsValid())
            device.DestroyBuffer(view.previousWorld[i]);
        view.previousWorld[i] = BufferHandle{};
        view.previousWorldCapacity[i] = 0u;
    }
    view.prepassMotionActive = false;
    view.movedLastFrame = false;
    view.prepassCovered.clear();
    view.tracker.Clear();
    view.width = 0u;
    view.height = 0u;
    view.historyValid = false;
}

bool EnsureViewTargets(IDevice& device, TaaViewState& view, uint32_t width, uint32_t height)
{
    if (view.width == width && view.height == height && view.history[0].IsValid() && view.history[1].IsValid())
        return true;
    ReleaseView(device, view);
    for (uint32_t i = 0u; i < 2u; ++i)
    {
        RenderTargetDesc desc{};
        desc.width = width;
        desc.height = height;
        desc.colorFormat = Format::RGBA16_FLOAT;
        desc.hasDepth = false;
        desc.hasColor = true;
        desc.debugName = i == 0u ? "ForwardTaa_History0" : "ForwardTaa_History1";
        view.history[i] = device.CreateRenderTarget(desc);
        if (DepthHistory())
        {
            desc.colorFormat = Format::R32_FLOAT;
            desc.debugName = "ForwardTaa_DepthHistory";
            view.depthHistory[i] = device.CreateRenderTarget(desc);
            if (!view.depthHistory[i].IsValid()) { ReleaseView(device, view); return false; }
        }
    }
    RenderTargetDesc motionDesc{};
    motionDesc.width = width;
    motionDesc.height = height;
    motionDesc.colorFormat = DepthHistory() ? Format::RGBA16_FLOAT : Format::RG16_FLOAT;
    motionDesc.hasDepth = false;
    motionDesc.hasColor = true;
    motionDesc.debugName = "ForwardTaa_Motion";
    view.motion = device.CreateRenderTarget(motionDesc);
    if (!view.history[0].IsValid() || !view.history[1].IsValid() || !view.motion.IsValid())
    {
        Debug::LogError("ForwardTaa.cpp: history targets (%u x %u) could not be created", width, height);
        ReleaseView(device, view);
        return false;
    }
    view.width = width;
    view.height = height;
    return true;
}

// The moved objects of one frame.
struct MotionInstance
{
    float world[16];
    float previousWorld[16];
};

struct MotionDraws
{
    struct Draw
    {
        const DrawItem* item = nullptr;
        uint32_t first = 0u;
        uint32_t count = 0u;
    };
    std::vector<MotionInstance> instances;
    std::vector<Draw> draws;
};

// Every opaque object is noted for the next frame, the moved ones are returned.
MotionDraws CollectMotion(TaaViewState& view, const RenderQueue* queue)
{
    MotionDraws result;
    view.tracker.BeginFrame();
    view.movedLastFrame = false;
    if (!queue)
        return result;
    for (const DrawList& list : queue->GetLists())
    {
        if (list.passId != StandardRenderPasses::Opaque() && list.passId != StandardRenderPasses::AlphaCutout())
            continue;
        for (const DrawItem& item : list.items)
        {
            if (!item.hasGpuData())
                continue;
            const bool range = item.instanceCount > 1u &&
                item.firstInstance <= queue->instanceObjectConstants.size() &&
                item.instanceCount <= queue->instanceObjectConstants.size() - item.firstInstance &&
                item.firstInstance <= queue->instanceEntities.size() &&
                item.instanceCount <= queue->instanceEntities.size() - item.firstInstance;
            if (!range && item.cbOffset >= queue->objectConstants.size())
                continue;
            const uint32_t first = static_cast<uint32_t>(result.instances.size());
            // The depth prepass wrote the motion of this item (all its instances).
            const bool covered = view.prepassMotionActive && view.prepassCovered.count(TaaPrepassItemKey(item)) != 0u;
            for (uint32_t i = 0u; i < (range ? item.instanceCount : 1u); ++i)
            {
                const EntityID entity = range ? queue->instanceEntities[item.firstInstance + i] : item.entity;
                const PerObjectConstants& object = range ? queue->instanceObjectConstants[item.firstInstance + i]
                                                         : queue->objectConstants[item.cbOffset];
                const float* previous = view.tracker.Track(entity, object.worldMatrix);
                if (!previous)
                    continue;
                view.movedLastFrame = true;
                if (covered)
                    continue;
                MotionInstance& instance = result.instances.emplace_back();
                std::memcpy(instance.world, object.worldMatrix, sizeof(instance.world));
                std::memcpy(instance.previousWorld, previous, sizeof(instance.previousWorld));
            }
            const uint32_t count = static_cast<uint32_t>(result.instances.size()) - first;
            if (count != 0u)
                result.draws.push_back({ &item, first, count });
        }
    }
    return result;
}

bool EnsureMotionBuffer(IDevice& device, BufferHandle& buffer, uint32_t& capacity, uint32_t count, uint32_t stride,
                        BufferType type, ResourceUsage usage, ResourceState state, const char* name)
{
    if (buffer.IsValid() && capacity >= count)
        return true;
    if (buffer.IsValid())
        device.DestroyBuffer(buffer);
    capacity = std::max({ 16u, count, capacity * 2u });
    BufferDesc desc{};
    desc.byteSize     = static_cast<uint64_t>(capacity) * stride;
    desc.stride       = stride;
    desc.type         = type;
    desc.usage        = usage;
    desc.access       = MemoryAccess::CpuWrite;
    desc.initialState = state;
    desc.debugName    = name;
    buffer = device.CreateBuffer(desc);
    if (!buffer.IsValid())
        capacity = 0u;
    return buffer.IsValid();
}

bool NeedsFirstInstanceConstant(IDevice& device)
{
    return device.GetShaderTargetProfile() != assets::ShaderTargetProfile::Vulkan_SPIRV;
}

bool UploadMotion(IDevice& device, TaaViewState& view, const MotionDraws& motion)
{
    TaaViewState::MotionBuffers& buffers =
        view.motionBuffers[device.GetGpuTimestampFrameId() % TaaViewState::kMotionBufferFrames];
    if (!EnsureMotionBuffer(device, buffers.instances, buffers.instanceCapacity,
                            static_cast<uint32_t>(motion.instances.size()), sizeof(MotionInstance), BufferType::Structured,
                            ResourceUsage::ShaderResource, ResourceState::ShaderRead, "ForwardTaa_MotionInstances"))
        return false;
    device.UploadBufferData(buffers.instances, motion.instances.data(), motion.instances.size() * sizeof(MotionInstance));
    if (!NeedsFirstInstanceConstant(device))
        return true;
    if (!EnsureMotionBuffer(device, buffers.draws, buffers.drawCapacity, static_cast<uint32_t>(motion.draws.size()),
                            kConstantBufferAlignment, BufferType::Constant, ResourceUsage::ConstantBuffer,
                            ResourceState::ConstantBuffer, "ForwardTaa_MotionDraws"))
        return false;
    std::vector<uint8_t> bytes(motion.draws.size() * kConstantBufferAlignment, 0u);
    for (size_t i = 0u; i < motion.draws.size(); ++i)
        std::memcpy(bytes.data() + i * kConstantBufferAlignment, &motion.draws[i].first, sizeof(uint32_t));
    device.UploadBufferData(buffers.draws, bytes.data(), bytes.size());
    return true;
}

PipelineHandle MotionPipeline(IDevice& device, TaaGpuResources& res, uint32_t stride, bool skinned,
                              const RasterizerState& material)
{
    const uint64_t key = (static_cast<uint64_t>(material.frontFace) << 48u) |
                         (static_cast<uint64_t>(material.cullMode) << 40u) |
                         (static_cast<uint64_t>(skinned) << 32u) | stride;
    if (const auto it = res.motionPipelines.find(key); it != res.motionPipelines.end())
        return it->second;
    PipelineDesc desc{};
    const ShaderHandle vs = skinned ? res.motionSkinnedVertexShader : res.motionVertexShader;
    PipelineHandle pipeline;
    if (vs.IsValid() && res.motionPixelShader.IsValid())
    {
        desc.shaderStages.push_back({ vs, ShaderStageMask::Vertex });
        desc.shaderStages.push_back({ res.motionPixelShader, ShaderStageMask::Fragment });
        desc.vertexLayout.bindings.push_back(VertexBinding{ 0u, stride, VertexInputRate::PerVertex });
        desc.vertexLayout.attributes.push_back(VertexAttribute{ VertexSemantic::Position, Format::RGB32_FLOAT, 0u, 0u });
        if (skinned)
        {
            desc.vertexLayout.attributes.push_back(VertexAttribute{
                VertexSemantic::BoneWeight, Format::RGBA32_FLOAT, 0u, stride - kSkinStreamBytes });
            desc.vertexLayout.attributes.push_back(VertexAttribute{
                VertexSemantic::BoneIndex, Format::RGBA32_UINT, 0u, stride - kSkinStreamBytes + 16u });
        }
        desc.topology                 = PrimitiveTopology::TriangleList;
        desc.colorFormat              = DepthHistory() ? Format::RGBA16_FLOAT : Format::RG16_FLOAT;
        desc.depthFormat              = kSceneDepthFormat;
        desc.sampleCount              = 1u;
        desc.rasterizer.cullMode      = material.cullMode;
        desc.rasterizer.frontFace     = material.frontFace;
        desc.depthStencil.depthEnable = true;
        desc.depthStencil.depthWrite  = false;
        desc.depthStencil.depthFunc   = DepthFunc::LessEqual;
        desc.debugName                = skinned ? "ForwardTaaMotionSkinned_Pipeline" : "ForwardTaaMotion_Pipeline";
        pipeline = device.CreatePipeline(desc);
    }
    res.motionPipelines.emplace(key, pipeline);   // also a failure: not tried every frame
    return pipeline;
}

void DrawMotion(ICommandList& cmd, IDevice& device, TaaGpuResources& res, const TaaViewState& view,
                const MotionDraws& motion, const MaterialSystem* materials, BufferHandle perFrame, BufferHandle constants)
{
    const TaaViewState::MotionBuffers& buffers =
        view.motionBuffers[device.GetGpuTimestampFrameId() % TaaViewState::kMotionBufferFrames];
    const bool firstInstanceConstant = NeedsFirstInstanceConstant(device);
    PipelineHandle bound;
    for (size_t i = 0u; i < motion.draws.size(); ++i)
    {
        const MotionDraws::Draw& draw = motion.draws[i];
        const DrawItem& item = *draw.item;
        const bool skinned = item.boneBuffer.IsValid() && item.gpuVertexStride >= 12u + kSkinStreamBytes;
        const MaterialRuntimeDesc* material =
            materials ? MaterialRuntimeBridge::GetRuntimeDesc(*materials, item.material) : nullptr;
        RasterizerState rasterizer{};
        rasterizer.cullMode = CullMode::None;
        if (material)
            rasterizer = material->rasterizer;
        if (item.flipFrontFace)
            rasterizer.frontFace = Opposite(rasterizer.frontFace);
        const PipelineHandle pipeline = MotionPipeline(device, res, item.gpuVertexStride, skinned, rasterizer);
        if (!pipeline.IsValid())
            continue;
        if (pipeline != bound)
        {
            cmd.SetPipeline(pipeline);
            cmd.SetConstantBuffer(CBSlots::PerFrame, perFrame, ShaderStageMask::Vertex);
            cmd.SetConstantBuffer(CBSlots::PerPass, constants, ShaderStageMask::Vertex);
            cmd.SetShaderResource(BufSRVSlots::ObjectConstants, buffers.instances, ShaderStageMask::Vertex);
            bound = pipeline;
        }
        if (skinned)
            cmd.SetShaderResource(BufSRVSlots::BonePalette, item.boneBuffer, ShaderStageMask::Vertex);
        if (firstInstanceConstant)
            cmd.SetConstantBufferRange(CBSlots::PerObject,
                BufferBinding{ buffers.draws, static_cast<uint32_t>(i) * kConstantBufferAlignment, kConstantBufferAlignment },
                ShaderStageMask::Vertex);
        cmd.SetVertexBuffer(0u, item.gpuVertexBuffer, 0u);
        cmd.SetIndexBuffer(item.gpuIndexBuffer, true, 0u);
        cmd.DrawIndexed(item.gpuIndexCount, draw.count, 0u, 0, firstInstanceConstant ? 0u : draw.first);
    }
}

BufferHandle NextConstants(IDevice& device, TaaGpuResources& res, const TaaConstants& constants)
{
    if (res.constants.empty())
    {
        res.constants.resize(kConstantCopies);
        for (BufferHandle& cb : res.constants)
        {
            BufferDesc desc{};
            desc.byteSize     = kConstantBufferAlignment;
            desc.type         = BufferType::Constant;
            desc.usage        = ResourceUsage::ConstantBuffer | ResourceUsage::CopyDest;
            desc.access       = MemoryAccess::CpuWrite;
            desc.initialState = ResourceState::ConstantBuffer;
            desc.debugName    = "ForwardTaa_PerPassCB";
            cb = device.CreateBuffer(desc);
        }
    }
    res.constantIndex = (res.constantIndex + 1u) % kConstantCopies;
    const BufferHandle cb = res.constants[res.constantIndex];
    if (cb.IsValid())
        device.UploadBufferData(cb, &constants, sizeof(constants));
    return cb;
}

// Halton sequence, index from 1.
float Halton(uint32_t index, uint32_t base) noexcept
{
    float result = 0.0f;
    float fraction = 1.0f / static_cast<float>(base);
    while (index > 0u)
    {
        result += static_cast<float>(index % base) * fraction;
        index /= base;
        fraction /= static_cast<float>(base);
    }
    return result;
}

class TaaExtractionStep final : public ISceneExtractionStep
{
public:
    explicit TaaExtractionStep(std::shared_ptr<TaaGpuResources> resources)
        : m_resources(std::move(resources)) {}

    std::string_view GetName() const noexcept override { return "forward.taa.extract"; }

    void Extract(const SceneExtractionContext& ctx) const override
    {
        auto& frame = ctx.GetOrCreateFrameData<TaaFrameData>(kTaaFrameDataName);
        frame = TaaFrameData{};
        TaaGpuResources* res = m_resources.get();
        if (!res || !res->device)
            return;
        IDevice& device = *res->device;
        if (!res->Wanted())
        {
            // Off: the histories go back, so an unused mode costs nothing.
            for (auto& [key, view] : res->views)
                if (view)
                    ReleaseView(device, *view);
            res->views.clear();
            return;
        }
        for (auto it = res->views.begin(); it != res->views.end();)
        {
            if (it->second && ++it->second->idleExtractions > kViewIdleExtractions)
            {
                ReleaseView(device, *it->second);
                it = res->views.erase(it);
            }
            else
                ++it;
        }
        // Main scene and game views only (they allow the depth prepass);
        // previews, captures and probe bakes keep a stable projection.
        if (!ctx.view || !ctx.view->enableDepthPrepass || !EnsureTaaResources(device, *res))
            return;
        std::shared_ptr<TaaViewState>& slot = res->views[ctx.view->sceneOutputRT.value];
        if (!slot)
            slot = std::make_shared<TaaViewState>();
        slot->idleExtractions = 0u;
        slot->currentKnown = false;
        frame.view = slot;
    }

private:
    std::shared_ptr<TaaGpuResources> m_resources;
};

class TaaFrameConstantsContributor final : public IFrameConstantsContributor
{
public:
    explicit TaaFrameConstantsContributor(std::shared_ptr<TaaGpuResources> resources)
        : m_resources(std::move(resources)) {}

    std::string_view GetName() const noexcept override { return "krom-forward-taa-constants"; }

    void Contribute(const FrameConstantsContributionContext& ctx, FrameConstants& fc) const override
    {
        const TaaGpuResources* res = m_resources.get();
        if (!res || !res->Wanted() || !res->Ready() || ctx.viewportWidth == 0u || ctx.viewportHeight == 0u)
            return;
        const auto* frame = ctx.GetFrameData<TaaFrameData>();
        if (!frame || !frame->view)
            return;
        TaaViewState& view = *frame->view;

        math::Mat4 projection = ctx.projectionClipSpaceAdjustment * ctx.view.projection;
        const math::Mat4 viewProj = projection * ctx.view.view;
        std::memcpy(view.currentViewProj, viewProj.Data(), sizeof(view.currentViewProj));
        view.currentKnown = true;

        // Offset inside the pixel (+-0.5), as a shift of the clip position: x += offset * w.
        const uint32_t sample = view.jitterIndex++ % kJitterSamples + 1u;
        const float offsetX = (Halton(sample, 2u) - 0.5f) * 2.0f / static_cast<float>(ctx.viewportWidth);
        const float offsetY = (Halton(sample, 3u) - 0.5f) * 2.0f / static_cast<float>(ctx.viewportHeight);
        for (int column = 0; column < 4; ++column)
        {
            projection.m[column][0] += offsetX * projection.m[column][3];
            projection.m[column][1] += offsetY * projection.m[column][3];
        }
        const math::Mat4 shifted = projection * ctx.view.view;
        std::memcpy(fc.projMatrix, projection.Data(), sizeof(fc.projMatrix));
        std::memcpy(fc.viewProjMatrix, shifted.Data(), sizeof(fc.viewProjMatrix));
        std::memcpy(fc.invViewProjMatrix, shifted.Inverse().Data(), sizeof(fc.invViewProjMatrix));
    }

private:
    std::shared_ptr<TaaGpuResources> m_resources;
};

} // namespace

const char* TaaResolvePixelShaderHlsl() noexcept { return kResolvePsHlsl; }
const char* TaaCopyPixelShaderHlsl() noexcept { return kCopyPsHlsl; }
const char* TaaMotionVertexShaderHlsl() noexcept { return kMotionVsHlsl; }
const char* TaaMotionPixelShaderHlsl() noexcept { return kMotionPsHlsl; }

const float* TaaMotionTracker::Track(EntityID entity, const float* world)
{
    const size_t index = entity.Index();
    if (!entity.IsValid() || !world)
        return nullptr;
    if (index >= m_entries.size())
        m_entries.resize(std::max(index + 1u, m_entries.size() * 2u));
    Entry& entry = m_entries[index];
    if (entry.entity == entity.value && entry.frame == m_frame)
        return entry.moved ? entry.previous : nullptr;
    entry.moved = entry.entity == entity.value && entry.frame + 1u == m_frame &&
                  std::memcmp(entry.world, world, sizeof(entry.world)) != 0;
    if (entry.moved)
        std::memcpy(entry.previous, entry.world, sizeof(entry.previous));
    std::memcpy(entry.world, world, sizeof(entry.world));
    entry.entity = entity.value;
    entry.frame = m_frame;
    return entry.moved ? entry.previous : nullptr;
}

const float* TaaMotionTracker::LastWorld(EntityID entity) const noexcept
{
    const size_t index = entity.Index();
    if (!entity.IsValid() || index >= m_entries.size())
        return nullptr;
    const Entry& entry = m_entries[index];
    return entry.entity == entity.value && entry.frame == m_frame ? entry.world : nullptr;
}

uint64_t TaaPrepassItemKey(const DrawItem& item) noexcept
{
    uint64_t h = 1469598103934665603ull;
    const auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ull; h ^= h >> 29u; };
    mix(item.material.value);
    mix(item.firstInstance);
    mix(item.instanceCount);
    mix(item.cbOffset);
    mix(item.entity.value);
    mix(item.submeshIndex);
    return h;
}

TaaViewState* TaaPrepassMotionView(const FrameGraphRuntimeBindings& bindings) noexcept
{
    const auto* frame = bindings.scene.frameData.GetFrameData<TaaFrameData>();
    return frame && frame->view && frame->view->prepassMotionActive ? frame->view.get() : nullptr;
}

bool BeginTaaPrepassMotion(ICommandList& cmd, IDevice& device, TaaGpuResources& res,
                           const FrameGraphRuntimeBindings& bindings, RenderTargetHandle sceneTarget,
                           uint32_t width, uint32_t height, uint32_t samples, bool late)
{
    const auto* frame = bindings.scene.frameData.GetFrameData<TaaFrameData>();
    if (!frame || !frame->view)
        return false;
    TaaViewState& view = *frame->view;
    ShaderRuntime* shaderRuntime = bindings.material.shaderRuntime;
    const RenderQueue* queue = bindings.scene.renderQueue;
    if (late)
    {
        if (!view.prepassMotionActive)
            return false;
    }
    else
    {
        view.prepassMotionActive = false;
        view.prepassCovered.clear();
        // Only while objects move: a still scene keeps the depth-only prepass.
        if (!view.movedLastFrame || !view.currentKnown || !res.Ready() || !res.motionPixelShader.IsValid() ||
            !res.noMotionPixelShader.IsValid() || !sceneTarget.IsValid() || !shaderRuntime || !queue ||
            !bindings.resources.perObjectStructured.IsValid() || queue->instanceObjectConstants.empty() ||
            device.GetShaderTargetProfile() != assets::ShaderTargetProfile::Vulkan_SPIRV ||
            (samples > 1u ? !res.resolvePrepassMsPipeline.IsValid() : !res.resolvePrepassPipeline.IsValid()))
            return false;

        if (!view.prepassMotion.IsValid() || view.prepassMotionWidth != width ||
            view.prepassMotionHeight != height || view.prepassMotionSamples != samples)
        {
            if (view.prepassMotion.IsValid())
                device.DestroyRenderTarget(view.prepassMotion);
            RenderTargetDesc desc{};
            desc.width = width;
            desc.height = height;
            desc.colorFormat = Format::RG16_FLOAT;
            desc.sampleCount = std::max(samples, 1u);
            desc.hasDepth = false;
            desc.hasColor = true;
            desc.debugName = "ForwardTaa_PrepassMotion";
            view.prepassMotion = device.CreateRenderTarget(desc);
            view.prepassMotionWidth = width;
            view.prepassMotionHeight = height;
            view.prepassMotionSamples = samples;
            if (!view.prepassMotion.IsValid())
            {
                view.prepassMotionWidth = view.prepassMotionHeight = view.prepassMotionSamples = 0u;
                return false;
            }
        }

        // The last world matrix of every per-object entry, in the order of the
        // frame's list (pbr_lit.vs.hlsl reads it by entityId.y). Entries not drawn
        // in the last frame keep this frame's matrix: camera motion only.
        const auto& entries = queue->instanceObjectConstants;
        std::vector<float> previous(entries.size() * 16u);
        for (size_t i = 0u; i < entries.size(); ++i)
        {
            const float* last = i < queue->instanceEntities.size() ? view.tracker.LastWorld(queue->instanceEntities[i])
                                                                   : nullptr;
            std::memcpy(&previous[i * 16u], last ? last : entries[i].worldMatrix, 16u * sizeof(float));
        }
        const uint32_t ring = device.GetGpuTimestampFrameId() % TaaViewState::kMotionBufferFrames;
        BufferHandle& buffer = view.previousWorld[ring];
        uint32_t& capacity = view.previousWorldCapacity[ring];
        if (!buffer.IsValid() || capacity < entries.size())
        {
            if (buffer.IsValid())
                device.DestroyBuffer(buffer);
            capacity = std::max({ 64u, static_cast<uint32_t>(entries.size()), capacity * 2u });
            BufferDesc desc{};
            desc.byteSize     = static_cast<uint64_t>(capacity) * 16u * sizeof(float);
            desc.stride       = 16u * sizeof(float);
            desc.type         = BufferType::Structured;
            desc.usage        = ResourceUsage::ShaderResource;
            desc.access       = MemoryAccess::CpuWrite;
            desc.initialState = ResourceState::ShaderRead;
            desc.debugName    = "ForwardTaa_PreviousWorld";
            buffer = device.CreateBuffer(desc);
            if (!buffer.IsValid())
            {
                capacity = 0u;
                return false;
            }
        }
        device.UploadBufferData(buffer, previous.data(), previous.size() * sizeof(float));
        view.previousWorldIndex = ring;

        TaaConstants constants{};
        std::memcpy(constants.currentViewProj, view.currentViewProj, sizeof(constants.currentViewProj));
        std::memcpy(constants.previousViewProj, view.previousViewProj, sizeof(constants.previousViewProj));
        view.prepassConstants = NextConstants(device, res, constants);
        if (!view.prepassConstants.IsValid())
            return false;
        view.prepassMotionActive = true;
    }

    // The graph opened a depth-only pass (and cleared the depth): continue the
    // depth in a pass that also has the motion target.
    cmd.EndRenderPass();
    const TextureHandle motionTex = device.GetRenderTargetColorTexture(view.prepassMotion);
    cmd.TransitionResource(motionTex, ResourceState::Unknown, ResourceState::RenderTarget);
    ICommandList::RenderPassBeginInfo rp{};
    rp.renderTarget = view.prepassMotion;
    rp.depthTarget = sceneTarget;
    rp.clearColor = !late;
    for (float& channel : rp.colorClear.color)
        channel = 1000.0f;   // no object motion
    rp.clearDepth = false;
    cmd.BeginRenderPass(rp);
    cmd.SetViewport(0.f, 0.f, static_cast<float>(width), static_cast<float>(height), 0.f, 1.f);
    cmd.SetScissor(0, 0, width, height);
    cmd.SetConstantBuffer(CBSlots::PerPass, view.prepassConstants, ShaderStageMask::Vertex);
    cmd.SetShaderResource(kPreviousWorldSlot, view.previousWorld[view.previousWorldIndex], ShaderStageMask::Vertex);
    shaderRuntime->SetPrepassMotion(res.motionPixelShader, late ? res.noMotionPixelShader : ShaderHandle{});
    return true;
}

void EndTaaPrepassMotion(ICommandList& cmd, IDevice& device, const FrameGraphRuntimeBindings& bindings,
                         RenderTargetHandle sceneTarget, uint32_t width, uint32_t height)
{
    TaaViewState* view = TaaPrepassMotionView(bindings);
    if (bindings.material.shaderRuntime)
        bindings.material.shaderRuntime->SetPrepassMotion({}, {});
    cmd.EndRenderPass();
    if (view)
        cmd.TransitionResource(device.GetRenderTargetColorTexture(view->prepassMotion),
                               ResourceState::Unknown, ResourceState::ShaderRead);
    // Back to the depth-only pass the graph ends.
    ICommandList::RenderPassBeginInfo rp{};
    rp.renderTarget = sceneTarget;
    rp.depthOnly = true;
    rp.clearColor = false;
    rp.clearDepth = false;
    cmd.BeginRenderPass(rp);
    cmd.SetViewport(0.f, 0.f, static_cast<float>(width), static_cast<float>(height), 0.f, 1.f);
    cmd.SetScissor(0, 0, width, height);
}

bool EnsureTaaResources(IDevice& device, TaaGpuResources& res)
{
    if (res.attempted)
        return res.Ready();
    res.attempted = true;
    const assets::ShaderTargetProfile target = ShaderCompiler::ResolveTargetProfile(device);
    res.vertexShader = CompileTaaShader(device, target, assets::ShaderStage::Vertex, kFullscreenVsHlsl, "ForwardTaaVS");
    res.resolveShader = CompileTaaShader(device, target, assets::ShaderStage::Fragment, kResolvePsHlsl, "ForwardTaaResolvePS");
    res.copyShader = CompileTaaShader(device, target, assets::ShaderStage::Fragment, kCopyPsHlsl, "ForwardTaaCopyPS");
    // Without these, moved objects only lose their motion (DrawMotion skips them).
    res.motionVertexShader = CompileTaaShader(device, target, assets::ShaderStage::Vertex, kMotionVsHlsl, "ForwardTaaMotionVS");
    res.motionSkinnedVertexShader = CompileTaaShader(device, target, assets::ShaderStage::Vertex, kMotionVsHlsl,
                                                     "ForwardTaaMotionSkinnedVS", "KROM_SKINNED");
    res.motionPixelShader = CompileTaaShader(device, target, assets::ShaderStage::Fragment, kMotionPsHlsl, "ForwardTaaMotionPS");
    // Motion from the depth prepass (Vulkan only, see BeginTaaPrepassMotion).
    // Extended motion needs four channels. Use the existing moved-object
    // draw path on both backends and keep the shared RG prepass unchanged.
    if (DepthHistory())
        Debug::Log("TAA: previous depth enabled, debug view %d", MotionDebug());
    if (!DepthHistory() && target == assets::ShaderTargetProfile::Vulkan_SPIRV)
    {
        res.noMotionPixelShader = CompileTaaShader(device, target, assets::ShaderStage::Fragment, kNoMotionPsHlsl,
                                                   "ForwardTaaNoMotionPS");
        res.resolvePrepassShader = CompileTaaShader(device, target, assets::ShaderStage::Fragment, kResolvePsHlsl,
                                                    "ForwardTaaResolvePrepassPS", "TAA_PREPASS_MOTION 1");
        res.resolvePrepassMsShader = CompileTaaShader(device, target, assets::ShaderStage::Fragment, kResolvePsHlsl,
                                                      "ForwardTaaResolvePrepassMsPS", "TAA_PREPASS_MOTION_MS 1");
    }
    if (res.vertexShader.IsValid() && res.resolveShader.IsValid() && res.copyShader.IsValid())
    {
        res.resolvePipeline = CreateFullscreenPipeline(device, res.vertexShader, res.resolveShader,
                                                       Format::Unknown, "ForwardTaaResolve_Pipeline");
        if (res.resolvePrepassShader.IsValid())
            res.resolvePrepassPipeline = CreateFullscreenPipeline(device, res.vertexShader, res.resolvePrepassShader,
                                                                  Format::Unknown, "ForwardTaaResolvePrepass_Pipeline");
        if (res.resolvePrepassMsShader.IsValid())
            res.resolvePrepassMsPipeline = CreateFullscreenPipeline(device, res.vertexShader, res.resolvePrepassMsShader,
                                                                    Format::Unknown, "ForwardTaaResolvePrepassMs_Pipeline");
        // The scene colour is a render target with D24S8 attached; the
        // pipeline depth format must match it (Vulkan VUID-08914).
        res.copyPipeline = CreateFullscreenPipeline(device, res.vertexShader, res.copyShader,
                                                    kSceneDepthFormat, "ForwardTaaCopy_Pipeline");
    }
    if (!res.Ready())
    {
        Debug::LogError("ForwardTaa.cpp: shaders or pipelines failed, TAA stays off");
        return false;
    }
    return true;
}

void DestroyTaaResources(IDevice& device, TaaGpuResources& res)
{
    for (auto& [key, view] : res.views)
        if (view)
            ReleaseView(device, *view);
    res.views.clear();
    for (BufferHandle& cb : res.constants)
        if (cb.IsValid())
            device.DestroyBuffer(cb);
    res.constants.clear();
    for (auto& [key, pipeline] : res.motionPipelines)
        if (pipeline.IsValid())
            device.DestroyPipeline(pipeline);
    res.motionPipelines.clear();
    for (PipelineHandle* pipeline : { &res.resolvePipeline, &res.copyPipeline })
        if (pipeline->IsValid()) { device.DestroyPipeline(*pipeline); *pipeline = {}; }
    for (ShaderHandle* shader : { &res.vertexShader, &res.resolveShader, &res.copyShader, &res.motionVertexShader,
                                   &res.motionSkinnedVertexShader, &res.motionPixelShader })
        if (shader->IsValid()) { device.DestroyShader(*shader); *shader = {}; }
    res.attempted = false;
}

SceneExtractionStepPtr CreateTaaExtractionStep(std::shared_ptr<TaaGpuResources> resources)
{
    return std::make_shared<TaaExtractionStep>(std::move(resources));
}

FrameConstantsContributorPtr CreateTaaFrameConstantsContributor(std::shared_ptr<TaaGpuResources> resources)
{
    return std::make_shared<TaaFrameConstantsContributor>(std::move(resources));
}

void ExecuteTaa(const rendergraph::RGExecContext& ec, TaaGpuResources& res,
                const FrameGraphRuntimeBindings& bindings,
                rendergraph::RGResourceID source, rendergraph::RGResourceID hdrSceneColor,
                uint32_t width, uint32_t height)
{
    if (!ec.cmd || !ec.device || !res.Ready() || !bindings.resources.perFrameCB.IsValid())
        return;
    const auto* frame = bindings.scene.frameData.GetFrameData<TaaFrameData>();
    if (!frame || !frame->view || !frame->view->currentKnown)
        return;
    TaaViewState& view = *frame->view;
    IDevice& device = *ec.device;
    ICommandList& cmd = *ec.cmd;

    const TextureHandle sourceTex = ec.GetTexture(source);
    const RenderTargetHandle sourceRT = ec.GetRenderTarget(source);
    const RenderTargetHandle hdrRT = ec.GetRenderTarget(hdrSceneColor);
    const TextureHandle depth = hdrRT.IsValid() ? device.GetRenderTargetDepthTexture(hdrRT) : TextureHandle::Invalid();
    if (!sourceTex.IsValid() || !sourceRT.IsValid() || !depth.IsValid() || !EnsureViewTargets(device, view, width, height))
        return;

    const uint32_t last = view.parity;
    const uint32_t next = view.parity ^ 1u;
    const TextureHandle lastTex = device.GetRenderTargetColorTexture(view.history[last]);
    const TextureHandle nextTex = device.GetRenderTargetColorTexture(view.history[next]);

    TaaConstants constants{};
    std::memcpy(constants.currentViewProj, view.currentViewProj, sizeof(constants.currentViewProj));
    std::memcpy(constants.previousViewProj, view.previousViewProj, sizeof(constants.previousViewProj));
    constants.historyValid = view.historyValid ? 1.0f : 0.0f;
    const MotionDraws motionDraws = CollectMotion(view, bindings.scene.renderQueue);
    const bool motionReady = !motionDraws.draws.empty() && UploadMotion(device, view, motionDraws);
    constants.motionWritten = motionReady ? 1.0f : 0.0f;
    const BufferHandle cb = NextConstants(device, res, constants);
    if (!cb.IsValid())
        return;
    const TextureHandle motionTex = device.GetRenderTargetColorTexture(view.motion);

    const auto beginPass = [&](RenderTargetHandle target)
    {
        ICommandList::RenderPassBeginInfo rp{};
        rp.renderTarget = target;
        if (DepthHistory() && target == view.history[next])
        {
            rp.extraColorTargets[0] = view.depthHistory[next];
            rp.extraColorTargetCount = 1u;
        }
        rp.clearColor = false;   // every pixel is written
        rp.clearDepth = false;
        cmd.BeginRenderPass(rp);
        cmd.SetViewport(0.f, 0.f, static_cast<float>(width), static_cast<float>(height), 0.f, 1.f);
        cmd.SetScissor(0, 0, width, height);
    };
    const auto unbind = [&]
    {
        for (uint32_t slot : { TexSlots::PassSRV0, TexSlots::PassSRV1, TexSlots::PassSRV2, TexSlots::HistoryBuffer })
            cmd.SetShaderResource(slot, TextureHandle::Invalid(), ShaderStageMask::Fragment);
    };

    // Resolve into the other history target. The graph left the scene colour
    // as render target (this pass is declared as its writer); it is read here
    // and written again below. Barriers come before the render pass (Vulkan),
    // textures are bound again inside it (DX11 unbinds them when a pass opens).
    if (motionReady)
    {
        cmd.TransitionResource(motionTex, ResourceState::Unknown, ResourceState::RenderTarget);
        ICommandList::RenderPassBeginInfo rp{};
        rp.renderTarget = view.motion;
        rp.depthTarget = hdrRT;
        rp.readOnlyDepth = true;
        rp.clearColor = true;
        for (float& channel : rp.colorClear.color)
            channel = 1000.0f;   // no object motion
        rp.clearDepth = false;
        cmd.BeginRenderPass(rp);
        cmd.SetViewport(0.f, 0.f, static_cast<float>(width), static_cast<float>(height), 0.f, 1.f);
        cmd.SetScissor(0, 0, width, height);
        DrawMotion(cmd, device, res, view, motionDraws, bindings.material.materials,
                   bindings.resources.perFrameCB, cb);
        cmd.EndRenderPass();
    }
    cmd.TransitionResource(depth, ResourceState::Unknown, ResourceState::ShaderRead);
    cmd.TransitionResource(motionTex, ResourceState::Unknown, ResourceState::ShaderRead);
    cmd.TransitionResource(sourceTex, ResourceState::Unknown, ResourceState::ShaderRead);
    cmd.TransitionResource(lastTex, ResourceState::Unknown, ResourceState::ShaderRead);
    // The prepass wrote the motion of the instanced draws (BeginTaaPrepassMotion).
    const bool prepassMotion = view.prepassMotionActive && view.prepassMotion.IsValid();
    const TextureHandle prepassMotionTex = prepassMotion ? device.GetRenderTargetColorTexture(view.prepassMotion)
                                                         : TextureHandle::Invalid();
    const PipelineHandle resolvePipeline = !prepassMotion ? res.resolvePipeline
        : view.prepassMotionSamples > 1u ? res.resolvePrepassMsPipeline : res.resolvePrepassPipeline;
    TextureHandle oldDepth{};
    if (DepthHistory())
    {
        oldDepth = device.GetRenderTargetColorTexture(view.depthHistory[last]);
        cmd.TransitionResource(oldDepth, ResourceState::Unknown, ResourceState::ShaderRead);
        cmd.TransitionResource(device.GetRenderTargetColorTexture(view.depthHistory[next]),
                               ResourceState::Unknown, ResourceState::RenderTarget);
    }
    const auto bindResolveInputs = [&]
    {
        cmd.SetShaderResource(TexSlots::PassSRV0, depth, ShaderStageMask::Fragment);
        cmd.SetShaderResource(TexSlots::PassSRV1, sourceTex, ShaderStageMask::Fragment);
        cmd.SetShaderResource(TexSlots::PassSRV2, lastTex, ShaderStageMask::Fragment);
        cmd.SetShaderResource(TexSlots::HistoryBuffer, motionTex, ShaderStageMask::Fragment);
        if (DepthHistory())
            cmd.SetShaderResource(TexSlots::BloomTexture, oldDepth, ShaderStageMask::Fragment);
        if (prepassMotion)
            cmd.SetShaderResource(TexSlots::BloomTexture, prepassMotionTex, ShaderStageMask::Fragment);
    };
    bindResolveInputs();
    beginPass(view.history[next]);
    cmd.SetPipeline(resolvePipeline);
    cmd.SetConstantBuffer(CBSlots::PerFrame, bindings.resources.perFrameCB, ShaderStageMask::Vertex | ShaderStageMask::Fragment);
    cmd.SetConstantBuffer(CBSlots::PerPass, cb, ShaderStageMask::Fragment);
    bindResolveInputs();
    cmd.SetSampler(SamplerSlots::LinearClamp, SamplerSlots::LinearClamp, ShaderStageMask::Fragment);
    cmd.Draw(3u, 1u, 0u, 0u);
    unbind();
    if (prepassMotion || DepthHistory())
        cmd.SetShaderResource(TexSlots::BloomTexture, TextureHandle::Invalid(), ShaderStageMask::Fragment);
    cmd.EndRenderPass();

    // Back into the scene colour, which bloom and tonemap read.
    cmd.TransitionResource(nextTex, ResourceState::Unknown, ResourceState::ShaderRead);
    cmd.TransitionResource(depth, ResourceState::Unknown, ResourceState::DepthWrite);
    cmd.TransitionResource(sourceTex, ResourceState::Unknown, ResourceState::RenderTarget);
    cmd.SetShaderResource(TexSlots::PassSRV0, nextTex, ShaderStageMask::Fragment);
    beginPass(sourceRT);
    cmd.SetPipeline(res.copyPipeline);
    cmd.SetShaderResource(TexSlots::PassSRV0, nextTex, ShaderStageMask::Fragment);
    cmd.Draw(3u, 1u, 0u, 0u);
    unbind();
    cmd.EndRenderPass();

    view.parity = next;
    view.prepassMotionActive = false;   // the next prepass decides again
    std::memcpy(view.previousViewProj, view.currentViewProj, sizeof(view.previousViewProj));
    view.historyValid = true;
}

} // namespace engine::renderer::addons::forward
