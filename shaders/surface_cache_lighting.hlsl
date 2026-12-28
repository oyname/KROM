// =============================================================================
// KROM Engine - shaders/surface_cache_lighting.hlsl
// Direct light of the local lights (point, spot) at a point of the scene, for
// the kernels of the radiance cache and the final gather (doc/PLAN_GI.md,
// package 5). Needs scene_bvh_trace.hlsl and the PerFrame block
// (surface_cache_common.hlsl) in front.
// =============================================================================
#ifndef KROM_SURFACE_CACHE_LIGHTING_HLSL
#define KROM_SURFACE_CACHE_LIGHTING_HLSL

#include "light_attenuation.hlsl"
#include "area_ltc.hlsl"

float ScCalcAttenuation(float dist, float range)
{
    return KromDistanceAttenuation(dist, range);
}

// Irradiance of the local light j at p (normal n) without its shadow; L and
// dist: the way to the light.
float3 ScLocalLightIrradiance(uint j, float3 p, float3 n, out float3 L, out float dist)
{
    const float3 toL = lights[j].positionWS.xyz - p;
    dist = length(toL);
    L = toL / max(dist, 1e-6f);
    if (dist < 1e-4f)
        return float3(0.0f, 0.0f, 0.0f);
    if (lights[j].params.w > 2.5f)
    {
        KromRect rect = KromAreaRect(toL, lights[j].directionWS, lights[j].params.xyz, lights[j].positionWS.w);
        dist = length(rect.c);
        L = rect.c / max(dist, 1e-6f);
        return lights[j].colorIntensity.rgb * (lights[j].colorIntensity.w * 3.14159265f * KromAreaDiffuse(rect, n));
    }
    const float NoL = dot(n, L);
    float atten = ScCalcAttenuation(dist, lights[j].params.z);
    if (lights[j].params.w > 1.5f)
    {
        atten *= KromSpotAttenuation(L, normalize(lights[j].directionWS.xyz), lights[j].params.x, lights[j].params.y);
    }
    if (NoL <= 0.0f || atten <= 0.0f)
        return float3(0.0f, 0.0f, 0.0f);
    return lights[j].colorIntensity.rgb * (lights[j].colorIntensity.w * atten * NoL);
}

// A local light shines out of its own housing: faces turned towards the
// receiver do not block it (the lamp mesh around a point light).
#if defined(SC_MOVING_SHADOWS) && defined(SC_KERNEL_RESOLVE)
// Same first accepted blocker as TraceAny. Capture its settling flag without
// a second traversal or an iteration over the dirty boxes.
static bool scUnsettledBlocker = false;
bool ScBlockerVisibility(float3 origin, float3 direction, float tMin, float tMax,
                         uint tlasNodeCount, inout TraceStats stats)
{
    if (tlasNodeCount == 0u) return false;
    const float3 invDir = BvhSafeInverse(direction);
    const float closest = tMax;
    BVH4_TRAVERSE(BVH_QUERY_VISIBILITY,
        scUnsettledBlocker = scUnsettledBlocker || (inst.flags & 1u) == 0u;
        return true;)
    return false;
}
#define SC_LIGHT_OCCLUDED ScBlockerVisibility
#else
#define SC_LIGHT_OCCLUDED TraceAny
#endif

bool ScLocalLightOccluded(float3 p, float3 L, float dist, inout TraceStats stats)
{
    gBvhIgnoreFrontFaces = true;
    const bool occluded = SC_LIGHT_OCCLUDED(p, L, 0.0f, dist - 1e-3f, scTlasNodeCount, stats);
    gBvhIgnoreFrontFaces = false;
    return occluded;
}

