// =============================================================================
// KROM Engine - shaders/radiance_cascades.hlsl
// Radiance cascades in world space (add-on addons/radiance_cascades, experiment).
//
// After Alexander Sannikov's radiance cascades: near light changes quickly from
// place to place but needs few directions, far light the other way round. So
// cascade i has probes every rcSpacing * 2^i metres with 16 * 4^i directions
// each, and its rays cover only their own stretch of the way. All probes lie on
// grids fixed in the world and all directions are fixed: no random numbers,
// nothing that depends on where the camera looks, and only a short smoothing of
// the probes' light over time (RC_INTEGRATE).
//
// RC_LEVELS such sets of probes lie inside each other around the camera, each
// with twice the probe distance of the one before and so twice its reach. A
// pixel takes the finest level it lies in and fades into the next one at the
// border. The add-on decides when each level is computed anew. The finest level
// has all cascades, the others only 0 and RC_OUTER_FAR: their probes follow the rays
// RC_OUTER_INTERVAL probe distances themselves. Handed on earlier, between probes
// 2 m and more apart, the light of a lamp in a room went astray, and a wall lit up
// as the camera came closer. Never handed on, a small lamp far away fell between
// the few rays of a probe and left spots.
//
// Takes from the surface cache add-on: the scene BVH and the light of the cell a
// ray hits. The includer defines exactly one pass:
//
//   RC_LINKS      compute, one thread per probe of cascade rcCascade. Bits 0-7:
//                 the 8 probes of the next cascade around it that it sees. Bits
//                 8-14 (cascade 0): something stands between it and its
//                 neighbour at offset 1..7 (bit 0 = +x, 1 = +y, 2 = +z). Bit 15
//                 (cascade 0): it is inside an object.
//   RC_TRACE      compute, one thread per ray of cascade rcCascade, from the last
//                 cascade to the first. A ray that hits nothing on its stretch
//                 takes the light of its 4 child directions from the probes of
//                 the next cascade it sees. In the outer levels 4 rays per direction.
//   RC_INTEGRATE  compute, one thread per probe of cascade 0: its light per
//                 direction, smoothed over time, and its links for the output.
//   RC_OUTPUT     pixel shader at half resolution: the light of a pixel, from a few
//                 short rays. One that hits nothing within rcNearRange takes the
//                 light of the probes around its end, level by level.
//   RC_BLUR_X/_Y  pixel shaders: average along the surface over the texels that
//                 share the directions of those rays among them.
//   RC_TEMPORAL   pixel shader: the same blended with the last frames, over the same
//                 short time as the probes.
//   RC_UPSAMPLE   pixel shader: the GI texture of the PBR shaders, every pixel from
//                 the half-resolution texels on its own surface.
// =============================================================================
#include "surface_cache_trace.hlsl"
#if defined(RC_TRACE)
#define SC_WITH_ENVIRONMENT 1
#endif
#include "surface_cache_common.hlsl"

// A buffer, not a cbuffer: the engine's binding layout shows compute shaders only
// PerFrame and PerPass, and both are taken by the surface cache.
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
// Off the round positions scenes are built on: with probes on the grid, the line
// between two of them runs exactly through the edge where a wall meets the floor,
// finds neither, and the sky leaks in along the whole wall.
static const float3 RC_GRID_SHIFT = float3(0.137f, 0.211f, 0.173f);   // probe distances of cascade 0
// The element of gParams that counts: 0 in the compute passes, which get the
// level they work on only; the level in RC_OUTPUT.
static uint gLevel = 0u;
#define rcOrigin      (gParams[gLevel].origin + RC_GRID_SHIFT * gParams[gLevel].spacing)
#define rcOriginCorner (gParams[gLevel].origin)
#define rcSpacing     (gParams[gLevel].spacing)
#define rcDim         (gParams[gLevel].dim)
#define rcCascade     (gParams[gLevel].cascade)
#define rcInterval    (gParams[gLevel].interval)
#define rcOverlap     (gParams[gLevel].overlap)
#define rcNearRange   (gParams[0].nearRange)

static const uint RC_CASCADES = 4u;
static const uint RC_LEVELS = 4u;
static const uint RC_OUTER_FAR = 2u;             // the cascade the outer levels have beside 0
static const float RC_OUTER_INTERVAL = 8.0f;     // where it takes over, in probe distances
static const uint RC_NO_LEVEL = 0xFFFFFFFFu;
static const uint RC_PROBE_WORDS = 17u;     // gProbeLight per probe: RGB9E5 per direction of cascade 0, links
static const uint RC_INSIDE = 1u << 15u;    // links
static const uint RC_CLUTTERED = 1u << 16u; // links in gProbeLight: one of the 8 probes from this one on is inside or parted from another
static const uint RC_HISTORY_WORDS = 25u;   // gHistory per probe: the same as 3 halves each, 1 = inside an object
static const uint RC_DIRECTIONS_SIDE = 4u;   // cascade 0: 4 x 4 directions

uint3 RcDim(uint cascade)             { return rcDim >> cascade; }
float RcSpacing(uint cascade)         { return rcSpacing * (float)(1u << cascade); }
// The cascade the rays of a cascade go on with; RC_CASCADES: none.
uint RcNextCascade(uint cascade)
{
    if (gParams[0].level == 0u)
        return cascade + 1u;
    return cascade == 0u ? RC_OUTER_FAR : RC_CASCADES;
}
uint  RcSide(uint cascade)            { return RC_DIRECTIONS_SIDE << cascade; }
uint  RcProbeCount(uint cascade)      { const uint3 d = RcDim(cascade); return d.x * d.y * d.z; }

