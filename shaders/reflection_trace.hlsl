// One deterministic world-space reflection per selected pixel. The screen
// supplies shading only, never visibility, so crossing a screen edge or
// moving behind the reflector does not change the first intersection.
#include "surface_cache_lighting.hlsl"

KROM_BUFFER_SRV(StructuredBuffer<float4>, gMaterials, 10);
#ifdef KROM_SSR_CACHE
KROM_BUFFER_SRV(StructuredBuffer<uint>,  gCellKeys, 12);
KROM_BUFFER_SRV(StructuredBuffer<uint4>, gCellA,    13);
KROM_BUFFER_SRV(StructuredBuffer<uint4>, gCellB,    14);
KROM_BUFFER_SRV(StructuredBuffer<uint>,  gCellAccum, 15);
SC_DEFINE_FIND(ReflectionCell, gCellKeys)

// Four samples on the hit plane. Project the cell centres onto that plane
// before hashing, so a sloped surface can cross a layer of the grid. Reject
// anchors on another surface and renormalise around missing neighbours.
float4 ReflectionGather(float3 p, float3 n, uint level)
{
    const float size = ScCellSizeOfLevel(level);
    const uint bucket = ScNormalBucket(n);
    const uint axis = bucket / 2u;
    const uint u = (axis + 1u) % 3u, v = (axis + 2u) % 3u;
    const float2 f = frac(float2(p[u], p[v]) / size - 0.5f);
    float4 sum = 0.0f;
    [loop] for (uint i = 0u; i < 4u; ++i)
    {
        const float2 corner = float2(i & 1u, i >> 1u);
        const float2 offset = (corner - f) * size;
        // Cyclic order (axis,u,v). FXC cannot write vector components by index.
        const float3 step = float3(-dot(offset, float2(n[u], n[v])) / n[axis], offset);
        const float3 q = p + (axis == 0u ? step : axis == 1u ? step.zxy : step.yzx);
        const uint slot = ReflectionCell(ScMakeKeyAt(ScCellOf(q, bucket, size), level, bucket));
        if (slot == SC_NONE)
            continue;
        const uint4 cell = gCellA[slot];
        const uint direct = gCellAccum[slot * SC_ACCUM_WORDS + SC_ACCUM_DIRECT];
        if (cell.w == 0u && direct == 0u)
            continue;
        const float plane = abs(dot(asfloat(gCellB[slot].xyz) - p, n));
        const float2 w = lerp(1.0f - f, f, corner);
        const float weight = w.x * w.y * saturate(1.0f - 2.0f * plane / size);
        const float3 indirect = cell.w > 0u ? asfloat(cell.xyz) : 0.0f;
        sum += float4(indirect + ScUnpackRgb9e5(direct), 1.0f) * weight;
    }
    return sum;
}
#endif

