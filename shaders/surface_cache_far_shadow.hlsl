// =============================================================================
// KROM Engine - shaders/surface_cache_far_shadow.hlsl
// Far shadows of the sun, after Unreal's distance field shadows: beyond the
// shadow distance of the cascades the sun's visibility comes from an occlusion
// ray through the scene BVH of the surface cache. Without it the cascades fade
// out at their distance and the sun shines into enclosed rooms seen from afar.
//
// A fullscreen pass between the depth prepass and the opaque pass, which reads
// it on TexSlots::FarShadow (KromSampleFarShadow, shaders/pbr_gi.hlsl). Full
// resolution: in half resolution the 2 x 2 blocks took the nearest depth, and
// a door a few pixels wide seen from 50 m showed the lit wall around it
// instead of the room behind it.
// Rays only where the cascades fade out (the last kKromShadowFadeBand of the
// shadow distance) or beyond them; everything nearer costs a depth load.
//
// Output (RG16F): r = visibility of the sun, already weighted with the fade-in
// and the light's shadow strength (1 = lit: in front of the fade band, for the
// sky and wherever this pass did not run); g = view depth (0 = sky).
// =============================================================================

#include "surface_cache_trace.hlsl"
#include "surface_cache_common.hlsl"

#ifdef SC_APPLY_MSAA
Texture2DMS<float> tFarDepth : register(t8);
#else
Texture2D<float>   tFarDepth : register(t8);
#endif

// featureParams[8].x (SurfaceCacheFrameParams::flags, SurfaceCacheTypes.hpp):
// bit 1 far shadows on, bits 8..15 the index of their light.
static const uint SC_SHADE_FLAG_FAR_SHADOW = 1u << 1u;
static const uint SC_SHADE_FAR_LIGHT_SHIFT = 8u;
// As kKromShadowFadeBand (shaders/shadow_csm_lookup.hlsl): the cascades fade
// out over this part of the shadow distance, the far shadow fades in.
static const float SC_FAR_FADE_BAND = 0.1f;

static int2 gFarDepthSize;

float ScFarLoadDepth(int2 pixel)
{
    const int2 p = clamp(pixel, int2(0, 0), gFarDepthSize - 1);
#ifdef SC_APPLY_MSAA
    return tFarDepth.Load(p, 0);
#else
    return tFarDepth.Load(int3(p, 0));
#endif
}

float3 ScFarPositionAt(int2 pixel)
{
    const int2 p = clamp(pixel, int2(0, 0), gFarDepthSize - 1);
    const float2 uv = (float2(p) + 0.5f) / float2(gFarDepthSize);
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    const float4 h = mul(invViewProjMatrix, float4(ndc, ScFarLoadDepth(p), 1.0f));
    return h.xyz / h.w;
}

// Normal from the depth: per axis the neighbour with the smaller depth step
// (keeps silhouettes from bending it), facing the camera.
float3 ScFarNormal(int2 pixel, float3 P)
{
    const float3 toCamera = cameraPositionWS.xyz - P;
    const float3 viewDir = normalize(toCamera);
    const float3 pl = ScFarPositionAt(pixel + int2(-1, 0));
    const float3 pr = ScFarPositionAt(pixel + int2( 1, 0));
    const float3 pu = ScFarPositionAt(pixel + int2(0, -1));
    const float3 pd = ScFarPositionAt(pixel + int2(0,  1));
    const float3 dx = abs(dot(pr - P, viewDir)) < abs(dot(P - pl, viewDir)) ? (pr - P) : (P - pl);
    const float3 dy = abs(dot(pd - P, viewDir)) < abs(dot(P - pu, viewDir)) ? (pd - P) : (P - pu);
    float3 n = cross(dx, dy);
    const float len = length(n);
    n = len > 1e-12f ? n / len : viewDir;
    return dot(n, toCamera) < 0.0f ? -n : n;
}

float2 main(float4 pos : SV_POSITION) : SV_Target
{
#ifdef SC_APPLY_MSAA
    uint w, h, samples;
    tFarDepth.GetDimensions(w, h, samples);
#else
    uint w, h;
    tFarDepth.GetDimensions(w, h);
#endif
    gFarDepthSize = int2(w, h);

    const int2 pixel = int2(pos.xy);
    if (ScFarLoadDepth(pixel) <= 0.0f)   // sky (reversed depth: far = 0)
        return float2(1.0f, 0.0f);   // sky

    const float3 P = ScFarPositionAt(pixel);
    const float viewDepth = max(-mul(viewMatrix, float4(P, 1.0f)).z, 1e-4f);
    const uint flags = asuint(featureParams[8].x);
    if ((flags & SC_SHADE_FLAG_FAR_SHADOW) == 0u)
        return float2(1.0f, viewDepth);
    const uint lightIndex = (flags >> SC_SHADE_FAR_LIGHT_SHIFT) & 0xFFu;
    if (lightIndex >= min(lightCount, 7u) || lights[lightIndex].params.w >= 0.5f)
        return float2(1.0f, viewDepth);

    // Shadow distance and strength of the light (its settings, not the shadow
    // feature's per-frame entry: seen from beyond the shadow distance the
    // cascades hold nothing and the light has no entry at all).
    const float shadowDistance = scFarShadowDistance;
    const float strength = saturate(scFarShadowStrength);
    if (strength <= 0.0f || shadowDistance <= 0.0f)
        return float2(1.0f, viewDepth);
    const float shadowEnd = max(min(farPlane, shadowDistance), 1e-3f);
    const float fade = saturate((viewDepth - shadowEnd * (1.0f - SC_FAR_FADE_BAND)) / (shadowEnd * SC_FAR_FADE_BAND));
    if (fade <= 0.0f)
        return float2(1.0f, viewDepth);

    const float3 L = normalize(-lights[lightIndex].positionWS.xyz);
    const float3 n = ScFarNormal(pixel, P);
    // Facing away from the sun: unlit anyway (as in the shadow maps).
    bool occluded = dot(n, L) <= 0.0f;
    if (!occluded)
    {
        // The depth of a distant pixel is coarse: the offset grows with it.
        const float offset = 0.02f + 0.002f * viewDepth;
        TraceStats stats = TraceStatsZero();
        occluded = TraceAny(P + n * offset, L, 0.0f, 1e30f, scTlasNodeCount, stats);
    }
    return float2(occluded ? 1.0f - fade * strength : 1.0f, viewDepth);
}