uint RcProbeOffset(uint cascade)
{
    uint offset = 0u;
    [unroll] for (uint i = 0u; i < RC_CASCADES; ++i)
        offset += i < cascade ? RcProbeCount(i) : 0u;
    return offset;
}

uint RcRayOffset(uint cascade)
{
    uint offset = 0u;
    [unroll] for (uint i = 0u; i < RC_CASCADES; ++i)
        offset += i < cascade ? RcProbeCount(i) * RcSide(i) * RcSide(i) : 0u;
    return offset;
}

uint RcProbeIndex(uint3 g, uint cascade)
{
    const uint3 d = RcDim(cascade);
    return g.x + d.x * (g.y + d.y * g.z);
}

uint3 RcProbeCoord(uint index, uint cascade)
{
    const uint3 d = RcDim(cascade);
    return uint3(index % d.x, (index / d.x) % d.y, index / (d.x * d.y));
}

float3 RcProbePosition(uint3 g, uint cascade)
{
    return rcOrigin + (float3(g) + 0.5f) * RcSpacing(cascade);
}

uint3 RcCorner(uint i) { return uint3(i & 1u, (i >> 1u) & 1u, (i >> 2u) & 1u); }

// The 8 probes of a cascade around p: lower corner and trilinear fraction.
// Beyond the outermost probes the outermost ones count.
void RcAround(float3 p, uint cascade, out uint3 base, out float3 f)
{
    const float3 last = float3(RcDim(cascade)) - 1.0f;
    const float3 c = clamp((p - rcOrigin) / RcSpacing(cascade) - 0.5f, 0.0f, last);
    base = (uint3)min(floor(c), last - 1.0f);
    f = c - float3(base);
}

float RcCornerWeight(float3 f, uint i)
{
    const float3 w = lerp(1.0f - f, f, float3(RcCorner(i)));
    return w.x * w.y * w.z;
}

// Whether something stands between a and b.
bool RcBlocked(float3 a, float3 b)
{
    const float3 d = b - a;
    const float len = length(d);
    if (len < 1e-4f)
        return false;
    TraceStats stats = TraceStatsZero();
    return TraceAny(a, d / len, 0.0f, len, scTlasNodeCount, stats);
}

// Word of a ray in gRadiance: RGB with 7 bits each and a shared exponent, and how
// far its hit is in 1/RC_REACH_FAR of the end of its stretch, rounded up.
// RC_REACH_FAR: beyond it, or no hit.
static const uint RC_REACH_FAR = 63u;

uint RcPackRay(float3 c, uint reach)
{
    const uint e = ScPackRgb9e5(c);   // its mantissas cut to 7 bits, rounded
    const uint3 m = min((uint3(e, e >> 9u, e >> 18u) & 511u) + 2u, 511u) >> 2u;
    return m.r | (m.g << 7u) | (m.b << 14u) | ((e >> 27u) << 21u) | (reach << 26u);
}

float3 RcUnpackRay(uint v)
{
    const uint3 m = (uint3(v, v >> 7u, v >> 14u) & 127u) << 2u;
    return ScUnpackRgb9e5(m.r | (m.g << 9u) | (m.b << 18u) | (((v >> 21u) & 31u) << 27u));
}

uint RcRayReach(uint v) { return v >> 26u; }

#if defined(RC_TRACE) || defined(RC_OUTPUT)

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

#if defined(RC_LINKS)

RWStructuredBuffer<uint> gLinks : register(u0);

[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    const uint index = dtid.x;
    if (index >= RcProbeCount(rcCascade))
        return;
    const uint3 g = RcProbeCoord(index, rcCascade);
    const float3 p = RcProbePosition(g, rcCascade);
    uint3 base;
    float3 f;
    const uint next = min(RcNextCascade(rcCascade), RC_CASCADES - 1u);
    RcAround(p, next, base, f);
    uint bits = 0u;
    // 0-7: the next cascade; 8-14: the neighbours in cascade 0.
    const uint count = rcCascade == 0u ? 15u : 8u;
    [loop] for (uint i = 0u; i < count; ++i)
    {
        float3 target;
        if (i < 8u)
            target = RcProbePosition(base + RcCorner(i), next);
        else
        {
            const uint3 neighbour = g + RcCorner(i - 7u);
            if (any(neighbour >= RcDim(0u)))
                continue;
            target = RcProbePosition(neighbour, 0u);
        }
        const bool blocked = RcBlocked(p, target);
        if (blocked == (i >= 8u))
            bits |= 1u << i;
    }
    // Inside an object: the first surface on the way out shows its back.
    if (rcCascade == 0u)
    {
        const float3 dir = float3(0.2857f, 0.8571f, 0.4286f);   // off the axes and edges of most things
        TraceHit hit;
        TraceStats stats = TraceStatsZero();
        if (TraceClosest(p, dir, 0.0f, 1e30f, scTlasNodeCount, hit, stats) && dot(hit.normalWS, dir) > 0.0f)
            bits |= RC_INSIDE;
    }
    gLinks[RcProbeOffset(rcCascade) + index] = bits;
}

#elif defined(RC_TRACE)

RWStructuredBuffer<uint> gLinks    : register(u0);
RWStructuredBuffer<uint> gRadiance : register(u1);   // RcPackRay per ray, all cascades