float3 ReflectionIrradiance(float3 p, float3 n)
{
#ifdef KROM_SSR_CACHE
    const uint level = ScLevel(p);
    float4 light = ReflectionGather(p, n, level);
    const float blend = ScNextLevelWeight(p, level);
    if (blend > 0.0f)
    {
        const float4 next = ReflectionGather(p, n, level + 1u);
        if (next.w > 0.0f)
            light = lerp(light, next, blend);
    }
    if (light.w > 1e-5f)
        return light.rgb / light.w;
    float3 indirect = 0.0f;
#else
    float3 indirect = ScFarFieldIrradiance(p, n);
#endif
#ifdef KROM_REFLECTION_MARKERS
    // Diagnostic only. Negative irradiance is a sentinel at the call site
    // so the marker stays visible even on black or emissive materials.
    return -1.0f;
#elif defined(KROM_REFLECTION_SHADOW)
    // Keep the brightest contribution separate. Accumulating the rest directly
    // avoids cancellation when a very bright source is occluded.
    float3 strongest = 0.0f;
    float weight = 0.0f;
    uint chosen = 0u;
    [loop] for (uint j = 0u; j < min(lightCount, 7u); ++j)
    {
        float3 contribution;
        if (lights[j].params.w < 0.5f)
        {
            const float cosine = saturate(dot(n, normalize(-lights[j].positionWS.xyz)));
            contribution = lights[j].colorIntensity.rgb * (lights[j].colorIntensity.w * cosine);
        }
        else
        {
            float3 L;
            float dist;
            contribution = ScLocalLightIrradiance(j, p, n, L, dist);
        }
        const float candidate = dot(contribution, float3(0.2126f, 0.7152f, 0.0722f));
        if (candidate > weight)
        {
            indirect += strongest;
            strongest = contribution;
            chosen = j;
            weight = candidate;
        }
        else
            indirect += contribution;
    }
    [branch] if (weight > 0.0f)
    {
#ifdef KROM_EXPERIMENT_RAY_OFFSET
        const float3 origin = KromOffsetRayOrigin(p, n);
#else
        const float3 origin = p + n * 0.001f;
#endif
        const bool sun = lights[chosen].params.w < 0.5f;
        const float3 toLight = sun ? -lights[chosen].positionWS.xyz : lights[chosen].positionWS.xyz - origin;
        const float limit = sun ? 1e30f : length(toLight) - 0.001f;
        if (limit <= 0.0f)
            return indirect + strongest;
        TraceStats stats = TraceStatsZero();
        if (!TraceShadow(origin, normalize(toLight), 0.0f, limit, scTlasNodeCount, stats))
            indirect += strongest;
    }
    return indirect;
#else
    // A newly exposed surface may have no cache entry yet. Use analytic
    // lighting without launching a second set of rays towards the lights.
    [loop] for (uint i = 0; i < min(lightCount, 7u); ++i)
    {
        if (lights[i].params.w < 0.5f)
        {
            float NoL = saturate(dot(n, normalize(-lights[i].positionWS.xyz)));
            indirect += lights[i].colorIntensity.rgb * (lights[i].colorIntensity.w * NoL);
        }
        else
        {
            float3 L;
            float dist;
            indirect += ScLocalLightIrradiance(i, p, n, L, dist);
        }
    }
    return indirect;
#endif
}

#ifdef KROM_MIRROR_MOTION
// The compute ray list invalidates every pixel, including misses and
// omitted rays. The trace dispatch then repopulates eligible pixels only.
// scGatherFrame holds the reflection instance count in these two kernels.
// Keep the instance tags contiguous. Clearing only these words costs
// four bytes per pixel, even when most of the view is matte. Layout in
// uints: 16 per instance, one tag per pixel, seven payload words per pixel.
RWStructuredBuffer<uint> gMirrorNext : register(u3);
uint MirrorIndex(uint2 pixel)
{
    return pixel.y * uint(screenSize.x) + pixel.x;
}
uint MirrorTag(uint index)
{
    return 16u * scGatherFrame + index;
}
uint MirrorPayload(uint index)
{
    return MirrorTag(uint(screenSize.x) * uint(screenSize.y)) + 7u * index;
}
void MirrorWrite4(uint at, uint4 data)
{
    [unroll] for (uint k = 0u; k < 4u; ++k)
        gMirrorNext[at + k] = data[k];
}
#ifdef KROM_SSR_RAY_LIST
void MirrorPrepare(uint2 pixel)
{
    const uint index = MirrorIndex(pixel);
    gMirrorNext[MirrorTag(index)] = 0u;
    const uint pixels = uint(screenSize.x) * uint(screenSize.y);
    for (uint id = index; id < scGatherFrame; id += pixels)
    {
        const BvhInstance inst = gInstances[id];
        MirrorWrite4(16u * id, uint4(inst.entity, inst.submesh, inst.blasTriangleOffset, inst.materialId));
        [unroll] for (uint i = 0u; i < 3u; ++i)
            MirrorWrite4(16u * id + 4u * (i + 1u), asuint(inst.objectToWorld[i]));
    }
}
#elif defined(KROM_SSR_RAY_COMPUTE)
KROM_BUFFER_SRV(StructuredBuffer<uint>, gMirrorLast, 4);
uint4 MirrorRead4(uint at)
{
    return uint4(gMirrorLast[at], gMirrorLast[at + 1u], gMirrorLast[at + 2u], gMirrorLast[at + 3u]);
}

