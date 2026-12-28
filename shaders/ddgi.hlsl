// Desktop DDGI. Each toroidal slot stores a signed world cell and six
// directional irradiance lobes with the first two moments of ray distance.
// The surface cache supplies hit radiance, including indirect bounces.
#ifdef DDGI_TRACE
#include "scene_bvh_trace.hlsl"
#endif
#if defined(DDGI_TRACE) || defined(DDGI_STABLE_EDGES)
#define SC_WITH_ENVIRONMENT 1
#endif
#include "surface_cache_common.hlsl"
#include "gi_texel.hlsl"

KROM_BUFFER_SRV(StructuredBuffer<uint4>, field, 6);
KROM_BUFFER_SRV(StructuredBuffer<uint>, keys, 12);
KROM_BUFFER_SRV(StructuredBuffer<uint4>, cells, 13);
KROM_BUFFER_SRV(StructuredBuffer<uint>, accum, 15);
SC_DEFINE_FIND(FindCell, keys)

static const int3 Dim = int3(16, 8, 16);
static const float3 Offset = float3(0.39f, 0.53f, 0.41f);
#ifdef DDGI_FORWARD_GRID
// Keep the lattice world-aligned. Only the set of resident cells follows
// the view, so overlapping cells retain their keys when the camera turns.
static const float MaxDistance = 2.5f;
static const float PeakFactor = 8.0f;
static const float3 Spacing = float3(1.25f, 1.0f, 1.25f);
float3 GridCentre()
{
    const float3 forward = normalize(cameraForwardWS.xyz);
    return cameraPositionWS.xyz + forward * (5.25f / max(ScProbeDistance(forward / Spacing), 1e-5f));
}
int3 GridMin() { return int3(round((GridCentre() - Offset) / Spacing - 0.5f * float3(Dim - 1))); }
#else
static const float MaxDistance = 2.0f;
static const float PeakFactor = 3.0f;
static const float3 Spacing = float3(1.0f, 1.0f, 1.0f);
int3 GridMin() { return int3(floor(cameraPositionWS.xyz - Offset)) - Dim / 2; }
#endif
uint Address(int3 cell)
{
    const uint3 p = uint3(cell) & uint3(Dim - 1);
    return 7u * (p.x + 16u * (p.y + 8u * p.z));
}

#if !defined(DDGI_TRACE) || defined(DDGI_HYBRID)
#ifdef SC_APPLY_MSAA
Texture2DMS<float> zBuffer : register(t8);
#else
Texture2D<float> zBuffer : register(t8);
#endif
float Depth(int2 p)
{
#ifdef SC_APPLY_MSAA
    return zBuffer.Load(p, 0);
#else
    return zBuffer.Load(int3(p, 0));
#endif
}

float3 Position(int2 p, float z)
{
    float2 center = float2(p) + 0.5f;
#ifdef SC_APPLY_MSAA
    center += zBuffer.GetSamplePosition(0);
#endif
    const float2 uv = center / float2(scViewportWidth, scViewportHeight);
    const float4 v = mul(invViewProjMatrix, float4(uv * float2(2,-2) + float2(-1,1), z, 1));
    return v.xyz / v.w;
}

float3 Tangent(int2 p, int2 stepDir, float z, float3 pos)
{
    const int2 end = int2(scViewportWidth, scViewportHeight) - 1;
    const int2 l = max(p - stepDir, 0), r = min(p + stepDir, end);
    const float a = Depth(l), b = Depth(r);
    const bool useR = all(p >= stepDir) && (b <= 0.0f || abs(a-z) < abs(b-z)) ? false : any(r != p);
    return useR ? Position(r,b) - pos : pos - Position(l,a);
}

float3 SurfaceNormal(int2 p, float z, float3 world, float3 eye)
{
    float3 n = cross(Tangent(p,int2(1,0),z,world), Tangent(p,int2(0,1),z,world));
    n = dot(n,n) > 1e-14f ? normalize(n) : eye;
    return dot(n,eye) < 0.0f ? -n : n;
}
#endif

