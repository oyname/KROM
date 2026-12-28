#include <cstdlib>
#include <cstring>
#include "SsrPass.hpp"
#ifdef KROM_SSR_RAYS
#include "addons/surface_cache/SurfaceCacheGather.hpp"
#include "addons/surface_cache/SurfaceCachePass.hpp"
#endif
#include "renderer/StandardFrameResources.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "assets/AssetRegistry.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "renderer/RenderRuntimeFrameBindings.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "rendergraph/CompiledFrame.hpp"
#include "core/Debug.hpp"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <string>

namespace engine::renderer::addons::ssr {

namespace {

constexpr std::string_view kResNormalRoughness   = "SsrNormalRoughness";
constexpr std::string_view kResSpecularWeight    = "SsrSpecularWeight";
constexpr std::string_view kResSpecularLight     = "SsrSpecularLight";
constexpr std::string_view kResNormalRoughnessMS = "SsrNormalRoughnessMS";
constexpr std::string_view kResSpecularWeightMS  = "SsrSpecularWeightMS";
constexpr std::string_view kResSpecularLightMS   = "SsrSpecularLightMS";
constexpr std::string_view kResReflection        = "SsrReflection";
constexpr std::string_view kResFiltered          = "SsrReflectionFiltered";
constexpr std::string_view kExecResolve          = "frame.ssr_resolve";
constexpr std::string_view kExecTrace            = "frame.ssr_trace";
constexpr std::string_view kExecFilter           = "frame.ssr_filter";
constexpr std::string_view kExecComposite        = "frame.ssr_composite";
constexpr std::string_view kExecCopy             = "frame.ssr_copy";
constexpr Format kInputFormat = Format::RGBA16_FLOAT;

// ─── HLSL ────────────────────────────────────────────────────────────────────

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

// PerFrame layout (FrameConstants) plus the SSR block and shared helpers.
constexpr const char* kCommonHlsl = R"(
#ifdef KROM_SSR_RAY
#define KROM_BVH_REFLECTION
#define SC_WITH_ENVIRONMENT
#include "scene_bvh_trace.hlsl"
#include "surface_cache_common.hlsl"
#else
struct GpuLightData
{
    float4 positionWS;
    float4 directionWS;
    float4 colorIntensity;
    float4 params;
};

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

#endif

// SSR add-on block (krom-ssr, featureParams slot 7, see kSsrFrameParameterBlock).
#define ssrMaxDistance  (featureParams[7].x)
#define ssrThickness    (featureParams[7].y)
#define ssrMaxRoughness (featureParams[7].z)
#define ssrIntensity    (featureParams[7].w)

struct PSInput { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };

// Valid flag (w) of a normal whose surface is not the one in the scene depth.
#define KROM_SSR_OTHER_DEPTH 0.625f
bool HasOwnDepth(float4 nr) { return nr.w > 0.75f; }
// Reflections fade out towards the roughness limit. The ray mode traces nothing
// where less than one percent is left.
bool ReflectsVisibly(float roughness)
{
    const float fade = 1.0f - smoothstep(ssrMaxRoughness * 0.6f, ssrMaxRoughness, roughness);
    return fade * ssrIntensity >= 0.01f;
}

// Inverse of KromOctEncode (shaders/pbr_ssr_output.hlsl).
float3 OctDecode(float2 e)
{
    float3 n = float3(e, 1.0f - abs(e.x) - abs(e.y));
    const float t = saturate(-n.z);
    n.xy += float2(n.x >= 0.0f ? -t : t, n.y >= 0.0f ? -t : t);
    return normalize(n);
}

float3 WorldFromDepth(float2 uv, float depth)
{
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    const float4 h = mul(invViewProjMatrix, float4(ndc, depth, 1.0f));
    return h.xyz / max(abs(h.w), 1e-6f);
}

float Luminance(float3 c) { return dot(c, float3(0.2126f, 0.7152f, 0.0722f)); }

// Distance along the camera forward axis.
float ViewDepth(float3 positionWS)
{
    return dot(positionWS - cameraPositionWS.xyz, normalize(cameraForwardWS.xyz));
}

// invViewProj folded with a world axis a: dot(row, (ndc, depth, 1)) / w equals
// dot(WorldFromDepth(...), a), without reconstructing the position.
float4 InvViewProjAlong(float3 a)
{
    return invViewProjMatrix[0] * a.x + invViewProjMatrix[1] * a.y + invViewProjMatrix[2] * a.z;
}

// View depth of a depth-buffer sample at ndc: ViewDepth(WorldFromDepth(...)) with
// two dot products instead of a matrix product and a normalize.
float ViewDepthFromDepth(float2 ndc, float depth)
{
    const float3 fwd = normalize(cameraForwardWS.xyz);
    const float4 h = float4(ndc, depth, 1.0f);
    return dot(InvViewProjAlong(fwd), h) / max(abs(dot(invViewProjMatrix[3], h)), 1e-6f) -
           dot(cameraPositionWS.xyz, fwd);
}
)";

// MSAA: the opaque pass wrote multisampled inputs. Normal and roughness come
// from the first sample with data; weight and light are averaged, so an edge
// pixel gets the replacement in proportion to its covered samples. The resolved
// depth is that of sample 0: where another sample supplied the normal, w is
// KROM_SSR_OTHER_DEPTH and the pixel takes the reflection of its neighbours.
const std::string kResolvePsHlsl = std::string(kCommonHlsl) + R"(
Texture2DMS<float4> tNormalRoughnessMS : register(t8);
Texture2DMS<float4> tSpecularWeightMS  : register(t9);
Texture2DMS<float4> tSpecularLightMS   : register(t10);

struct PSOutput
{
    float4 normalRoughness : SV_Target0;
    float4 specularWeight  : SV_Target1;
    float4 specularLight   : SV_Target2;
};

PSOutput main(PSInput IN)
{
    uint width, height, samples;
    tNormalRoughnessMS.GetDimensions(width, height, samples);
    const int2 pixel = int2(IN.pos.xy);

    PSOutput o;
    o.normalRoughness = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float4 weight = 0.0f;
    float4 light = 0.0f;
    [loop]
    for (uint i = 0u; i < samples; ++i)
    {
        const float4 nr = tNormalRoughnessMS.Load(pixel, i);
        if (o.normalRoughness.w < 0.5f && nr.w > 0.5f)
            o.normalRoughness = float4(nr.xyz, i == 0u ? nr.w : KROM_SSR_OTHER_DEPTH);
        weight += tSpecularWeightMS.Load(pixel, i);
        light  += tSpecularLightMS.Load(pixel, i);
    }
    const float inv = 1.0f / max(float(samples), 1.0f);
    o.specularWeight = weight * inv;
    o.specularLight  = light * inv;
    return o;
}
)";

// Marches the reflected view ray in world space and tests it against the
// scene depth in screen space. rgb = scene colour at the hit as colour / (1 +
// luminance), times the confidence; a = confidence. Compressed like this, one ray
// that finds a very bright spot does not outweigh all others in the filter.
// Keep each raw literal below the MSVC C2026 limit. Adjacent literals preserve the shader bytes.
const std::string kTracePsHlsl = std::string(kCommonHlsl) + R"(
Texture2D<float>  tSceneDepth      : register(t8);
Texture2D<float4> tSceneColor      : register(t9);
#ifdef KROM_SSR_RAY
Texture2D<float4> tNormalRoughness : register(t11); // materials occupy t10
#include "reflection_trace.hlsl"
#else
Texture2D<float4> tNormalRoughness : register(t10);
SamplerState      sLinear          : register(s1);
#endif
SamplerState      sPoint           : register(s2);

#ifdef KROM_SSR_HIZ
// Hi-Z mode: twice the steps; runs of steps in front of everything are skipped
// with one look at the pyramid (SegmentInFront). Same result as a linear march
// with 96 steps (tests/test_hiz.cpp), but measured slower than it (Room 2,
// Vulkan: 0.35 against 0.20 ms, linear with 48 steps 0.13 ms): the rays are
// short and run close to surfaces, where the skips fail.
static const int kSteps  = 96;
static const int kMaxLeapLevel = 5;   // at most 32 steps at once
cbuffer SsrHiZ : register(b3) { HiZLayout gHiZLayout; };
KROM_BUFFER_SRV(StructuredBuffer<float2>, gHiZPyramid, 11);   // t8..t10 are the textures
#else
static const int kSteps  = 48;
#endif
static const int kRefine = 6;

// The reflected ray, prepared once per pixel. Along origin + R * t its clip
// position, view depth and height over the start plane are linear in t; the
// scene surface under a ray point needs three rows of invViewProj (w, view
// depth, height) instead of a full reconstruction. A step then costs one depth
// fetch, a divide and a few dot products instead of two matrix products.
struct SsrRay
{
    float4 clipO, clipR;       // clip position: clipO + clipR * t
    float  viewO, viewR;       // view depth of the ray point
    float  heightO, heightR;   // height of the ray point over the start plane
    float4 rowW, rowF, rowN;   // invViewProj: w, along the forward axis, along Ng
    float  camF, planeN;       // dot(camera, forward), dot(P, Ng)
};

SsrRay MakeRay(float3 origin, float3 R, float3 P, float3 Ng)
{
    const float3 fwd = normalize(cameraForwardWS.xyz);
    SsrRay r;
    r.clipO = mul(viewProjMatrix, float4(origin, 1.0f));
    r.clipR = mul(viewProjMatrix, float4(R, 0.0f));
    r.camF = dot(cameraPositionWS.xyz, fwd);
    r.viewO = dot(origin, fwd) - r.camF;
    r.viewR = dot(R, fwd);
    r.heightO = dot(origin - P, Ng);
    r.heightR = dot(R, Ng);
    r.rowW = invViewProjMatrix[3];
    r.rowF = InvViewProjAlong(fwd);
    r.rowN = InvViewProjAlong(Ng);
    r.planeN = dot(P, Ng);
    return r;
}

// Screen position of the ray point t (ndc and uv); false off screen or behind the
// camera (uv then (0, 0)).
bool RayToScreen(SsrRay r, float t, out float2 ndc, out float2 uv)
{
    const float4 clip = r.clipO + r.clipR * t;
    ndc = float2(-1.0f, 1.0f);
    uv = float2(0.0f, 0.0f);
    if (clip.w <= 1e-4f)
        return false;
    ndc = clip.xy / clip.w;
    uv = float2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
    return all(uv >= 0.0f.xx) && all(uv <= 1.0f.xx);
}

// The scene surface under the ray point t: diff = view depth of the ray point
// minus the scene's (sky = very far), and the heights over the start plane of
// the scene surface and of the ray point.
void SceneAt(SsrRay r, float t, float2 ndc, float2 uv, out float diff, out float sceneHeight, out float rayHeight)
{
    const float d = tSceneDepth.SampleLevel(sPoint, uv, 0);
    const float4 h = float4(ndc, d, 1.0f);
    const float invW = 1.0f / max(abs(dot(r.rowW, h)), 1e-6f);
    const float sceneDepth = d <= 0.0f ? 1e30f : dot(r.rowF, h) * invW - r.camF;   // reversed depth: far/sky = 0
    diff = r.viewO + r.viewR * t - sceneDepth;
    sceneHeight = dot(r.rowN, h) * invW - r.planeN;
    rayHeight = r.heightO + r.heightR * t;
}

