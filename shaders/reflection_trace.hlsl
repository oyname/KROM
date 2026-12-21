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
}

float4 TraceReflection(float3 origin, float3 R, float roughness, float bias)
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
        color = lerp(emission + albedo * ReflectionIrradiance(p, n) / SC_PI, color, visible);
    }
    color = max(color, 0.0f);
    const float confidence = (1.0f - smoothstep(0.9f, 1.0f, hit.t / ssrMaxDistance)) *
                             (1.0f - smoothstep(ssrMaxRoughness * 0.6f, ssrMaxRoughness, roughness));
    return float4(color * (confidence / (1.0f + Luminance(color))), confidence);
}