// Equal-area mapping of [0, 1]^2 onto the sphere, as ScEquiAreaDirection
// (surface_cache_gather.hlsl). The 2 x 2 texels of the next cascade inside a
// texel cover exactly its directions.
float3 RcDirection(float2 uv)
{
    uv = 2.0f * uv - 1.0f;
    const float d = 1.0f - (abs(uv.x) + abs(uv.y));
    const float r = 1.0f - abs(d);
    const float phi = r == 0.0f ? 0.0f : (SC_PI / 4.0f) * ((abs(uv.y) - abs(uv.x)) / r + 1.0f);
    const float f = r * sqrt(2.0f - r * r);
    return float3(f * (uv.x >= 0.0f ? 1.0f : -1.0f) * abs(cos(phi)),
                  f * (uv.y >= 0.0f ? 1.0f : -1.0f) * abs(sin(phi)),
                  (d >= 0.0f ? 1.0f : -1.0f) * (1.0f - r * r));
}

// Cascade i covers the way from rcInterval * (2^i - 1) to rcInterval * (2^(i + 1) - 1).
// The probe whose light a ray goes on with lies beside the ray: started exactly
// where the ray ended, its own ray could begin behind a wall the first one had
// not reached yet, and light leaked in. So it starts earlier, by rcOverlap probe
// distances of its cascade.
float RcIntervalStart(uint cascade)
{
    const float start = gParams[0].level != 0u ? RC_OUTER_INTERVAL * rcSpacing : rcInterval * (float)((1u << cascade) - 1u);
    return cascade == 0u ? 0.0f : max(0.0f, start - rcOverlap * RcSpacing(cascade));
}

float RcIntervalEnd(uint cascade)
{
    if (gParams[0].level != 0u)
        return RC_OUTER_INTERVAL * rcSpacing * (cascade == 0u ? 1.0f : 2.0f);
    return rcInterval * (float)((2u << cascade) - 1u);
}

// Where in its part of the directions each ray of a probe points. In the outer
// levels another place for every probe, fixed in the world: the probes around a
// point together then see what falls between the few rays of one.
float2 RcRayShift(uint3 g)
{
    if (gParams[0].level == 0u)
        return float2(0.5f, 0.5f);
    const float3 world = float3(((int3)g + (int3)round(rcOriginCorner / rcSpacing)) & 255);
    return frac(0.5f + float2(0.8191725f, 0.6710436f) * world.x + float2(0.5497005f, 0.4502995f) * world.y +
                float2(0.7548777f, 0.5698403f) * world.z);
}

[numthreads(64, 1, 1)]
void main(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    const uint side = RcSide(rcCascade);
    const uint directions = side * side;
    const uint ray = gParams[0].firstRay + gid.x * 64u + gi;
    if (ray >= RcProbeCount(rcCascade) * directions)
        return;
    const uint probe = ray / directions;
    const uint2 texel = uint2((ray % directions) % side, (ray % directions) / side);
    const uint3 coord = RcProbeCoord(probe, rcCascade);
    const float3 o = RcProbePosition(coord, rcCascade);

    // The probes to go on with. None (the last cascade, or a probe that sees none of
    // them): the ray goes all the way itself.
    const bool outer = gParams[0].level != 0u;
    const uint next = RcNextCascade(rcCascade);
    const bool last = next >= RC_CASCADES;
    uint3 base = uint3(0u, 0u, 0u);
    float3 f = float3(0.0f, 0.0f, 0.0f);
    uint links = 0u;
    float weightSum = 0.0f;
    if (!last)
    {
        RcAround(o, next, base, f);
        links = gLinks[RcProbeOffset(rcCascade) + probe] & 0xFFu;
        [unroll] for (uint i = 0u; i < 8u; ++i)
            weightSum += (links & (1u << i)) != 0u ? RcCornerWeight(f, i) : 0.0f;
    }
    const bool alone = weightSum < 1e-3f;

    const uint raysSide = outer ? 2u : 1u;   // per side of a direction's part
    const float2 shift = RcRayShift(coord);
    const float width = sqrt(4.0f * SC_PI) / (float)(side * raysSide);
    const uint upperSide = last ? side : RcSide(next);
    const uint upperOffset = last ? 0u : RcRayOffset(next);
    const float start = RcIntervalStart(rcCascade);
    const float end = RcIntervalEnd(rcCascade);
    const float upperReach = RcIntervalEnd(next) / (float)RC_REACH_FAR;
    float3 sum = float3(0.0f, 0.0f, 0.0f);
    uint reach = RC_REACH_FAR;
    [loop] for (uint k = 0u; k < raysSide * raysSide; ++k)
    {
        const uint2 sub = uint2(k % raysSide, k / raysSide);
        const float3 dir = RcDirection((float2(texel * raysSide + sub) + shift) / (float)(side * raysSide));
        // Its own stretch first; the rest of the way only if no probe can tell.
        bool whole = alone;
        [loop] for (uint part = 0u; part < 2u; ++part)
        {
            TraceHit hit;
            TraceStats stats = TraceStatsZero();
            if (TraceClosest(o, dir, part == 0u ? start : end, whole ? 1e30f : end, scTlasNodeCount, hit, stats))
            {
                float3 n, albedo, indirect, own;
                RcHitSurface(o, dir, hit, width, SC_MAX_RADIANCE, n, albedo, indirect, own);
                sum += clamp(own + albedo * (1.0f / SC_PI) * indirect, 0.0f, SC_MAX_RADIANCE);
                reach = min(reach, (uint)min(ceil(hit.t / end * (float)RC_REACH_FAR), (float)RC_REACH_FAR));
                break;
            }
            if (whole)
            {
                sum += min(ScFarFieldIrradiance(o + dir * 1e4f, dir, true) * (1.0f / SC_PI), SC_MAX_RADIANCE);
                break;
            }
            // The way up to end is free. What a probe beside the ray hit before
            // that is not on the way: a probe behind a box took the light of the
            // box's lit front from one that looks at it, and its dark side glowed
            // and pulsed as it moved.
            // The 4 directions of the next cascade within the ray's part.
            float3 farther = float3(0.0f, 0.0f, 0.0f);
            float weights = 0.0f;
            [loop] for (uint c = 0u; c < 8u; ++c)
            {
                if ((links & (1u << c)) == 0u)
                    continue;
                const uint3 g = base + RcCorner(c);
                const uint rays = upperOffset + RcProbeIndex(g, next) * upperSide * upperSide;
                const float ahead = dot(RcProbePosition(g, next) - o, dir);
                const float weight = RcCornerWeight(f, c);
                [loop] for (uint child = 0u; child < 4u; ++child)
                {
                    const uint2 at = (texel * raysSide + sub) * 2u + uint2(child & 1u, child >> 1u);
                    const uint v = gRadiance[rays + at.y * upperSide + at.x];
                    if (RcRayReach(v) < RC_REACH_FAR && ahead + (float)RcRayReach(v) * upperReach < end)
                        continue;
                    farther += RcUnpackRay(v) * weight;
                    weights += weight;
                }
            }
            if (weights > 0.02f)
            {
                sum += farther / weights;
                break;
            }
            whole = true;
        }
    }
    gRadiance[RcRayOffset(rcCascade) + ray] = RcPackRay(sum / (float)(raysSide * raysSide), reach);
}