#ifdef KROM_SSR_HIZ
// Whether the ray between t0 and t1 lies in front of every surface it passes
// over: its farthest depth (reversed: the smaller ndc depth of the two ends,
// ndc depth is monotonic along the ray) against the nearest scene depth of the
// pyramid texel covering the segment's screen rectangle. Every
// march step on the segment would then find the scene behind the ray. False when
// unsure (off screen, behind the camera): the steps then run one by one.
bool SegmentInFront(SsrRay r, float t0, float t1)
{
    const float4 c0 = r.clipO + r.clipR * t0;
    const float4 c1 = r.clipO + r.clipR * t1;
    if (c0.w <= 1e-4f || c1.w <= 1e-4f)
        return false;
    const float3 n0 = c0.xyz / c0.w;
    const float3 n1 = c1.xyz / c1.w;
    const float2 uv0 = float2(n0.x * 0.5f + 0.5f, 0.5f - n0.y * 0.5f);
    const float2 uv1 = float2(n1.x * 0.5f + 0.5f, 0.5f - n1.y * 0.5f);
    const float2 lo = min(uv0, uv1);
    const float2 hi = max(uv0, uv1);
    if (any(lo < 0.0f) || any(hi > 1.0f))
        return false;
    const float rayFar = min(n0.z, n1.z);
    const float2 size = float2(gHiZLayout.size.xy);
    const uint2 p0 = uint2(min(lo * size, size - 1.0f));
    const uint2 p1 = uint2(min(hi * size, size - 1.0f));
    // The smallest mip whose texel holds the whole rectangle: one load. Two
    // pixels a apart share a texel of mip m when a >> (m + 1) is equal, so
    // search from the mip of the extent up to one beyond (else: unsure).
    const uint extent = max(p1.x - p0.x, p1.y - p0.y);
    uint mip = extent <= 1u ? 0u : firstbithigh(extent);
    mip = min(mip, gHiZLayout.size.z - 1u);
    if (any(HiZTexelOf(p0, mip) != HiZTexelOf(p1, mip)))
    {
        if (mip + 1u >= gHiZLayout.size.z)
            return false;
        ++mip;
        if (any(HiZTexelOf(p0, mip) != HiZTexelOf(p1, mip)))
            return false;
    }
    return rayFar > HiZNear(gHiZPyramid, gHiZLayout, mip, int2(HiZTexelOf(p0, mip)));
}
#endif

// Interleaved gradient noise: start offset per pixel against banding.
float StepJitter(float2 pixel)
{
    return frac(52.9829189f * frac(dot(pixel, float2(0.06711056f, 0.00583715f))));
}

float3 PositionAt(int2 pixel)
{
    const float2 uv = (float2(pixel) + 0.5f) / max(screenSize.xy, float2(1.0f, 1.0f));
    return WorldFromDepth(uv, tSceneDepth.Load(int3(pixel, 0)));
}

// Geometric normal from the depth buffer (the stored normal includes the
// normal map). Per axis the neighbour closer in depth is used, so silhouette
// edges do not tilt it.
float3 GeometricNormal(int2 pixel, float3 P, float3 toCamera)
{
    const int2 maxPixel = int2(screenSize.xy) - 1;
    const float3 px = PositionAt(min(pixel + int2(1, 0), maxPixel));
    const float3 nx = PositionAt(max(pixel - int2(1, 0), int2(0, 0)));
    const float3 py = PositionAt(min(pixel + int2(0, 1), maxPixel));
    const float3 ny = PositionAt(max(pixel - int2(0, 1), int2(0, 0)));
    const float3 dx = abs(ViewDepth(px) - ViewDepth(P)) < abs(ViewDepth(nx) - ViewDepth(P)) ? px - P : P - nx;
    const float3 dy = abs(ViewDepth(py) - ViewDepth(P)) < abs(ViewDepth(ny) - ViewDepth(P)) ? py - P : P - ny;
    float3 n = cross(dy, dx);
    const float len = length(n);
    if (len < 1e-12f)
        return float3(0.0f, 0.0f, 0.0f);
    n /= len;
    return dot(n, toCamera) < 0.0f ? -n : n;
}

// Whether the pixel needs a ray of its own. Otherwise omitted is its result's
// alpha: 0 without a reflection, -1 where it shares the ray of another pixel.
bool NeedsRay(int2 pixel, out float omitted)
{
    omitted = 0.0f;
    const float4 nr = tNormalRoughness.Load(int3(pixel, 0));
    if (nr.w < 0.5f || ssrIntensity <= 0.0f || nr.z >= ssrMaxRoughness)
        return false;
    if (!HasOwnDepth(nr))   // no place to start from: the filter fills it in
    {
        omitted = -1.0f;
        return false;
    }
    const float depth = tSceneDepth.Load(int3(pixel, 0));
    if (depth <= 0.0f)   // sky (reversed depth: far = 0)
        return false;

#ifdef KROM_SSR_RAY
    // A real miss has zero confidence. Negative confidence marks a sample
    // omitted from the filter, so sharing never attenuates the reflection.
    if (!ReflectsVisibly(nr.z))
        return false;
    // Keep mirrors and detail at full rate. Share only with a valid, traced
    // top-left pixel on the same surface. This also handles odd framebuffer sizes.
    const int2 anchor = pixel & ~1;
    [branch] if (nr.z >= 0.24f && nr.z >= 0.5f * ssrMaxRoughness && any(pixel != anchor))
    {
        const float4 other = tNormalRoughness.Load(int3(anchor, 0));
        const float z = tSceneDepth.Load(int3(anchor, 0));
        if (HasOwnDepth(other) && abs(nr.z - other.z) < 0.02f && ReflectsVisibly(other.z) &&
            abs(z - depth) < depth * 0.01f && dot(OctDecode(nr.xy), OctDecode(other.xy)) > 0.998f)
        {
            omitted = -1.0f;
            return false;
        }
    }
#endif
    return true;
}
)" R"(
// The reflection of a pixel that needs a ray.
float4 TracePixel(int2 pixel)
{
    const float4 nr = tNormalRoughness.Load(int3(pixel, 0));
    const float depth = tSceneDepth.Load(int3(pixel, 0));
    const float2 uv = (float2(pixel) + 0.5f) / max(screenSize.xy, float2(1.0f, 1.0f));
    const float3 P = WorldFromDepth(uv, depth);
    // Zero, not NaN, for a surface at the camera itself: rayRise then rejects it.
    const float3 toP = P - cameraPositionWS.xyz;
    const float3 V = toP * rsqrt(max(dot(toP, toP), 1e-12f));
    const float3 N = OctDecode(nr.xy);
    const float3 R = reflect(V, N);
    float3 Ng = GeometricNormal(pixel, P, -V);
#if defined(KROM_MIRROR_MOTION) && defined(KROM_SSR_RAY_COMPUTE)
    const float agreement = dot(Ng,N);
#endif
    if (dot(Ng, Ng) < 0.5f)
        Ng = N;
    // A normal map can tilt the reflection below the actual surface: such a
    // ray would only find the surface itself, so the probe keeps that pixel.
    const float rayRise = dot(R, Ng);
    if (rayRise <= 0.02f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
#ifdef KROM_SSR_RAY
    // The resolved MSAA depth can come from a sample displaced from the
    // pixel centre. Lift by one projected pixel to clear the source triangle
    // at grazing angles, scaling with both field of view and resolution.
    const float pixelHeight = 2.0f * abs(ViewDepth(P)) / max(abs(projMatrix[1][1]) * screenSize.y, 1.0f);
    const float bias = max(0.001f, pixelHeight);
#ifdef KROM_EXPERIMENT_RAY_OFFSET
    // Keep the MSAA footprint and the original minimum hit distance. Do
    // not add both lifts, which would unnecessarily skip thin geometry.
    const float3 rayOrigin = P + Ng * max(bias, KromRayLift(P, Ng));
#else
    const float3 rayOrigin = P + Ng * bias;
#endif
#if defined(KROM_MIRROR_MOTION) && defined(KROM_SSR_RAY_COMPUTE)
    return TraceReflection(rayOrigin, R, nr.z, bias, pixel, P, Ng, agreement);
#else
    return TraceReflection(rayOrigin, R, nr.z, bias);
#endif
#else
    const float bias = max(0.01f, ViewDepth(P) * 0.003f);
    const float3 origin = P + Ng * bias;
    const float jitter = StepJitter(float2(pixel) + 0.5f);

    // Steps grow with distance (quadratic): fine near the surface, where
    // contact reflections need them, coarse far away.
    // frontT is the last point that was visibly in front of the scene. While
    // the ray runs hidden behind a surface (occluded), the point where it
    // meets the next surface is not in the screen data: a "hit" found then
    // lies on some other, visible surface (e.g. the floor in front of a
    // sphere instead of the floor under it) and is rejected.
    const SsrRay ray = MakeRay(origin, R, P, Ng);
    float frontT = 0.0f;
    float hitT = -1.0f;
    bool occluded = false;
    // The values of the point hi of the search below: the march hands over its hit.
    float2 hiUV = float2(0.0f, 0.0f);
    bool hiOnScreen = false;
    float hiDiff = 0.0f, hiSceneHeight = 0.0f, hiRayHeight = 0.0f;
#ifdef KROM_SSR_HIZ
    int leap = 0;   // try to skip 2^leap steps before the next one
#endif
    // Every iteration moves on by at least one step (a failed skip falls through
    // to the single step), so lanes of a wave stay in step: kSteps iterations at most.
    int i = 1;
    [loop]
    for (int iter = 0; iter < kSteps && i <= kSteps; ++iter)
    {
#ifdef KROM_SSR_HIZ
        if (leap > 0)
        {
            const int last = min(i + (1 << leap) - 1, kSteps);
            const float fa = (float(i) - 1.0f + jitter) / float(kSteps);
            const float fb = (float(last) - 1.0f + jitter) / float(kSteps);
            if (SegmentInFront(ray, max(fa * fa * ssrMaxDistance, 1e-3f), max(fb * fb * ssrMaxDistance, 1e-3f)))
            {
                // As if every step on it had found the scene behind the ray.
                frontT = max(fb * fb * ssrMaxDistance, 1e-3f);
                occluded = false;
                i = last + 1;
                leap = min(leap + 1, kMaxLeapLevel);
                continue;
            }
            --leap;   // a shorter run next time; this iteration takes the single step
        }
#endif
        const float f = (float(i) - 1.0f + jitter) / float(kSteps);
        ++i;
        const float t = max(f * f * ssrMaxDistance, 1e-3f);
        float2 qndc, quv;
        if (!RayToScreen(ray, t, qndc, quv))
            break;
        float diff, sceneHeight, rayHeight;
        SceneAt(ray, t, qndc, quv, diff, sceneHeight, rayHeight);
        if (diff <= 0.0f)
        {
            frontT = t;
            occluded = false;
#ifdef KROM_SSR_HIZ
            leap = max(leap, 1);
#endif
            continue;
        }
#ifdef KROM_SSR_HIZ
        leap = 0;   // near or behind a surface: single steps
#endif
        // The depth buffer at a grazing angle steps in whole pixels, so the
        // start surface itself can appear in front of the ray. A real surface
        // lies above the start plane, about as high as the ray point; one on
        // the start plane is that artefact and counts as "in front"; one
        // clearly below it (a curved start surface, an object in front)
        // really hides the ray.
        if (sceneHeight > 0.5f * rayHeight)
        {
            if (!occluded && diff < ssrThickness + t * 0.02f)
            {
                hitT = t;
                hiUV = quv;
                hiOnScreen = true;
                hiDiff = diff;
                hiSceneHeight = sceneHeight;
                hiRayHeight = rayHeight;
                break;
            }
            occluded = true;
        }
        else if (sceneHeight > -bias)
        {
            if (!occluded)
                frontT = t;
        }
        else
        {
            occluded = true;
        }
    }
    if (hitT < 0.0f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);

    // Binary search between the last point in front and the first behind,
    // with the same notion of "behind a real surface" as the march.
    float lo = frontT;
    float hi = hitT;
    [unroll]
    for (int k = 0; k < kRefine; ++k)
    {
        const float mid = 0.5f * (lo + hi);
        float2 mndc, muv;
        const bool onScreen = RayToScreen(ray, mid, mndc, muv);
        float diff, sceneHeight, rayHeight;
        SceneAt(ray, mid, mndc, muv, diff, sceneHeight, rayHeight);
        const bool behind = diff > 0.0f && sceneHeight > 0.5f * rayHeight;
        if (behind)
        {
            hi = mid;
            hiUV = muv;
            hiOnScreen = onScreen;
            hiDiff = diff;
            hiSceneHeight = sceneHeight;
            hiRayHeight = rayHeight;
        }
        else
            lo = mid;
    }
    // The refined point must still be a valid hit (its values are kept from the
    // step that moved hi there, no new fetch).
    const float2 hitUV = hiUV;
    if (!hiOnScreen || hiDiff < 0.0f || hiDiff > ssrThickness + hi * 0.02f ||
        hiSceneHeight <= 0.5f * hiRayHeight)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);

    float confidence = 1.0f;
    // The ray met the back of a surface: that is not what it would see.
    const float4 hitNR = tNormalRoughness.SampleLevel(sPoint, hitUV, 0);
    if (HasOwnDepth(hitNR) && dot(OctDecode(hitNR.xy), R) > 0.25f)
        confidence = 0.0f;
    // Fade near the screen border, at the end of the range, towards rough
    // surfaces and for rays coming back to the camera (little screen data).
    const float2 border = saturate(min(hitUV, 1.0f.xx - hitUV) * 12.0f);
    confidence *= border.x * border.y;
    confidence *= 1.0f - smoothstep(0.7f, 1.0f, hi / ssrMaxDistance);
    confidence *= 1.0f - smoothstep(ssrMaxRoughness * 0.6f, ssrMaxRoughness, nr.z);
    confidence *= saturate(1.0f + dot(R, normalize(cameraForwardWS.xyz)) * 2.5f);

    const float3 color = max(tSceneColor.SampleLevel(sLinear, hitUV, 0).rgb, 0.0f);
    confidence = saturate(confidence);
    return float4(color * (confidence / (1.0f + Luminance(color))), confidence);
#endif
}
)" R"(
#if defined(KROM_SSR_RAY_LIST) || defined(KROM_SSR_RAY_COMPUTE)
RWStructuredBuffer<uint2> gRayResult : register(u0);   // per pixel: rgba as half floats
RWStructuredBuffer<uint>  gRayList   : register(u1);   // the count, then x | y << 16

void StoreResult(uint2 pixel, float4 v)
{
    gRayResult[pixel.y * uint(screenSize.x) + pixel.x] = f32tof16(v.xz) | (f32tof16(v.yw) << 16u);
}
#endif

#if defined(KROM_SSR_RAY_LIST)
// Lists the pixels that need a ray, 8 x 8 pixels at a time in their own order,
// so neighbouring rays stay together. The other pixels get their result here.
RWByteAddressBuffer gRayArgs : register(u2);
groupshared uint gsNeeds[2];
groupshared uint gsFirst;

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    if (lane < 2u)
        gsNeeds[lane] = 0u;
    GroupMemoryBarrierWithGroupSync();

    const uint word = lane >> 5u;
    const uint bit = 1u << (lane & 31u);
    bool needs = false;
    if (all(id.xy < uint2(screenSize.xy)))
    {
#ifdef KROM_MIRROR_MOTION
        MirrorPrepare(id.xy);
#endif
        float omitted;
        needs = NeedsRay(int2(id.xy), omitted);
        if (needs)
            InterlockedOr(gsNeeds[word], bit);
        else
            StoreResult(id.xy, float4(0.0f, 0.0f, 0.0f, omitted));
    }
    GroupMemoryBarrierWithGroupSync();

    if (lane == 0u)
    {
        const uint count = countbits(gsNeeds[0]) + countbits(gsNeeds[1]);
        uint first = 0u;
        if (count > 0u)
        {
            uint previous;
            InterlockedAdd(gRayList[0], count, first);
            // Rows of groups: a single one could exceed the limit per dimension
            // (Vulkan guarantees 65535 groups, 4 million pixels).
            const uint groups = (first + count + 63u) / 64u;
            gRayArgs.InterlockedMax(0u, min(groups, KROM_SSR_GROUPS_PER_ROW), previous);
            gRayArgs.InterlockedMax(4u, (groups + KROM_SSR_GROUPS_PER_ROW - 1u) / KROM_SSR_GROUPS_PER_ROW, previous);
        }
        gsFirst = first;
    }
    GroupMemoryBarrierWithGroupSync();

    if (needs)
    {
        const uint before = countbits(gsNeeds[word] & (bit - 1u)) + (word > 0u ? countbits(gsNeeds[0]) : 0u);
        gRayList[1u + gsFirst + before] = id.x | (id.y << 16u);
    }
}
#elif defined(KROM_SSR_RAY_COMPUTE)
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.y * (KROM_SSR_GROUPS_PER_ROW * 64u) + id.x;
    if (index >= gRayList[0])
        return;
    const uint xy = gRayList[1u + index];
    const uint2 pixel = uint2(xy & 0xffffu, xy >> 16u);
    StoreResult(pixel, TracePixel(int2(pixel)));
}
#else
float4 main(PSInput IN) : SV_TARGET
{
    const int2 pixel = int2(IN.pos.xy);
    float omitted;
    if (!NeedsRay(pixel, omitted))
        return float4(0.0f, 0.0f, 0.0f, omitted);
    return TracePixel(pixel);
}
#endif
)";