#ifdef DDGI_HYBRID
// Match ScreenCount in DdgiFeature.cpp. Increase spacing on large targets
// instead of truncating the last rows. Each probe owns two uint4 records.
uint ScreenSpacing()
{
    return max(24u, max((scViewportWidth + 79u) / 80u, (scViewportHeight + 49u) / 50u));
}
uint2 ScreenTiles(uint stepSize)
{
    return (uint2(scViewportWidth, scViewportHeight) + stepSize - 1u) / stepSize;
}
uint ScreenSlot(uint tile) { return 2048u * 13u + tile * 2u; }
#endif

#ifdef DDGI_TRACE
KROM_BUFFER_SRV(StructuredBuffer<float4>, materials, 10);
RWStructuredBuffer<uint4> nextField : register(u0);
groupshared float3 directions[32];
groupshared float4 samples[32];

float4 ProbeRay(float3 o, float3 d)
{
    TraceStats stats = TraceStatsZero();
    TraceHit hit;
    float3 light;
    float distance = MaxDistance; // maximum separation of a receiver and its eight neighbours
    const float limit = scRayLength > 0.0f ? scRayLength : 1e30f;
    if (TraceClosest(o, d, 0.001f, limit, scTlasNodeCount, hit, stats))
    {
        float3 n = hit.normalWS;
        if (dot(n, d) > 0.0f) n = -n;
        distance = min(distance, hit.t);
        const uint mat = gInstances[hit.instance].materialId;
        float3 albedo = 0.5f;
        light = 0.0f;
        if (mat < scMaterialCount)
        {
            albedo = materials[2u * mat].rgb;
            light = materials[2u * mat + 1u].rgb;
        }
        const uint i = FindCell(ScMakeKey(o + d * hit.t, n));
        if (i != SC_NONE)
        {
            const uint4 cell = cells[i];
            const float3 direct = ScUnpackRgb9e5(accum[i * SC_ACCUM_WORDS + SC_ACCUM_DIRECT]);
            light += (direct + (cell.w ? asfloat(cell.xyz) : 0.0f)) * albedo / SC_PI;
        }
    }
    else
    {
        bool sky = true;
        if (scRayLength > 0.0f)
            sky = !TraceAny(o, d, limit, 1e30f, scTlasNodeCount, stats);
        light = ScFarFieldIrradiance(o + d * min(limit, 1e4f), d, sky) / SC_PI;
    }
    light = clamp(light, 0.0f, SC_MAX_RADIANCE);
    light *= min(1.0f, scGatherMaxRayRadiance / max(max(light.r, max(light.g, light.b)), 1e-6f));
    return float4(light, distance);
}