#elif defined(RC_INTEGRATE)

RWStructuredBuffer<uint> gLinks      : register(u0);
RWStructuredBuffer<uint> gRadiance   : register(u1);
RWStructuredBuffer<uint> gProbeLight : register(u2);   // all levels, RC_PROBE_WORDS per probe
RWStructuredBuffer<uint> gHistory    : register(u3);   // all levels, RC_HISTORY_WORDS per probe: RGB9E5 would stop short of the goal
KROM_BUFFER_SRV(StructuredBuffer<uint>, gLastHistory, 6);

[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= RcProbeCount(0u))
        return;
    float3 radiance[16];
    uint d;
    [unroll] for (d = 0u; d < 16u; ++d)
        radiance[d] = RcUnpackRay(gRadiance[dtid.x * 16u + d]);
    // In the outer levels together with the 6 probes beside it, as Lumen filters its
    // world radiance cache: a bright spot beside a lamp, hit by a ray of one probe
    // and missed by the next, left blotches on the walls. Only probes that see each
    // other (Lumen compares the hits instead).
    if (gParams[0].level != 0u && (gLinks[dtid.x] & RC_INSIDE) == 0u)
    {
        const int3 here = int3(RcProbeCoord(dtid.x, 0u));
        float weights = 1.0f;
        [loop] for (uint s = 0u; s < 6u; ++s)
        {
            const uint axis = 1u << (s >> 1u);
            const int3 step = int3(RcCorner(axis));
            const int3 there = (s & 1u) != 0u ? here + step : here - step;
            if (any(there < 0) || any(there >= int3(rcDim)))
                continue;
            const uint other = RcProbeIndex(uint3(there), 0u);
            const uint blocked = gLinks[(s & 1u) != 0u ? dtid.x : other] & (1u << (7u + axis));
            if (blocked != 0u || (gLinks[other] & RC_INSIDE) != 0u)
                continue;
            [loop] for (uint e = 0u; e < 16u; ++e)
                radiance[e] += RcUnpackRay(gRadiance[other * 16u + e]);
            weights += 1.0f;
        }
        [unroll] for (d = 0u; d < 16u; ++d)
            radiance[d] /= weights;
    }
    // Blended over about a tenth of a second (longer in the outer levels). Few fixed directions and the 0.5 m
    // cells the hits read their bounce light from make the light of a probe jump
    // while something moves past it: the wall flickered, the soft shadow of a
    // moving box hopped. The probes stand still in the world, so turning the
    // camera smears nothing.
    const int3 last = int3(RcProbeCoord(dtid.x, 0u)) + gParams[0].historyShift;
    bool known = gParams[0].blend < 1.0f && all(last >= 0) && all(last < int3(rcDim));
    const uint firstProbe = gParams[0].level * RcProbeCount(0u);
    const uint from = (firstProbe + (known ? RcProbeIndex(uint3(last), 0u) : 0u)) * RC_HISTORY_WORDS;
    const uint to = (firstProbe + dtid.x) * RC_HISTORY_WORDS;
    const uint result = (firstProbe + dtid.x) * RC_PROBE_WORDS;
    // A probe an object has just moved off starts anew: with the light from inside
    // the object in it, the rear face of a moving box flashed at every row of
    // probes it left behind. Its history is marked by a negative first value.
    const bool inside = (gLinks[dtid.x] & RC_INSIDE) != 0u;
    known = known && gLastHistory[from + 24u] == 0u;
    [unroll] for (d = 0u; d < 16u; d += 2u)
    {
        float3 e0 = radiance[d], e1 = radiance[d + 1u];
        const uint at = d / 2u * 3u;
        if (known)
        {
            const uint3 h = uint3(gLastHistory[from + at], gLastHistory[from + at + 1u], gLastHistory[from + at + 2u]);
            e0 = lerp(float3(f16tof32(h.x), f16tof32(h.x >> 16u), f16tof32(h.y)), e0, gParams[0].blend);
            e1 = lerp(float3(f16tof32(h.y >> 16u), f16tof32(h.z), f16tof32(h.z >> 16u)), e1, gParams[0].blend);
        }
        gHistory[to + at]      = f32tof16(e0.x) | (f32tof16(e0.y) << 16u);
        gHistory[to + at + 1u] = f32tof16(e0.z) | (f32tof16(e1.x) << 16u);
        gHistory[to + at + 2u] = f32tof16(e1.y) | (f32tof16(e1.z) << 16u);
        gProbeLight[result + d] = ScPackRgb9e5(e0);
        gProbeLight[result + d + 1u] = ScPackRgb9e5(e1);
    }
    gHistory[to + 24u] = inside ? 1u : 0u;
    // Most cells are open; the output then needs no other links than these.
    const uint3 g = RcProbeCoord(dtid.x, 0u);
    uint cluttered = 0u;
    [unroll] for (uint i = 0u; i < 8u; ++i)
    {
        // Its neighbours at offsets that stay within the 8.
        uint mask = RC_INSIDE;
        [unroll] for (uint o = 1u; o < 8u; ++o)
            mask |= (i & o) == 0u ? 1u << (7u + o) : 0u;
        const uint3 at = g + RcCorner(i);
        if (all(at < rcDim))
            cluttered |= gLinks[RcProbeIndex(at, 0u)] & mask;
    }
    gProbeLight[result + 16u] = gLinks[dtid.x] | (cluttered != 0u ? RC_CLUTTERED : 0u);
}