const std::string kTraceHiZPsHlsl = std::string("#define KROM_SSR_HIZ 1\n#include \"krom_platform.hlsl\"\n"
                                                  "#include \"hiz_common.hlsl\"\n") + kTracePsHlsl;

const std::string kRayPsHlsl =
#if defined(KROM_EXPERIMENT_RAY_OFFSET)
    "#define KROM_EXPERIMENT_RAY_OFFSET 1\n"
#endif
    "#define KROM_FXC_PREFER_FLOW_CONTROL 1\n#define KROM_SSR_RAY 1\n" + kTracePsHlsl;
const std::string kRayCachePsHlsl =
#if defined(KROM_EXPERIMENT_REFLECTION_MARKERS)
    "#define KROM_REFLECTION_MARKERS 1\n"
#elif defined(KROM_EXPERIMENT_REFLECTION_SHADOW)
    "#define KROM_REFLECTION_SHADOW 1\n"
#endif
    "#define KROM_SSR_CACHE 1\n" + kRayPsHlsl;
// Compute path of the ray mode (SsrGpuResources::rayCompute).
const std::string kRayResetHlsl = R"(
RWStructuredBuffer<uint> gRayList : register(u1);
RWByteAddressBuffer      gRayArgs : register(u2);

[numthreads(1, 1, 1)]
void main()
{
    gRayList[0] = 0u;
    gRayArgs.Store3(0u, uint3(0u, 1u, 1u));
}
)";
const std::string kRayRowHlsl = "#define KROM_SSR_GROUPS_PER_ROW " + std::to_string(kSsrRayGroupsPerRow) + "u\n";
const std::string kRayListHlsl = kRayRowHlsl + "#define KROM_SSR_RAY_LIST 1\n" + kRayPsHlsl;
constexpr const char* kPackedReflectionHlsl = R"(
#include "krom_platform.hlsl"
KROM_BUFFER_SRV(StructuredBuffer<uint2>, gRayResult, 8);

float4 UnpackReflection(uint2 v)
{
    return float4(f16tof32(v.x), f16tof32(v.x >> 16u), f16tof32(v.y), f16tof32(v.y >> 16u));
}
)";
const std::string kRayOutputPsHlsl = std::string(kCommonHlsl) + kPackedReflectionHlsl + R"(
float4 main(PSInput IN) : SV_TARGET
{
    return UnpackReflection(gRayResult[uint(IN.pos.y) * uint(screenSize.x) + uint(IN.pos.x)]);
}
)";
const std::string kRayOpaquePsHlsl = "#define KROM_SCENE_BVH_NO_ALPHA_TEST 1\n" + kRayCachePsHlsl;

// Rougher surfaces gather the hits over a wider footprint (normal- and
// depth-aware): SsrFilter along x, SsrComposite along y. Every pixel within the
// footprint counts. A few taps with gaps between them would copy a single bright
// hit as a pattern of dots.
constexpr const char* kTextureReflectionHlsl = R"(
Texture2D<float4> tReflection      : register(t8);
float4 LoadReflection(int2 p) { return tReflection.Load(int3(p, 0)); }
)";
constexpr const char* kFilterHlsl = R"(
Texture2D<float4> tNormalRoughness : register(t9);
Texture2D<float>  tSceneDepth      : register(t12);

float LinearDepthAt(int2 pixel)
{
    const float d = tSceneDepth.Load(int3(pixel, 0));
    const float2 uv = (float2(pixel) + 0.5f) / max(screenSize.xy, float2(1.0f, 1.0f));
    return ViewDepthFromDepth(float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f), d);
}

bool HasReflection(float4 nr)
{
    return nr.w >= 0.5f && ssrIntensity > 0.0f && nr.z < ssrMaxRoughness;
}

// Sorted by distance, the closest first.
static const int2 kSourceOffsets[24] = {
    int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1), int2(-1, -1), int2(1, -1), int2(-1, 1), int2(1, 1),
    int2(-2, 0), int2(2, 0), int2(0, -2), int2(0, 2), int2(-2, -1), int2(-2, 1), int2(2, -1), int2(2, 1),
    int2(-1, -2), int2(1, -2), int2(-1, 2), int2(1, 2), int2(-2, -2), int2(2, -2), int2(-2, 2), int2(2, 2) };

// A pixel without a depth of its own shows the filtered reflection of one neighbour,
// exactly as that one does. Not an average: the neighbours can lie on surfaces far
// apart, and nothing tells which depth would be the right one for weights.
// Candidates have a depth and a reflection of their own and about the same normal.
// Of all 24, those within 0.02 of the smallest difference in normal and roughness
// count as equal; of these, the ones within 2 % of the nearest to the camera; of
// these, the closest pixel. Each step looks at all of them, so their order does not
// matter. False without a candidate: the probe/IBL reflection stays.
bool ReflectionSource(int2 pixel, float4 nr, out int2 source, out float4 sourceNr)
{
    source = pixel;
    sourceNr = nr;
    const float3 N = OctDecode(nr.xy);
    const int2 maxPixel = int2(screenSize.xy) - 1;
    float cost[24];
    float depth[24];
    float least = 1e9f;
    int i;
    [loop]
    for (i = 0; i < 24; ++i)
    {
        cost[i] = 1e9f;
        depth[i] = 0.0f;
        const int2 p = pixel + kSourceOffsets[i];
        if (any(p < int2(0, 0)) || any(p > maxPixel))
            continue;
        const float4 n2 = tNormalRoughness.Load(int3(p, 0));
        const float z = tSceneDepth.Load(int3(p, 0));   // reversed: larger is nearer
        const float facing = dot(N, OctDecode(n2.xy));
        if (!HasOwnDepth(n2) || !HasReflection(n2) || !ReflectsVisibly(n2.z) || z <= 0.0f || facing <= 0.9f)
            continue;
        cost[i] = 4.0f * (1.0f - facing) + abs(n2.z - nr.z);
        depth[i] = z;
        least = min(least, cost[i]);
    }
    if (least >= 1e9f || !ReflectsVisibly(nr.z))
        return false;
    float nearest = 0.0f;
    [loop]
    for (i = 0; i < 24; ++i)
        if (cost[i] <= least + 0.02f)
            nearest = max(nearest, depth[i]);
    [loop]
    for (i = 23; i >= 0; --i)
        if (cost[i] <= least + 0.02f && depth[i] * 1.02f >= nearest)
            source = pixel + kSourceOffsets[i];
    sourceNr = tNormalRoughness.Load(int3(source, 0));
    return true;
}