float4 MirrorResolve(int2 pixel, float3 planePoint, float3 planeN, float3 hitPoint, TraceHit hit, float4 value)
{
    const BvhInstance inst = gInstances[hit.instance];
    // Skinned objects are shadow-only in the GI tree. A rigid transform
    // cannot reconstruct deformed vertices. Alpha-tested holes also move.
    if ((inst.flags & (64u | 8u)) != 0u || value.a < 0.95f)
        return value;
    const uint index = MirrorIndex(uint2(pixel));
    const uint id = MirrorPayload(index);
    const uint2 packed = f32tof16(value.xz) | (f32tof16(value.yw) << 16u);
    const float planeD = dot(planeN, planePoint);
    // Keep only one raw frame. Accumulating the filtered value would
    // compound the final TAA's history and lengthen trails after stopping.
    gMirrorNext[MirrorTag(index)] = hit.instance + 1u;
    gMirrorNext[id] = hit.triangleIndex;
    gMirrorNext[id + 1u] = packed.x;
    gMirrorNext[id + 2u] = packed.y;
    MirrorWrite4(id + 3u, asuint(float4(planeN, planeD)));
    if (scPrevCamera.w < 0.5f)
        return value;

    const uint row = 16u * hit.instance;
    if (any(MirrorRead4(row) != uint4(inst.entity, inst.submesh, inst.blasTriangleOffset, inst.materialId)))
        return value;
    float4 local = float4(0, 0, 0, 1);
    float3 lastHit;
    [unroll] for (uint i = 0u; i < 3u; ++i)
        local[i] = dot(inst.worldToObject[i], float4(hitPoint, 1.0f));
    [unroll] for (uint j = 0u; j < 3u; ++j)
        lastHit[j] = dot(asfloat(MirrorRead4(row + 4u * (j + 1u))), local);

    // Reproject the virtual image behind a fixed planar mirror. This is
    // equivalent to subtracting current-minus-previous UV from current UV.
    // Anchor the current virtual hit on the actual eye ray. Mirroring
    // hitPoint directly would also reflect the origin bias and shift
    // the sampled pixel even with a static camera and a static surface.
    const float3 eyeRay = normalize(planePoint - cameraPositionWS.xyz);
    const float3 image = planePoint + eyeRay * hit.t + reflect(lastHit - hitPoint, planeN);
    const float4 clip = mul(scPrevViewProj, float4(image, 1.0f));
    if (!(clip.w > 1e-5f))
        return value;
    const float2 uv = float2(0.5f, -0.5f) * clip.xy / clip.w + 0.5f;
    if (!(all(uv >= 0.0f) && all(uv < 1.0f)))
        return value;
    const uint oldIndex = MirrorIndex(min(uint2(uv * screenSize.xy), uint2(screenSize.xy) - 1u));
    if (gMirrorLast[MirrorTag(oldIndex)] != hit.instance + 1u)
        return value;
    const uint old = MirrorPayload(oldIndex);
    if (gMirrorLast[old] != hit.triangleIndex)
        return value;
    const float4 plane = asfloat(MirrorRead4(old + 3u));
    if (dot(plane.xyz, planeN) < 0.99995f || abs(dot(plane.xyz, planePoint) - plane.w) > 0.002f)
        return value;
    const uint2 prior = uint2(gMirrorLast[old + 1u], gMirrorLast[old + 2u]);
    const float4 previous = float4(f16tof32(prior & 65535u), f16tof32(prior >> 16u)).xzyw;
    // Do not drag a changing highlight or cached illumination onto the
    // newly visible surface. Confidence remains that of the current ray.
    if (any(abs(previous - value) > 0.025f))
        return value;
    const float travel = length(uv * screenSize.xy - (float2(pixel) + 0.5f));
    const float reuse = 0.25f * (1.f - smoothstep(0.5f, 6.f, travel));
    return float4(lerp(value.rgb, previous.rgb, reuse), value.a);
}
#endif
#endif