#elif defined(RC_OUTPUT) || defined(RC_BLUR_X) || defined(RC_BLUR_Y) || defined(RC_TEMPORAL) || defined(RC_UPSAMPLE)

#include "gi_texel.hlsl"

// The rays of 8 x 8 texels together cover the hemisphere; see RC_BLUR_X.
static const uint RC_PATTERN = 8u;

#if defined(RC_OUTPUT) || defined(RC_UPSAMPLE)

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

#endif // RC_OUTPUT || RC_UPSAMPLE

#ifdef RC_OUTPUT

KROM_BUFFER_SRV(StructuredBuffer<uint>,  gProbeLight, 6);

// First word of a probe of cascade 0 of level gLevel.
uint RcProbeWords(uint3 g) { return (gLevel * RcProbeCount(0u) + RcProbeIndex(g, 0u)) * RC_PROBE_WORDS; }

// The direction of cascade 0 whose bin dir lies in; inverse of RcDirection.
uint RcDirectionIndex(float3 dir)
{
    const float r = sqrt(max(1.0f - abs(dir.z), 0.0f));
    const float v = r * (2.0f / SC_PI) * atan2(abs(dir.y), max(abs(dir.x), 1e-9f));
    float2 uv = float2(r - v, v);
    if (dir.z < 0.0f)
        uv = 1.0f - uv.yx;
    uv = uv * float2(dir.x >= 0.0f ? 0.5f : -0.5f, dir.y >= 0.0f ? 0.5f : -0.5f) + 0.5f;
    const uint2 texel = min((uint2)(uv * (float)RC_DIRECTIONS_SIDE), RC_DIRECTIONS_SIDE - 1u);
    return texel.y * RC_DIRECTIONS_SIDE + texel.x;
}

// How much level gLevel counts at P: 1 near the camera, 0 from RC_REACH on. The
// volume follows the camera in steps of 8 probe distances; a fade at its border
// would move in such steps too, and the light of a whole wall jumped with it.
// Upwards and downwards there is no room for that, so the border has to do.
static const float RC_REACH = 18.0f;   // probe distances; the volume ends 20 to 28 from the camera
static const float RC_FADE = 4.0f;
static const float RC_BORDER_FADE = 2.0f;
float RcLevelShare(float3 P)
{
    if (gParams[gLevel].level == RC_NO_LEVEL)
        return 0.0f;
    const float2 d = abs(P.xz - cameraPositionWS.xz);
    const float3 toBorder = min(P - rcOrigin, rcOrigin + float3(rcDim) * rcSpacing - P);
    return saturate((RC_REACH - max(d.x, d.y) / rcSpacing) / RC_FADE) *
           saturate(min(toBorder.x, min(toBorder.y, toBorder.z)) / (RC_BORDER_FADE * rcSpacing));
}

// Which of the 8 probes from base on count at X (bits). Something stands between
// them: those the nearest one sees, if the point sees that one, otherwise the
// others. A pair that differs in both directions is linked through their common
// lower corner.
uint RcProbesInSight(float3 X, uint3 base, float3 f)
{
    const uint nearest = (f.x >= 0.5f ? 1u : 0u) | (f.y >= 0.5f ? 2u : 0u) | (f.z >= 0.5f ? 4u : 0u);
    uint links[8];
    uint i;
    [unroll] for (i = 0u; i < 8u; ++i)
        links[i] = gProbeLight[RcProbeWords(base + RcCorner(i)) + 16u];
    uint parted = 0u;
    uint inside = 0u;
    [unroll] for (i = 0u; i < 8u; ++i)
    {
        const uint low = i & nearest;
        const uint toI = low == i ? 0u : (links[low] >> (7u + (low ^ i))) & 1u;
        const uint toNearest = low == nearest ? 0u : (links[low] >> (7u + (low ^ nearest))) & 1u;
        parted |= (toI | toNearest) << i;
        inside |= (links[i] & RC_INSIDE) != 0u ? 1u << i : 0u;
    }
    if (parted != 0u)
        parted = RcBlocked(X, RcProbePosition(base + RcCorner(nearest), 0u)) ? ~parted : parted;
    return ~(parted | inside);
}