// For pixels with a depth of their own (HasOwnDepth).
float4 FilterReflection(int2 pixel, float4 nr, int2 axis)
{
    const float3 N = OctDecode(nr.xy);
    const float centerZ = LinearDepthAt(pixel);
    const float roughness01 = saturate(nr.z / max(ssrMaxRoughness, 1e-3f));
    // At least one pixel even for mirrors: the per-pixel step jitter makes hit and
    // miss alternate pixel by pixel where the ray only sometimes finds a
    // visible crossing (contact areas); gathering turns that dither into a
    // smooth confidence. Normal and depth weights keep edges.
    const float sigma = max(roughness01 * 4.8f * max(screenSize.y / 1080.0f, 0.5f), 1.0f);
    const int range = int(ceil(1.5f * sigma));
    const int2 maxPixel = int2(screenSize.xy) - 1;

    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float weightSum = 0.0f;
    [loop]
    for (int i = -range; i <= range; ++i)
    {
        const int2 p = pixel + axis * i;
        if (any(p < int2(0, 0)) || any(p > maxPixel))
            continue;
        const float4 n2 = tNormalRoughness.Load(int3(p, 0));
        const float4 sampleValue = LoadReflection(p);
        if (!HasOwnDepth(n2) || sampleValue.a < 0.0f)
            continue;
        const float normalW = pow(saturate(dot(N, OctDecode(n2.xy))), 8.0f);
        const float dz = i == 0 ? 0.0f : (LinearDepthAt(p) - centerZ) / max(centerZ * 0.05f, 0.02f);
        const float x = float(i) / sigma;
        float w = normalW * exp(-dz * dz - 0.5f * x * x);
#ifdef KROM_SPECULAR_FILTER
        w *= 1.f - smoothstep(0.02f, 0.16f, abs(nr.z - n2.z));
        w *= lerp(normalW * normalW, 1.f, roughness01);
#endif
        sum += sampleValue * w;
        weightSum += w;
    }
    // A whole row may be absent. Let the vertical pass interpolate it.
    return weightSum > 1e-5f ? sum / weightSum : float4(0.0f, 0.0f, 0.0f, -1.0f);
}
)";

constexpr const char* kHorizontalHlsl = R"(
float4 main(PSInput IN) : SV_TARGET
{
    const int2 pixel = int2(IN.pos.xy);
    const float4 nr = tNormalRoughness.Load(int3(pixel, 0));
    if (!HasReflection(nr))
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    if (!HasOwnDepth(nr))   // SsrComposite takes a neighbour's
        return float4(0.0f, 0.0f, 0.0f, -1.0f);
    return FilterReflection(pixel, nr, int2(1, 0));
}
)";

const std::string kFilterPsHlsl = std::string(kCommonHlsl) + kTextureReflectionHlsl + kFilterHlsl + kHorizontalHlsl;

// The filtered hit replaces the probe/IBL reflection:
//   colour += intensity * confidence * (hit * weight - specular light)
// Written with additive blending into the scene composite.
const std::string kCompositePsHlsl = std::string(kCommonHlsl) + kTextureReflectionHlsl + kFilterHlsl + R"(
Texture2D<float4> tSpecularWeight  : register(t10);
Texture2D<float4> tSpecularLight   : register(t11);

float4 main(PSInput IN) : SV_TARGET
{
    const int2 pixel = int2(IN.pos.xy);
    const float4 nr = tNormalRoughness.Load(int3(pixel, 0));
    if (!HasReflection(nr))
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    int2 source = pixel;
    float4 sourceNr = nr;
    // Nested: FXC evaluates both sides of &&, and the search writes source.
    [branch] if (!HasOwnDepth(nr))
    {
        if (!ReflectionSource(pixel, nr, source, sourceNr))
            return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    const float4 filtered = FilterReflection(source, sourceNr, int2(0, 1));
    if (filtered.a <= 1e-5f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);

    // Back from colour / (1 + luminance).
    const float3 compressed = filtered.rgb / filtered.a;
    const float3 hit = compressed / max(1.0f - Luminance(compressed), 1e-3f);
    const float confidence = saturate(filtered.a);
    const float3 weight = tSpecularWeight.Load(int3(pixel, 0)).rgb;
    const float3 light  = tSpecularLight.Load(int3(pixel, 0)).rgb;
    return float4(ssrIntensity * confidence * (hit * weight - light), 0.0f);
}
)";

// HDRSceneColor -> scene composite (only while GTAO, which does it otherwise,
// is off).
const std::string kCopyPsHlsl = std::string(kCommonHlsl) + R"(
Texture2D<float4> tHDRColor : register(t8);
SamplerState      sLinear   : register(s1);

float4 main(PSInput IN) : SV_TARGET
{
    return tHDRColor.SampleLevel(sLinear, IN.uv, 0);
}
)";

// ─── Helpers ─────────────────────────────────────────────────────────────────

rendergraph::RGResourceID FindResourceId(const std::vector<rendergraph::CompiledResourceSnapshot>& snaps,
                                         std::string_view name)
{
    for (const auto& s : snaps)
        if (s.debugName == name)
            return s.id;
    return rendergraph::RG_INVALID_RESOURCE;
}

ShaderHandle CompileSsrShader(IDevice& device, assets::ShaderTargetProfile target,
                              assets::ShaderStage stage, const char* source, const char* debugName)
{
    assets::ShaderAsset asset{};
    asset.debugName      = debugName;
    asset.stage          = stage;
    asset.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    asset.entryPoint     = "main";
    asset.sourceCode     = source;
    const char* filters = std::getenv("KROM_SEPARATE_FILTERS");
    if (filters && std::strcmp(filters, "1") == 0 && std::strstr(source, "FilterReflection("))
        asset.sourceCode.insert(0, "#define KROM_SPECULAR_FILTER 1\n");

    const ShaderStageMask stageMask = stage == assets::ShaderStage::Vertex
        ? ShaderStageMask::Vertex : ShaderStageMask::Fragment;

    assets::CompiledShaderArtifact compiled{};
    std::string error;
    if (!ShaderCompiler::CompileForTarget(asset, target, compiled, &error))
    {
        Debug::LogError("SsrPass: shader compile failed '%s': %s", debugName, error.c_str());
        return ShaderHandle::Invalid();
    }
    if (!compiled.bytecode.empty())
        return device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(), stageMask, debugName);
    return device.CreateShaderFromSource(compiled.sourceText.empty() ? asset.sourceCode : compiled.sourceText,
                                         stageMask,
                                         compiled.entryPoint.empty() ? "main" : compiled.entryPoint.c_str(),
                                         debugName);
}

PipelineDesc FullscreenPipelineDesc(ShaderHandle vs, ShaderHandle ps, Format colorFormat,
                                    Format depthFormat, const char* debugName)
{
    PipelineDesc desc{};
    desc.shaderStages.push_back({ vs, ShaderStageMask::Vertex });
    desc.shaderStages.push_back({ ps, ShaderStageMask::Fragment });
    desc.topology                 = PrimitiveTopology::TriangleList;
    desc.colorFormat              = colorFormat;
    desc.depthFormat              = depthFormat;
    desc.sampleCount              = 1u;
    desc.rasterizer.cullMode      = CullMode::None;
    desc.depthStencil.depthEnable = false;
    desc.depthStencil.depthWrite  = false;
    desc.debugName                = debugName;
    return desc;
}

void BindPerFrame(const rendergraph::RGExecContext& ec, const std::shared_ptr<FrameGraphRuntimeBindings>& bindings)
{
    if (bindings && bindings->resources.perFrameCB.IsValid())
        ec.cmd->SetConstantBuffer(CBSlots::PerFrame, bindings->resources.perFrameCB,
                                  ShaderStageMask::Vertex | ShaderStageMask::Fragment);
}

// Depth of the (resolved) scene target; read directly like GTAO does.
TextureHandle SceneDepthTexture(const rendergraph::RGExecContext& ec)
{
    const rendergraph::RGResourceID hdrId = FindResourceId(*ec.resources, StandardFrameResources::HDRSceneColor);
    if (hdrId == rendergraph::RG_INVALID_RESOURCE)
        return TextureHandle::Invalid();
    const RenderTargetHandle hdrRT = ec.GetRenderTarget(hdrId);
    return hdrRT.IsValid() ? ec.device->GetRenderTargetDepthTexture(hdrRT) : TextureHandle::Invalid();
}

FrameRecipeResourceDesc ColorResource(std::string_view name, uint32_t w, uint32_t h, uint32_t samples)
{
    FrameRecipeResourceDesc d{};
    d.name        = std::string(name);
    d.width       = w;
    d.height      = h;
    d.format      = kInputFormat;
    d.kind        = RGResourceKind::ColorTexture;
    d.sampleCount = samples;
    return d;
}

} // namespace

// ─── GPU resources ───────────────────────────────────────────────────────────

#ifdef KROM_SSR_RAYS
static bool CreateRayCompute(IDevice& device, assets::ShaderTargetProfile target, SsrGpuResources& res);
static void CreateRayFragment(IDevice& device, assets::ShaderTargetProfile target, SsrGpuResources& res);
#endif

bool InitializeSsrResources(IDevice& device, SsrGpuResources& res)
{
    const assets::ShaderTargetProfile target = ShaderCompiler::ResolveTargetProfile(device);
    res.vsFullscreen = CompileSsrShader(device, target, assets::ShaderStage::Vertex,   kFullscreenVsHlsl,         "ssr_fullscreen.vs");
    res.psResolve    = CompileSsrShader(device, target, assets::ShaderStage::Fragment, kResolvePsHlsl.c_str(),    "ssr_resolve.ps");
    res.psTrace      = CompileSsrShader(device, target, assets::ShaderStage::Fragment, kTracePsHlsl.c_str(),      "ssr_trace.ps");
    // Hi-Z variant (SsrTraceMode::HiZ); without it the linear trace stays.
    res.psTraceHiZ   = CompileSsrShader(device, target, assets::ShaderStage::Fragment, kTraceHiZPsHlsl.c_str(),   "ssr_trace_hiz.ps");
    res.psFilter     = CompileSsrShader(device, target, assets::ShaderStage::Fragment, kFilterPsHlsl.c_str(),     "ssr_filter.ps");
    res.psComposite  = CompileSsrShader(device, target, assets::ShaderStage::Fragment, kCompositePsHlsl.c_str(),  "ssr_composite.ps");
    res.psCopy       = CompileSsrShader(device, target, assets::ShaderStage::Fragment, kCopyPsHlsl.c_str(),       "ssr_copy.ps");
    if (!res.vsFullscreen.IsValid() || !res.psResolve.IsValid() || !res.psTrace.IsValid() ||
        !res.psFilter.IsValid() || !res.psComposite.IsValid() || !res.psCopy.IsValid())
    {
        Debug::LogError("SsrPass: shader compilation failed");
        DestroySsrResources(device, res);
        return false;
    }

    PipelineDesc resolve = FullscreenPipelineDesc(res.vsFullscreen, res.psResolve, kInputFormat, Format::Unknown, "SsrResolve");
    resolve.extraColorCount      = 2u;
    resolve.extraColorFormats[0] = kInputFormat;
    resolve.extraColorFormats[1] = kInputFormat;
    res.pipelineResolve = device.CreatePipeline(resolve);

    res.pipelineTrace = device.CreatePipeline(
        FullscreenPipelineDesc(res.vsFullscreen, res.psTrace, Format::RGBA16_FLOAT, Format::Unknown, "SsrTrace"));
    if (res.psTraceHiZ.IsValid())
        res.pipelineTraceHiZ = device.CreatePipeline(
            FullscreenPipelineDesc(res.vsFullscreen, res.psTraceHiZ, Format::RGBA16_FLOAT, Format::Unknown, "SsrTraceHiZ"));

#ifdef KROM_SSR_RAYS
    if (res.scene && device.GetComputeRuntime().computePipelinesSupported)
    {
        // Vulkan: a list of the pixels that need a ray, traced in full groups. In a
        // fragment shader the few scattered ones run in almost empty waves (level 3,
        // GTX 1660: 0.78 ms, listed 0.44 ms). DX11 measured no gain and keeps that.
        if (target == assets::ShaderTargetProfile::Vulkan_SPIRV && device.SupportsDispatchIndirect())
            res.rayCompute = CreateRayCompute(device, target, res);
        if (!res.rayCompute)
            CreateRayFragment(device, target, res);
    }
#endif
    res.pipelineFilter = device.CreatePipeline(
        FullscreenPipelineDesc(res.vsFullscreen, res.psFilter, Format::RGBA16_FLOAT, Format::Unknown, "SsrFilter"));

    // The scene composite is an RGResourceKind::RenderTarget (D24S8 attached);
    // the pipeline depth format must match it (Vulkan VUID-08914).
    PipelineDesc composite = FullscreenPipelineDesc(res.vsFullscreen, res.psComposite, Format::RGBA16_FLOAT,
                                                    kSceneDepthFormat, "SsrComposite");
    composite.blendStates[0].blendEnable = true;
    composite.blendStates[0].srcBlend    = BlendFactor::One;
    composite.blendStates[0].dstBlend    = BlendFactor::One;
    composite.blendStates[0].blendOp     = BlendOp::Add;
    composite.blendStates[0].writeMask   = 0x7u;   // colour only, alpha untouched
    res.pipelineComposite = device.CreatePipeline(composite);

    res.pipelineCopy = device.CreatePipeline(
        FullscreenPipelineDesc(res.vsFullscreen, res.psCopy, Format::RGBA16_FLOAT, kSceneDepthFormat, "SsrCopy"));

    if (!res.pipelineResolve.IsValid() || !res.pipelineTrace.IsValid() || !res.pipelineFilter.IsValid() ||
        !res.pipelineComposite.IsValid() || !res.pipelineCopy.IsValid())
    {
        Debug::LogError("SsrPass: pipeline creation failed");
        DestroySsrResources(device, res);
        return false;
    }
    res.initialized = true;
    return true;
}