#ifdef DDGI_HYBRID
// Sample visible surfaces at the grid boundary and beyond. The extra margin
// brings history up to date before the blend starts at 5.8 cells.
void TraceScreenProbe(uint tile, uint lane)
{
    const uint base = ScreenSlot(tile);
    const uint stepSize = ScreenSpacing();
    const uint columns = ScreenTiles(stepSize).x;
    const uint2 centre = uint2(tile % columns, tile / columns) * stepSize + stepSize / 2u;
    const int2 p = int2(min(centre, uint2(scViewportWidth, scViewportHeight) - 1u));
    const float z = Depth(p);
    const float3 world = Position(p, z);
    const float3 a = abs(world - GridCentre()) / Spacing;
    if (z <= 0.0f || max(max(a.x, a.z), a.y * (7.0f / 3.0f)) < 4.8f)
    {
        if (lane == 0u)
        {
            nextField[base] = 0u;
            nextField[base + 1u] = 0u;
        }
        return;
    }
    const float3 eye = normalize(cameraPositionWS.xyz - world);
    const float3 n = SurfaceNormal(p, z, world, eye);
    // Cosine-weighted hemisphere, R2 sequence with a separate shift per tile.
    const uint rayCount = 16u;
    if (lane < rayCount)
    {
        const uint index = scFrame * rayCount + lane;
        const uint2 shift = uint2(ScPcg(tile), ScPcg(tile + 32571u));
        const uint2 bits = shift + index * uint2(3242174889u, 2447445414u);
        const float2 uv = float2(bits >> 8u) / 16777216.0f;
        const float3 t = normalize(cross(n, abs(n.x) > 0.5f ? float3(0,1,0) : float3(1,0,0)));
        const float3 b = cross(n, t);
        const float angle = uv.y * 2.0f * SC_PI;
        const float3 d = n * sqrt(1.0f - uv.x) + sqrt(uv.x) * (cos(angle) * t + sin(angle) * b);
        samples[lane] = ProbeRay(world + n * 0.004f, d);
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane != 0u) return;

    float3 light = 0.0f;
    [unroll] for (uint j = 0u; j < rayCount; ++j) light += samples[j].rgb;
    light *= SC_PI / float(rayCount);
    uint age = 1u;
#ifdef DDGI_HISTORY
    // Same tile only. Reject the old estimate at disocclusions, large
    // camera steps, and changes of surface orientation.
    const uint4 prev = field[base];
    const uint4 value = field[base + 1u];
    const float3 delta = asfloat(prev.xyz) - world;
    const float reach = max(0.06f, 0.026f * length(cameraPositionWS.xyz - world));
    if (value.w != 0u && dot(ScOctDecode(prev.w), n) > 0.95f &&
        length(delta) < reach && abs(dot(n, delta)) < 0.25f * reach)
    {
        age = min(value.w + 1u, 48u);
        light = lerp(asfloat(value.xyz), light, rcp(float(age)));
    }
#endif
    nextField[base] = uint4(asuint(world), ScOctEncode(n));
    nextField[base + 1u] = uint4(asuint(light), age);
}
#endif