// Light from direction dir at a point in the open, from the 8 probes around it.
// Black where no level reaches.
float3 RcProbeRadiance(float3 X, float3 dir)
{
    const uint direction = RcDirectionIndex(dir);
    float3 radiance = float3(0.0f, 0.0f, 0.0f);
    float open = 1.0f;   // share not covered yet
    [loop] for (uint level = 0u; level < RC_LEVELS && open > 1e-3f; ++level)
    {
        gLevel = level;
        const float share = RcLevelShare(X);
        if (share <= 0.0f)
            continue;
        uint3 base;
        float3 f;
        RcAround(X, 0u, base, f);
        uint use = 0xFFu;
        [branch] if ((gProbeLight[RcProbeWords(base) + 16u] & RC_CLUTTERED) != 0u)
            use = RcProbesInSight(X, base, f);
        float3 sum = float3(0.0f, 0.0f, 0.0f);
        float weights = 0.0f;
        [unroll] for (uint i = 0u; i < 8u; ++i)
        {
            const float w = (use & (1u << i)) != 0u ? RcCornerWeight(f, i) : 0.0f;
            sum += ScUnpackRgb9e5(gProbeLight[RcProbeWords(base + RcCorner(i)) + direction]) * w;
            weights += w;
        }
        if (weights > 1e-3f)
        {
            radiance += sum * (open * share / weights);
            open *= 1.0f - share;
        }
    }
    return radiance / max(1.0f - open, 1e-3f);
}

// Rays from the surface itself for what is near, as Lumen does between its screen
// probes and its world radiance cache: the probes are too far apart for the soft
// shadow beside a box. It hopped from probe to probe as the box moved, and was gone
// where a coarser level took over. The directions are fixed: 16 x 16, cosine
// weighted, four of them per texel (RcPatternCell).
static const uint RC_NEAR_RAYS_SIDE = 2u;
static const float RC_NEAR_WIDTH = 0.16f;   // of one of 256 directions over a hemisphere: sqrt(2 pi / 256)
// Of the bound the rays of the screen probes have (Lumen's MaxRayIntensity). Lower,
// because few rays share a pixel and no long history evens them out: the case of a
// lantern with a lamp inside left bright dots all around.
static const float RC_NEAR_MOST = 0.075f;

// Which of the 8 x 8 parts of a quarter of the square a texel of the pattern takes.
// Every row, every column and every 2 x 4 block of texels is spread evenly by itself
// (a digital net of 8 points): at the edge of a surface the blur gets only a part of
// the pattern, and with any other order the edge became jagged.
uint2 RcPatternCell(uint2 texel)
{
    const uint2 reversed = reversebits(texel) >> 29u;
    return uint2(reversed.x ^ ((0x43251670u >> (4u * texel.y)) & 7u), texel.x ^ reversed.y);
}

// Cosine weighted direction around n for u in [0, 1]^2: concentric map of the square
// onto the disk (Shirley and Chiu).
float3 RcCosineDirection(float3 n, float2 u)
{
    u = u * 2.0f - 1.0f;
    const float3 t = normalize(abs(n.y) < 0.9f ? cross(n, float3(0.0f, 1.0f, 0.0f)) : cross(n, float3(1.0f, 0.0f, 0.0f)));
    const float3 b = cross(n, t);
    const bool wide = abs(u.x) > abs(u.y);
    const float r = wide ? u.x : u.y;
    const float ratio = abs(r) > 1e-6f ? (wide ? u.y : u.x) / r : 0.0f;
    const float phi = wide ? (SC_PI / 4.0f) * ratio : SC_PI / 2.0f - (SC_PI / 4.0f) * ratio;
    const float2 d = r * float2(cos(phi), sin(phi));
    return t * d.x + b * d.y + n * sqrt(max(1.0f - dot(d, d), 1e-4f));
}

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

float3 RcPixelIrradiance(float3 P, float3 n, float viewDepth, uint2 texel)
{
    const float3 o = P + n * max(0.005f, 0.002f * viewDepth);
    const uint2 cell = RcPatternCell(texel % RC_PATTERN);
    // Beyond the last level the cell of the surface cache.
    float beyond = 1.0f;
    [unroll] for (uint level = 0u; level < RC_LEVELS; ++level)
    {
        gLevel = level;
        beyond *= 1.0f - RcLevelShare(P);
    }
    float3 outer = float3(0.0f, 0.0f, 0.0f);
    [branch] if (beyond > 1e-3f)
    {
        outer = RcCellIrradiance(P, n);
        if (beyond > 0.999f)
            return outer;
    }
    float3 sum = float3(0.0f, 0.0f, 0.0f);
    [loop] for (uint k = 0u; k < RC_NEAR_RAYS_SIDE * RC_NEAR_RAYS_SIDE; ++k)
    {
        const uint2 quarter = uint2(k % RC_NEAR_RAYS_SIDE, k / RC_NEAR_RAYS_SIDE);
        const float2 u = (float2(cell + RC_PATTERN * quarter) + 0.5f) / (float)(RC_PATTERN * RC_NEAR_RAYS_SIDE);
        const float3 dir = RcCosineDirection(n, u);
        float3 X = o + dir * rcNearRange;
        float3 look = dir;
        float3 albedo = float3(1.0f, 1.0f, 1.0f);
        float3 most = float3(1e9f, 1e9f, 1e9f);
        TraceHit hit;
        TraceStats stats = TraceStatsZero();
        if (TraceClosest(o, dir, 0.0f, rcNearRange, scTlasNodeCount, hit, stats))
        {
            // The indirect light there from the probes as well, one direction per ray.
            // Not from its cell: the faces of a moving box get new cells every half
            // metre, whose first values are far off, and the floor beside it flashed. The cell is
            // only the upper bound: in a corner the probes see past the things there.
            float3 hitN, indirect, own;
            RcHitSurface(o, dir, hit, RC_NEAR_WIDTH, RC_NEAR_MOST * scGatherMaxRayRadiance, hitN, albedo, indirect, own);
            sum += min(own, SC_MAX_RADIANCE);
            if (any(indirect > 0.0f))
                most = indirect / SC_PI;
            look = RcCosineDirection(hitN, frac(u.yx * 7.0f + 0.37f));
            X = o + dir * hit.t + hitN * 0.02f + look * (0.5f * gParams[0].spacing);
        }
        sum += albedo * min(RcProbeRadiance(X, look), most);
    }
    return lerp(sum * (SC_PI / (float)(RC_NEAR_RAYS_SIDE * RC_NEAR_RAYS_SIDE)), outer, beyond);
}