const std::string& SsrTraceShaderSource(SsrTraceMode mode, SsrGpuResources::RayVariant variant)
{
    if (mode == SsrTraceMode::RayTraced)
        return variant == SsrGpuResources::CachedOpaque ? kRayOpaquePsHlsl
             : variant == SsrGpuResources::Cached ? kRayCachePsHlsl : kRayPsHlsl;
    return mode == SsrTraceMode::HiZ ? kTraceHiZPsHlsl : kTracePsHlsl;
}

const std::string& SsrFilterShaderSource(bool composite)
{
    return composite ? kCompositePsHlsl : kFilterPsHlsl;
}

#if defined(KROM_EXPERIMENT_SSR_BUFFER)
const std::string& SsrPackedFilterShaderSource()
{
    static const std::string source = std::string(kCommonHlsl) + kPackedReflectionHlsl + R"(
float4 LoadReflection(int2 p)
{
    return UnpackReflection(gRayResult[uint(p.y) * uint(screenSize.x) + uint(p.x)]);
}
)" + kFilterHlsl + kHorizontalHlsl;
    return source;
}
#endif

bool SsrRaysWanted(const SsrGpuResources& res) noexcept
{
    if (!res.settings.enabled || res.settings.intensity <= 0.f || res.settings.traceMode != SsrTraceMode::RayTraced)
        return false;
    const auto valid = [](PipelineHandle p) { return p.IsValid(); };
    return std::any_of(std::begin(res.pipelineRayTrace), std::end(res.pipelineRayTrace), valid) ||
           std::any_of(std::begin(res.pipelineRay), std::end(res.pipelineRay), valid);
}

PipelineHandle SelectSsrRayPipeline(const PipelineHandle (&pipelines)[SsrGpuResources::RayVariantCount],
                                    bool cached, bool opaqueOnly) noexcept
{
    if (!cached)
        return pipelines[SsrGpuResources::MaterialOnly];
    return opaqueOnly && pipelines[SsrGpuResources::CachedOpaque].IsValid()
        ? pipelines[SsrGpuResources::CachedOpaque] : pipelines[SsrGpuResources::Cached];
}

static bool MirrorEnabled() noexcept
{
    static const bool enabled = [] {
        if (const char* v = std::getenv("KROM_MIRROR_MOTION"))
            return std::strcmp(v, "1") == 0;
#if defined(KROM_EXPERIMENT_MIRROR_MOTION)
        return true;
#else
        return false;
#endif
    }();
    return enabled;
}

bool SsrMirrorCameraContinuous(const FrameConstants& last, const FrameConstants& now) noexcept
{
    float distance2 = 0.f, facing = 0.f;
    for (int i = 0; i < 3; ++i)
    {
        const float delta = last.cameraPosition[i] - now.cameraPosition[i];
        distance2 += delta * delta;
        facing += last.cameraForward[i] * now.cameraForward[i];
    }
    return distance2 < 0.25f && facing > 0.98f &&
           std::abs(last.projMatrix[0] - now.projMatrix[0]) < 0.001f &&
           std::abs(last.projMatrix[5] - now.projMatrix[5]) < 0.001f;
}

bool SsrRayComputeFits(uint32_t width, uint32_t height, uint64_t maxBufferBytes) noexcept
{
    const uint64_t pixels = static_cast<uint64_t>(width) * height;
    return width <= 0x10000u && height <= 0x10000u && pixels <= maxBufferBytes / 8u;
}

std::string SsrRayComputeSource(SsrGpuResources::RayKernel kernel, SsrGpuResources::RayVariant variant)
{
    switch (kernel)
    {
    case SsrGpuResources::RayReset: return kRayResetHlsl;
    case SsrGpuResources::RayList: return MirrorEnabled() ? "#define KROM_MIRROR_MOTION 1\n" + kRayListHlsl : kRayListHlsl;
    default: return kRayRowHlsl + (MirrorEnabled() ? "#define KROM_MIRROR_MOTION 1\n" : "") +
                    "#define KROM_SSR_RAY_COMPUTE 1\n" + SsrTraceShaderSource(SsrTraceMode::RayTraced, variant);
    }
}

#ifdef KROM_SSR_RAYS
static void DestroyRayCompute(IDevice& device, SsrGpuResources& res)
{
    const auto destroy = [&](PipelineHandle& pipeline, ShaderHandle& shader)
    {
        if (pipeline.IsValid()) { device.DestroyPipeline(pipeline); pipeline = {}; }
        if (shader.IsValid()) { device.DestroyShader(shader); shader = {}; }
    };
    for (uint32_t i = 0u; i < SsrGpuResources::RayVariantCount; ++i)
        destroy(res.pipelineRayTrace[i], res.csRayTrace[i]);
    destroy(res.pipelineRayReset, res.csRayReset);
    destroy(res.pipelineRayList, res.csRayList);
    destroy(res.pipelineRayOutput, res.psRayOutput);
#if defined(KROM_EXPERIMENT_SSR_BUFFER)
    destroy(res.pipelinePackedFilter, res.psPackedFilter);
#endif
    res.rayCompute = false;
}

// All or nothing: without one of them the fragment shaders trace.
static bool CreateRayCompute(IDevice& device, assets::ShaderTargetProfile target, SsrGpuResources& res)
{
    const auto create = [&](ShaderHandle& shader, PipelineHandle& pipeline, SsrGpuResources::RayKernel kernel,
                            SsrGpuResources::RayVariant variant, const char* name)
    {
        shader = surface_cache::CompileSurfaceCacheShader(device, assets::ShaderStage::Compute,
                                                          SsrRayComputeSource(kernel, variant).c_str(), name);
        pipeline = surface_cache::CreateSurfaceCacheCompute(device, shader, name);
        return pipeline.IsValid();
    };
    constexpr const char* kNames[] = { "reflection.cs", "reflection_cache.cs", "reflection_cache_opaque.cs" };
    bool ok = create(res.csRayReset, res.pipelineRayReset, SsrGpuResources::RayReset, SsrGpuResources::MaterialOnly, "ssr_ray_reset.cs") &&
              create(res.csRayList, res.pipelineRayList, SsrGpuResources::RayList, SsrGpuResources::MaterialOnly, "ssr_ray_list.cs");
    for (uint32_t i = 0u; ok && i < SsrGpuResources::RayVariantCount; ++i)
        ok = create(res.csRayTrace[i], res.pipelineRayTrace[i], SsrGpuResources::RayTrace, static_cast<SsrGpuResources::RayVariant>(i), kNames[i]);
    if (ok)
    {
        res.psRayOutput = CompileSsrShader(device, target, assets::ShaderStage::Fragment, kRayOutputPsHlsl.c_str(), "ssr_ray_output.ps");
        if (res.psRayOutput.IsValid())
            res.pipelineRayOutput = device.CreatePipeline(FullscreenPipelineDesc(
                res.vsFullscreen, res.psRayOutput, kInputFormat, Format::Unknown, "SsrRayOutput"));
        ok = res.pipelineRayOutput.IsValid();
#if defined(KROM_EXPERIMENT_SSR_BUFFER)
        // Optional: if compilation fails we can still use the normal copy and texture filter.
        if (ok)
        {
            res.psPackedFilter = CompileSsrShader(device, target, assets::ShaderStage::Fragment,
                                                  SsrPackedFilterShaderSource().c_str(), "ssr_packed_filter.ps");
            if (res.psPackedFilter.IsValid())
                res.pipelinePackedFilter = device.CreatePipeline(FullscreenPipelineDesc(
                    res.vsFullscreen, res.psPackedFilter, kInputFormat, Format::Unknown, "SsrPackedFilter"));
            if (!res.pipelinePackedFilter.IsValid())
                Debug::LogWarning("SsrPass: packed filter unavailable, keeping the texture pass");
        }
#endif
    }
    if (!ok)
    {
        Debug::LogWarning("SsrPass: compute reflections unavailable, tracing in the fragment shader");
        DestroyRayCompute(device, res);
    }
    return ok;
}

// The fragment shaders of the ray mode: DX11, and on Vulkan once a view needs them
// (see SsrRayComputeFits); compiling them always would only cost start-up time.
static void CreateRayFragment(IDevice& device, assets::ShaderTargetProfile target, SsrGpuResources& res)
{
    if (res.rayFragmentCreated)
        return;
    res.rayFragmentCreated = true;
    constexpr const char* kNames[] = { "reflection.ps", "reflection_cache.ps", "reflection_cache_opaque.ps" };
    for (uint32_t i = 0u; i < SsrGpuResources::RayVariantCount; ++i)
    {
        const auto& source = SsrTraceShaderSource(SsrTraceMode::RayTraced, static_cast<SsrGpuResources::RayVariant>(i));
        res.psRay[i] = CompileSsrShader(device, target, assets::ShaderStage::Fragment, source.c_str(), kNames[i]);
        if (res.psRay[i].IsValid())
            res.pipelineRay[i] = device.CreatePipeline(FullscreenPipelineDesc(
                res.vsFullscreen, res.psRay[i], kInputFormat, Format::Unknown, kNames[i]));
    }
}

static void DestroyRayBuffers(IDevice& device, SsrGpuResources& res)
{
    for (BufferHandle b : { res.mirror.previous, res.mirror.current })
        if (b.IsValid()) device.DestroyBuffer(b);
    res.mirror = {};
    for (BufferHandle* b : { &res.rayResult, &res.rayList, &res.rayArgs })
        if (b->IsValid()) { device.DestroyBuffer(*b); *b = {}; }
    for (BufferHandle b : res.rayRetired)
        device.DestroyBuffer(b);
    res.rayRetired.clear();
    res.rayPixels = 0u;
}