[numthreads(32, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    const uint id = group.x;
#ifdef DDGI_HYBRID
    if (id >= 2048u)
    {
        TraceScreenProbe(id - 2048u, lane);
        return;
    }
#endif
    const int3 cell = GridMin() + int3(id & 15u, (id >> 4u) & 7u, id >> 7u);
    const uint base = Address(cell);
#if defined(DDGI_THROTTLE_OFFSCREEN) && defined(DDGI_HISTORY)
    // Keep the full rate for every cell that can feed the visible gather,
    // including the tangential neighbour filter and the surface bias.
    // A stride of three still visits all eight Fibonacci phases.
    const uint4 resident = field[base];
    if (resident.w >= 16u && all(asint(resident.xyz) == cell) &&
        (scFrame + base) % 3u != 0u)
    {
        const float3 centre = float3(cell) * Spacing + Offset;
        const float4 clip = mul(viewProjMatrix, float4(centre, 1));
        const float4 planes = clip.wwww + float4(clip.xy, -clip.xy);
        bool outside = false;
        [unroll] for (uint j = 0u; j < 4u; ++j)
        {
            const float3 axis = viewProjMatrix[3].xyz +
                (j < 2u ? 1.0f : -1.0f) * viewProjMatrix[j & 1u].xyz;
            const float3 extent = abs(axis) * Spacing;
            const float radius = extent.x + extent.y + extent.z +
                max(max(extent.x, extent.y), extent.z) + 0.275f * length(axis);
            outside = outside || planes[j] < -radius;
        }
        if (outside)
        {
            if (lane < 7u) nextField[base + lane] = field[base + lane];
            if (lane < 6u)
            {
                const uint slot = 7u * 2048u + (base / 7u) * 6u + lane;
                nextField[slot] = field[slot];
            }
            return;
        }
    }
#endif
    // Eight interleaved Fibonacci sets. Their phase is tied to world space.
    const uint phase = (scFrame + ScPcg(base)) & 7u;
    const float u = (float(lane) + (float(phase) + 0.5f) / 8.0f) / 32.0f;
    const float y = 1.0f - 2.0f * u;
    const float angle = 2.0f * SC_PI * frac(float(lane) * 0.61803399f + float(phase) * 0.375f);
    const float r = sqrt(saturate(1.0f - y*y));
    const float3 d = float3(cos(angle) * r, y, sin(angle) * r);
    directions[lane] = d;
    samples[lane] = ProbeRay(float3(cell) * Spacing + Offset, d);
    GroupMemoryBarrierWithGroupSync();
    if (lane >= 6u) return;

    float3 axis = 0.0f;
    axis[lane >> 1u] = (lane & 1u) ? -1.0f : 1.0f;
    float4 energy = 0.0f;
    float3 moments = 0.0f;
    [loop] for (uint j = 0; j < 32u; ++j)
    {
        float w = saturate(dot(directions[j], axis));
        energy += float4(samples[j].rgb, 1.0f) * w;
        const float t = samples[j].w;
        w *= w; w *= w; w *= w;
        moments += float3(t, t*t, 1.0f) * w;
    }
    float3 irradiance = SC_PI * energy.rgb / max(energy.w, 1e-5f);
    float2 depth = moments.xy / max(moments.z, 1e-5f);
    // Separate the accumulated estimate from its display value. Low-pass
    // the residual eight-phase ripple without filtering across surfaces.
    const uint display = 7u * 2048u + (base / 7u) * 6u + lane;
    float3 filtered = irradiance;
    uint age = 1u;
#ifdef DDGI_HISTORY
    const uint4 previous = field[base];
    if (all(asint(previous.xyz) == cell))
    {
        age = min(96u, previous.w + 1u);
        const uint4 old = field[base + 1u + lane];
        const float2 oldDepth = float2(f16tof32(old.w), f16tof32(old.w >> 16u));
        const float alpha = rcp(float(age));
        // Limit isolated bright hits without shifting their hue. Let newly
        // exposed cells collect a full angular cycle before limiting changes.
        const float3 prior = asfloat(old.xyz);
        if (age > 8u)
        {
            const float3 luma = float3(0.2126f, 0.7152f, 0.0722f);
            const float limit = 0.05f + PeakFactor * dot(prior, luma);
            irradiance *= min(1.0f, limit / max(dot(irradiance, luma), 1e-6f));
        }
        irradiance = lerp(prior, irradiance, alpha);
#ifdef DDGI_FORWARD_GRID
        // Smooth the display estimate in the lobe tangent plane. Opposing
        // distance moments attenuate neighbours near likely occluders.
        // Never feed this spatial average back into the ray estimate.
        float4 neighbours = float4(irradiance, 1.0f);
        [loop] for (uint j = 0u; j < 4u; ++j)
        {
            const uint dim = ((lane >> 1u) + 1u + (j >> 1u)) % 3u;
            const uint dir = 2u * dim + (j & 1u);
            int3 other = cell;
            other[dim] += (j & 1u) ? -1 : 1;
            const uint slot = Address(other);
            if (any(asint(field[slot].xyz) != other)) continue;
            const float a = f16tof32(field[base + 1u + dir].w);
            const float b = f16tof32(field[slot + 1u + (dir ^ 1u)].w);
            const float weight = 0.38f * smoothstep(0.7f, 1.0f, min(a,b) / Spacing[dim]);
            neighbours += weight * float4(asfloat(field[slot + 1u + lane].xyz), 1.0f);
        }
        filtered = lerp(asfloat(field[display].xyz), neighbours.rgb / neighbours.a, max(alpha, 0.125f));
#else
        filtered = lerp(asfloat(field[display].xyz), irradiance, max(alpha, 0.125f));
#endif
        depth = lerp(oldDepth, depth, max(alpha, 0.025f));
    }
#endif
    nextField[display] = uint4(asuint(filtered), 0u);
    if (lane == 0u) nextField[base] = uint4(asuint(cell), age);
    nextField[base + 1u + lane] = uint4(asuint(irradiance), f32tof16(depth.x) | (f32tof16(depth.y) << 16u));
}
#else
float3 ReadIrradiance(uint base, float3 n)
{
    const uint display = 7u * 2048u + (base / 7u) * 6u;
    float3 sum = 0.0f;
    [unroll] for (uint i = 0; i < 3u; ++i)
        sum += n[i]*n[i] * asfloat(field[display + 2u*i + (n[i] < 0 ? 1u : 0u)].xyz);
    return sum;
}

float Visibility(uint base, float3 delta, float dist)
{
    float2 m = 0.0f;
    const float3 w = delta * delta / max(dist * dist, 1e-8f);
    [unroll] for (uint i = 0; i < 3u; ++i)
    {
        const uint v = field[base + 1u + 2u*i + (delta[i] < 0 ? 1u : 0u)].w;
        m += w[i] * float2(f16tof32(v), f16tof32(v >> 16u));
    }
    const float variance = max(0.02f, m.y - m.x*m.x);
    const float gap = max(0.0f, dist - m.x);
    const float p = variance / (variance + gap*gap);
    return p;
}

KROM_BUFFER_SRV(StructuredBuffer<uint4>, anchors, 14);

// Beyond the probe volume, interpolate the display values along the receiving
// surface. Reject unrelated sheets and renormalize sparse neighbourhoods.
float4 SurfaceLight(float3 world, float3 n)
{
    const uint level = ScLevel(world);
    const float size = ScCellSizeOfLevel(level);
    const uint bucket = ScNormalBucket(n);
    float4 sum = 0.0f;
    [loop] for (uint i = 0u; i < 4u; ++i)
    {
        float weight;
        const int3 q = ScSurfaceTap(world, n, size, bucket, i, weight);
        const uint slot = FindCell(ScMakeKeyAt(q, level, bucket));
        if (slot == SC_NONE || cells[slot].w == 0u) continue;
        weight *= ScSurfaceWeight(world, n, size, anchors[slot]);
        const uint word = slot * SC_ACCUM_WORDS + SC_ACCUM_DISPLAY;
        const float3 cached = asfloat(uint3(accum[word], accum[word+1u], accum[word+2u]));
        sum += float4(cached, 1.0f) * weight;
    }
    return sum;
}

#ifdef DDGI_HYBRID
float4 ScreenGather(int2 pixel, float3 world, float3 n)
{
    const uint stepSize = ScreenSpacing();
    const float2 coord = (float2(pixel) - float(stepSize / 2u)) / float(stepSize);
    const int2 corner = int2(floor(coord));
    const float2 f = frac(coord);
    const int2 size = int2(ScreenTiles(stepSize));
    const float dist = max(0.01f, length(world - cameraPositionWS.xyz));
    float4 sum = 0.0f;
    [loop] for (uint j = 0u; j < 4u; ++j)
    {
        const int2 off = int2(j & 1u, j >> 1u);
        const int2 tile = clamp(corner + off, 0, size - 1);
        const uint base = ScreenSlot(uint(tile.y * size.x + tile.x));
        const uint4 entry = field[base + 1u];
        if (entry.w == 0u) continue;
        const uint4 anchor = field[base];
        const float3 m = ScOctDecode(anchor.w);
        const float3 delta = asfloat(anchor.xyz) - world;
        const float2 weight = lerp(1.0f - f, f, float2(off));
        // Symmetric plane distance retains neighbours along smooth curves.
        float w = weight.x * weight.y * smoothstep(0.55f, 0.94f, dot(m, n));
        w *= 1.0f - smoothstep(0.003f, 0.015f, abs(dot(n + m, delta)) / dist);
#ifdef DDGI_STABLE_EDGES
        // New screen probes on a moving silhouette have little history.
        // Fade their contribution in instead of promoting a single hit.
        w *= smoothstep(0.0f, 8.0f, float(entry.w));
#endif
        sum += float4(asfloat(entry.xyz), 1.0f) * w;
    }
    return sum;
}
#endif

float4 main(float4 screen : SV_POSITION) : SV_Target
{
    const int2 p = int2(screen.xy);
    const float z = Depth(p);
    if (z <= 0.0f) return 0.0f;
    const float3 world = Position(p,z);
    const float3 eye = normalize(cameraPositionWS.xyz - world);
    const float3 n = SurfaceNormal(p, z, world, eye);
    const float3 biased = world + 0.25f*n + 0.025f*eye;
    const int3 corner = int3(floor((biased - Offset) / Spacing));
    const float3 f = frac((biased - Offset) / Spacing);
    float4 sum = 0.0f;
#ifdef DDGI_FORWARD_GRID
    // Allow half a cell for rounding the grid centre. All eight corners
    // are resident up to seven horizontal or three vertical cell widths.
    const float3 gridDelta = abs(biased - GridCentre()) / Spacing;
    const float fade = smoothstep(5.8f, 7.0f, max(max(gridDelta.x, gridDelta.z), gridDelta.y * (7.0f/3.0f)));
#else
    const float fade = ScCacheWeight(ScProbeDistance(world - cameraPositionWS.xyz), scProbeReach);
#endif
    [branch] if (fade < 1.0f)
    {
        [loop] for (uint i = 0; i < 8u; ++i)
        {
            const int3 side = int3(i & 1u, (i >> 1u) & 1u, i >> 2u);
            const int3 cell = corner + side;
            const uint base = Address(cell);
            if (any(asint(field[base].xyz) != cell)) continue;
            const float3 toPoint = biased - (float3(cell) * Spacing + Offset);
            const float dist = length(toPoint);
            const float3 weights = lerp(1.0f - f, f, float3(side));
            float w = weights.x * weights.y * weights.z;
            w *= smoothstep(0.0f, 0.24f, dot(float3(cell) * Spacing + Offset - world, n));
            w *= lerp(0.12f, 1.0f, Visibility(base, toPoint, dist));
            sum += float4(ReadIrradiance(base,n), 1.0f) * w;
        }
    }
    float3 light = sum.rgb / max(sum.a, 1e-6f);
    if (fade > 0.0f || sum.a < 1e-5f)
    {
#ifdef DDGI_HYBRID
        float4 cached = ScreenGather(p, world, n);
#ifdef DDGI_STABLE_EDGES
        // A rotating silhouette against the sky frequently has only one
        // weak screen sample. Do not normalize its noise to full strength.
        // Never inject sky light at an interior depth discontinuity.
        float skyWeight = 0.0f;
        [branch] if (cached.a < 0.60f)
        {
            const int2 end = int2(scViewportWidth, scViewportHeight) - 1;
            const int2 dx = int2(4, 0), dy = int2(0, 4);
            const float4 z4 = float4(Depth(max(p - dx, 0)), Depth(min(p + dx, end)),
                                     Depth(max(p - dy, 0)), Depth(min(p + dy, end)));
            skyWeight = saturate(dot(1.0f - step(1e-8f, z4), 0.5f.xxxx));
        }
        [branch] if (skyWeight > 0.0f)
        {
            const float support = smoothstep(0.0f, 0.60f, cached.a);
            const float3 ambient = ScFarFieldIrradiance(world, n);
            cached += float4(ambient, 1.0f) * (0.6f * skyWeight * (1.0f - support));
        }
#endif
        [branch] if (cached.a < 0.35f)
        {
            const float4 fallback = SurfaceLight(world, n);
            if (fallback.a > 1e-6f)
                cached += float4(fallback.rgb / fallback.a, 1.0f) * (0.35f - cached.a);
        }
#else
        const float4 cached = SurfaceLight(world, n);
#endif
        if (cached.a > 1e-6f)
            light = lerp(light, cached.rgb / cached.a, sum.a < 1e-5f ? 1.0f : fade);
        else if (sum.a < 1e-5f) return 0.0f;
    }
    const float depth = dot(world - cameraPositionWS.xyz, normalize(cameraForwardWS.xyz));
    return float4(light, GiTexelEncode(max(depth,1e-4f),n));
}
#endif
