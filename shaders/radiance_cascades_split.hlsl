// Trial: Split Radiance Cascades (Freeman, Sannikov, Pitt-Francis 2026, arXiv 2607.20384).
// Only with the environment variable KROM_RC_SPLIT, Vulkan only. One ray per half-resolution
// texel goes all the way from the visible surface; its light is sorted by distance into the
// probes of 4 cascades (128 directions in the first, each next one with 4 times as many and
// 4 times the reach), which exist only where something visible is.
#include "surface_cache_trace.hlsl"
#if defined(SP_TRACE)
#define SC_WITH_ENVIRONMENT 1
#endif
#include "surface_cache_common.hlsl"
struct RadianceCascadeParams
{
    float3 origin;         // lower corner of the volume (m)
    float  spacing;        // probe distance of cascade 0 (m)
    uint3  dim;            // probes of cascade 0 per axis, multiples of 2^(RC_CASCADES - 1)
    uint   cascade;
    float  interval;       // length of the rays of cascade 0 (m)
    float  overlap;        // see RcIntervalStart
    float  nearRange;      // length of the rays of a pixel (m)
    float  blend;          // share of this frame in the probes' light; 1: no history
    int3   historyShift;   // probe of the last frame at the place of probe 0 (cascade 0)
    uint   level;          // RC_NO_LEVEL: nothing computed yet (RC_OUTPUT)
    uint   firstRay;       // of the dispatch (RC_TRACE)
    uint3  pad;
};
KROM_BUFFER_SRV(StructuredBuffer<RadianceCascadeParams>, gParams, 7);

#define spCamera  (gParams[0].origin)
#define spSpacing (gParams[0].spacing)
#define spCascade (gParams[0].cascade)
#define spDecay   (gParams[0].blend)
#define spFrame   (gParams[0].level)
#define spSize    (uint2(gParams[0].firstRay, gParams[0].pad.x))

static const uint SP_CASCADES = 4u;
static const uint SP_LODS = 4u;
static const uint3 SP_DIM = uint3(64u, 32u, 64u);
static const uint SP_TABLE_LOD = 131072u + 16384u + 2048u + 256u;
static const uint SP_TABLE = SP_TABLE_LOD * SP_LODS;
static const uint SP_POOL[4] = { 4096u, 2048u, 512u, 128u };
static const uint SP_POOL_BASE[4] = { 0u, 16384u, 24576u, 26624u };
static const uint SP_SLOTS = 27136u;
static const uint SP_BIN_BASE[4] = { 0u, 524288u, 1572864u, 2621440u };   // 3670016 in all
static const uint SP_NONE = 0xFFFFFFFFu;
static const uint SP_ACCUM = SP_TABLE + SP_SLOTS;
static const float SP_REACH = 28.0f;        // probe distances a level of detail is used for
static const float SP_LENGTH = 1.60f;        // ray length of cascade 0 in probe distances
static const float SP_SCALE = 65536.0f;
static const float SP_MOST = 64.0f;
static const bool SP_JITTER = true;
static const float3 SP_SHIFT = float3(0.137f, 0.211f, 0.173f);