// Room for every pixel of the largest view; the views use them one after the other.
static bool EnsureRayBuffers(IDevice& device, const ICommandList& cmd, SsrGpuResources& res, uint64_t pixels)
{
    // The device keeps a destroyed buffer for the submitted commands, not for the ones
    // still being recorded: an earlier view of this recording may use the smaller
    // buffers. They go once it is submitted.
    const uint64_t submitted = cmd.GetLastSubmittedFenceValue();
    if (!res.rayRetired.empty() && submitted != res.rayRetiredFence)
    {
        for (BufferHandle b : res.rayRetired)
            device.DestroyBuffer(b);
        res.rayRetired.clear();
    }
    if (res.rayPixels >= pixels)
        return true;
    if (pixels >= res.rayPixelsFailed)
        return false;
    const auto create = [&](uint64_t bytes, uint32_t stride, const char* name)
    {
        const bool args = stride == 0u;
        BufferDesc desc{};
        desc.byteSize     = bytes;
        desc.stride       = stride;
        desc.type         = args ? BufferType::Raw : BufferType::Structured;
        desc.usage        = ResourceUsage::UnorderedAccess | (args ? ResourceUsage::IndirectArgs : ResourceUsage::ShaderResource);
        desc.access       = MemoryAccess::GpuOnly;
        desc.initialState = args ? ResourceState::IndirectArg : ResourceState::ShaderRead;
        desc.debugName    = name;
        return device.CreateBuffer(desc);
    };
    const BufferHandle made[] = { create(pixels * 8u, 8u, "SsrRays_Result"),
                                  create((pixels + 1u) * sizeof(uint32_t), sizeof(uint32_t), "SsrRays_List"),
                                  create(sizeof(DispatchIndirectArgs), 0u, "SsrRays_Args") };
    if (!made[0].IsValid() || !made[1].IsValid() || !made[2].IsValid())
    {
        // The buffers of the smaller views stay.
        Debug::LogWarning("SsrPass: no memory for the ray list, tracing in the fragment shader");
        for (BufferHandle b : made)
            if (b.IsValid())
                device.DestroyBuffer(b);
        res.rayPixelsFailed = pixels;
        return false;
    }
    for (BufferHandle b : { res.rayResult, res.rayList, res.rayArgs })
        if (b.IsValid())
            res.rayRetired.push_back(b);
    res.rayRetiredFence = submitted;
    res.rayResult = made[0];
    res.rayList   = made[1];
    res.rayArgs   = made[2];
    res.rayPixels = pixels;
    return true;
}
#endif

void DestroySsrResources(IDevice& device, SsrGpuResources& res)
{
#ifdef KROM_SSR_RAYS
    if (res.materialOnly)
    {
        surface_cache::ReleaseSurfaceCacheGpu(device, *res.materialOnly);
        res.materialOnly.reset();
    }
    DestroyRayCompute(device, res);
    DestroyRayBuffers(device, res);
    res.rayPixelsFailed = UINT64_MAX;
    for (uint32_t i = 0u; i < SsrGpuResources::RayVariantCount; ++i)
    {
        if (res.pipelineRay[i].IsValid()) { device.DestroyPipeline(res.pipelineRay[i]); res.pipelineRay[i] = {}; }
        if (res.psRay[i].IsValid()) { device.DestroyShader(res.psRay[i]); res.psRay[i] = {}; }
    }
    res.rayFragmentCreated = false;
#endif
    for (PipelineHandle* p : { &res.pipelineResolve, &res.pipelineTrace, &res.pipelineTraceHiZ, &res.pipelineFilter,
                               &res.pipelineComposite, &res.pipelineCopy })
        if (p->IsValid()) { device.DestroyPipeline(*p); *p = {}; }
    for (ShaderHandle* s : { &res.psResolve, &res.psTrace, &res.psTraceHiZ, &res.psFilter, &res.psComposite, &res.psCopy,
                             &res.vsFullscreen })
        if (s->IsValid()) { device.DestroyShader(*s); *s = {}; }
    res.initialized = false;
}

#ifdef KROM_SSR_RAYS
// Bind before BeginRenderPass: the environment can need a transition and
// without GI the material averages may need a compute dispatch. Inside the render
// pass RebindReflectionTrace binds the shader resources again (DX11 clears them).
struct ReflectionTrace
{
    PipelineHandle pipeline{};
    const surface_cache::SurfaceCacheWorldState* world = nullptr;   // null: material averages only, no cells
    std::shared_ptr<const scene_bvh::SceneBvhWorld> scene;
    bool compute = false;   // pipeline is one of pipelineRayTrace
};

static void RebindReflectionTrace(const rendergraph::RGExecContext& ec, const SsrGpuResources& res,
                                  const FrameGraphRuntimeBindings& bindings, const ReflectionTrace& trace)
{
    if (trace.world)
    {
        surface_cache::RebindSurfaceCacheForTracing(ec, *res.cache, bindings, *trace.world, ShaderStageMask::Fragment,
                                                    true, surface_cache::TracePurpose::Reflections);
        return;
    }
    surface_cache::SurfaceCacheWorldState world{};
    world.scene = trace.scene;
    surface_cache::RebindSurfaceCacheForTracing(ec, *res.materialOnly, bindings, world, ShaderStageMask::Fragment,
                                                true, surface_cache::TracePurpose::Reflections);
}

static bool EnsureMirrorHistory(const rendergraph::RGExecContext& ec, SsrGpuResources& res,
                                uint64_t pixels, uint32_t instances)
{
    // Sixteen words per rigid transform, eight per pixel (shaders/reflection_trace.hlsl).
    auto& history = res.mirror;
    const uint64_t bytes = pixels * 32u + uint64_t(instances) * 64u;
    if (bytes <= history.capacity)
        return true;
    const auto limit = std::min<uint64_t>(ec.device->GetMaxShaderBufferBytes(), UINT32_MAX);
    if (bytes > limit || bytes >= history.failedBytes)
        return false;
    // Leave room for spawning small batches without reallocating two full frames.
    const uint64_t rounded = (bytes + 65535u) & ~uint64_t(65535u);
    BufferDesc desc{};
    desc.byteSize = rounded <= limit && rounded < history.failedBytes ? rounded : bytes;
    desc.type = BufferType::Structured;
    desc.stride = sizeof(uint32_t);
    desc.usage = ResourceUsage::UnorderedAccess | ResourceUsage::ShaderResource;
    desc.access = MemoryAccess::GpuOnly;
    desc.initialState = ResourceState::ShaderRead;
    desc.debugName = "SSR_MirrorHistory";
    const auto a = ec.device->CreateBuffer(desc);
    if (!a.IsValid())
    {
        history.failedBytes = bytes;
        return false;
    }
    const auto b = ec.device->CreateBuffer(desc);
    if (!b.IsValid())
    {
        ec.device->DestroyBuffer(a);
        history.failedBytes = bytes;
        return false;
    }
    for (BufferHandle old : {history.previous, history.current})
        if (old.IsValid()) res.rayRetired.push_back(old);
    res.rayRetiredFence = ec.cmd->GetLastSubmittedFenceValue();
    const auto failedBytes = history.failedBytes;
    history = {};
    history.failedBytes = failedBytes;
    history.previous = a;
    history.current = b;
    history.capacity = desc.byteSize;
    return true;
}



static ReflectionTrace BindReflectionTrace(const rendergraph::RGExecContext& ec, SsrGpuResources& res,
                                          const FrameGraphRuntimeBindings& bindings, uint32_t w, uint32_t h, uint64_t viewKey)
{
    if (!res.scene || res.settings.traceMode != SsrTraceMode::RayTraced)
        return {};
    const auto& data = bindings.scene.frameData;
    const auto* bvh = data.GetFrameData<scene_bvh::SceneBvhFrameData>();
    if (!bvh || !bvh->world || !bvh->world->ready || !bvh->world->gpu.tlasNodeCount)
        return {};
    bool compute = res.rayCompute && SsrRayComputeFits(w, h, ec.device->GetMaxShaderBufferBytes()) &&
                         EnsureRayBuffers(*ec.device, *ec.cmd, res, static_cast<uint64_t>(w) * h);
    if (compute && MirrorEnabled())
        compute = EnsureMirrorHistory(ec, res, uint64_t(w) * h, bvh->world->gpu.instanceCount);
    if (!compute && res.rayCompute)
        CreateRayFragment(*ec.device, ShaderCompiler::ResolveTargetProfile(*ec.device), res);
    const auto& pipelines = compute ? res.pipelineRayTrace : res.pipelineRay;
    const ShaderStageMask stage = compute ? ShaderStageMask::Compute : ShaderStageMask::Fragment;

    const auto previousMirror = [&](PipelineHandle pipeline) -> const FrameConstants*
    {
        const auto& last = res.mirror;
        if (MirrorEnabled() && compute && bindings.scene.perFrameConstantsData && last.scene.lock() == bvh->world &&
            last.frame + 1 == bvh->world->lastFrame && last.viewKey == viewKey &&
            last.width == w && last.height == h && last.instances == bvh->world->gpu.instanceCount &&
            last.pool == bvh->world->gpu.uploadedBlasVersion && last.pipeline == pipeline &&
            SsrMirrorCameraContinuous(last.camera, *bindings.scene.perFrameConstantsData))
            return &last.camera;
        return nullptr;
    };
    const auto* frame = data.GetFrameData<surface_cache::SurfaceCacheFrameData>();
    // Each variant stands on its own: one that failed to build does not stop the others.
    const PipelineHandle cached = SelectSsrRayPipeline(pipelines, true, bvh->world->gpu.opaqueOnly);
    if (res.cache && cached.IsValid() && frame && frame->world &&
        frame->world->scene == bvh->world && frame->world->grid.ready && res.cache->materials.buffer.IsValid())
    {
        if (surface_cache::BindSurfaceCacheForTracing(ec, *res.cache, bindings, *frame->world,
                                                     stage, w, h, true, surface_cache::TracePurpose::Reflections, previousMirror(cached)))
            return { cached, &*frame->world, bvh->world, compute };
        return {};
    }
    const PipelineHandle materialOnly = SelectSsrRayPipeline(pipelines, false, false);
    if (!materialOnly.IsValid())
        return {};
    if (!res.materialOnly)
        res.materialOnly = std::make_shared<surface_cache::SurfaceCacheGpuResources>();
    surface_cache::SurfaceCacheWorldState world{};
    world.scene = bvh->world;
    if (surface_cache::PrepareTraceMaterials(ec, *res.materialOnly, bindings, res.scene->MaterialIds()) &&
        surface_cache::BindSurfaceCacheForTracing(ec, *res.materialOnly, bindings, world,
                                                 stage, w, h, true, surface_cache::TracePurpose::Reflections, previousMirror(materialOnly)))
        return { materialOnly, nullptr, bvh->world, compute };
    return {};
}