float4 main(float4 pos : SV_POSITION) : SV_Target
{
    RcInitDepthSize();
    // The nearest of the 2 x 2 pixels, so that thin things get a texel.
    const int2 corner = int2(pos.xy) * 2;
    int2 pixel = corner;
    float depth = 1.0f;
    [unroll] for (uint i = 0u; i < 4u; ++i)
    {
        const int2 candidate = corner + int2(i & 1u, i >> 1u);
        const float d = all(candidate < gDepthSize) ? RcDepth(candidate) : 1.0f;
        if (d < depth)
        {
            depth = d;
            pixel = candidate;
        }
    }
    if (depth >= 1.0f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);   // sky
    const float3 P = RcPositionAt(pixel);
    const float3 n = RcNormal(pixel, P);
    const float viewDepth = RcViewDepth(P);
    return float4(RcPixelIrradiance(P, n, viewDepth, uint2(pos.xy)), GiTexelEncode(viewDepth, n));
}

#else // RC_BLUR_X, RC_BLUR_Y, RC_TEMPORAL, RC_UPSAMPLE

Texture2D<float4> tHalf : register(t9);

// The place of a texel of the half-resolution textures: from h, a point on its line
// of sight, seen from camera.
float2 RcTexelClip(int2 q)
{
    const float2 uv = (float2(q) * 2.0f + 1.0f) / screenSize.xy;
    return float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
}
float3 RcAlongSight(float4 h, float3 camera, float3 forward, float viewDepth)
{
    const float3 ray = h.xyz / h.w - camera;
    return camera + ray * (viewDepth / dot(ray, normalize(forward)));
}
float3 RcTexelPosition(int2 q, float viewDepth)
{
    return RcAlongSight(mul(invViewProjMatrix, float4(RcTexelClip(q), 0.5f, 1.0f)), cameraPositionWS.xyz,
                        cameraForwardWS.xyz, viewDepth);
}

// How badly a texel fits the surface at P: 0 in its plane, 1 at RC_PLANE_TOLERANCE
// from it, up to 8 more where it faces elsewhere.
static const float RC_PLANE_TOLERANCE = 0.01f;   // of the view depth
float RcMisfitAt(float3 texelP, float3 texelN, float3 P, float3 n, float viewDepth)
{
    return abs(dot(texelP - P, n)) / (RC_PLANE_TOLERANCE * viewDepth) + 8.0f * saturate(0.95f - dot(texelN, n));
}
float RcMisfit(int2 q, float alpha, float3 P, float3 n, float viewDepth)
{
    float texelDepth;
    float3 texelN;
    GiTexelDecode(alpha, texelDepth, texelN);
    return RcMisfitAt(RcTexelPosition(q, texelDepth), texelN, P, n, viewDepth);
}

// All the same within half the tolerance: the pattern only cancels out if its
// texels count equally.
float RcFit(float misfit) { return saturate(2.0f - 2.0f * misfit); }

#if defined(RC_TEMPORAL)

Texture2D<float4> tLast : register(t10);   // the result of the last frame
// The view of the last frame: 0-3 the columns of viewProj, 4-7 those of its inverse,
// 8 camera and the share of this frame, 9 forward and the number of movers.
KROM_BUFFER_SRV(StructuredBuffer<float4>, gLastView, 6);
// 3 per mover, as gGatherMovers (surface_cache_gather.hlsl): lower and upper corner
// of its bounds (w of the upper one > 0.5: those it has now), step and margin.
KROM_BUFFER_SRV(StructuredBuffer<float4>, gMovers, 5);

// How far the thing at P came this frame. Without it a moving box kept the light of
// its edge where the edge had been: a row of stripes on its faces.
float3 RcMoverStep(float3 P)
{
    const uint count = (uint)gLastView[9].w;
    [loop] for (uint i = 0u; i < count; ++i)
    {
        const float4 lo = gMovers[i * 3u];
        const float4 hi = gMovers[i * 3u + 1u];
        const float4 step = gMovers[i * 3u + 2u];
        const float tight = step.w - 0.03f;
        if (hi.w > 0.5f && all(P >= lo.xyz + tight) && all(P <= hi.xyz - tight))
            return step.xyz;
    }
    return float3(0.0f, 0.0f, 0.0f);
}