uint SpDirections(uint c) { return 128u << (2u * c); }
uint2 SpSides(uint c) { return uint2(16u, 8u) << c; }
float SpEnd(uint c) { return SP_LENGTH * (float)(1u << (2u * c)); }
int3 SpCoord(float3 P, uint lod) { return (int3)floor(P / (spSpacing * (float)(1u << lod)) - SP_SHIFT); }   // cascade 0
uint SpTableIndex(int3 g, uint c, uint lod)
{
    const uint3 d = SP_DIM >> c;
    const uint3 t = (uint3)(g + 4096) & (d - 1u);
    const uint base = c == 0u ? 0u : (c == 1u ? 131072u : (c == 2u ? 147456u : 149504u));
    return lod * SP_TABLE_LOD + base + t.x + d.x * (t.y + d.y * t.z);
}
uint SpKey(int3 g, uint lod) { const uint3 u = (uint3)(g + int3(1024, 128, 1024)); return lod | (u.x << 2u) | (u.y << 13u) | (u.z << 21u); }
int3 SpKeyCoord(uint k) { return int3((k >> 2u) & 2047u, (k >> 13u) & 255u, k >> 21u) - int3(1024, 128, 1024); }
float SpMeasure(float3 P) { const float3 d = abs(P - spCamera); return max(max(d.x, d.z), 2.0f * d.y) / (spSpacing * SP_REACH); }
// Level of detail of P and the share of the next one.
bool SpLod(float3 P, out uint lod, out float next)
{
    float m = SpMeasure(P);
    lod = 0u;
    next = 0.0f;
    [unroll] for (uint i = 0u; i < SP_LODS - 1u; ++i)
        if (m > 1.0f) { m *= 0.5f; ++lod; }
    if (m >= 1.0f)
        return false;
    next = lod + 1u < SP_LODS ? saturate((m - 0.9f) * 10.0f) : 0.0f;
    return true;
}
// Equal-area map of the paper, its axis upwards.
float3 SpDirection(float2 u)
{
    const float y = 2.0f * u.y - 1.0f;
    const float r = sqrt(max(1.0f - y * y, 0.0f));
    return float3(r * cos(u.x * 2.0f * SC_PI), y, r * sin(u.x * 2.0f * SC_PI));
}
float2 SpDirectionUv(float3 d) { return float2(frac(atan2(d.z, d.x) / (2.0f * SC_PI) + 1.0f), saturate(d.y * 0.5f + 0.5f)); }
uint SpBin(uint c, uint slot, float2 u)
{
    const uint2 s = SpSides(c);
    const uint2 t = min((uint2)(u * float2(s)), s - 1u);
    return SP_BIN_BASE[c] + slot * SpDirections(c) + t.y * s.x + t.x;
}
uint SpInfo(uint c, uint slot) { return 16u + (SP_POOL_BASE[c] + slot) * 4u; }   // rays, offset within parent, parent, next ray

#if !defined(SP_OUTPUT)
RWStructuredBuffer<uint> gState  : register(u0);   // table, keys of the slots, sums of the bins (3 words)
RWStructuredBuffer<uint> gWork   : register(u1);
RWStructuredBuffer<uint> gBins   : register(u2);
RWStructuredBuffer<uint> gMerged : register(u3);
RWStructuredBuffer<uint> gIrr    : register(u4);
KROM_BUFFER_SRV(StructuredBuffer<uint>, gLast, 6);
#else
KROM_BUFFER_SRV(StructuredBuffer<uint>, gState, 6);
KROM_BUFFER_SRV(StructuredBuffer<uint>, gIrr, 5);
#endif
#if defined(SP_TRACE) || defined(SP_OUTPUT)
uint3 RcCorner(uint i) { return uint3(i & 1u, (i >> 1u) & 1u, (i >> 2u) & 1u); }
float RcCornerWeight(float3 f, uint i) { const float3 w = lerp(1.0f - f, f, float3(RcCorner(i))); return w.x * w.y * w.z; }
KROM_BUFFER_SRV(StructuredBuffer<float4>, gMaterials, 10);
KROM_BUFFER_SRV(StructuredBuffer<uint>,   gCellKeys,  12);
KROM_BUFFER_SRV(StructuredBuffer<uint4>,  gCellA,     13);
KROM_BUFFER_SRV(StructuredBuffer<uint>,   gCellAccum, 15);
SC_DEFINE_FIND(RcFindCell, gCellKeys)

// The direct light on a surface, averaged over the square a ray stands for there.
// From the one cell it hits, the bright spot a lamp makes on a wall beside it was
// hit in full by one ray and missed by the next: spots on all surfaces around.
// (Lumen: the mip level of the surface cache follows the cone of the ray.)
float3 RcDirectLight(float3 P, float3 n, float side)
{
    const float3 t = normalize(abs(n.y) < 0.9f ? cross(n, float3(0.0f, 1.0f, 0.0f)) : cross(n, float3(1.0f, 0.0f, 0.0f)));
    const float3 b = cross(n, t);
    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    [loop] for (int i = 0; i < 9; ++i)
    {
        const float2 at = float2(i % 3 - 1, i / 3 - 1) * (side / 3.0f);
        const uint slot = RcFindCell(ScMakeKey(P + t * at.x + b * at.y, n));
        const uint direct = slot != SC_NONE ? gCellAccum[slot * SC_ACCUM_WORDS + SC_ACCUM_DIRECT] : 0u;
        if (direct != 0u)
            sum += float4(ScUnpackRgb9e5(direct), 1.0f);
    }
    return sum.rgb / max(sum.a, 1.0f);
}