// The compute path after BindReflectionTrace: list the pixels, trace them. Leaves
// the results in rayResult for the output pass.
static void TraceRayList(const rendergraph::RGExecContext& ec, const SsrGpuResources& res,
                         const FrameGraphRuntimeBindings& bindings, PipelineHandle ray,
                         TextureHandle depth, TextureHandle color, TextureHandle normalRoughness, uint32_t w, uint32_t h)
{
    constexpr ShaderStageMask stage = ShaderStageMask::Compute;
    ICommandList& cmd = *ec.cmd;
    const uint32_t list = ec.BeginGpuPart();
    for (BufferHandle b : { res.rayResult, res.rayList })
        cmd.TransitionResource(b, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
    cmd.TransitionResource(res.rayArgs, ResourceState::IndirectArg, ResourceState::UnorderedAccess);
    cmd.SetConstantBuffer(CBSlots::PerFrame, bindings.resources.perFrameCB, stage);
    cmd.SetShaderResource(TexSlots::PassSRV0, depth, stage);
    cmd.SetShaderResource(TexSlots::PassSRV1, color, stage);
    cmd.SetShaderResource(11u, normalRoughness, stage);
    cmd.SetSampler(SamplerSlots::LinearClamp, SamplerSlots::LinearClamp, stage);
    cmd.SetSampler(SamplerSlots::PointClamp, SamplerSlots::PointClamp, stage);
    cmd.SetUnorderedAccess(0u, res.rayResult, stage);
    cmd.SetUnorderedAccess(1u, res.rayList, stage);
    cmd.SetUnorderedAccess(2u, res.rayArgs, stage);
    // The backends put a UAV barrier after every dispatch.
    cmd.SetPipeline(res.pipelineRayReset);
    cmd.Dispatch(1u, 1u, 1u);
    if (MirrorEnabled())
    {
        cmd.TransitionResource(res.mirror.current, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
        cmd.SetUnorderedAccess(3u, res.mirror.current, stage);
        cmd.SetShaderResource(4u, res.mirror.previous, stage);
    }
    cmd.SetPipeline(res.pipelineRayList);
    cmd.Dispatch((w + 7u) / 8u, (h + 7u) / 8u, 1u);
    cmd.SetUnorderedAccess(2u, BufferHandle::Invalid(), stage);
    cmd.TransitionResource(res.rayArgs, ResourceState::UnorderedAccess, ResourceState::IndirectArg);
    ec.EndGpuPart("List", list);

    const uint32_t rays = ec.BeginGpuPart();
    cmd.SetPipeline(ray);
    cmd.DispatchIndirect(res.rayArgs, 0u);
    ec.EndGpuPart("Rays", rays);
    if (MirrorEnabled())
    {
        cmd.SetShaderResource(4u, BufferHandle::Invalid(), stage);
        cmd.SetUnorderedAccess(3u, BufferHandle::Invalid(), stage);
        cmd.TransitionResource(res.mirror.current, ResourceState::UnorderedAccess, ResourceState::ShaderRead);
    }

    cmd.SetUnorderedAccess(0u, BufferHandle::Invalid(), stage);
    cmd.SetUnorderedAccess(1u, BufferHandle::Invalid(), stage);
    for (BufferHandle b : { res.rayResult, res.rayList })
        cmd.TransitionResource(b, ResourceState::UnorderedAccess, ResourceState::ShaderRead);
    for (uint32_t slot : { uint32_t(TexSlots::PassSRV0), uint32_t(TexSlots::PassSRV1), 11u })
        cmd.SetShaderResource(slot, TextureHandle::Invalid(), stage);
    surface_cache::UnbindSurfaceCacheForTracing(ec, stage, true);
}
#endif

// ─── SsrPass ─────────────────────────────────────────────────────────────────

SsrPass::SsrPass(uint32_t id, std::shared_ptr<SsrGpuResources> resources)
    : m_id(id)
    , m_resources(std::move(resources))
{}

bool SsrPass::Active() const noexcept
{
    return m_resources && m_resources->initialized && m_resources->settings.enabled;
}

bool SsrPass::DeclaresResource(std::string_view name) const noexcept
{
    if (!Active())
        return false;
    return name == kResNormalRoughness || name == kResSpecularWeight ||
           name == kResSpecularLight || name == kResReflection || name == kResFiltered;
}

bool SsrPass::HiZWanted() const noexcept
{
    return Active() && m_resources->hiz && m_resources->pipelineTraceHiZ.IsValid() &&
           m_resources->settings.traceMode == SsrTraceMode::HiZ;
}

uint64_t SsrPass::GetStructureRevision() const noexcept
{
    // Keeps the Hi-Z request in step with the setting: the graph key is taken
    // before any pass is built, so the pyramid pass sees it in the same rebuild
    // or the next one (until then the trace stays linear).
    const bool hiz = HiZWanted();
    if (m_resources && m_resources->hiz)
    {
        if (hiz)
            m_resources->hiz->Request(hiz::kHiZRequestSsr);
        else
            m_resources->hiz->Release(hiz::kHiZRequestSsr);
    }
    return (Active() ? 1u : 0u) | (hiz ? 2u : 0u);
}

void SsrPass::BuildPass(const PassBuildContext& ctx) const
{
    if (!Active() || !ctx.frame.enableScreenSpaceReflections || !ctx.frame.mrtSupported)
        return;

    const uint32_t w = ctx.frame.viewportWidth;
    const uint32_t h = ctx.frame.viewportHeight;
    const uint32_t samples = std::max(ctx.frame.msaaSamples, 1u);
    const bool msaa = samples > 1u;
    const std::string hdrName(StandardFrameResources::HDRSceneColor);
    const std::string compositeName(kSceneCompositeResource);

    // Inputs written by the opaque pass (multisampled with MSAA, then resolved).
    ctx.recipe.resources.push_back(ColorResource(kResNormalRoughness, w, h, 1u));
    ctx.recipe.resources.push_back(ColorResource(kResSpecularWeight, w, h, 1u));
    ctx.recipe.resources.push_back(ColorResource(kResSpecularLight, w, h, 1u));
    if (msaa)
    {
        ctx.recipe.resources.push_back(ColorResource(kResNormalRoughnessMS, w, h, samples));
        ctx.recipe.resources.push_back(ColorResource(kResSpecularWeightMS, w, h, samples));
        ctx.recipe.resources.push_back(ColorResource(kResSpecularLightMS, w, h, samples));
    }
    ctx.recipe.sceneOutputs.push_back({ std::string(msaa ? kResNormalRoughnessMS : kResNormalRoughness), kInputFormat });
    ctx.recipe.sceneOutputs.push_back({ std::string(msaa ? kResSpecularWeightMS : kResSpecularWeight), kInputFormat });
    ctx.recipe.sceneOutputs.push_back({ std::string(msaa ? kResSpecularLightMS : kResSpecularLight), kInputFormat });

    ctx.recipe.resources.push_back(ColorResource(kResReflection, w, h, 1u));
    ctx.recipe.resources.push_back(ColorResource(kResFiltered, w, h, 1u));

    // The scene composite exists when GTAO (an earlier contributor) made it.
    const bool haveComposite = std::any_of(ctx.recipe.resources.begin(), ctx.recipe.resources.end(),
        [&](const FrameRecipeResourceDesc& r) { return r.name == compositeName; });
    if (!haveComposite)
        ctx.recipe.resources.push_back(FrameRecipeResourceDesc{ compositeName, false, w, h,
                                                                Format::RGBA16_FLOAT, RGResourceKind::RenderTarget });

    auto res = m_resources;
    auto rtBindings = ctx.frame.runtimeBindings;

    if (msaa)
    {
        FrameRecipePassDesc pass{};
        pass.name         = "SsrResolve";
        pass.executorName = std::string(kExecResolve);
        pass.accesses.push_back({ std::string(kResNormalRoughnessMS), FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ std::string(kResSpecularWeightMS),  FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ std::string(kResSpecularLightMS),   FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ std::string(kResNormalRoughness),   FrameRecipeAccessKind::WriteRenderTarget });
        pass.accesses.push_back({ std::string(kResSpecularWeight),    FrameRecipeAccessKind::WriteRenderTarget });
        pass.accesses.push_back({ std::string(kResSpecularLight),     FrameRecipeAccessKind::WriteRenderTarget });
        pass.renderPass.enabled            = true;
        pass.renderPass.targetResourceName = std::string(kResNormalRoughness);
        pass.renderPass.viewportWidth      = w;
        pass.renderPass.viewportHeight     = h;
        pass.renderPass.clearColor         = false;   // every pixel is written
        pass.renderPass.clearExtraColors   = false;
        pass.renderPass.extraColorTargets.push_back({ std::string(kResSpecularWeight) });
        pass.renderPass.extraColorTargets.push_back({ std::string(kResSpecularLight) });
        ctx.recipe.passes.push_back(std::move(pass));

        ctx.callbacks.Register(kExecResolve,
            [res, rtBindings](const rendergraph::RGExecContext& ec)
            {
                if (!ec.cmd || !ec.resources || !res || !res->initialized)
                    return;
                const TextureHandle nr = ec.GetTexture(FindResourceId(*ec.resources, kResNormalRoughnessMS));
                const TextureHandle sw = ec.GetTexture(FindResourceId(*ec.resources, kResSpecularWeightMS));
                const TextureHandle sl = ec.GetTexture(FindResourceId(*ec.resources, kResSpecularLightMS));
                if (!nr.IsValid() || !sw.IsValid() || !sl.IsValid())
                    return;
                ec.cmd->SetPipeline(res->pipelineResolve);
                BindPerFrame(ec, rtBindings);
                ec.cmd->SetShaderResource(TexSlots::PassSRV0, nr, ShaderStageMask::Fragment);
                ec.cmd->SetShaderResource(TexSlots::PassSRV1, sw, ShaderStageMask::Fragment);
                ec.cmd->SetShaderResource(TexSlots::PassSRV2, sl, ShaderStageMask::Fragment);
                ec.cmd->Draw(3u, 1u, 0u, 0u);
            });
    }

#if defined(KROM_EXPERIMENT_SSR_BUFFER)
    // Keep SsrReflection as the graph edge and fallback target. Only execution
    // knows if this view actually traced with compute. Never reuse another
    // view's result or infer the active path from the presence of a buffer.
    const auto packed = std::make_shared<BufferHandle>();
#endif
    // Trace. The executor opens the render pass itself: the scene depth is read
    // directly and its barrier must come before the render pass (Vulkan).
    {
        FrameRecipePassDesc pass{};
        pass.name         = "SsrTrace";
        pass.executorName = std::string(kExecTrace);
        pass.accesses.push_back({ hdrName,                           FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ std::string(kResNormalRoughness), FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ std::string(kResReflection),      FrameRecipeAccessKind::WriteRenderTarget });
        // Hi-Z mode: after this frame's pyramid (built in the same phase, earlier).
        const bool hizToken = HiZWanted() &&
            std::any_of(ctx.recipe.resources.begin(), ctx.recipe.resources.end(),
                        [](const FrameRecipeResourceDesc& r) { return r.name == hiz::kResHiZ; });
        if (hizToken)
            pass.accesses.push_back({ std::string(hiz::kResHiZ), FrameRecipeAccessKind::ReadTexture });
        pass.renderPass.enabled = false;
        ctx.recipe.passes.push_back(std::move(pass));

        const uint64_t viewKey = ctx.frame.viewKey;
        ctx.callbacks.Register(kExecTrace,
            [res, rtBindings, w, h, hizToken, viewKey
#if defined(KROM_EXPERIMENT_SSR_BUFFER)
             , packed
#endif
            ](const rendergraph::RGExecContext& ec)
            {
#if defined(KROM_EXPERIMENT_SSR_BUFFER)
                *packed = BufferHandle::Invalid();
#endif
                if (!ec.cmd || !ec.device || !ec.resources || !res || !res->initialized)
                    return;
                const rendergraph::RGResourceID hdrId = FindResourceId(*ec.resources, StandardFrameResources::HDRSceneColor);
                const TextureHandle hdrColor = ec.GetTexture(hdrId);
                const TextureHandle depth = SceneDepthTexture(ec);
                const TextureHandle nr = ec.GetTexture(FindResourceId(*ec.resources, kResNormalRoughness));
                const RenderTargetHandle out = ec.GetRenderTarget(FindResourceId(*ec.resources, kResReflection));
                if (!hdrColor.IsValid() || !depth.IsValid() || !nr.IsValid() || !out.IsValid())
                    return;

                PipelineHandle ray{};
                bool rayList = false;
#ifdef KROM_SSR_RAYS
                ReflectionTrace trace;
                if (rtBindings)
                    trace = BindReflectionTrace(ec, *res, *rtBindings, w, h, viewKey);
                ray = trace.pipeline;
                rayList = ray.IsValid() && trace.compute;
#endif
                // Hi-Z mode with this view's pyramid of the same size; otherwise linear.
                std::shared_ptr<hiz::HiZPyramid> pyramid;
                if (hizToken && res->hiz && res->settings.traceMode == SsrTraceMode::HiZ)
                {
                    pyramid = res->hiz->FindPyramid(viewKey);
                    if (pyramid && (pyramid->layout.depthWidth != w || pyramid->layout.depthHeight != h ||
                                    !pyramid->layoutConstants.IsValid()))
                        pyramid.reset();
                }
                ec.cmd->TransitionResource(depth, ResourceState::Unknown, ResourceState::ShaderRead);
#ifdef KROM_SSR_RAYS
                if (rayList)
                {
                    TraceRayList(ec, *res, *rtBindings, ray, depth, hdrColor, nr, w, h);
                    if (MirrorEnabled())
                    {
                        auto& history = res->mirror;
                        std::swap(history.current, history.previous);
                        history.scene.reset();
                        if (const auto* camera = rtBindings->scene.perFrameConstantsData)
                        {
                            history.camera = *camera;
                            history.scene = trace.scene;
                            history.viewKey = viewKey;
                            history.pipeline = ray;
                            history.frame = trace.scene->lastFrame;
                            history.pool = trace.scene->gpu.uploadedBlasVersion;
                            history.instances = trace.scene->gpu.instanceCount;
                            history.width = w;
                            history.height = h;
                        }
                    }
#if defined(KROM_EXPERIMENT_SSR_BUFFER)
                    // TraceRayList transitioned rayResult from UAV to shader read.
                    if (res->pipelinePackedFilter.IsValid())
                    {
                        *packed = res->rayResult;
                        ec.cmd->TransitionResource(depth, ResourceState::Unknown, ResourceState::DepthWrite);
                        return;
                    }
#endif
                }
#endif
                ICommandList::RenderPassBeginInfo rp{};
                rp.renderTarget = out;
                rp.clearColor   = false;   // every pixel is written
                rp.clearDepth   = false;
                ec.cmd->BeginRenderPass(rp);
                ec.cmd->SetViewport(0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f);
                ec.cmd->SetScissor(0, 0, w, h);
                if (rayList)
                {
                    ec.cmd->SetPipeline(res->pipelineRayOutput);
                    BindPerFrame(ec, rtBindings);
                    ec.cmd->SetShaderResource(8u, res->rayResult, ShaderStageMask::Fragment);
                    ec.cmd->Draw(3u, 1u, 0u, 0u);
                    ec.cmd->EndRenderPass();
                    ec.cmd->SetShaderResource(8u, BufferHandle::Invalid(), ShaderStageMask::Fragment);
                    ec.cmd->TransitionResource(depth, ResourceState::Unknown, ResourceState::DepthWrite);
                    return;
                }
                ec.cmd->SetPipeline(ray.IsValid() ? ray : pyramid ? res->pipelineTraceHiZ : res->pipelineTrace);
                BindPerFrame(ec, rtBindings);
#ifdef KROM_SSR_RAYS
                if (ray.IsValid())
                    RebindReflectionTrace(ec, *res, *rtBindings, trace);
#endif
                if (pyramid)
                {
                    ec.cmd->SetConstantBuffer(CBSlots::PerPass, pyramid->layoutConstants, ShaderStageMask::Fragment);
                    ec.cmd->SetShaderResource(11u, pyramid->buffer, ShaderStageMask::Fragment);   // gHiZPyramid, t11
                }
                ec.cmd->SetShaderResource(TexSlots::PassSRV0, depth, ShaderStageMask::Fragment);
                ec.cmd->SetShaderResource(TexSlots::PassSRV1, hdrColor, ShaderStageMask::Fragment);
                ec.cmd->SetShaderResource(ray.IsValid() ? 11u : TexSlots::PassSRV2, nr, ShaderStageMask::Fragment);
                ec.cmd->SetSampler(SamplerSlots::LinearClamp, SamplerSlots::LinearClamp, ShaderStageMask::Fragment);
                ec.cmd->SetSampler(SamplerSlots::PointClamp, SamplerSlots::PointClamp, ShaderStageMask::Fragment);
                ec.cmd->Draw(3u, 1u, 0u, 0u);
                ec.cmd->EndRenderPass();
#ifdef KROM_SSR_RAYS
                if (ray.IsValid())
                    surface_cache::UnbindSurfaceCacheForTracing(ec, ShaderStageMask::Fragment, true);
#endif
                if (pyramid)   // the next build writes it as a UAV
                    ec.cmd->SetShaderResource(11u, BufferHandle::Invalid(), ShaderStageMask::Fragment);
                ec.cmd->TransitionResource(depth, ResourceState::Unknown, ResourceState::DepthWrite);
            });
    }

    // First half of the filter. Opens its render pass itself for the depth barrier.
    {
        FrameRecipePassDesc pass{};
        pass.name         = "SsrFilter";
        pass.executorName = std::string(kExecFilter);
        pass.accesses.push_back({ std::string(kResReflection),      FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ std::string(kResNormalRoughness), FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ hdrName,                          FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ std::string(kResFiltered),        FrameRecipeAccessKind::WriteRenderTarget });
        pass.renderPass.enabled = false;
        ctx.recipe.passes.push_back(std::move(pass));

        ctx.callbacks.Register(kExecFilter,
            [res, rtBindings, w, h
#if defined(KROM_EXPERIMENT_SSR_BUFFER)
             , packed
#endif
            ](const rendergraph::RGExecContext& ec)
            {
                if (!ec.cmd || !ec.device || !ec.resources || !res || !res->initialized)
                    return;
                const TextureHandle refl = ec.GetTexture(FindResourceId(*ec.resources, kResReflection));
                const TextureHandle nr   = ec.GetTexture(FindResourceId(*ec.resources, kResNormalRoughness));
                const TextureHandle depth = SceneDepthTexture(ec);
                const RenderTargetHandle out = ec.GetRenderTarget(FindResourceId(*ec.resources, kResFiltered));
                if (!refl.IsValid() || !nr.IsValid() || !depth.IsValid() || !out.IsValid())
                    return;

                ec.cmd->TransitionResource(depth, ResourceState::Unknown, ResourceState::ShaderRead);
                ICommandList::RenderPassBeginInfo rp{};
                rp.renderTarget = out;
                rp.clearColor   = false;   // every pixel is written
                rp.clearDepth   = false;
                ec.cmd->BeginRenderPass(rp);
                ec.cmd->SetViewport(0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f);
                ec.cmd->SetScissor(0, 0, w, h);
#if defined(KROM_EXPERIMENT_SSR_BUFFER)
                if (packed->IsValid())
                {
                    ec.cmd->SetPipeline(res->pipelinePackedFilter);
                    ec.cmd->SetShaderResource(8u, *packed, ShaderStageMask::Fragment);
                }
                else
#endif
                {
                    ec.cmd->SetPipeline(res->pipelineFilter);
                    ec.cmd->SetShaderResource(TexSlots::PassSRV0, refl, ShaderStageMask::Fragment);
                }
                BindPerFrame(ec, rtBindings);
                ec.cmd->SetShaderResource(TexSlots::PassSRV1, nr, ShaderStageMask::Fragment);
                ec.cmd->SetShaderResource(TexSlots::BloomTexture, depth, ShaderStageMask::Fragment);
                ec.cmd->Draw(3u, 1u, 0u, 0u);
                ec.cmd->EndRenderPass();
#if defined(KROM_EXPERIMENT_SSR_BUFFER)
                if (packed->IsValid())
                    ec.cmd->SetShaderResource(8u, BufferHandle::Invalid(), ShaderStageMask::Fragment);
#endif
                ec.cmd->TransitionResource(depth, ResourceState::Unknown, ResourceState::DepthWrite);
            });
    }

    // Scene composite = HDR copy, when GTAO does not provide it.
    if (!haveComposite)
    {
        FrameRecipePassDesc pass{};
        pass.name         = "SsrSceneCopy";
        pass.executorName = std::string(kExecCopy);
        pass.accesses.push_back({ hdrName,       FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ compositeName, FrameRecipeAccessKind::WriteRenderTarget });
        pass.renderPass.enabled            = true;
        pass.renderPass.targetResourceName = compositeName;
        pass.renderPass.viewportWidth      = w;
        pass.renderPass.viewportHeight     = h;
        pass.renderPass.clearColor         = false;
        ctx.recipe.passes.push_back(std::move(pass));

        ctx.callbacks.Register(kExecCopy,
            [res, rtBindings](const rendergraph::RGExecContext& ec)
            {
                if (!ec.cmd || !ec.resources || !res || !res->initialized)
                    return;
                const TextureHandle hdr = ec.GetTexture(FindResourceId(*ec.resources, StandardFrameResources::HDRSceneColor));
                if (!hdr.IsValid())
                    return;
                ec.cmd->SetPipeline(res->pipelineCopy);
                BindPerFrame(ec, rtBindings);
                ec.cmd->SetShaderResource(TexSlots::PassSRV0, hdr, ShaderStageMask::Fragment);
                ec.cmd->SetSampler(SamplerSlots::LinearClamp, SamplerSlots::LinearClamp, ShaderStageMask::Fragment);
                ec.cmd->Draw(3u, 1u, 0u, 0u);
            });
    }

    // Composite: additive into the scene composite (after GTAO's copy, before
    // the overlays). Opens its render pass itself for the depth barrier.
    {
        FrameRecipePassDesc pass{};
        pass.name         = "SsrComposite";
        pass.executorName = std::string(kExecComposite);
        pass.accesses.push_back({ std::string(kResFiltered),        FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ std::string(kResNormalRoughness), FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ std::string(kResSpecularWeight),  FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ std::string(kResSpecularLight),   FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ hdrName,                          FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ compositeName,                    FrameRecipeAccessKind::WriteRenderTarget });
        pass.renderPass.enabled = false;
        ctx.recipe.passes.push_back(std::move(pass));

        ctx.callbacks.Register(kExecComposite,
            [res, rtBindings, w, h](const rendergraph::RGExecContext& ec)
            {
                if (!ec.cmd || !ec.device || !ec.resources || !res || !res->initialized)
                    return;
                const TextureHandle refl = ec.GetTexture(FindResourceId(*ec.resources, kResFiltered));
                const TextureHandle nr   = ec.GetTexture(FindResourceId(*ec.resources, kResNormalRoughness));
                const TextureHandle sw   = ec.GetTexture(FindResourceId(*ec.resources, kResSpecularWeight));
                const TextureHandle sl   = ec.GetTexture(FindResourceId(*ec.resources, kResSpecularLight));
                const TextureHandle depth = SceneDepthTexture(ec);
                const RenderTargetHandle out = ec.GetRenderTarget(FindResourceId(*ec.resources, kSceneCompositeResource));
                if (!refl.IsValid() || !nr.IsValid() || !sw.IsValid() || !sl.IsValid() || !depth.IsValid() || !out.IsValid())
                    return;

                ec.cmd->TransitionResource(depth, ResourceState::Unknown, ResourceState::ShaderRead);
                ICommandList::RenderPassBeginInfo rp{};
                rp.renderTarget = out;
                rp.clearColor   = false;
                rp.clearDepth   = false;
                ec.cmd->BeginRenderPass(rp);
                ec.cmd->SetViewport(0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f);
                ec.cmd->SetScissor(0, 0, w, h);
                ec.cmd->SetPipeline(res->pipelineComposite);
                BindPerFrame(ec, rtBindings);
                ec.cmd->SetShaderResource(TexSlots::PassSRV0, refl, ShaderStageMask::Fragment);
                ec.cmd->SetShaderResource(TexSlots::PassSRV1, nr, ShaderStageMask::Fragment);
                ec.cmd->SetShaderResource(TexSlots::PassSRV2, sw, ShaderStageMask::Fragment);
                ec.cmd->SetShaderResource(TexSlots::HistoryBuffer, sl, ShaderStageMask::Fragment);
                ec.cmd->SetShaderResource(TexSlots::BloomTexture, depth, ShaderStageMask::Fragment);
                ec.cmd->Draw(3u, 1u, 0u, 0u);
                ec.cmd->EndRenderPass();
                ec.cmd->TransitionResource(depth, ResourceState::Unknown, ResourceState::DepthWrite);
            });
    }
}

} // namespace engine::renderer::addons::ssr