#if defined(KROM_MIRROR_MOTION) && defined(KROM_SSR_RAY_COMPUTE)
float4 TraceReflection(float3 origin, float3 R, float roughness, float bias,
                       int2 mirrorPixel, float3 mirrorPoint, float3 mirrorNormal, float normalAgreement)
#else
float4 TraceReflection(float3 origin, float3 R, float roughness, float bias)
#endif
{
    TraceStats stats = TraceStatsZero();
    TraceHit hit;
    if (!TraceClosest(origin, R, bias, ssrMaxDistance, scTlasNodeCount, hit, stats))
        return 0.0f;

    const float3 p = origin + hit.t * R;
    const float3 n = dot(hit.normalWS, R) > 0.0f ? -hit.normalWS : hit.normalWS;
    const float4 clip = mul(viewProjMatrix, float4(p, 1.0f));
    const float2 uv = float2(0.5f, -0.5f) * clip.xy / max(clip.w, 1e-6f) + 0.5f;
    float visible = 0.0f;
    float3 color = 0.0f;
    if (clip.w > 0.0f && all(uv > 0.0f) && all(uv < 1.0f) && dot(n, cameraPositionWS.xyz - p) > 0.0f)
    {
        // Check the actual HDR texel's depth. Bilinear colour could pick
        // up the foreground at an occluder's silhouette.
        const int2 pixel = int2(uv * screenSize.xy);
        const float depth = tSceneDepth.Load(int3(pixel, 0));
        const float2 centre = (float2(pixel) + 0.5f) / screenSize.xy;
        const float3 delta = WorldFromDepth(centre, depth) - p;
        const float tolerance = max(0.005f, ViewDepth(p) * 0.004f);
        const float2 edge = min(uv, 1.0f - uv) * screenSize.xy;
        visible = smoothstep(0.0f, 16.0f, min(edge.x, edge.y)) *
                  (1.0f - smoothstep(tolerance, 2.0f * tolerance, length(delta)));
        color = tSceneColor.Load(int3(pixel, 0)).rgb;
    }
    [branch] if (visible < 1.0f)
    {
        const uint id = gInstances[hit.instance].materialId;
        float3 albedo = 0.5f;
        float3 emission = 0.0f;
        if (id < scMaterialCount)
        {
            albedo = gMaterials[2u * id].rgb;
            emission = gMaterials[2u * id + 1u].rgb;
        }
#ifdef KROM_REFLECTION_MARKERS
        const float3 irradiance = ReflectionIrradiance(p, n);
        const float3 fallback = irradiance.x < 0.0f ? float3(8, 0, 8) : emission + albedo * irradiance / SC_PI;
        color = lerp(fallback, color, visible);
#else
        color = lerp(emission + albedo * ReflectionIrradiance(p, n) / SC_PI, color, visible);
#endif
    }
    color = max(color, 0.0f);
    const float confidence = (1.0f - smoothstep(0.9f, 1.0f, hit.t / ssrMaxDistance)) *
                             (1.0f - smoothstep(ssrMaxRoughness * 0.6f, ssrMaxRoughness, roughness));
    const float4 result = float4(color * (confidence / (1.0f + Luminance(color))), confidence);
#if defined(KROM_MIRROR_MOTION) && defined(KROM_SSR_RAY_COMPUTE)
    [branch] if (roughness <= 0.1f && normalAgreement > 0.99995f)
        return MirrorResolve(mirrorPixel, mirrorPoint, mirrorNormal, p, hit, result);
#endif
    return result;
}