// One local light with an occlusion ray, standing in for all of them. It is
// picked in proportion to what it would give unshadowed (distance, angle,
// cone: no ray needed for that), and its value is divided by that chance.
// Picked evenly among all local lights, a hit next to a lamp got that lamp
// with one ray in seven and then seven times its light.
float3 ScLocalLightsSampled(float3 p, float3 n, inout uint seed, inout TraceStats stats)
{
    const float3 luma = float3(0.2126f, 0.7152f, 0.0722f);
    const uint count = min(lightCount, 7u);
#ifdef KROM_OPT_GI_TRACE
    // A lone sun has no local candidates. Do not consume a random value.
    // Keep both scans for local lights to preserve shader rounding.
    [branch] if (count == 1u && lights[0].params.w < 0.5f)
        return float3(0.0f, 0.0f, 0.0f);
#endif
    float total = 0.0f;
    [loop] for (uint i = 0u; i < count; ++i)
    {
        if (lights[i].params.w < 0.5f)
            continue;
        float3 L;
        float dist;
        total += dot(ScLocalLightIrradiance(i, p, n, L, dist), luma);
    }
    if (total <= 1e-9f)
        return float3(0.0f, 0.0f, 0.0f);
    float pick = ScRandom(seed) * total;
    float3 chosen = float3(0.0f, 0.0f, 0.0f);
    float3 chosenL = float3(0.0f, 1.0f, 0.0f);
    float chosenDist = 0.0f;
    float chosenWeight = 0.0f;
    [loop] for (uint j = 0u; j < count; ++j)
    {
        if (lights[j].params.w < 0.5f)
            continue;
        float3 L;
        float dist;
        const float3 unshadowed = ScLocalLightIrradiance(j, p, n, L, dist);
        const float weight = dot(unshadowed, luma);
        if (weight <= 0.0f)
            continue;
        // The last light with a share stays chosen if rounding leaves the pick behind it.
        chosen = unshadowed;
        chosenL = L;
        chosenDist = dist;
        chosenWeight = weight;
        pick -= weight;
        if (pick <= 0.0f)
            break;
    }
    if (chosenWeight <= 0.0f || ScLocalLightOccluded(p, chosenL, chosenDist, stats))
        return float3(0.0f, 0.0f, 0.0f);
    return chosen * (total / chosenWeight);
}

// Every local light with its own occlusion ray: exact, for the few points per
// frame that can afford it (the cells' stored direct light).
float3 ScLocalLightsAll(float3 p, float3 n, inout TraceStats stats)
{
    float3 e = float3(0.0f, 0.0f, 0.0f);
    const uint count = min(lightCount, 7u);
    [loop] for (uint j = 0u; j < count; ++j)
    {
        if (lights[j].params.w < 0.5f)
            continue;
        float3 L;
        float dist;
        const float3 unshadowed = ScLocalLightIrradiance(j, p, n, L, dist);
        if (dot(unshadowed, float3(1.0f, 1.0f, 1.0f)) <= 1e-6f)
            continue;
        if (!ScLocalLightOccluded(p, L, dist, stats))
            e += unshadowed;
    }
    return e;
}

#if defined(KROM_OPT_SUN_BLOCKER) && defined(SC_KERNEL_RESOLVE) && !defined(SC_MOVING_SHADOWS)
// Private to one invocation. Only remember opaque hits of this visibility
// query, never hits from the alpha-ignoring offset checks. Instance buffers
// and flags cannot change between these samples of the same cell.
static uint2 scSunBlocker = uint2(0xffffffffu, 0u);

bool ScSunBlocked(float3 origin, float3 direction, inout TraceStats stats)
{
    if (scTlasNodeCount == 0u)
        return false;
    const float tMin = 0.0f;
    const float closest = 1e30f;
    [branch] if (scSunBlocker.x != 0xffffffffu)
    {
        const BvhInstance candidate = gInstances[scSunBlocker.x];
        float t, u, v;
        if (BvhRayTriangle(gBlasTriangles[scSunBlocker.y],
                           BvhRowsPoint(candidate.worldToObject, origin),
                           BvhRowsDirection(candidate.worldToObject, direction),
                           tMin, closest, gBvhIgnoreFrontFaces, t, u, v))
            return true;
    }
    const float3 invDir = BvhSafeInverse(direction);
    BVH4_TRAVERSE(BVH_QUERY_VISIBILITY,
        if (alphaMode == BVH_ALPHA_OPAQUE) scSunBlocker = uint2(instanceIndex, first + i);
        return true;)
    return false;
}
#endif

// The directional lights, each with an occlusion ray.
float3 ScSunIrradiance(float3 p, float3 n, inout TraceStats stats)
{
    float3 e = float3(0.0f, 0.0f, 0.0f);
    const uint count = min(lightCount, 7u);
    [loop] for (uint i = 0u; i < count; ++i)
    {
        if (lights[i].params.w >= 0.5f)
            continue;
        const float3 L = normalize(-lights[i].positionWS.xyz);
        const float NoL = dot(n, L);
        if (NoL <= 0.0f)
            continue;
#if defined(KROM_OPT_SUN_BLOCKER) && defined(SC_KERNEL_RESOLVE) && !defined(SC_MOVING_SHADOWS)
        if (!ScSunBlocked(p, L, stats))
#else
        if (!SC_LIGHT_OCCLUDED(p, L, 0.0f, 1e30f, scTlasNodeCount, stats))
#endif
            e += lights[i].colorIntensity.rgb * (lights[i].colorIntensity.w * NoL);
    }
    return e;
}

#undef SC_LIGHT_OCCLUDED
#endif // KROM_SURFACE_CACHE_LIGHTING_HLSL