// A probe or a cell of the surface cache can change within one frame (a box leaves
// the sunlight), and with it all the floor beside the box.
float4 main(float4 pos : SV_POSITION) : SV_Target
{
    const float4 now = tHalf.Load(int3(int2(pos.xy), 0));
    if (now.a == 0.0f)
        return now;   // sky
    float viewDepth;
    float3 n;
    GiTexelDecode(now.a, viewDepth, n);
    float3 P = RcTexelPosition(int2(pos.xy), viewDepth);
    P -= RcMoverStep(P);   // where it was
    const float4 clip = gLastView[0] * P.x + gLastView[1] * P.y + gLastView[2] * P.z + gLastView[3];
    if (clip.w <= 1e-4f)
        return now;
    const float2 p = float2(clip.x / clip.w * 0.5f + 0.5f, 0.5f - clip.y / clip.w * 0.5f) * screenSize.xy * 0.5f - 0.5f;
    const float2 base = floor(p);
    const float2 f = p - base;
    const int2 last = (int2(screenSize.xy) + 1) / 2 - 1;
    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    [unroll] for (uint i = 0u; i < 4u; ++i)
    {
        const int2 o = int2(i & 1u, i >> 1u);
        const int2 q = int2(base) + o;
        if (any(q < 0) || any(q > last))
            continue;
        const float4 t = tLast.Load(int3(q, 0));
        if (t.a == 0.0f)
            continue;
        float lastDepth;
        float3 lastN;
        GiTexelDecode(t.a, lastDepth, lastN);
        const float2 c = RcTexelClip(q);
        const float3 lastP = RcAlongSight(gLastView[4] * c.x + gLastView[5] * c.y + gLastView[6] * 0.5f + gLastView[7],
                                          gLastView[8].xyz, gLastView[9].xyz, lastDepth);
        const float2 b = lerp(1.0f - f, f, float2(o));
        sum += float4(t.rgb, 1.0f) * (b.x * b.y * RcFit(RcMisfitAt(lastP, lastN, P, n, viewDepth)));
    }
    if (sum.a <= 0.01f)
        return now;   // not seen in the last frame
    return float4(lerp(sum.rgb / sum.a, now.rgb, gLastView[8].w), now.a);
}

#elif !defined(RC_UPSAMPLE)

float4 main(float4 pos : SV_POSITION) : SV_Target
{
    const int2 q = int2(pos.xy);
    const float4 centre = tHalf.Load(int3(q, 0));
    if (centre.a == 0.0f)
        return centre;   // sky
#ifdef RC_BLUR_X
    const int2 step = int2(1, 0);
#else
    const int2 step = int2(0, 1);
#endif
    const int2 last = (int2(screenSize.xy) + 1) / 2 - 1;
    float viewDepth;
    float3 n;
    GiTexelDecode(centre.a, viewDepth, n);
    const float3 P = RcTexelPosition(q, viewDepth);
    float4 sum = float4(centre.rgb, 1.0f);
    // A tent, not a box of RC_PATTERN texels: both cancel the pattern, but with a
    // box a single bright ray became a visible square.
    const int reach = (int)RC_PATTERN - 1;
    [unroll] for (int i = -reach; i <= reach; ++i)
    {
        const int2 at = q + step * i;
        if (i == 0 || any(at < 0) || any(at > last))
            continue;
        const float4 t = tHalf.Load(int3(at, 0));
        if (t.a == 0.0f)
            continue;
        sum += float4(t.rgb, 1.0f) * (RcFit(RcMisfit(at, t.a, P, n, viewDepth)) * (1.0f - (float)abs(i) / (float)RC_PATTERN));
    }
    return float4(sum.rgb / sum.a, centre.a);
}

#else

float4 main(float4 pos : SV_POSITION) : SV_Target
{
    RcInitDepthSize();
    const int2 pixel = int2(pos.xy);
    if (RcDepth(pixel) >= 1.0f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);   // sky
    const float3 P = RcPositionAt(pixel);
    const float3 n = RcNormal(pixel, P);
    const float viewDepth = RcViewDepth(P);

    const float2 p = pos.xy * 0.5f - 0.5f;
    const int2 base = int2(floor(p));
    const float2 f = p - floor(p);
    const int2 last = (gDepthSize + 1) / 2 - 1;
    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    uint i;
    [unroll] for (i = 0u; i < 4u; ++i)
    {
        const int2 o = int2(i & 1u, i >> 1u);
        const int2 q = clamp(base + o, int2(0, 0), last);
        const float4 t = tHalf.Load(int3(q, 0));
        if (t.a == 0.0f)
            continue;   // sky
        const float2 b = lerp(1.0f - f, f, float2(o));
        sum += float4(t.rgb, 1.0f) * (b.x * b.y * RcFit(RcMisfit(q, t.a, P, n, viewDepth)));
    }
    // An edge: the 4 x 4 around the pixel, the better they fit the more. Not just
    // the best one: where none fits well (the normal of an edge pixel is a guess)
    // that changes from pixel to pixel, and the edge became a dotted line.
    [branch] if (sum.a < 0.1f)
    {
        sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
        [loop] for (i = 0u; i < 16u; ++i)
        {
            const int2 q = clamp(base + int2(i & 3u, i >> 2u) - 1, int2(0, 0), last);
            const float4 t = tHalf.Load(int3(q, 0));
            if (t.a == 0.0f)
                continue;
            const float2 away = float2(q) - p;
            sum += float4(t.rgb, 1.0f) * exp2(-2.0f * min(RcMisfit(q, t.a, P, n, viewDepth), 8.0f) - dot(away, away));
        }
    }
    if (sum.a <= 0.0f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);   // only sky around it
    return float4(sum.rgb / sum.a, GiTexelEncode(viewDepth, n));
}

#endif
#endif
#endif