// What a ray hits, as ScGatherHitRadiance: radiance = albedo * indirect / pi + own.
// n faces the ray; indirect is the light the cell of the surface cache holds.
// width: how much wider the part of the directions the ray stands for gets per metre;
// most: bound of the direct light it reflects.
void RcHitSurface(float3 o, float3 dir, TraceHit hit, float width, float most, out float3 n, out float3 albedo, out float3 indirect, out float3 own)
{
    const BvhInstance inst = gInstances[hit.instance];
    albedo = float3(0.5f, 0.5f, 0.5f);
    own = float3(0.0f, 0.0f, 0.0f);
    if (inst.materialId < scMaterialCount)
    {
        albedo = gMaterials[inst.materialId * 2u + 0u].rgb;
        own = gMaterials[inst.materialId * 2u + 1u].rgb;
    }
    n = dot(hit.normalWS, dir) > 0.0f ? -hit.normalWS : hit.normalWS;
    indirect = float3(0.0f, 0.0f, 0.0f);
    const uint slot = RcFindCell(ScMakeKey(o + dir * hit.t, n));
    if (slot != SC_NONE)
    {
        const uint4 cell = gCellA[slot];
        if (cell.w > 0u)
            indirect = asfloat(cell.xyz);
    }
    const float3 direct = albedo * (1.0f / SC_PI) * RcDirectLight(o + dir * hit.t, n, width * hit.t);
    own += direct * min(1.0f, most / max(max(direct.r, max(direct.g, direct.b)), 1e-6f));
}

#endif
#if defined(SP_TRACE) || defined(SP_OUTPUT) || defined(SP_MARK) || defined(SP_COUNT)
#ifdef SC_APPLY_MSAA
Texture2DMS<float> tDepth : register(t8);
#else
Texture2D<float>   tDepth : register(t8);
#endif

static int2 gDepthSize;

float RcDepth(int2 pixel)
{
    const int2 p = clamp(pixel, int2(0, 0), gDepthSize - 1);
#ifdef SC_APPLY_MSAA
    return tDepth.Load(p, 0);
#else
    return tDepth.Load(int3(p, 0));
#endif
}

float3 RcPositionAt(int2 pixel)
{
    const int2 p = clamp(pixel, int2(0, 0), gDepthSize - 1);
    const float2 uv = (float2(p) + 0.5f) / float2(gDepthSize);
    const float4 h = mul(invViewProjMatrix, float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, RcDepth(p), 1.0f));
    return h.xyz / h.w;
}

// Normal from the depth, as ScGatherNormal.
float3 RcNormal(int2 pixel, float3 P)
{
    const float3 toCamera = cameraPositionWS.xyz - P;
    const float3 viewDir = normalize(toCamera);
    const float3 l = P - RcPositionAt(pixel + int2(-1, 0));
    const float3 r = RcPositionAt(pixel + int2(1, 0)) - P;
    const float3 u = P - RcPositionAt(pixel + int2(0, -1));
    const float3 d = RcPositionAt(pixel + int2(0, 1)) - P;
    const bool useR = pixel.x == 0 || (pixel.x + 1 < gDepthSize.x && abs(dot(r, viewDir)) < abs(dot(l, viewDir)));
    const bool useD = pixel.y == 0 || (pixel.y + 1 < gDepthSize.y && abs(dot(d, viewDir)) < abs(dot(u, viewDir)));
    float3 n = cross(useR ? r : l, useD ? d : u);
    const float len = length(n);
    n = len > 1e-12f ? n / len : viewDir;
    return dot(n, toCamera) < 0.0f ? -n : n;
}

float RcViewDepth(float3 P)
{
    return max(dot(P - cameraPositionWS.xyz, normalize(cameraForwardWS.xyz)), 1e-4f);
}

void RcInitDepthSize()
{
    uint width, height;
#ifdef SC_APPLY_MSAA
    uint samples;
    tDepth.GetDimensions(width, height, samples);
#else
    tDepth.GetDimensions(width, height);
#endif
    gDepthSize = int2(width, height);
}


// The surface of a half-resolution texel: the nearest of its 2 x 2 pixels.
bool SpSurface(uint2 texel, out float3 P, out float3 n, out float viewDepth)
{
    const int2 corner = int2(texel) * 2;
    int2 pixel = corner;
    float depth = 1.0f;
    [unroll] for (uint i = 0u; i < 4u; ++i)
    {
        const int2 candidate = corner + int2(i & 1u, i >> 1u);
        const float d = all(candidate < gDepthSize) ? RcDepth(candidate) : 1.0f;
        if (d < depth) { depth = d; pixel = candidate; }
    }
    P = float3(0.0f, 0.0f, 0.0f); n = P; viewDepth = 0.0f;
    if (depth >= 1.0f)
        return false;
    P = RcPositionAt(pixel);
    n = RcNormal(pixel, P);
    viewDepth = RcViewDepth(P);
    return true;
}
#endif

#if defined(SP_CLEAR)
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x < SP_TABLE) gState[id.x] = 0u;
    if (id.x < 16u) gWork[id.x] = 0u;
}
#elif defined(SP_MARK)
void SpInsert(int3 g, uint c, uint lod)
{
    const uint at = SpTableIndex(g, c, lod);
    if (gState[at] != 0u)
        return;
    uint old;
    InterlockedCompareExchange(gState[at], 0u, SP_NONE, old);
    if (old != 0u)
        return;
    uint slot;
    InterlockedAdd(gWork[c], 1u, slot);
    if (slot >= SP_POOL[c])
        return;
    const uint info = SpInfo(c, slot);
    gWork[info] = 0u; gWork[info + 1u] = 0u; gWork[info + 2u] = 0u; gWork[info + 3u] = 0u;
    gState[SP_TABLE + SP_POOL_BASE[c] + slot] = SpKey(g, lod);
    gState[at] = slot + 1u;
}
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    RcInitDepthSize();
    float3 P, n; float viewDepth;
    uint lod; float next;
    if (any(id.xy >= spSize) || !SpSurface(id.xy, P, n, viewDepth) || !SpLod(P, lod, next))
        return;
    const uint last = next > 0.0f ? lod + 1u : lod;
    [loop] for (uint l = lod; l <= last; ++l)
    {
        const int3 g = SpCoord(P, l);
        [loop] for (uint c = 0u; c < SP_CASCADES; ++c)
            SpInsert(g >> c, c, l);
    }
}
#elif defined(SP_COUNT)
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    RcInitDepthSize();
    float3 P, n; float viewDepth;
    uint lod; float next;
    if (any(id.xy >= spSize) || !SpSurface(id.xy, P, n, viewDepth) || !SpLod(P, lod, next))
        return;
    const uint slot = gState[SpTableIndex(SpCoord(P, lod), 0u, lod)];
    if (slot != 0u && slot != SP_NONE)
        InterlockedAdd(gWork[SpInfo(0u, slot - 1u)], 1u);
}
#elif defined(SP_CHAIN)
// The rays of the probes below one probe of the next cascade get one stretch of the sequence.
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= min(gWork[spCascade], SP_POOL[spCascade]))
        return;
    const uint key = gState[SP_TABLE + SP_POOL_BASE[spCascade] + id.x];
    const uint parent = gState[SpTableIndex(SpKeyCoord(key) >> 1, spCascade + 1u, key & 3u)];
    const uint info = SpInfo(spCascade, id.x);
    if (parent == 0u || parent == SP_NONE)
    {
        gWork[info + 2u] = SP_NONE;
        return;
    }
    uint offset;
    InterlockedAdd(gWork[SpInfo(spCascade + 1u, parent - 1u)], gWork[info], offset);
    gWork[info + 1u] = offset;
    gWork[info + 2u] = parent - 1u;
}
#elif defined(SP_CLEARBINS)
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x / SpDirections(spCascade) >= min(gWork[spCascade], SP_POOL[spCascade]))
        return;
    const uint at = (SP_BIN_BASE[spCascade] + id.x) * 4u;
    gBins[at] = 0u; gBins[at + 1u] = 0u; gBins[at + 2u] = 0u; gBins[at + 3u] = 0u;
}
#elif defined(SP_TRACE)
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    RcInitDepthSize();
    float3 P, n; float viewDepth;
    uint lod; float next;
    if (any(id.xy >= spSize) || !SpSurface(id.xy, P, n, viewDepth) || !SpLod(P, lod, next))
        return;
    uint slot = gState[SpTableIndex(SpCoord(P, lod), 0u, lod)];
    if (slot == 0u || slot == SP_NONE)
        return;
    --slot;
    uint ray;
    InterlockedAdd(gWork[SpInfo(0u, slot) + 3u], 1u, ray);
    uint c;
    [loop] for (c = 0u; c < SP_CASCADES - 1u && slot != SP_NONE; ++c)
    {
        ray += gWork[SpInfo(c, slot) + 1u];
        slot = gWork[SpInfo(c, slot) + 2u];
    }
    const int3 top = SpCoord(P, lod) >> 3;
    ray += (uint)(top.x * 7919 + top.y * 104729 + top.z * 1299709 + 40000000);
    if (SP_JITTER)
        ray += spFrame * 9973u;
    // R2 sequence, in 32 bit fractions.
    const float2 u0 = float2(uint2(ray * 3242174889u, ray * 2447445414u) >> 8u) / 16777216.0f;
    float3 dir = SpDirection(u0);
    if (dot(dir, n) < 0.0f)
        dir = -dir;
    const float2 u = SpDirectionUv(dir);
    const float3 o = P + n * max(0.005f, 0.002f * viewDepth);

    float3 light;
    float t = 1e30f;
    TraceHit hit;
    TraceStats stats = TraceStatsZero();
    if (TraceClosest(o, dir, 0.0f, 1e30f, scTlasNodeCount, hit, stats))
    {
        t = hit.t;
        float m = t / (spSpacing * (float)(1u << lod));
        uint at = 0u;
        [unroll] for (uint i = 0u; i < SP_CASCADES - 1u; ++i)
            at += m > SpEnd(i) ? 1u : 0u;
        float3 hitN, albedo, indirect, own;
        RcHitSurface(o, dir, hit, sqrt(4.0f * SC_PI / (float)SpDirections(at)), SC_MAX_RADIANCE, hitN, albedo, indirect, own);
        light = own + albedo * (1.0f / SC_PI) * indirect;
    }
    else
        light = ScFarFieldIrradiance(o + dir * 1e4f, dir, true) * (1.0f / SC_PI);
    const uint3 add = (uint3)(clamp(light, 0.0f, SP_MOST) * SP_SCALE + 0.5f);

    const uint last = next > 0.0f ? lod + 1u : lod;
    [loop] for (uint l = lod; l <= last; ++l)
    {
        const int3 g = SpCoord(P, l);
        const float m = t / (spSpacing * (float)(1u << l));
        [loop] for (c = 0u; c < SP_CASCADES; ++c)
        {
            const bool ends = c == SP_CASCADES - 1u || m <= SpEnd(c);
            const uint s = gState[SpTableIndex(g >> c, c, l)];
            if (s != 0u && s != SP_NONE)
            {
                const uint at = SpBin(c, s - 1u, u) * 4u;
                if (ends)
                {
                    InterlockedAdd(gBins[at], add.r);
                    InterlockedAdd(gBins[at + 1u], add.g);
                    InterlockedAdd(gBins[at + 2u], add.b);
                    InterlockedAdd(gBins[at + 3u], 1u);
                }
                else
                    InterlockedAdd(gBins[at + 3u], 0x10001u);   // passed, rays
            }
            if (ends)
                break;
        }
    }
}
#elif defined(SP_ACCUMULATE)
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint directions = SpDirections(spCascade);
    const uint slot = id.x / directions;
    if (slot >= min(gWork[spCascade], SP_POOL[spCascade]))
        return;
    const uint bin = SP_BIN_BASE[spCascade] + id.x;
    const uint packed = gBins[bin * 4u + 3u];
    float3 light = float3(gBins[bin * 4u], gBins[bin * 4u + 1u], gBins[bin * 4u + 2u]) / SP_SCALE;
    float passed = (float)(packed >> 16u);
    float rays = (float)(packed & 0xFFFFu);
    const uint key = gState[SP_TABLE + SP_POOL_BASE[spCascade] + slot];
    if (spDecay > 0.0f)
    {
        const uint old = gLast[SpTableIndex(SpKeyCoord(key), spCascade, key & 3u)];
        if (old != 0u && old != SP_NONE && gLast[SP_TABLE + SP_POOL_BASE[spCascade] + old - 1u] == key)
        {
            const uint at = SP_ACCUM + (SP_BIN_BASE[spCascade] + (old - 1u) * directions + id.x % directions) * 3u;
            const uint3 h = uint3(gLast[at], gLast[at + 1u], gLast[at + 2u]);
            light += float3(f16tof32(h.x), f16tof32(h.x >> 16u), f16tof32(h.y)) * spDecay;
            passed += f16tof32(h.y >> 16u) * spDecay;
            rays += f16tof32(h.z) * spDecay;
        }
    }
    const uint to = SP_ACCUM + bin * 3u;
    gState[to] = f32tof16(light.r) | (f32tof16(light.g) << 16u);
    gState[to + 1u] = f32tof16(light.b) | (f32tof16(passed) << 16u);
    gState[to + 2u] = f32tof16(rays);
}
#elif defined(SP_MERGE)
// Light from a direction from the start of cascade spCascade on. SP_NONE: nothing known.
[numthreads(32, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint directions = SpDirections(spCascade);
    const uint slot = id.x / directions;
    if (slot >= min(gWork[spCascade], SP_POOL[spCascade]))
        return;
    const uint bin = SP_BIN_BASE[spCascade] + id.x;
    const uint3 h = uint3(gState[SP_ACCUM + bin * 3u], gState[SP_ACCUM + bin * 3u + 1u], gState[SP_ACCUM + bin * 3u + 2u]);
    const float rays = f16tof32(h.z);
    if (rays < 1e-3f)
    {
        gMerged[bin] = SP_NONE;
        return;
    }
    float3 light = float3(f16tof32(h.x), f16tof32(h.x >> 16u), f16tof32(h.y)) / rays;
    const float passed = f16tof32(h.y >> 16u) / rays;
    if (spCascade + 1u < SP_CASCADES && passed > 1e-3f)
    {
        const uint key = gState[SP_TABLE + SP_POOL_BASE[spCascade] + slot];
        const int3 g = SpKeyCoord(key);
        const int3 base = (g - 1) >> 1;
        const float3 f = float3(g - base * 2) * 0.5f - 0.25f;
        const uint2 side = SpSides(spCascade);
        const uint2 texel = uint2((id.x % directions) % side.x, (id.x % directions) / side.x);
        float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
        [loop] for (uint i = 0u; i < 8u; ++i)
        {
            const int3 corner = int3(i & 1u, (i >> 1u) & 1u, i >> 2u);
            const uint up = gState[SpTableIndex(base + corner, spCascade + 1u, key & 3u)];
            if (up == 0u || up == SP_NONE)
                continue;
            const float3 w3 = lerp(1.0f - f, f, float3(corner));
            const uint first = SP_BIN_BASE[spCascade + 1u] + (up - 1u) * directions * 4u;
            [unroll] for (uint k = 0u; k < 4u; ++k)
            {
                const uint2 child = texel * 2u + uint2(k & 1u, k >> 1u);
                const uint v = gMerged[first + child.y * side.x * 2u + child.x];
                if (v != SP_NONE)
                    sum += float4(ScUnpackRgb9e5(v), 1.0f) * (w3.x * w3.y * w3.z);
            }
        }
        if (sum.a > 1e-4f)
            light += passed * sum.rgb / sum.a;
        else if (passed < 0.95f)
            light /= 1.0f - passed;
        else
        {
            gMerged[bin] = SP_NONE;
            return;
        }
    }
    gMerged[bin] = ScPackRgb9e5(light);
}
#elif defined(SP_IRRADIANCE)
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID, uint texel : SV_GroupIndex)
{
    const uint slot = id.x / 64u;
    if (slot >= min(gWork[0], SP_POOL[0]))
        return;
    const float2 oct = (float2(texel & 7u, texel >> 3u) + 0.5f) / 4.0f - 1.0f;
    float3 n = float3(oct, 1.0f - abs(oct.x) - abs(oct.y));
    if (n.z < 0.0f)
        n.xy = (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    n = normalize(n);
    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float all = 0.0f;
    [loop] for (uint i = 0u; i < 128u; ++i)
    {
        const float c = saturate(dot(n, SpDirection((float2(i & 15u, i >> 4u) + 0.5f) / float2(16.0f, 8.0f))));
        const uint v = gMerged[slot * 128u + i];
        all += c;
        if (v != SP_NONE && c > 0.0f)
            sum += float4(ScUnpackRgb9e5(v), 1.0f) * c;
    }
    gIrr[id.x * 2u] = ScPackRgb9e5(sum.rgb * (SC_PI / max(sum.a, 1e-4f)));
    gIrr[id.x * 2u + 1u] = asuint(sum.a / all);
}
#elif defined(SP_OUTPUT)
#include "gi_texel.hlsl"
// The light the surface cache holds around P, between the cells' centres. Not just
// that of the cell P lies in: a lamp far away had bright squares around it.
float3 RcCellIrradiance(float3 P, float3 n)
{
    const uint level = ScLevel(P);
    const float3 g = P / ScCellSizeOfLevel(level) - 0.5f;
    const float3 base = floor(g);
    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    [loop] for (uint i = 0u; i < 8u; ++i)
    {
        const uint slot = RcFindCell(ScMakeKeyAt((int3)base + (int3)RcCorner(i), level, ScNormalBucket(n)));
        if (slot == SC_NONE || gCellA[slot].w == 0u)
            continue;
        const uint word = slot * SC_ACCUM_WORDS + SC_ACCUM_DISPLAY;
        const float3 light = asfloat(uint3(gCellAccum[word], gCellAccum[word + 1u], gCellAccum[word + 2u]));
        sum += float4(light, 1.0f) * RcCornerWeight(g - base, i);
    }
    return sum.rgb / max(sum.a, 1e-4f);
}


uint SpOctTexel(int2 t)
{
    if (t.x < 0 || t.x > 7) { t.x = clamp(t.x, 0, 7); t.y = 7 - t.y; }
    if (t.y < 0 || t.y > 7) { t.y = clamp(t.y, 0, 7); t.x = 7 - t.x; }
    return (uint)(t.y * 8 + t.x);
}
float4 SpIrradiance(float3 P, float3 n, uint lod)
{
    const float3 m = n / (abs(n.x) + abs(n.y) + abs(n.z));
    const float2 oct = m.z >= 0.0f ? m.xy : (1.0f - abs(m.yx)) * float2(m.x >= 0.0f ? 1.0f : -1.0f, m.y >= 0.0f ? 1.0f : -1.0f);
    const float2 at = (oct * 0.5f + 0.5f) * 8.0f - 0.5f;
    const float2 fo = frac(at);
    const uint4 texels = uint4(SpOctTexel(int2(floor(at))), SpOctTexel(int2(floor(at)) + int2(1, 0)),
                               SpOctTexel(int2(floor(at)) + int2(0, 1)), SpOctTexel(int2(floor(at)) + int2(1, 1)));
    const float4 tw = float4((1.0f - fo.x) * (1.0f - fo.y), fo.x * (1.0f - fo.y), (1.0f - fo.x) * fo.y, fo.x * fo.y);
    const float3 c = P / (spSpacing * (float)(1u << lod)) - SP_SHIFT - 0.5f;
    const int3 base = (int3)floor(c);
    const float3 f = c - float3(base);
    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    [loop] for (uint i = 0u; i < 8u; ++i)
    {
        const uint slot = gState[SpTableIndex(base + int3(RcCorner(i)), 0u, lod)];
        if (slot == 0u || slot == SP_NONE)
            continue;
        const float w = RcCornerWeight(f, i);
        [unroll] for (uint k = 0u; k < 4u; ++k)
        {
            const uint word = ((slot - 1u) * 64u + texels[k]) * 2u;
            const float known = asfloat(gIrr[word + 1u]);
            sum += float4(ScUnpackRgb9e5(gIrr[word]), 1.0f) * (w * tw[k] * known * known);
        }
    }
    return sum;
}
float4 main(float4 pos : SV_POSITION) : SV_Target
{
    RcInitDepthSize();
    float3 P, n; float viewDepth;
    if (!SpSurface(uint2(pos.xy), P, n, viewDepth))
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    uint lod; float next;
    float3 light;
    if (!SpLod(P, lod, next))
        light = RcCellIrradiance(P, n);
    else
    {
        const float4 a = SpIrradiance(P, n, lod);
        light = a.rgb / max(a.a, 1e-6f);
        [branch] if (next > 0.0f)
        {
            const float4 b = SpIrradiance(P, n, lod + 1u);
            light = lerp(light, b.rgb / max(b.a, 1e-6f), b.a > 1e-6f ? next : 0.0f);
        }
    }
    return float4(light, GiTexelEncode(viewDepth, n));
}
#endif
