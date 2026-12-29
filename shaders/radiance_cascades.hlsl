// =============================================================================
// KROM Engine - shaders/radiance_cascades.hlsl
// Split radiance cascades (add-on addons/radiance_cascades).
//
// After Freeman, Sannikov and Pitt-Francis, "Split Radiance Cascades" (2026,
// arXiv 2607.20384): probes exist only where something visible is, in 4 cascades
// with 4 times the directions and 4 times the reach each (128 directions in the
// first). One ray per half-resolution texel goes from the visible surface all the
// way to what it hits; its light is sorted by that distance into the cascade whose
// stretch it ends in, and counted as passed in the ones before. Merging goes from
// the last cascade to the first: a direction takes its own light and, for the
// share of rays that passed, the light of the next cascade around it.
//
// Own choices beside the paper: 128 instead of 32 directions in cascade 0, a ray
// per 2 x 2 pixels, a table of the probes indexed by their place in a ring per
// cascade and level of detail with 32-bit keys instead of a 64-bit hash table,
// the second bounce from the surface cache, the sums of the probes kept over about
// 0.1 s, and the filters of the add-on afterwards. Probes of a level of detail are
// spacing * 2^lod apart; a pixel takes the finest level it lies in and fades into
// the next at its border.
//
// Takes from the surface cache add-on: the scene BVH and the light of the cell a
// ray hits. Define one pass for a shader, or none to include only the helpers.
//
//   RC_CLEAR        compute: empties the table of probes and the counters.
//   RC_MARK         compute, a thread per half-resolution texel: enters the probes
//                   around its surface into the table, in every cascade.
//   RC_COUNT        compute, the same: counts the rays of each probe of cascade 0
//                   and sums its origins and normals.
//   RC_GATHER       compute, a thread per probe of rcCascade (1-3): the sums of
//                   its children and their ray ranges in corner order.
//   RC_ARGS         compute, one thread: the group counts of the passes below that run
//                   per probe or per direction, for the probes there are.
//   RC_CLEAR_BINS   compute, a thread per direction of the probes of rcCascade.
//   RC_EMITTER_POWER  compute, a thread per leaf slot of the TLAS: the glowing
//                   instances counted by their strength from the camera
//                   (rcCascade 0), or the key bytes of the partly listed class
//                   (rcCascade 1 + level).
//   RC_EMITTER_SELECT compute, one thread: the weakest class still listed and how
//                   many of it (rcCascade 0), or the key byte of a level.
//   RC_EMITTERS     compute, a thread per leaf slot: the list of the strongest
//                   instances that glow.
//   RC_EMITTER_SORT compute, one group: the list in the order of the instances.
//   RC_CHAIN        compute, a thread per leaf: sequence counter and light distribution.
//   RC_EMISSIVE     compute, 64 threads per probe of cascade 0: sums the samples
//                   RC_TRACE aimed at the emitters of the list (next event
//                   estimation) per normal.
//   RC_TRACE        compute, a thread per texel: its ray and where its light goes.
//   RC_ACCUMULATE   compute, a thread per direction of rcCascade: adds the sums of
//                   the last frames.
//   RC_MERGE        compute, the same, from the last cascade to the first. Takes
//                   only the parents the probe sees (Lumen's occlusion test).
//                   Intermediate cascades also reduce their 2 x 2 directions locally.
//   RC_REDUCE       compute, the same reduction for the outermost cascade from RC_SUMS.
//   RC_IRRADIANCE   compute, 64 threads per probe of cascade 0: its light per
//                   normal, in an 8 x 8 octahedron.
//   RC_OUTPUT       pixel shader at half resolution: the light of a texel from the
//                   probes around it.
//   RC_BLUR_X/_Y    pixel shaders: average along the surface.
//   RC_TEMPORAL     pixel shader: the same blended with the last frames.
//   RC_UPSAMPLE     pixel shader: the GI texture of the PBR shaders, every pixel from
//                   the half-resolution texels on its own surface.
// =============================================================================
#include "scene_bvh_trace.hlsl"
#if defined(RC_TRACE)
#define SC_WITH_ENVIRONMENT 1
#endif
#include "surface_cache_common.hlsl"

// RadianceCascadesConstants (RadianceCascadesFeature.hpp).
struct RadianceCascadeParams
{
    float3 camera;    // of the view (m)
    float  spacing;   // of the probes of cascade 0 in the finest level of detail (m); 0: none, the cells only
    uint2  size;      // half-resolution texels
    uint   cascade;   // of the dispatch
    uint   frame;     // of the view; turns the rays from frame to frame
    float  decay;     // weight of the sums of the last frames; 0: none
    uint   flags;     // rcStats, rcGuideLearn, rcGuideRays, rcIndexLevels, rcRayDivisor
    uint   emitterSampling; // 0: uniform, 1: measure only, 2: guide
    uint   rayCap;    // about so many rays per probe of cascade 0 and frame (fast mode); 0: one per texel
};
KROM_BUFFER_SRV(StructuredBuffer<RadianceCascadeParams>, gParams, 7);

#define rcCamera  (gParams[0].camera)
#define rcSpacing (gParams[0].spacing)
#define rcSize    (gParams[0].size)
#define rcCascade (gParams[0].cascade)
#define rcFrame   (gParams[0].frame)
#define rcDecay   (gParams[0].decay)
#define rcSampling (gParams[0].emitterSampling)
#define rcStats   (gParams[0].flags & 1u)       // count actual rays and measure the fullest bins (rc_probe_debug)
#define rcGuideLearn (gParams[0].flags & 2u)    // RC_IRRADIANCE keeps where the light of a probe comes from
#define rcGuideRays  (gParams[0].flags & 4u)    // RC_TRACE aims its rays by that of the last frame
#define rcIndexLevels ((gParams[0].flags >> 4u) & 15u) // least index bytes of the emitter key
#define rcRayDivisor (gParams[0].flags >> 8u)   // with rcGuideRays: a probe sends one of so many rays; 0, 1: all
#define rcRayCap  (gParams[0].rayCap)

#if !defined(RC_BLUR_X) && !defined(RC_BLUR_Y) && !defined(RC_TEMPORAL) && !defined(RC_UPSAMPLE)

// The sizes below are those of RadianceCascadesFeature.cpp.
static const uint RC_CASCADES = 4u;
static const uint RC_LODS = 4u;
static const uint3 RC_DIM = uint3(64u, 32u, 64u);   // ring of the table per level of detail, cascade 0
static const uint RC_TABLE_LOD = 131072u + 16384u + 2048u + 256u;
static const uint RC_TABLE = RC_TABLE_LOD * RC_LODS;
static const uint RC_POOL[4] = { 4096u, 2048u, 512u, 128u };            // probes per cascade
static const uint RC_POOL_BASE[4] = { 0u, 4096u, 6144u, 6656u };
static const uint RC_SLOTS = 6784u;
static const uint RC_BIN_BASE[4] = { 0u, 524288u, 1572864u, 2621440u };   // 3670016 in all
static const uint RC_NONE = 0xFFFFFFFFu;
static const uint RC_SUMS = RC_TABLE + RC_SLOTS;   // in the state: 2 words per bin
static const float RC_REACH = 28.0f;    // probe distances a level of detail is used for
// End of the stretch of cascade 0 in probe distances: 2 * sqrt(3), the diagonal of a
// parent cell, as Lumen's MinTraceDistanceBeforeInterpolation. A shorter stretch
// lets light reach a probe through the parents that a wall hides from it.
static const float RC_LENGTH = 3.4641f;
static const float RC_SCALE = 65536.0f; // fixed point of the sums of light
static const float RC_MOST = 64.0f;     // bound of the light of a ray
// The probes sit off round positions: on them rays ran exactly along the edges where
// floor and wall only touch, and light leaked through.
static const float3 RC_SHIFT = float3(0.137f, 0.211f, 0.173f);
// For the occlusion test of RC_MERGE, which tests the probes of cascades 0-2 (the last
// has no parents), so depths exist only for their RC_DEPTH_BINS bins. In gBins after
// the bins: RC_FRAME_DEPTH, two words per such bin with the depths of this frame's rays
// (their sum in cm, their number: a bin near a wall gets thousands); then RC_PROBE_SUMS, 8 words per probe: the sums of its ray
// origins (relative to the corner of its cell, in probe distances * RC_SUM_SCALE), their
// number and the sums of their normals (* RC_SUM_SCALE). In the state after the sums:
// RC_DEPTHS, one word per such bin with the mean depth of its rays over the last
// frames and their weight.
static const uint RC_BINS = 3670016u;
static const uint RC_DEPTH_BINS = 2621440u;   // RC_BIN_BASE[3]
static const uint RC_FRAME_DEPTH = 4u * RC_BINS;
static const uint RC_PROBE_SUMS = 4u * RC_BINS + 2u * RC_DEPTH_BINS;
// Each half-res texel contributes a single ray to at most two LODs.
// One head per direction, one record per texel (RGB, depth & flags,
// 4 predecessor links per LOD). Fall back to the dense atomic bins
// when these records would not fit in the same scratch allocation.
static const uint RC_RECORD_WORDS = 12u;
bool RcRecordsFit(uint2 size) { return size.x * size.y <= (RC_PROBE_SUMS - RC_BINS) / RC_RECORD_WORDS; }
bool RcSparseBins() { return RcRecordsFit(rcSize); }
#if defined(RC_INIT_LIST) || defined(RC_BUILD_LIST) || defined(RC_USE_LIST) || defined(RC_RANK_LIST)
// The list grows down from the probe sums. The renderer checks the space
// for both the list and the sparse records before dispatching either kernel.
static const uint RC_LIST_COUNT = RC_PROBE_SUMS - 1u;
static const uint RC_LIST_ARGS = 9u * 12u;
#endif
// The high 16 bits store two bits per link (depth only, ended, passed).
uint RcContribution(uint index, bool passed, bool ends) { return (passed ? (ends ? 1u : 2u) : 0u) << (index * 2u); }
uint RcContributionKind(uint info, uint index) { return (info >> (16u + index * 2u)) & 3u; }
uint RcRecord(uint texel) { return RC_BINS + texel * RC_RECORD_WORDS; }

// Merge and reduction alias the scratch sums after accumulation. Keep the
// published irradiance separate so a new trace can span several frames.
static const uint RC_MERGED = 0u;
static const uint RC_REDUCED = RC_BINS;
static const uint RC_DEPTHS = RC_TABLE + RC_SLOTS + 2u * RC_BINS;
static const float RC_SUM_SCALE = 256.0f;
// Glowing instances are aimed at instead of being found by chance (next event
// estimation, as path tracers do): a small bright one is otherwise hit by one ray in a
// hundred, and its light on the walls around flickers. RC_EMITTERS lists up to
// RC_MAX_EMITTERS of them in gWork after the probe infos: RC_EMITTER_COUNT, then
// RC_EMITTER_WORDS per emitter (instance, emission, centre, the three half axes of its
// box in the world, the area of the box). The texels of RC_TRACE aim at points on their
// boxes; RC_EMISSIVE keeps the irradiance per normal of the 8 x 8 octahedron in the
// state after the depths (RC_NEE: RGB9E5 and the weight, over the last frames as the
// bins); RC_IRRADIANCE adds it.
static const uint RC_MAX_EMITTERS = 64u;
// Which glowing instances are listed: the strongest as seen from the camera (luminance
// * area / distance^2), at most RC_MAX_EMITTERS, within RC_EMITTER_RANGE classes (a
// factor of 2^(RANGE/4)) of the strongest. The set and its order depend only on the
// scene, never on the order of the threads. RC_EMITTER_POWER counts the candidates in
// a histogram of quarter octaves, RC_EMITTER_SELECT takes whole classes from the top
// while they fit; the class at the limit is filled up to RC_MAX_EMITTERS by a radix
// select over its key (RcEmitterKey): first the strength within the class in 1/1024
// octaves (stronger first), then the instance index (smaller first), a byte per level
// (RC_EMITTER_POWER and RC_EMITTER_SELECT again with rcCascade 1 + level).
// RC_EMITTERS lists what was chosen, RC_EMITTER_SORT orders the list by instance.
// Glow off the list is left to the rays (unbiased either way: an instance off the
// list keeps all its light when a ray hits it).
static const float RC_EMITTER_MIN_LUMA = 1e-3f;
static const uint  RC_EMITTER_CLASSES = 256u;
static const uint  RC_EMITTER_RANGE = 40u;   // 2^10: a thousandth of the strongest
static const uint RC_EMITTER_WORDS = 17u;
static const uint RC_EMITTER_COUNT = 16u + 4u * RC_SLOTS;
// Measurement (rc_probe_debug) in the free words of the head of gWork, emptied every
// frame by RC_CLEAR: the most rays of a bin per cascade, the largest sum of light of a
// bin (in RC_SCALE), the most depths of a bin, and how often a sum ran over.
static const uint RC_STAT_RAYS = 4u;             // 4 words
static const uint RC_STAT_LIGHT = 8u;
static const uint RC_STAT_DEPTH_RAYS = 9u;
static const uint RC_STAT_LIGHT_OVERFLOW = 10u;
static const uint RC_STAT_DEPTH_OVERFLOW = 11u;
static const uint RC_STAT_HEMISPHERE = 12u;
static const uint RC_STAT_AIMED = 13u;
static const uint RC_STAT_HITS = 14u;
static const uint RC_STAT_GUIDED = 15u;
static const uint RC_EMITTER_LIST = RC_EMITTER_COUNT + 1u;
// After the list: the histogram of RC_EMITTER_POWER, then the cut of RC_EMITTER_SELECT
// (the weakest class listed), whether that class is listed only in part, how many of
// it are still to be chosen, the key bytes chosen so far (strength byte, index
// prefix) and the largest index listed with the chosen strength byte; then a
// histogram of 256 per key level (1 strength byte + up to 4 index bytes).
static const uint RC_EMITTER_HISTOGRAM = RC_EMITTER_LIST + 64u * 17u;   // RC_MAX_EMITTERS * RC_EMITTER_WORDS
static const uint RC_EMITTER_CUT = RC_EMITTER_HISTOGRAM + 256u;         // RC_EMITTER_CLASSES
static const uint RC_EMITTER_PARTIAL = RC_EMITTER_CUT + 1u;
static const uint RC_EMITTER_REMAIN = RC_EMITTER_CUT + 2u;
static const uint RC_EMITTER_KEY_FINE = RC_EMITTER_CUT + 3u;
static const uint RC_EMITTER_KEY_INDEX = RC_EMITTER_CUT + 4u;
static const uint RC_EMITTER_KEY_LIMIT = RC_EMITTER_CUT + 5u;
static const uint RC_EMITTER_KEY_LEVELS = 5u;
static const uint RC_EMITTER_KEY_HISTOGRAM = RC_EMITTER_CUT + 6u;       // RC_EMITTER_KEY_LEVELS * 256 words
static const uint RC_NEE = RC_DEPTHS + RC_DEPTH_BINS;
// Per cascade-0 probe: instance, thin axis, four visibility bytes, four
// confidence bytes. RC_MARK restores the previous frame by key, RC_TRACE
// reads a frozen distribution and RC_EMISSIVE commits the next one.
static const uint RC_GUIDE = RC_NEE + 2u * 64u * 4096u;
// Adaptive hemisphere (rcGuideLearn, rcGuideRays): where the rays of a probe go. 16 words
// per probe of cascade 0, a byte per pair of opposite directions of its 16 x 8 bins:
// the share of its rays relative to the other bytes. See RcGuideUv.
static const uint RC_RAY_GUIDE = RC_GUIDE + 4u * 4096u;
static const float RC_RAY_GUIDE_EVEN = 0.5f;   // share of the rays that stays even over the hemisphere
static const float RC_RAY_GUIDE_MOST = 16.0f;  // bound of the rays of a pair, in even shares
static const float RC_RAYS_LEAST = 32.0f;      // rays of a probe rcRayDivisor leaves alone
// Two words per leaf, mean receiver position and normal with history age.
static const uint RC_RECEIVER = RC_RAY_GUIDE + 16u * 4096u;
static const uint RC_GUIDE_COUNTS = RC_EMITTER_KEY_HISTOGRAM + RC_EMITTER_KEY_LEVELS * 256u;
// One row per prefix for coalesced writes from adjacent slots. The last row
// holds the normalization, zero for an exact per-origin selection.
static const uint RC_LIGHT_CDF = RC_GUIDE_COUNTS + 4u * 4096u;
static const uint RC_LIGHT_TICKS = 1u << 24u;   // RcHash uses 24 random bits
static const uint RC_LIGHT_MIN_COUNT = 8u;
uint RcLightWord(uint slot, uint row) { return RC_LIGHT_CDF + row * RC_POOL[0] + slot; }
uint RcGuide(uint slot) { return RC_GUIDE + 4u * slot; }
uint RcTrials(uint slot) { return RC_GUIDE_COUNTS + 4u * slot; }
float4 RcBytes(uint word) { return float4((word >> uint4(0, 8, 16, 24)) & 255u); }
uint RcPackBytes(float4 v)
{
    const uint4 q = (uint4)round(clamp(v, 0.0f, 255.0f));
    return q.x | (q.y << 8u) | (q.z << 16u) | (q.w << 24u);
}
// The rays and the aimed samples are weighted against each other (multiple importance
// sampling, balance heuristic): a ray that hits a listed emitter keeps the share
// q_ray / (q_ray + q_nee) of its glow, an aimed sample q_nee / (q_ray + q_nee), with the
// densities per solid angle of one texel's ray and aimed sample: q_ray = 1 / 2 pi (over
// the hemisphere of its normal), q_nee = chance of the emitter * the density of the
// point on its box. Near a large emitter the rays carry it, far from a small one the
// aimed samples.
// Every texel aims once, from its own origin, as it sends its ray (RC_TRACE): the probe
// gets as many aimed samples as rays, up to RC_NEE_SAMPLES, and averages over the
// origins of its texels as the bins do. RC_TRACE keeps each sample in gBins after the
// probe sums (RC_NEE_LIST: 3 words per sample, the light over the densities as RGB9E5,
// the direction and the normal of the texel as octahedra of 2 x 16 bits, at the place
// of the texel among the samples of its probe, word 7 of the probe sums); RC_EMISSIVE
// sums them per normal. A texel between two LODs gives its sample to the probes of
// both, as its ray.
// As a bin averages the rays that went its way, a sample is divided by the texels of
// the probe that could aim its way (whose hemisphere holds its direction), not by all:
// in a corner, the texels of the other wall cannot see the emitter.
static const uint RC_NEE_SAMPLES = 128u;
static const uint RC_NEE_LIST = RC_PROBE_SUMS + 8u * RC_SLOTS;
static const uint RC_IRR = RC_NEE_LIST + 3u * RC_NEE_SAMPLES * 4096u;
static const float RC_ORIGIN_LIFT = 0.05f;   // metres off the surface, as the rays start

// Advance the entire ray block together, preserving the R2 sequence within
// each frame. Choose a full-period odd stride with well separated offsets
// over short histories. A stride of 9973 advanced the vertical coordinate
// by just 0.0172 per frame, correlating misses of small bright patches.
float2 RcRayUv(uint ray, uint frameIndex)
{
    ray += frameIndex * 482476385u;
    return float2(uint2(ray * 3242174889u, ray * 2447445414u) >> 8u) / 16777216.0f;
}

// The direction grid doubles along both axes in every cascade. Split a
// linear bin into its probe and texel without variable integer division.
uint RcDirectionBits(uint c) { return 7u + 2u * c; }
uint RcDirections(uint c) { return 1u << RcDirectionBits(c); }
uint RcBinSlot(uint bin, uint c) { return bin >> RcDirectionBits(c); }
uint RcBinDirection(uint bin, uint c) { return bin & (RcDirections(c) - 1u); }
uint2 RcDirectionTexel(uint d, uint c) { return uint2(d & ((16u << c) - 1u), d >> (4u + c)); }
uint2 RcSides(uint c) { return uint2(16u, 8u) << c; }
float RcEnd(uint c) { return RC_LENGTH * (float)(1u << (2u * c)); }
int3 RcCoord(float3 P, uint lod) { return (int3)floor(P / (rcSpacing * (float)(1u << lod)) - RC_SHIFT); }   // cascade 0
uint RcTableIndex(int3 g, uint c, uint lod)
{
    const uint3 d = RC_DIM >> c;
    const uint3 t = (uint3)(g + 4096) & (d - 1u);
    const uint base = c == 0u ? 0u : (c == 1u ? 131072u : (c == 2u ? 147456u : 149504u));
    return lod * RC_TABLE_LOD + base + t.x + d.x * (t.y + d.y * t.z);
}
// The key holds the coordinates modulo 2048 / 256 / 2048 probes, multiples of every
// ring of the table: RcKeyCoord gives back a coordinate with the same places in the
// tables (also of the parents and their corners), wherever the probe is in the world.
// Each field is masked, so a coordinate outside the range cannot spill into the next.
uint RcKey(int3 g, uint lod)
{
    const uint3 u = (uint3)(g + int3(1024, 128, 1024)) & uint3(2047u, 255u, 2047u);
    return lod | (u.x << 2u) | (u.y << 13u) | (u.z << 21u);
}
int3 RcKeyCoord(uint k) { return int3((k >> 2u) & 2047u, (k >> 13u) & 255u, k >> 21u) - int3(1024, 128, 1024); }
float3 RcLeafCentre(uint key, float stepSize)
{
    float3 cell = (float3)RcKeyCoord(key) + RC_SHIFT + 0.5f;
    const float3 period = float3(2048.0f, 256.0f, 2048.0f);
    cell += round((rcCamera / stepSize - cell) / period) * period;
    return cell * stepSize;
}
float RcMeasure(float3 P) { return ScProbeDistance(P - rcCamera) / (rcSpacing * RC_REACH); }
// Level of detail of P and the share of the next one; false beyond the last.
bool RcLod(float3 P, out uint lod, out float next)
{
    float m = RcMeasure(P);
    lod = 0u;
    next = 0.0f;
    [unroll] for (uint i = 0u; i < RC_LODS - 1u; ++i)
        if (m >= 1.0f) { m *= 0.5f; ++lod; }   // the same bound as the test below: no gap at m == 1
    if (m >= 1.0f)
        return false;
    next = lod + 1u < RC_LODS ? saturate((m - 0.9f) * 10.0f) : 0.0f;
    return true;
}
// The equal-area map of the paper, its axis upwards.
float3 RcDirection(float2 u)
{
    const float y = 2.0f * u.y - 1.0f;
    const float r = sqrt(max(1.0f - y * y, 0.0f));
    return float3(r * cos(u.x * 2.0f * SC_PI), y, r * sin(u.x * 2.0f * SC_PI));
}
float2 RcDirectionUv(float3 d) { return float2(frac(atan2(d.z, d.x) / (2.0f * SC_PI) + 1.0f), saturate(d.y * 0.5f + 0.5f)); }
uint RcBin(uint c, uint slot, float2 u)
{
    const uint2 s = RcSides(c);
    const uint2 t = min((uint2)(u * float2(s)), s - 1u);
    return RC_BIN_BASE[c] + slot * RcDirections(c) + t.y * s.x + t.x;
}
// gWork per probe: primary ray count, sibling prefix (then leaf counter),
// parent slot, validated previous slot. RC_NONE denotes a missing slot.
uint RcReducedIndex(uint parentCascade, uint slot, uint direction)
{
    return RC_REDUCED + 2u * ((RC_BIN_BASE[parentCascade] - RC_BIN_BASE[1]) / 4u + slot * RcDirections(parentCascade - 1u) + direction);
}
uint RcInfo(uint c, uint slot) { return 16u + (RC_POOL_BASE[c] + slot) * 4u; }
uint RcProbeSums(uint c, uint slot) { return RC_PROBE_SUMS + 8u * (RC_POOL_BASE[c] + slot); }
// A newly visible surface may have neither probes nor resolved cache cells.
// Leave it uncovered so the filters skip it and shading can use its normal
// environment fallback. A measured zero is still valid indirect light.
float4 RcResolveLight(float4 probes, float4 cells, float cacheWeight, float texel)
{
    const bool haveProbes = probes.a > 1e-6f;
    const bool haveCells = cells.a > 1e-6f;
    if (!haveProbes && !haveCells)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    const float3 light = probes.rgb / max(probes.a, 1e-6f);
    const float3 cached = cells.rgb / max(cells.a, 1e-6f);
    return float4(haveProbes ? (haveCells ? lerp(light, cached, cacheWeight) : light) : cached, texel);
}

uint3 RcCorner(uint i) { return uint3(i & 1u, (i >> 1u) & 1u, (i >> 2u) & 1u); }
float RcCornerWeight(float3 f, uint i) { const float3 w = lerp(1.0f - f, f, float3(RcCorner(i))); return w.x * w.y * w.z; }

#if !defined(RC_OUTPUT)
// Table (slot + 1 per place, RC_NONE while being entered or when the pool is full),
// the keys of the slots, then the sums of the bins over the last frames.
RWStructuredBuffer<uint> gState  : register(u0);
RWStructuredBuffer<uint> gWork   : register(u1);   // counters per cascade, then RcInfo
RWStructuredBuffer<uint> gBins   : register(u2);   // red, green, blue, passed << 16 | rays; later RC_MERGED, RC_IRR
KROM_BUFFER_SRV(StructuredBuffer<uint>, gLast, 6); // the state of the last frame

uint RcRayOffset(uint slot)
{
    uint offset = 0u;
    [unroll] for (uint level = 0u; level < RC_CASCADES - 1u; ++level)
    {
        if (slot == RC_NONE)
            break;
        const uint info = RcInfo(level, slot);
        offset += gWork[info + 1u];
        if (level + 2u < RC_CASCADES)
            slot = gWork[info + 2u];
    }
    return offset;
}

float2 RcFoldRay(float2 u0, float3 n, out float3 dir)
{
    dir = RcDirection(u0);
    // Opposite direction on the equal-area sphere. Keep the azimuth in
    // [0,1) without a round trip through atan2 (also at the half turn).
    const bool flip = dot(dir, n) < 0.0f;
    if (flip)
        dir = -dir;
    return flip ? float2(u0.x < 0.5f ? u0.x + 0.5f : u0.x - 0.5f, 1.0f - u0.y) : u0;
}

// The adaptive hemisphere: half of the rays of a probe stay even, the others go where its
// light came from in the last frame. A ray is folded onto the hemisphere of its texel
// (RcFoldRay), and the opposite of a bin of cascade 0 is again a whole bin: choosing among
// the 64 pairs therefore gives one density over both bins of a pair, whatever the
// normal. The bins of the other cascades are parts of those of cascade 0, so within
// any bin the rays of a probe stay even. Probes with different guides share the bins of
// the coarser cascades: there a ray counts 1 / ratio, or the probes that aim at a light
// would outvote those that do not see it, and the bin would be too bright.
struct RcRayGuide
{
    uint words[16];   // a row of 8 pairs in two words
    uint total;
};
uint RcByteSum(uint w)
{
    const uint two = (w & 0x00FF00FFu) + ((w >> 8u) & 0x00FF00FFu);
    return (two & 0xFFFFu) + (two >> 16u);
}
// ratio: the density of the ray against an even one. The warp is monotonic along both
// axes, so the R2 sequence stays spread out.
float2 RcGuideUv(RcRayGuide g, float2 u0, out float ratio)
{
    const bool fold = u0.x >= 0.5f;
    const float2 v = float2(fold ? u0.x * 2.0f - 1.0f : u0.x * 2.0f, fold ? 1.0f - u0.y : u0.y);
    float at = v.y * (float)g.total;
    uint row = 0u;
    uint sum = RcByteSum(g.words[0]) + RcByteSum(g.words[1]);
    [loop] while (row < 7u && at >= (float)sum)
    {
        at -= (float)sum;
        ++row;
        sum = RcByteSum(g.words[row * 2u]) + RcByteSum(g.words[row * 2u + 1u]);
    }
    const float y = min(at / (float)sum, 0.9999f);
    at = v.x * (float)sum;
    uint column = 0u;
    uint share = g.words[row * 2u] & 255u;
    [loop] while (column < 7u && at >= (float)share)
    {
        at -= (float)share;
        ++column;
        share = (g.words[row * 2u + (column >> 2u)] >> ((column & 3u) * 8u)) & 255u;
    }
    const float x = min(at / (float)share, 0.9999f);
    ratio = 64.0f * (float)share / (float)g.total;
    return float2(((float)column + x) / 16.0f, ((float)row + y) / 8.0f);
}
// The byte of a pair from its share of the light of the probe (0 to 1) and the largest one.
uint RcGuideByte(float share, float largest)
{
    const float2 rays = min(RC_RAY_GUIDE_EVEN + (1.0f - RC_RAY_GUIDE_EVEN) * 64.0f * float2(share, largest), RC_RAY_GUIDE_MOST);
    return (uint)clamp(round(255.0f * rays.x / rays.y), 1.0f, 255.0f);
}
// The weight 1 / ratio of a ray in the free upper bytes of the light in its record
// (the light needs 23 bits, RC_MOST * RC_SCALE).
static const float RC_WEIGHT_SCALE = 16384.0f;
uint2 RcPackRayWeight(float ratio)
{
    const uint w = (uint)clamp(RC_WEIGHT_SCALE / ratio + 0.5f, 1.0f, 65535.0f);
    return uint2(w & 255u, w >> 8u) << 24u;
}
float RcRayWeight(uint red, uint green) { return (float)((red >> 24u) | ((green >> 24u) << 8u)) / RC_WEIGHT_SCALE; }

uint RcEmitterCount() { return min(gWork[RC_EMITTER_COUNT], RC_MAX_EMITTERS); }
struct RcEmitter
{
    uint   instance;
    float3 emission;
    float3 centre;
    float3 axis[3];   // half axes of the box
    float  area;
};
RcEmitter RcLoadEmitter(uint e)
{
    const uint at = RC_EMITTER_LIST + e * RC_EMITTER_WORDS;
    RcEmitter r;
    r.instance = gWork[at];
    r.emission = asfloat(uint3(gWork[at + 1u], gWork[at + 2u], gWork[at + 3u]));
    r.centre = asfloat(uint3(gWork[at + 4u], gWork[at + 5u], gWork[at + 6u]));
    [unroll] for (uint k = 0u; k < 3u; ++k)
        r.axis[k] = asfloat(uint3(gWork[at + 7u + 3u * k], gWork[at + 8u + 3u * k], gWork[at + 9u + 3u * k]));
    r.area = asfloat(gWork[at + 16u]);
    return r;
}
// Split only the two large faces. The other four faces retain their
// uniform density. Both large faces use the same local (u,v) convention.
struct RcProposal
{
    uint axis;   // 3: uniform, including emitters that straddle the horizon
    float4 mass;
};
RcProposal RcProposalFor(RcEmitter em, uint slot, float3 origin, float3 normal)
{
    RcProposal p;
    p.axis = 3u;
    p.mass = 0.25f;
    if (rcSampling == 0u)
        return p;
    const uint at = RcGuide(slot);
    if (gState[at] != em.instance)
        return p;
    const float extent = abs(dot(em.axis[0], normal)) + abs(dot(em.axis[1], normal)) + abs(dot(em.axis[2], normal));
    if (dot(em.centre - origin, normal) <= extent + 1e-5f)
        return p; // remapping cannot turn a skipped ray into a traced one
    p.axis = gState[at + 1u];
    if (rcSampling == 2u)
    {
        const float4 v = RcBytes(gState[at + 2u]) / 255.0f;
        const float4 confidence = RcBytes(gState[at + 3u]);
        const float4 w = lerp(0.5f, v, saturate(confidence * 0.125f));
        const float sum = dot(w, 1.0f);
        // Keep 25% uniform for newly exposed quadrants. No signal: baseline.
        const float spread = max(max(w.x, w.y), max(w.z, w.w)) - min(min(w.x, w.y), min(w.z, w.w));
        if (spread > 0.1f)
            p.mass = 0.0625f + 0.75f * w / sum;
    }
    return p;
}
uint RcQuadrant(float2 uv) { return (uv.x >= 0.5f ? 1u : 0u) | (uv.y >= 0.5f ? 2u : 0u); }
float RcFaceScale(RcProposal p, uint face, float3 local)
{
    if (face != p.axis)
        return 1.0f;
    const float2 uv = float2(local[(face + 1u) % 3u], local[(face + 2u) % 3u]);
    return 4.0f * p.mass[RcQuadrant(0.5f + 0.5f * uv)];
}
// Solid-angle density of the directions RcSampleBox makes from o: a direction meets the
// surface twice (in, out). Each end can fall into a different quadrant.
float RcBoxPdf(RcEmitter em, float3 o, float3 d, RcProposal p)
{
    float3 localO = 0.0f, localD = 0.0f;
    uint enterFace = 4u, exitFace = 4u;
    float tin = -1e30f, tout = 1e30f;
    float3 nin = float3(0.0f, 0.0f, 0.0f), nout = nin;
    [unroll] for (uint k = 0u; k < 3u; ++k)
    {
        const float len2 = max(dot(em.axis[k], em.axis[k]), 1e-12f);
        const float od = dot(o - em.centre, em.axis[k]) / len2;
        const float dd = dot(d, em.axis[k]) / len2;
        localO[k] = od;
        localD[k] = dd;
        if (abs(dd) < 1e-9f)
        {
            if (abs(od) > 1.0f)
                return 0.0f;
            continue;
        }
        const float t1 = (-1.0f - od) / dd, t2 = (1.0f - od) / dd;
        const float n1 = min(t1, t2), n2 = max(t1, t2);
        const float3 axisN = em.axis[k] * rsqrt(len2);
        if (n1 > tin) { tin = n1; nin = axisN; enterFace = k; }
        if (n2 < tout) { tout = n2; nout = axisN; exitFace = k; }
    }
    if (tout <= max(tin, 0.0f))
        return 0.0f;
    float pdf = RcFaceScale(p, exitFace, localO + localD * tout) * tout * tout / (em.area * max(abs(dot(d, nout)), 1e-4f));
    if (tin > 0.0f)
        pdf += RcFaceScale(p, enterFace, localO + localD * tin) * tin * tin / (em.area * max(abs(dot(d, nin)), 1e-4f));
    return pdf;
}

float RcEmitterPower(RcEmitter em, float3 o)
{
    const float3 v = em.centre - o;
    return dot(em.emission, float3(0.2126f, 0.7152f, 0.0722f)) * em.area / max(dot(v, v), 1e-2f);
}
// Bound each weight at every possible lifted origin inside this leaf.
// For q_i = upper_i / sum(upper), the per-origin probability p_i satisfies
// p_i / q_i <= sum(upper) / sum(lower) before 24-bit quantization. This
// controls proposal quality, not visibility. Keep exact selection near
// dominant lights and where a table would not amortize.
float RcBuildLightCdf(uint slot, uint count, float3 centre, float stepSize)
{
    if (gWork[RcInfo(0u, slot)] < 4u)
        return 0.0f;
    const float halfSize = 0.5f * stepSize + RC_ORIGIN_LIFT;
    float lower = 0.0f, upper = 0.0f;
    [loop] for (uint i = 0u; i < count; ++i)
    {
        const RcEmitter em = RcLoadEmitter(i);
        const float strength = dot(em.emission, float3(0.2126f, 0.7152f, 0.0722f)) * em.area;
        const float3 delta = abs(em.centre - centre);
        const float3 nearD = max(delta - halfSize, 0.0f);
        const float3 farD = delta + halfSize;
        upper += strength / max(dot(nearD, nearD), 1e-2f);
        lower += strength / max(dot(farD, farD), 1e-2f);
        if (i + 1u < count)
            gWork[RcLightWord(slot, i)] = asuint(upper);
    }
    return lower > 1e-12f && upper <= 1.125f * lower ? (float)(RC_LIGHT_TICKS - count) / upper : 0.0f;
}
// Give each listed light at least one tick even if its float prefix rounded
// to the preceding one. The two MIS paths use the same integer intervals.
float RcLightScale(uint slot, uint count)
{
    return count >= RC_LIGHT_MIN_COUNT ? asfloat(gWork[RcLightWord(slot, RC_MAX_EMITTERS - 1u)]) : 0.0f;
}
uint RcLightEnd(uint slot, uint e, uint count, float scale)
{
    if (e + 1u >= count)
        return RC_LIGHT_TICKS;
    float prefix = asfloat(gWork[RcLightWord(slot, e)]);
    return e + 1u + min((uint)(prefix * scale), RC_LIGHT_TICKS - count);
}
float RcLightChance(uint slot, uint e, uint count, float scale)
{
    uint lo = e == 0u ? 0u : RcLightEnd(slot, max(e, 1u) - 1u, count, scale);
    return (float)(RcLightEnd(slot, e, count, scale) - lo) / (float)RC_LIGHT_TICKS;
}
uint RcPickLight(uint slot, uint count, float scale, float u, out float chance)
{
    const uint tick = (uint)(u * (float)RC_LIGHT_TICKS);
    uint chosen = 0u;
    [unroll] for (uint stride = RC_MAX_EMITTERS / 2u; stride > 0u; stride >>= 1u)
    {
        const uint next = chosen + stride;
        if (RcLightEnd(slot, next - 1u, count, scale) <= tick)
            chosen = next;
    }
    chance = RcLightChance(slot, chosen, count, scale);
    return chosen;
}
// q_nee of the direction d from o toward the listed emitter e.
float RcAimedDensity(uint e, float3 o, float3 d, uint slot, float3 aimOrigin, float3 normal)
{
    const uint count = RcEmitterCount();
    const RcEmitter em = RcLoadEmitter(e);
    const float scale = RcLightScale(slot, count);
    float chance;
    [branch] if (scale > 0.0f)
        chance = RcLightChance(slot, e, count, scale);
    else
    {
        // Short lists use the original MIS weights at the hemisphere ray's
        // origin. A rejected adaptive table still uses the aimed origin.
        const float3 weightOrigin = count < RC_LIGHT_MIN_COUNT ? o : aimOrigin;
        float total = 0.0f;
        [loop] for (uint i = 0u; i < count; ++i)
            total += RcEmitterPower(RcLoadEmitter(i), weightOrigin);
        chance = RcEmitterPower(em, weightOrigin) / max(total, 1e-12f);
    }
    return chance * RcBoxPdf(em, o, d, RcProposalFor(em, slot, aimOrigin, normal));
}
float RcHash(uint x)
{
    x ^= x >> 16u; x *= 0x7feb352du; x ^= x >> 15u; x *= 0x846ca68bu; x ^= x >> 16u;
    return (float)(x >> 8u) / 16777216.0f;
}
// Four numbers for the aimed ray 'index' of a probe: consecutive rays cover light and box
// evenly (R4 sequence), 'probe' shifts them per probe. Integers keep every bit.
float4 RcAimedUv(uint index, uint probe)
{
    const uint4 shift = uint4(RcHash(probe) * 16777216.0f, RcHash(probe ^ 0x68bc21ebu) * 16777216.0f,
                              RcHash(probe ^ 0x02e5be93u) * 16777216.0f, RcHash(probe ^ 0x967a889bu) * 16777216.0f) << 8u;
    return float4((index * uint4(0xdb4f0b91u, 0xbbe05633u, 0xa0f2ec77u, 0x89e18285u) + shift) >> 8u) / 16777216.0f;
}
// A point on the surface of the box, picked by area.
float3 RcSampleBox(RcEmitter em, float3 u, RcProposal p, out uint quadrant, out float3 original)
{
    float faces[3];
    [unroll] for (uint f = 0u; f < 3u; ++f)
        faces[f] = 8.0f * length(cross(em.axis[(f + 1u) % 3u], em.axis[(f + 2u) % 3u]));
    float pick = u.x * (faces[0] + faces[1] + faces[2]);
    uint k = 2u;
    if (pick < faces[0]) k = 0u;
    else if (pick < faces[0] + faces[1]) k = 1u;
    const float local = pick - (k > 0u ? faces[0] : 0.0f) - (k > 1u ? faces[1] : 0.0f);
    const float side = local < 0.5f * faces[k] ? -1.0f : 1.0f;   // the face pair: either side
    const float3 centre = em.centre + em.axis[k] * side;
    const float3 a = em.axis[(k + 1u) % 3u], b = em.axis[(k + 2u) % 3u];
    original = centre + a * (u.y * 2.0f - 1.0f) + b * (u.z * 2.0f - 1.0f);
    quadrant = 4u;
    if (k == p.axis)
    {
        quadrant = RcQuadrant(u.yz);
        if (any(p.mass != 0.25f))
        {
            // Invert the discrete CDF, recycling the residual for uniform jitter.
            const float3 cdf = float3(p.mass.x, p.mass.x + p.mass.y, 1.0f - p.mass.w);
            quadrant = u.y < cdf.x ? 0u : (u.y < cdf.y ? 1u : (u.y < cdf.z ? 2u : 3u));
            const float start = float4(0.0f, cdf)[quadrant];
            u.y = saturate((u.y - start) / p.mass[quadrant]);
            u.yz = 0.5f * (u.yz + float2(quadrant & 1u, quadrant >> 1u));
        }
    }
    return centre + a * (u.y * 2.0f - 1.0f) + b * (u.z * 2.0f - 1.0f);
}
uint RcPackDirection(float3 d)
{
    d /= abs(d.x) + abs(d.y) + abs(d.z);
    float2 e = d.xy;
    if (d.z < 0.0f)
        e = (1.0f - abs(d.yx)) * float2(d.x >= 0.0f ? 1.0f : -1.0f, d.y >= 0.0f ? 1.0f : -1.0f);
    const uint2 q = (uint2)round(saturate(e * 0.5f + 0.5f) * 65535.0f);
    return q.x | (q.y << 16u);
}
float3 RcUnpackDirection(uint w)
{
    const float2 e = float2(w & 0xFFFFu, w >> 16u) / 65535.0f * 2.0f - 1.0f;
    float3 d = float3(e, 1.0f - abs(e.x) - abs(e.y));
    if (d.z < 0.0f)
        d.xy = (1.0f - abs(d.yx)) * float2(d.x >= 0.0f ? 1.0f : -1.0f, d.y >= 0.0f ? 1.0f : -1.0f);
    return normalize(d);
}
// The index of a listed emitter, RC_MAX_EMITTERS if none.
uint RcFindEmitter(uint instance)
{
    const uint count = RcEmitterCount();
    [loop] for (uint e = 0u; e < count; ++e)
        if (gWork[RC_EMITTER_LIST + e * RC_EMITTER_WORDS] == instance)
            return e;
    return RC_MAX_EMITTERS;
}
#else
KROM_BUFFER_SRV(StructuredBuffer<uint>, gState, 6);
KROM_BUFFER_SRV(StructuredBuffer<uint>, gIrr, 5);   // gBins: RC_IRR
#endif

#if defined(RC_TRACE) || defined(RC_OUTPUT) || defined(RC_EMITTERS) || defined(RC_EMITTER_POWER) || defined(RC_EMITTER_SELECT)
KROM_BUFFER_SRV(StructuredBuffer<float4>, gMaterials, 10);
KROM_BUFFER_SRV(StructuredBuffer<uint>,   gCellKeys,  12);
KROM_BUFFER_SRV(StructuredBuffer<uint4>,  gCellA,     13);
KROM_BUFFER_SRV(StructuredBuffer<uint4>,  gCellB,     14);
KROM_BUFFER_SRV(StructuredBuffer<uint>,   gCellAccum, 15);
SC_DEFINE_FIND(RcFindCell, gCellKeys)
#endif

#if defined(RC_TRACE)
// The direct light on a surface, averaged over the square a ray stands for there.
// From the one cell it hits, the bright spot a lamp makes on a wall beside it was
// hit in full by one ray and missed by the next: spots on all surfaces around.
// (Lumen: the mip level of the surface cache follows the cone of the ray.)
// centreKey/centreSlot: the cell at P itself, which the caller looked up already.
// Neighbouring taps often fall into the same cell (all nine when the square is
// smaller than a cell, as for most short rays): a key equal to the centre or to the
// tap before reuses that lookup. Same cells, same values, same sum as nine lookups.
bool RcSameKey(ScKey a, ScKey b) { return a.key == b.key && a.start == b.start; }
uint RcCellDirect(uint slot) { return slot != SC_NONE ? gCellAccum[slot * SC_ACCUM_WORDS + SC_ACCUM_DIRECT] : 0u; }
float3 RcDirectLight(float3 P, float3 n, float side, ScKey centreKey, uint centreSlot)
{
    const float3 t = normalize(abs(n.y) < 0.9f ? cross(n, float3(0.0f, 1.0f, 0.0f)) : cross(n, float3(1.0f, 0.0f, 0.0f)));
    const float3 b = cross(n, t);
    const uint centreDirect = RcCellDirect(centreSlot);
    ScKey lastKey = centreKey;
    uint lastDirect = centreDirect;
    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    [loop] for (int i = 0; i < 9; ++i)
    {
        uint direct = centreDirect;
        if (i != 4)   // tap 4 is P itself
        {
            const float2 at = float2(i % 3 - 1, i / 3 - 1) * (side / 3.0f);
            const ScKey k = ScMakeKey(P + t * at.x + b * at.y, n);
            if (RcSameKey(k, lastKey))
                direct = lastDirect;
            else if (!RcSameKey(k, centreKey))
            {
                direct = RcCellDirect(RcFindCell(k));
                lastKey = k;
                lastDirect = direct;
            }
        }
        if (direct != 0u)
            sum += float4(ScUnpackRgb9e5(direct), 1.0f);
    }
    return sum.rgb / max(sum.a, 1.0f);
}

// The light a ray brings from what it hits, as ScGatherHitRadiance: albedo * indirect
// / pi + own, the indirect light from the cell of the surface cache. width: how much
// wider the part of the directions the ray stands for gets per metre.
float3 RcHitRadiance(float3 o, float3 dir, TraceHit hit, float width, float rayDensity, uint probe, float3 aimOrigin, float3 normal)
{
    const BvhInstance inst = gInstances[hit.instance];
    float3 albedo = float3(0.5f, 0.5f, 0.5f);
    float3 own = float3(0.0f, 0.0f, 0.0f);
    if (inst.materialId < scMaterialCount)
    {
        albedo = gMaterials[inst.materialId * 2u + 0u].rgb;
        own = gMaterials[inst.materialId * 2u + 1u].rgb;
    }
    if (any(own > 0.0f))
    {
        const uint e = RcFindEmitter(hit.instance);
        if (e < RC_MAX_EMITTERS)   // RC_EMISSIVE aims at it: the rays' share
            own *= rayDensity / max(rayDensity + RcAimedDensity(e, o, dir, probe, aimOrigin, normal), 1e-12f);
    }
    const float3 n = dot(hit.normalWS, dir) > 0.0f ? -hit.normalWS : hit.normalWS;
    const float3 P = o + dir * hit.t;
    float3 indirect = float3(0.0f, 0.0f, 0.0f);
    const ScKey key = ScMakeKey(P, n);
    const uint slot = RcFindCell(key);
    if (slot != SC_NONE)
    {
        const uint4 cell = gCellA[slot];
        if (cell.w > 0u)
            indirect = asfloat(cell.xyz);
    }
    const float3 direct = albedo * (1.0f / SC_PI) * RcDirectLight(P, n, width * hit.t, key, slot);
    return own + direct * min(1.0f, SC_MAX_RADIANCE / max(max(direct.r, max(direct.g, direct.b)), 1e-6f)) +
           albedo * (1.0f / SC_PI) * indirect;
}
#endif

#endif // the passes of the probes

#if defined(RC_MARK) || defined(RC_COUNT) || defined(RC_TRACE) || defined(RC_OUTPUT) || defined(RC_UPSAMPLE)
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

float3 RcPositionFromDepth(int2 p, float depth)
{
    float2 samplePosition = float2(p) + 0.5f;
#ifdef SC_APPLY_MSAA
    // RcDepth reads sample 0. Using the pixel centre with that depth can
    // put the ray origin across the adjoining surface at a room corner.
    samplePosition += tDepth.GetSamplePosition(0);
#endif
    const float2 uv = samplePosition / float2(gDepthSize);
    const float4 h = mul(invViewProjMatrix, float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f));
    return h.xyz / h.w;
}

float3 RcPositionAt(int2 pixel)
{
    const int2 p = clamp(pixel, int2(0, 0), gDepthSize - 1);
    return RcPositionFromDepth(p, RcDepth(p));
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
#endif

#if defined(RC_MARK) || defined(RC_COUNT) || defined(RC_TRACE) || defined(RC_OUTPUT)
// The surface of a half-resolution texel: the nearest of its 2 x 2 pixels.
// The scene depth is reversed (near = 1, far/sky = 0): nearest = largest.
bool RcSurface(uint2 texel, out float3 P, out float3 n, out float viewDepth)
{
    const int2 corner = int2(texel) * 2;
    int2 pixel = corner;
    float depth = 0.0f;
    [unroll] for (uint i = 0u; i < 4u; ++i)
    {
        const int2 candidate = corner + int2(i & 1u, i >> 1u);
        const float d = all(candidate < gDepthSize) ? RcDepth(candidate) : 0.0f;
        if (d > depth) { depth = d; pixel = candidate; }
    }
    P = float3(0.0f, 0.0f, 0.0f); n = P; viewDepth = 0.0f;
    if (depth <= 0.0f)
        return false;
    P = RcPositionFromDepth(pixel, depth);
    n = RcNormal(pixel, P);
    viewDepth = RcViewDepth(P);
    return true;
}
#endif

#ifndef RC_TILE_X
#define RC_TILE_X 8
#define RC_TILE_Y 8
#endif
#ifndef RC_BIN_THREADS
#define RC_BIN_THREADS 64
#endif

#if RC_BIN_THREADS == 32
// Two rows keep X under 65536 groups and each warp contiguous.
uint RcBinIndex32(uint2 id)
{
    return (id.x & ~31u) * 2u + id.y * 32u + (id.x & 31u);
}
#endif

#if defined(RC_BUILD_LIST) || defined(RC_RANK_LIST)
// Until Trace, reuse the 384 NEE words of a leaf for 112 chain heads
// and two 128-word histograms (112 buckets plus 16 blocks of seven).
// The hash spreads adjacent texels over the probe. Ties use pixel order.
// No sample number depends on slot allocation or the order of appends.
uint RcBucket(uint pixel) { return ((pixel * 0x9e3779b9u) >> 16u) % 112u; }
uint RcRankBase(uint slot) { return RC_NEE_LIST + slot * 384u; }
uint RcLink(uint pixel, uint level) { return RcRecord(pixel) + level; }
uint RcNode(uint pixel, uint level, uint flags) { return (pixel << 3u) | (level << 2u) | flags; }

#ifdef RC_BUILD_LIST
void RcRegisterSample(uint pixel, uint level, uint slot, uint flags)
{
    // Bit 0 is a hemisphere ray, bit 1 an aimed sample. Secondary LODs
    // register only the latter. Zero is reserved for the end of a chain.
    const uint record = RcRecord(pixel);
    const uint bucket = RcBucket(pixel);
    const uint base = RcRankBase(slot);
    uint prior;
    InterlockedExchange(gBins[base + bucket], RcNode(pixel, level, flags), prior);
    gBins[RcLink(pixel, level)] = prior;
    gBins[record + 2u + level] = (slot << 2u) | flags;
    [unroll] for (uint channel = 0u; channel < 2u; ++channel)
        if ((flags & (1u << channel)) != 0u)
        {
            const uint histogram = base + 112u + channel * 128u;
            InterlockedAdd(gBins[histogram + bucket], 1u);
            InterlockedAdd(gBins[histogram + 112u + bucket / 7u], 1u);
        }
    if ((flags & 2u) != 0u)
        InterlockedAdd(gBins[RcProbeSums(0u, slot) + 7u], 1u);
}
#else
uint2 RcSampleRank(uint pixel, uint slot)
{
    const uint bucket = RcBucket(pixel);
    const uint base = RcRankBase(slot);
    const uint block = bucket / 7u;
    uint2 rank = 0u;
    [loop] for (uint i = 0u; i < block; ++i)
        rank += uint2(gBins[base + 224u + i], gBins[base + 352u + i]);
    [loop] for (uint j = block * 7u; j < bucket; ++j)
        rank += uint2(gBins[base + 112u + j], gBins[base + 240u + j]);
    // Only the order inside this bucket remains. Each pixel occurs once
    // per probe, even where one pixel contributes to two different LODs.
    uint node = gBins[base + bucket];
    [loop] while (node != 0u)
    {
        const uint other = node >> 3u;
        if (other < pixel)
            rank += uint2(node & 1u, (node >> 1u) & 1u);
        node = gBins[RcLink(other, (node >> 2u) & 1u)];
    }
    return rank;
}
#endif
#endif

#if defined(RC_BATCH_BINS) && (defined(RC_CLEAR_BINS) || defined(RC_ACCUMULATE))
// A 256-wide group can span two cascades. Each thread resolves its own offset.
#undef rcCascade
// Every probe owns a multiple of 64 bins in both layouts.
uint RcBinCascade(inout uint localBin)
{
    [unroll] for (uint c = 0u; c < RC_CASCADES - 1u; ++c)
    {
        const uint count = min(gWork[c], RC_POOL[c]) * RcDirections(c);
        if (localBin < count) return c;
        localBin -= count;
    }
    return RC_CASCADES - 1u; // caller rejects excess threads on a direct dispatch
}
#endif

#if defined(RC_CLEAR)
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x < RC_TABLE) gState[id.x] = 0u;
    if (id.x < 16u) gWork[id.x] = 0u;
    if (id.x == 0u) gWork[RC_EMITTER_COUNT] = 0u;
    if (id.x < RC_EMITTER_CLASSES) gWork[RC_EMITTER_HISTOGRAM + id.x] = 0u;
    if (id.x < RC_EMITTER_KEY_LEVELS * 256u) gWork[RC_EMITTER_KEY_HISTOGRAM + id.x] = 0u;
}

#elif defined(RC_MARK)
bool RcInsert(int3 g, uint c, uint lod)
{
    const uint at = RcTableIndex(g, c, lod);
    if (gState[at] != 0u)
        return false;
    uint old;
    InterlockedCompareExchange(gState[at], 0u, RC_NONE, old);
    if (old != 0u)
        return false;
    uint slot;
    InterlockedAdd(gWork[c], 1u, slot);
    if (slot >= RC_POOL[c])
        return true;   // Leave RC_NONE here, still try the coarser pools.
    const uint info = RcInfo(c, slot);
    gWork[info] = 0u; gWork[info + 1u] = 0u; gWork[info + 2u] = RC_NONE;
    const uint sums = RcProbeSums(c, slot);
    [unroll] for (uint i = 0u; i < 8u; ++i)
        gBins[sums + i] = 0u;
    const uint key = RcKey(g, lod);
    gState[RC_TABLE + RC_POOL_BASE[c] + slot] = key;
    // Resolve history once per probe, including the key check for a ring wrap.
    const uint prior = rcDecay > 0.0f ? gLast[at] : 0u;
    const uint previousSlot = min(max(prior, 1u), RC_POOL[c]) - 1u;
    const bool valid = prior > 0u && prior <= RC_POOL[c] && gLast[RC_TABLE + RC_POOL_BASE[c] + previousSlot] == key;
    gWork[info + 3u] = valid ? previousSlot : RC_NONE;
    if (c == 0u && rcSampling != 0u)
    {
        const uint base = RcGuide(slot);
        [unroll] for (uint j = 0u; j < 4u; ++j)
        {
            gState[base + j] = valid ? gLast[RcGuide(previousSlot) + j] : RC_NONE;
            gWork[RcTrials(slot) + j] = 0u;
        }
    }
    gState[at] = slot + 1u;
    return true;
}
[numthreads(RC_TILE_X, RC_TILE_Y, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    RcInitDepthSize();
    float3 P, n; float viewDepth;
    uint lod; float next;
    if (any(id.xy >= rcSize) || !RcSurface(id.xy, P, n, viewDepth) || !RcLod(P, lod, next))
        return;
    const uint last = next > 0.0f ? lod + 1u : lod;
    [loop] for (uint l = lod; l <= last; ++l)
    {
        const int3 g = RcCoord(P, l);
        // The thread that claimed a cell also inserts its ancestors,
        // even if its own pool was full. No other texel needs to.
        [loop] for (uint c = 0u; c < RC_CASCADES; ++c)
            if (!RcInsert(g >> c, c, l))
                break;
    }
}

#elif defined(RC_COUNT)
[numthreads(RC_TILE_X, RC_TILE_Y, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    RcInitDepthSize();
    float3 P, n; float viewDepth;
    uint lod; float next;
    if (any(id.xy >= rcSize) || !RcSurface(id.xy, P, n, viewDepth) || !RcLod(P, lod, next))
        return;
    // Origin and normal into the sums of the probes of cascade 0; RC_GATHER passes them up.
    const int3 qn = (int3)round(n * RC_SUM_SCALE);
    const uint last = next > 0.0f ? lod + 1u : lod;
    [loop] for (uint l = lod; l <= last; ++l)
    {
        const int3 g = RcCoord(P, l);
        const uint s = gState[RcTableIndex(g, 0u, l)];
        if (s == 0u || s == RC_NONE)
            continue;
        // Secondary LODs receive the same ray but do not launch one.
        if (l == lod)
            InterlockedAdd(gWork[RcInfo(0u, s - 1u)], 1u);
        const int3 q = (int3)round(((P + n * RC_ORIGIN_LIFT) / (rcSpacing * (float)(1u << l)) - RC_SHIFT - (float3)g) * RC_SUM_SCALE);
        const uint sums = RcProbeSums(0u, s - 1u);
        InterlockedAdd(gBins[sums], asuint(q.x));
        InterlockedAdd(gBins[sums + 1u], asuint(q.y));
        InterlockedAdd(gBins[sums + 2u], asuint(q.z));
        InterlockedAdd(gBins[sums + 3u], 1u);
        InterlockedAdd(gBins[sums + 4u], asuint(qn.x));
        InterlockedAdd(gBins[sums + 5u], asuint(qn.y));
        InterlockedAdd(gBins[sums + 6u], asuint(qn.z));
    }
}

#elif defined(RC_GATHER)
// The sums of a probe of rcCascade from those of its 8 children: the origins moved to
// the corner of its own cell, by whole probe distances, so they stay exact.
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= min(gWork[rcCascade], RC_POOL[rcCascade]))
        return;
    const uint key = gState[RC_TABLE + RC_POOL_BASE[rcCascade] + id.x];
    const int3 g = RcKeyCoord(key);
    const uint lod = key & 3u;
    // Assign contiguous ranges in spatial order, independent of the order
    // in which workgroups claimed probe slots. Only this parent owns the
    // eight child addresses (the ring dimensions halve at each level).
    uint prefix = 0u;
    int sums[7] = { 0, 0, 0, 0, 0, 0, 0 };
    [loop] for (uint i = 0u; i < 8u; ++i)
    {
        const int3 corner = int3(RcCorner(i));
        const uint s = gState[RcTableIndex(g * 2 + corner, rcCascade - 1u, lod)];
        if (s == 0u || s == RC_NONE)
            continue;
        const uint child = RcInfo(rcCascade - 1u, s - 1u);
        gWork[child + 1u] = prefix;
        gWork[child + 2u] = id.x;
        prefix += gWork[child];
        const uint from = RcProbeSums(rcCascade - 1u, s - 1u);
        const int count = (int)gBins[from + 3u];
        const int3 shift = corner * (int)(1u << (rcCascade - 1u)) * (int)RC_SUM_SCALE * count;
        sums[0] += (int)gBins[from] + shift.x;
        sums[1] += (int)gBins[from + 1u] + shift.y;
        sums[2] += (int)gBins[from + 2u] + shift.z;
        sums[3] += count;
        sums[4] += (int)gBins[from + 4u];
        sums[5] += (int)gBins[from + 5u];
        sums[6] += (int)gBins[from + 6u];
    }
    gWork[RcInfo(rcCascade, id.x)] = prefix;
    const uint to = RcProbeSums(rcCascade, id.x);
    [unroll] for (uint k = 0u; k < 7u; ++k)
        gBins[to + k] = asuint(sums[k]);
}

#elif defined(RC_CHAIN)
// Flatten the offsets once per leaf. A missing parent ends the chain.
// Only this leaf reads its own prefix before replacing it with the counter.
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= min(gWork[0], RC_POOL[0]))
        return;
    const uint info = RcInfo(0u, id.x);
    gWork[info + 1u] = RcRayOffset(id.x);

    // Reuse only receivers with stable coverage in the same world cell.
    // RC_MARK checked the key and invalidated history on a reset. Compare
    // the local centroid and the mean normal, including its length (corners).
    const uint sums = RcProbeSums(0u, id.x);
    const uint coverage = gBins[sums + 3u];
    const float scaleInv = 1.0f / (RC_SUM_SCALE * max(float(coverage), 1.0f));
    const float3 p = float3(asint(gBins[sums]), asint(gBins[sums + 1u]), asint(gBins[sums + 2u])) * scaleInv;
    const float3 n = float3(asint(gBins[sums + 4u]), asint(gBins[sums + 5u]), asint(gBins[sums + 6u])) * scaleInv;
    const float4 pos = float4(p * 128.0f + 64.0f, log2(max(float(coverage), 1.0f)) * 8.0f);
    const float3 norm = n * 127.0f + 128.0f;
    const uint old = gWork[info + 3u];
    float age = 0.0f;
#ifdef KROM_OPT_RC_STABLE
    bool settledPlane = false;
#endif
    if (old != RC_NONE && rcDecay > 0.0f && coverage >= 16u)
    {
        const float4 prev = RcBytes(gLast[RC_RECEIVER + 2u * old]);
        const float4 prevN = RcBytes(gLast[RC_RECEIVER + 2u * old + 1u]);
        if (all(abs(pos - prev) < float4(8, 8, 8, 2)) && all(abs(norm - prevN.xyz) < 10.0f))
            age = min(prevN.w + 1.0f, 255.0f);
#ifdef KROM_OPT_RC_STABLE
        // Only extend the quarter-rate tier to nearly planar receivers.
        // Tight local deltas reject changes before the normal age reset.
        settledPlane = dot(n, n) >= 0.98f && all(abs(pos - prev) < float4(2, 2, 2, 1)) &&
                       all(abs(norm - prevN.xyz) < 3.0f);
#endif
    }
    gState[RC_RECEIVER + 2u * id.x] = RcPackBytes(pos);
    gState[RC_RECEIVER + 2u * id.x + 1u] = RcPackBytes(float4(norm, age));
    // The parent link is dead after RcRayOffset. Use it for the trace rate.
    // Densely covered receivers can amortize samples across four frames
    // when stable. Small and moving receivers stay at full rate. The longer a
    // frame takes the fewer frames the history holds, so a slow frame sends
    // more rays again. It keeps the age: one hitch must not cost twelve full frames.
    uint skip = 0u;
    if (rcDecay > 0.65f && age >= 4.0f)
        skip = rcDecay > 0.8f && age >= 12.0f && coverage >= 128u ? 3u : 1u;
#ifdef KROM_OPT_RC_STABLE
    // Keep the existing 8x4 rotation and both emitter and hemisphere samples
    // in phase. New and changing receivers retain their normal budget.
    if (settledPlane && coverage >= 96u && age >= 24.0f && rcDecay > 0.82f)
        skip = 3u;
#endif
    // One reduction at a time. The adaptive hemisphere and the bound of the fast
    // mode choose their own share of the texels in RC_TRACE.
    if ((rcGuideRays != 0u && rcRayDivisor >= 2u) || (rcRayCap != 0u && coverage > rcRayCap))
        skip = 0u;
    gWork[info + 2u] = skip;
    const uint count = RcEmitterCount();
    if (count >= RC_LIGHT_MIN_COUNT)
    {
        const uint key = gState[RC_TABLE + id.x];
        const float stepSize = rcSpacing * (float)(1u << (key & 3u));
        const float scale = RcBuildLightCdf(id.x, count, RcLeafCentre(key, stepSize), stepSize);
        gWork[RcLightWord(id.x, RC_MAX_EMITTERS - 1u)] = asuint(scale);
    }
}

#elif defined(RC_ARGS)
// DispatchIndirect arguments, 3 words each (RadianceCascadesFeature.hpp, IndirectArgs):
// per cascade its bin dispatch, per cascade in groups of 128 (also the
// 32 threads per 4 directions of RC_REDUCE), then a group per probe of cascade 0.
RWByteAddressBuffer gArgs : register(u3);
// Input counts are in units of 64 bins. Merge and Reduce keep their own records.
uint3 RcDispatchBins(uint units)
{
#if RC_BIN_THREADS == 32
    return uint3(units, 2u, 1u);
#elif RC_BIN_THREADS == 64
    return uint3(units, 1u, 1u);
#else
    const uint scale = RC_BIN_THREADS / 64u;
    return uint3((units + scale - 1u) / scale, 1u, 1u);
#endif
}
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
#ifdef RC_BATCH_BINS
    uint totalGroups = 0u;
#endif
    [unroll] for (uint c = 0u; c < RC_CASCADES; ++c)
    {
        const uint groups = min(gWork[c], RC_POOL[c]) * (RcDirections(c) / 64u);
#ifdef RC_BATCH_BINS
        totalGroups += groups;
#else
        gArgs.Store3(c * 12u, RcDispatchBins(groups));
#endif
        gArgs.Store3((RC_CASCADES + c) * 12u, uint3(groups / 2u, 1u, 1u));
    }
#ifdef RC_BATCH_BINS
    // Both batched passes use the first bin record. The separate
    // 128-wide records remain mandatory for the ordered merge.
    gArgs.Store3(0u, RcDispatchBins(totalGroups));
#endif
#ifdef RC_INIT_LIST
    if (rcSize.x * rcSize.y <= (RC_LIST_COUNT - RC_BINS) / (RC_RECORD_WORDS + 1u))
    {
        gBins[RC_LIST_COUNT] = 0u;
        gArgs.Store3(RC_LIST_ARGS, uint3(0u, 1u, 1u));
    }
#endif
    gArgs.Store3(2u * RC_CASCADES * 12u, uint3(min(gWork[0], RC_POOL[0]), 1u, 1u));
}

#elif defined(RC_CLEAR_BINS)
[numthreads(RC_BIN_THREADS, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
#if RC_BIN_THREADS == 32
    id.x = RcBinIndex32(id.xy);
#endif
#ifdef RC_BATCH_BINS
    const uint rcCascade = RcBinCascade(id.x);
#endif
    if (RcBinSlot(id.x, rcCascade) >= min(gWork[rcCascade], RC_POOL[rcCascade]))
        return;
    if (RcSparseBins())
    {
#ifdef RC_INIT_LIST
        // Exactly 128 bins per leaf. Clear all three temporary rows.
        if (rcCascade == 0u)
        {
            const uint row = RC_NEE_LIST + (id.x / 128u) * 384u + id.x % 128u;
            gBins[row] = 0u;
            gBins[row + 128u] = 0u;
            gBins[row + 256u] = 0u;
        }
#endif
        gBins[RC_BIN_BASE[rcCascade] + id.x] = 0u;
        return;
    }
    // Keep the storage layout in blocks of 64 regardless of group size.
    // Clear consecutive words per instruction, leaving the atomic layout intact.
    const uint first = RC_BIN_BASE[rcCascade] + (id.x & ~63u);
    const uint lane = id.x & 63u;
    [unroll] for (uint i = 0u; i < 4u; ++i)
        gBins[first * 4u + lane + i * 64u] = 0u;
    if (rcCascade + 1u < RC_CASCADES)
    {
        const uint depth = RC_FRAME_DEPTH + first * 2u + lane;
        gBins[depth] = 0u;
        gBins[depth + 64u] = 0u;
    }
}

#elif defined(RC_EMITTER_POWER) || defined(RC_EMITTERS) || defined(RC_EMITTER_SELECT)
// A glowing instance in leaf slot ref of the wide TLAS: its box in the world and its
// strength from the camera. False for an empty or inner slot and for no glow.
struct RcCandidate
{
    uint   instance;
    float3 emission;
    float3 centre;
    float3 axis[3];
    float  area;
    float  power;
};
bool RcEmitterCandidate(uint ref, out RcCandidate c)
{
    c = (RcCandidate)0;
    if (ref >= scTlasNodeCount * 4u)
        return false;
    const Bvh4Node tlasNode = gTlasNodes[ref >> 2u];
    if (tlasNode.count[ref & 3u] == 0u)
        return false;
    c.instance = tlasNode.child[ref & 3u];
    const BvhInstance inst = gInstances[c.instance];
    if (inst.materialId >= scMaterialCount)
        return false;
    c.emission = gMaterials[inst.materialId * 2u + 1u].rgb;
    const float luma = dot(c.emission, float3(0.2126f, 0.7152f, 0.0722f));
    if (luma < RC_EMITTER_MIN_LUMA)
        return false;
    float3 rootMin, rootMax;
    Bvh4NodeBounds(gBlasNodes[inst.blasNodeOffset], rootMin, rootMax);
    const float3 halfSize = (rootMax - rootMin) * 0.5f;
    [unroll] for (uint k = 0u; k < 3u; ++k)
        c.axis[k] = float3(inst.objectToWorld[0][k], inst.objectToWorld[1][k], inst.objectToWorld[2][k]) * halfSize[k];
    c.area = 0.0f;
    [unroll] for (uint f = 0u; f < 3u; ++f)
        c.area += 8.0f * length(cross(c.axis[(f + 1u) % 3u], c.axis[(f + 2u) % 3u]));
    c.centre = BvhRowsPoint(inst.objectToWorld, (rootMin + rootMax) * 0.5f);
    const float3 v = c.centre - rcCamera;
    c.power = luma * c.area / max(dot(v, v), 1e-2f);   // as RcEmitterPower
    return true;
}
// Quarter octaves of the strength, 2^-32 to 2^32 (the class), and the strength within
// the class in 256 steps, stronger first (the first byte of the key in the class).
// One function for every kernel, so they all see the same class.
void RcPowerKey(float power, out uint cls, out uint fine)
{
    const float octaves = log2(max(power, 1e-30f)) * 4.0f;
    const float whole = floor(octaves);
    cls = (uint)clamp(whole + 128.0f, 0.0f, (float)(RC_EMITTER_CLASSES - 1u));
    fine = 255u - (uint)clamp(floor((octaves - whole) * 256.0f), 0.0f, 255.0f);
}
// Index bytes of the key: enough for every instance index. The leaf slots of the full
// TLAS bound it, but a TLAS of the resting instances alone is smaller than the table it
// indexes, so the CPU passes the least number (RadianceCascadesEmitterIndexLevels()).
uint RcEmitterIndexLevels()
{
    const uint slots = scTlasNodeCount * 4u;
    const uint bits = slots <= 1u ? 1u : firstbithigh(slots - 1u) + 1u;
    return max((bits + 7u) / 8u, rcIndexLevels);
}
// Shift of the index byte of key level `level` (1 = the highest index byte).
uint RcEmitterIndexShift(uint level)
{
    return 8u * (RcEmitterIndexLevels() - level);
}
// Whether the bytes of the key above `level` are those chosen so far.
bool RcEmitterKeyMatches(uint fine, uint instance, uint level)
{
    if (level == 0u)
        return true;
    if (fine != gWork[RC_EMITTER_KEY_FINE])
        return false;
    const uint above = RcEmitterIndexShift(level) + 8u;
    const uint mask = above >= 32u ? 0u : (0xFFFFFFFFu << above);
    return ((instance ^ gWork[RC_EMITTER_KEY_INDEX]) & mask) == 0u;
}

#if defined(RC_EMITTER_POWER)
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (rcCascade > 0u && gWork[RC_EMITTER_PARTIAL] == 0u)
        return;   // the class at the limit fits whole: no key needed
    RcCandidate c;
    if (!RcEmitterCandidate(id.x, c))
        return;
    uint cls, fine;
    RcPowerKey(c.power, cls, fine);
    if (rcCascade == 0u)
    {
        InterlockedAdd(gWork[RC_EMITTER_HISTOGRAM + cls], 1u);
        return;
    }
    const uint level = rcCascade - 1u;
    if (cls != gWork[RC_EMITTER_CUT] || level >= RC_EMITTER_KEY_LEVELS || level > RcEmitterIndexLevels() ||
        !RcEmitterKeyMatches(fine, c.instance, level))
        return;
    const uint byte = level == 0u ? fine : (c.instance >> RcEmitterIndexShift(level)) & 255u;
    InterlockedAdd(gWork[RC_EMITTER_KEY_HISTOGRAM + level * 256u + byte], 1u);
}
#elif defined(RC_EMITTER_SELECT)
// rcCascade 0: whole classes from the strongest down while they fit into the list and
// lie within RC_EMITTER_RANGE of it; the first class that does not fit is taken in
// part (RC_EMITTER_REMAIN of it). RC_EMITTER_CLASSES: nothing to list.
// rcCascade 1 + level: the byte of the key at that level below which (with the bytes
// chosen before) the remaining count is reached.
#ifdef RC_PARALLEL_SELECT
groupshared uint gsClassPrefix[2][64];
groupshared uint gsStrongest, gsChoice;
[numthreads(64, 1, 1)]
#else
[numthreads(1, 1, 1)]
#endif
void main(uint3 id : SV_DispatchThreadID)
{
    if (rcCascade == 0u)
    {
#ifdef RC_PARALLEL_SELECT
        // Four consecutive classes per lane, strongest first. The prefix
        // counts stronger instances, including any class crossing the limit.
        const uint lane = id.x;
        const uint first = RC_EMITTER_CLASSES - 1u - 4u * lane;
        if (lane == 0u) { gsStrongest = 0u; gsChoice = 0u; }
        GroupMemoryBarrierWithGroupSync();
        uint counts[4];
        uint sum = 0u;
        [unroll] for (uint j = 0u; j < 4u; ++j)
        {
            counts[j] = gWork[RC_EMITTER_HISTOGRAM + first - j];
            if (counts[j] != 0u && sum == 0u) InterlockedMax(gsStrongest, first - j);
            sum += counts[j];
        }
        gsClassPrefix[0][lane] = sum;
        GroupMemoryBarrierWithGroupSync();
        [unroll] for (uint step = 0u; step < 6u; ++step)
        {
            const uint offset = 1u << step;
            if (lane >= offset) sum += gsClassPrefix[step & 1u][lane - offset];
            gsClassPrefix[1u - (step & 1u)][lane] = sum;
            GroupMemoryBarrierWithGroupSync();
        }
        // Pack the weakest included class and its partial count (0..64).
        [unroll] for (uint k = 0u; k < 4u; ++k)
        {
            const uint cls = first - (3u - k);
            const uint n = counts[3u - k];
            const uint before = sum - n;
            if (n != 0u && cls + RC_EMITTER_RANGE >= gsStrongest && before < RC_MAX_EMITTERS)
            {
                const uint partial = sum > RC_MAX_EMITTERS ? RC_MAX_EMITTERS - before : 0u;
                InterlockedMax(gsChoice, ((RC_EMITTER_CLASSES - cls) << 8u) | partial);
            }
            sum = before;
        }
        GroupMemoryBarrierWithGroupSync();
        if (lane != 0u) return;
        const uint cut = RC_EMITTER_CLASSES - (gsChoice >> 8u);
        const uint remain = gsChoice & 255u;
#else
        uint cut = RC_EMITTER_CLASSES;
        uint taken = 0u;
        uint top = RC_EMITTER_CLASSES;
        uint remain = 0u;
        [loop] for (uint i = RC_EMITTER_CLASSES; i-- > 0u;)
        {
            const uint count = gWork[RC_EMITTER_HISTOGRAM + i];
            if (count == 0u)
                continue;
            if (top == RC_EMITTER_CLASSES)
                top = i;
            if (i + RC_EMITTER_RANGE < top)
                break;
            if (taken + count > RC_MAX_EMITTERS)
            {
                if (taken < RC_MAX_EMITTERS)
                {
                    cut = i;
                    remain = RC_MAX_EMITTERS - taken;
                }
                break;
            }
            taken += count;
            cut = i;
        }
#endif
        gWork[RC_EMITTER_CUT] = cut;
        gWork[RC_EMITTER_PARTIAL] = remain > 0u ? 1u : 0u;
        gWork[RC_EMITTER_REMAIN] = remain;
        gWork[RC_EMITTER_KEY_FINE] = 255u;           // until chosen: every key
        gWork[RC_EMITTER_KEY_INDEX] = 0u;
        gWork[RC_EMITTER_KEY_LIMIT] = 0xFFFFFFFFu;
        return;
    }
    // Key refinement is infrequent and always serial.
#ifdef RC_PARALLEL_SELECT
    if (id.x != 0u) return;
#endif
    const uint level = rcCascade - 1u;
    if (gWork[RC_EMITTER_PARTIAL] == 0u || level >= RC_EMITTER_KEY_LEVELS || level > RcEmitterIndexLevels())
        return;
    const uint remain = gWork[RC_EMITTER_REMAIN];
    uint below = 0u;
    uint byte = 255u;   // stays if the counts do not reach (they always do)
    [loop] for (uint b = 0u; b < 256u; ++b)
    {
        const uint count = gWork[RC_EMITTER_KEY_HISTOGRAM + level * 256u + b];
        if (below + count >= remain)
        {
            byte = b;
            break;
        }
        below += count;
    }
    gWork[RC_EMITTER_REMAIN] = remain > below ? remain - below : 1u;
    if (level == 0u)
    {
        gWork[RC_EMITTER_KEY_FINE] = byte;
        gWork[RC_EMITTER_KEY_LIMIT] = 0xFFFFFFFFu;   // every index of that byte, until chosen
        return;
    }
    const uint shift = RcEmitterIndexShift(level);
    const uint prefix = gWork[RC_EMITTER_KEY_INDEX] | (byte << shift);
    gWork[RC_EMITTER_KEY_INDEX] = prefix;
    gWork[RC_EMITTER_KEY_LIMIT] = prefix | ((1u << shift) - 1u);
}
#else
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    RcCandidate c;
    if (!RcEmitterCandidate(id.x, c))
        return;
    uint cls, fine;
    RcPowerKey(c.power, cls, fine);
    const uint cut = gWork[RC_EMITTER_CUT];
    if (cls < cut)
        return;
    // In the class at the limit: keys up to the chosen one (strength byte, then index).
    if (cls == cut && gWork[RC_EMITTER_PARTIAL] != 0u)
    {
        const uint chosen = gWork[RC_EMITTER_KEY_FINE];
        if (fine > chosen || (fine == chosen && c.instance > gWork[RC_EMITTER_KEY_LIMIT]))
            return;
    }
    uint e;
    InterlockedAdd(gWork[RC_EMITTER_COUNT], 1u, e);
    if (e >= RC_MAX_EMITTERS)
        return;   // not with a complete key (the selection gives at most RC_MAX_EMITTERS)
    const uint at = RC_EMITTER_LIST + e * RC_EMITTER_WORDS;
    gWork[at] = c.instance;
    gWork[at + 1u] = asuint(c.emission.x); gWork[at + 2u] = asuint(c.emission.y); gWork[at + 3u] = asuint(c.emission.z);
    gWork[at + 4u] = asuint(c.centre.x); gWork[at + 5u] = asuint(c.centre.y); gWork[at + 6u] = asuint(c.centre.z);
    [unroll] for (uint a = 0u; a < 3u; ++a)
    {
        gWork[at + 7u + 3u * a] = asuint(c.axis[a].x);
        gWork[at + 8u + 3u * a] = asuint(c.axis[a].y);
        gWork[at + 9u + 3u * a] = asuint(c.axis[a].z);
    }
    gWork[at + 16u] = asuint(c.area);
}
#endif

#elif defined(RC_EMITTER_SORT)
// RC_EMITTERS writes in the order of the threads: here the list is put in the order of
// the instance indices (unique), so the same scene gives the same list.
groupshared uint gsEmitterKey[RC_MAX_EMITTERS];

[numthreads(64, 1, 1)]
void main(uint thread : SV_GroupIndex)
{
    // No return before the barrier (FXC).
    const uint count = RcEmitterCount();
    const bool used = thread < count;
    const uint at = RC_EMITTER_LIST + thread * RC_EMITTER_WORDS;
    uint words[RC_EMITTER_WORDS];
    [unroll] for (uint k = 0u; k < RC_EMITTER_WORDS; ++k)
        words[k] = gWork[at + k];   // within the list for every thread
    gsEmitterKey[thread] = used ? words[0] : 0xFFFFFFFFu;
    // All reads of the list before any write below.
    AllMemoryBarrierWithGroupSync();
    if (!used)
        return;
    uint rank = 0u;
    [loop] for (uint j = 0u; j < count; ++j)
        rank += (gsEmitterKey[j] < words[0] || (gsEmitterKey[j] == words[0] && j < thread)) ? 1u : 0u;
    const uint to = RC_EMITTER_LIST + rank * RC_EMITTER_WORDS;
    [unroll] for (uint k2 = 0u; k2 < RC_EMITTER_WORDS; ++k2)
        gWork[to + k2] = words[k2];
}

#elif defined(RC_EMISSIVE)
// The aimed samples of RC_TRACE, per normal of the 8 x 8 octahedron.
// One lane per listed emitter. The strongest thin box near this probe
// becomes next frame's guide. The list is stable by instance on ties.
groupshared float gsPower[64];
groupshared uint gsAxis[64];
void RcGuideCandidate(uint slot, uint lane)
{
    float power = 0.0f;
    uint axis = 3u;
    if (lane < RcEmitterCount())
    {
        const RcEmitter em = RcLoadEmitter(lane);
        const float3 size = float3(dot(em.axis[0], em.axis[0]), dot(em.axis[1], em.axis[1]), dot(em.axis[2], em.axis[2]));
        axis = size.x < size.y ? 0u : 1u;
        if (size.z < size[axis]) axis = 2u;
        const float other = min(size[(axis + 1u) % 3u], size[(axis + 2u) % 3u]);
        if (size[axis] >= 1e-12f && size[axis] <= other * 0.0625f)
        {
            const uint key = gState[RC_TABLE + slot];
            const float stepSize = rcSpacing * (float)(1u << (key & 3u));
            power = RcEmitterPower(em, RcLeafCentre(key, stepSize));
        }
    }
    gsPower[lane] = power;
    gsAxis[lane] = axis;
}
void RcUpdateGuide(uint slot, uint count)
{
    uint best = 0u;
    [loop] for (uint i = 1u; i < count; ++i)
        if (gsPower[i] > gsPower[best]) best = i;
    const uint at = RcGuide(slot);
    const uint instance = count > 0u && gsPower[best] > 0.0f ? gWork[RC_EMITTER_LIST + best * RC_EMITTER_WORDS] : RC_NONE;
    float4 rate = 0.5f, confidence = 0.0f;
    if (instance != RC_NONE && instance == gState[at] && gsAxis[best] == gState[at + 1u])
    {
        const float4 old = RcBytes(gState[at + 2u]) / 255.0f;
        const float4 kept = floor(RcBytes(gState[at + 3u]) * min(rcDecay, 0.95f));
        uint4 samples;
        [unroll] for (uint j = 0u; j < 4u; ++j)
            samples[j] = gWork[RcTrials(slot) + j];
        const float4 total = kept + float4(samples & 65535u);
        rate = (old * kept + float4(samples >> 16u)) / max(total, 1.0f);
        confidence = min(total, 64.0f);
    }
    gState[at] = instance;
    gState[at + 1u] = gsAxis[best];
    gState[at + 2u] = RcPackBytes(rate * 255.0f);
    gState[at + 3u] = RcPackBytes(confidence);
}
groupshared float4 gsAim[RC_NEE_SAMPLES];      // direction, 1 / the texels that could aim this way
groupshared float3 gsNormal[RC_NEE_SAMPLES];
groupshared float3 gsLight[RC_NEE_SAMPLES];

[numthreads(64, 1, 1)]
void main(uint3 gid : SV_GroupID, uint thread : SV_GroupIndex)
{
    // No return before the barriers (FXC).
    const uint slot = gid.x;
    const bool used = slot < min(gWork[0], RC_POOL[0]);
    const uint samples = used ? min(gBins[RcProbeSums(0u, slot) + 7u], RC_NEE_SAMPLES) : 0u;
    // Without emitters every sample is dark (RC_TRACE does not write them): the frame
    // adds nothing but its weight, so the history fades as with dark samples.
    const uint lit = RcEmitterCount() > 0u ? samples : 0u;
    if (used && rcSampling != 0u)
        RcGuideCandidate(slot, thread); // shared data ready at the first barrier below
    [unroll] for (uint h = 0u; h < RC_NEE_SAMPLES / 64u; ++h)
    {
        const uint k = thread + h * 64u;
        gsAim[k] = float4(0.0f, 0.0f, 1.0f, 0.0f);
        gsNormal[k] = float3(0.0f, 0.0f, 1.0f);
        gsLight[k] = float3(0.0f, 0.0f, 0.0f);
        if (k < lit)
        {
            const uint at = RC_NEE_LIST + (slot * RC_NEE_SAMPLES + k) * 3u;
            gsLight[k] = ScUnpackRgb9e5(gBins[at]);
            gsAim[k] = float4(RcUnpackDirection(gBins[at + 1u]), 0.0f);
            gsNormal[k] = RcUnpackDirection(gBins[at + 2u]);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint h2 = 0u; h2 < RC_NEE_SAMPLES / 64u; ++h2)
    {
        const uint k = thread + h2 * 64u;
        if (k < lit && any(gsLight[k] > 0.0f))
        {
            float could = 0.0f;
            [loop] for (uint j = 0u; j < lit; ++j)
                could += dot(gsNormal[j], gsAim[k].xyz) > 0.0f ? 1.0f : 0.0f;
            gsAim[k].w = 1.0f / max(could, 1.0f);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (!used)
        return;   // after the barriers
    if (thread == 0u && rcSampling != 0u)
        RcUpdateGuide(slot, RcEmitterCount());
    const float2 oct = (float2(thread & 7u, thread >> 3u) + 0.5f) / 4.0f - 1.0f;
    float3 n = float3(oct, 1.0f - abs(oct.x) - abs(oct.y));
    if (n.z < 0.0f)
        n.xy = (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    n = normalize(n);
    // The estimate of this frame; over the frames it is weighted by the samples behind it.
    float3 frame = float3(0.0f, 0.0f, 0.0f);
    [loop] for (uint k = 0u; k < lit; ++k)
        frame += gsLight[k] * (gsAim[k].w * saturate(dot(n, gsAim[k].xyz)));
    float weight = (float)samples;
    float3 sum = frame * weight;
    // RC_MARK already validated the previous slot once for all 64 normals.
    const uint old = gWork[RcInfo(0u, slot) + 3u];
    if (old != RC_NONE)
    {
        const uint at = RC_NEE + (old * 64u + thread) * 2u;
        const float oldWeight = asfloat(gLast[at + 1u]) * rcDecay;
        sum += ScUnpackRgb9e5(gLast[at]) * oldWeight;
        weight += oldWeight;
    }
    const uint to = RC_NEE + (slot * 64u + thread) * 2u;
    gState[to] = ScPackRgb9e5(sum / max(weight, 1e-4f));
    gState[to + 1u] = asuint(min(weight, 60000.0f));
}

#elif defined(RC_RANK_LIST)
[numthreads(RC_TILE_X * RC_TILE_Y, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= gBins[RC_LIST_COUNT]) return;
    const uint pixel = gBins[RC_LIST_COUNT - 1u - index];
    const uint record = RcRecord(pixel);
    uint rayRank = RC_NONE;
    [unroll] for (uint level = 0u; level < 2u; ++level)
    {
        const uint entry = gBins[record + 2u + level];
        uint place = RC_NEE_SAMPLES;
        if (entry != 0u)
        {
            const uint2 rank = RcSampleRank(pixel, entry >> 2u);
            if ((entry & 1u) != 0u) rayRank = rank.x;
            if ((entry & 2u) != 0u) place = rank.y;
        }
        gBins[record + 5u + level] = place;
    }
    gBins[record + 4u] = rayRank;
}

#elif defined(RC_TRACE)
#ifdef RC_BUILD_LIST
RWByteAddressBuffer gArgs : register(u3);
#endif
[numthreads(RC_TILE_X, RC_TILE_Y, 1)]
#ifdef RC_USE_LIST
void main(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex, uint3 group : SV_GroupID)
#else
void main(uint3 id : SV_DispatchThreadID)
#endif
{
#ifdef RC_USE_LIST
    const uint index = group.x * (RC_TILE_X * RC_TILE_Y) + lane;
    if (index >= gBins[RC_LIST_COUNT]) return;
    const uint pixel = gBins[RC_LIST_COUNT - 1u - index];
    id.xy = uint2(pixel % rcSize.x, pixel / rcSize.x);
#endif
    RcInitDepthSize();
    float3 P, n; float viewDepth;
    uint lod; float next;
    if (any(id.xy >= rcSize) || !RcSurface(id.xy, P, n, viewDepth) || !RcLod(P, lod, next))
        return;
    const int3 originCell = RcCoord(P, lod);
    const uint originSlot = gState[RcTableIndex(originCell, 0u, lod)];
    if (originSlot == 0u || originSlot == RC_NONE)
        return;
    const uint slot = originSlot - 1u;
#ifndef RC_USE_LIST
    // Cycle over 8x4 blocks (one 32-lane warp). Keep the aimed and
    // hemisphere samples paired, including the secondary LOD.
    const uint phase = id.x / 8u + id.y / 4u + rcFrame;
    if ((phase & gWork[RcInfo(0u, slot) + 2u]) != 0u)
        return;
    // The place of the texel in an order spread evenly over the image, another one
    // every frame.
    const float order = frac(52.9829189f * frac(dot(float2(id.xy), float2(0.06711056f, 0.00583715f))) +
                             0.61803399f * (float)(rcFrame & 1023u)) * (float)gWork[RcInfo(0u, slot)];
    // Fast mode: a probe seen up close covers thousands of texels. Only a share of them
    // sends rays, evenly spread over the image and changing from frame to frame. The
    // bins and the aimed samples average over the rays there are.
    if (rcRayCap != 0u && order >= (float)rcRayCap)
        return;
#endif
    // Fewer rays with the adaptive hemisphere. Not for a probe without a guide (just come
    // into view), and the texel still aims at the lamps, which the guide does not help.
    const uint previous = rcGuideRays != 0u ? gWork[RcInfo(0u, slot) + 3u] : RC_NONE;
#ifdef RC_USE_LIST
    const uint rank = gBins[RcRecord(pixel) + 4u];
    const bool sends = rank != RC_NONE;
#else
    const bool sends = previous == RC_NONE || rcRayDivisor < 2u ||
                       order < max((float)gWork[RcInfo(0u, slot)] / (float)max(rcRayDivisor, 1u), RC_RAYS_LEAST);
#endif
#ifdef RC_BUILD_LIST
    const uint pixel = id.y * rcSize.x + id.x;
    gBins[RcRecord(pixel) + 2u] = 0u;
    gBins[RcRecord(pixel) + 3u] = 0u;
#else
    // q_ray: one ray over the hemisphere. Also with the adaptive hemisphere: the bins
    // average over their rays, so the weights of both sides only have to add up to one,
    // and with one density they do so too where probes with different guides share a bin.
    const float rayDensity = 1.0f / (2.0f * SC_PI);
#ifdef RC_USE_LIST
    uint ray = sends ? gWork[RcInfo(0u, slot) + 1u] + rank : 0u;
#else
    // A workgroup can change which texel gets which index, but the
    // probe's range is stable for the same spatial distribution of rays.
    uint ray = 0u;
    if (sends)
        InterlockedAdd(gWork[RcInfo(0u, slot) + 1u], 1u, ray);
#endif
#endif
    // The aimed sample of this texel, for the probes of cascade 0 of its LODs (RC_EMISSIVE
    // sums them).
    const uint emitters = RcEmitterCount();
    const uint lastLod = next > 0.0f ? lod + 1u : lod;
    uint places[2] = { RC_NEE_SAMPLES, RC_NEE_SAMPLES };
    uint probes[2] = { 0u, 0u };
    [unroll] for (uint pl = 0u; pl < 2u; ++pl)
    {
        const uint l = lod + pl;
        if (l > lastLod)
            break;
        const uint s0 = pl == 0u ? originSlot : gState[RcTableIndex(RcCoord(P, l), 0u, l)];
        if (s0 == 0u || s0 == RC_NONE)
            continue;
        probes[pl] = s0 - 1u;
#ifdef RC_USE_LIST
        places[pl] = gBins[RcRecord(pixel) + 5u + pl];
#else
        // Thin out candidates evenly before capping the list per leaf.
        const uint sums = RcProbeSums(0u, s0 - 1u);
        const uint dither = id.x * 0xc13fa9a9u + id.y * 0x91e10da5u + rcFrame * 0x9e3779b9u;
        const float fits = 0.9f * (float)RC_NEE_SAMPLES * (float)(gWork[RcInfo(0u, slot) + 2u] + 1u);
#ifdef RC_BUILD_LIST
        const bool aimed = (float)(dither >> 8u) / 16777216.0f * (float)gBins[sums + 3u] < fits;
        const uint flags = (pl == 0u && sends ? 1u : 0u) | (aimed ? 2u : 0u);
        if (flags != 0u) RcRegisterSample(pixel, pl, s0 - 1u, flags);
#else
        if ((float)(dither >> 8u) / 16777216.0f * (float)gBins[sums + 3u] < fits)
            InterlockedAdd(gBins[sums + 7u], 1u, places[pl]);
#endif
#endif
    }
#ifdef RC_BUILD_LIST
    // Preserve aimed-only texels too. Do not assign sample IDs in this pass.
    uint at;
    InterlockedAdd(gBins[RC_LIST_COUNT], 1u, at);
    gBins[RC_LIST_COUNT - 1u - at] = id.y * rcSize.x + id.x;
    const uint width = RC_TILE_X * RC_TILE_Y;
    if (at % width == 0u)
    {
        uint ignored;
        gArgs.InterlockedMax(RC_LIST_ARGS, at / width + 1u, ignored);
    }
#else
    if (places[0] < RC_NEE_SAMPLES || places[1] < RC_NEE_SAMPLES)
    {
        uint light = 0u, direction = 0u;
        if (emitters > 0u)
        {
            const float3 ao = P + n * RC_ORIGIN_LIFT;
            const uint first = places[0] < RC_NEE_SAMPLES ? 0u : 1u;
            const uint3 cell = (uint3)originCell * uint3(73856093u, 19349663u, 83492791u);
            const float4 aim = RcAimedUv(places[first] + rcFrame * RC_NEE_SAMPLES, cell.x ^ cell.y ^ cell.z ^ (lod + first));
            uint chosen;
            float chance;
            const float scale = RcLightScale(slot, emitters);
            [branch] if (scale > 0.0f)
                chosen = RcPickLight(slot, emitters, scale, aim.w, chance);
            else
            {
                // Each power is loaded and computed once; the pick walks the kept values in
                // the same order, so it chooses as before.
                float power[RC_MAX_EMITTERS];
                float total = 0.0f;
                [loop] for (uint e = 0u; e < emitters; ++e)
                {
                    power[e] = RcEmitterPower(RcLoadEmitter(e), ao);
                    total += power[e];
                }
                float pick = aim.w * total;
                chosen = emitters - 1u;
                [loop] for (uint e2 = 0u; e2 < emitters; ++e2)
                {
                    const float w = power[e2];
                    if (pick < w)
                    {
                        chosen = e2;
                        break;
                    }
                    pick -= w;
                }
                chance = power[chosen] / max(total, 1e-12f);
            }
            const RcEmitter em = RcLoadEmitter(chosen);
            const RcProposal proposal = RcProposalFor(em, slot, ao, n);
            uint quadrant;
            float3 original;
            const float3 random = aim.zxy;
            const float3 p = RcSampleBox(em, random, proposal, quadrant, original);
            // At grazing edges floating point slab tests occasionally reject the
            // original point. Never spend a ray the uniform sampler would skip.
            const bool guided = quadrant < 4u && any(proposal.mass != 0.25f);
            bool allowed = true;
            if (guided)
            {
                RcProposal uniformBox;
                uniformBox.axis = 3u;
                uniformBox.mass = 0.25f;
                const float3 before = normalize(original - ao);
                allowed = dot(before, n) > 0.0f && chance * RcBoxPdf(em, ao, before, uniformBox) > 0.0f;
            }
            const float3 d = normalize(p - ao);
            const float aimed = chance * RcBoxPdf(em, ao, d, proposal);   // RcAimedDensity
            const float rays = rayDensity;   // as RcHitRadiance, so that both weights add up to one
            TraceStats aimStats = TraceStatsZero();
            // Behind the texel it could not aim (RC_EMISSIVE does not count it for that way).
            if (allowed && aimed > 0.0f && dot(d, n) > 0.0f)
            {
                const bool found = TraceReaches(ao, d, em.instance, scTlasNodeCount, aimStats);
                // Only the primary probe learns. Both LODs still share this one ray.
                // At most 128 trials per probe, so the two half words cannot carry.
                if (quadrant < 4u && places[0] < RC_NEE_SAMPLES)
                    InterlockedAdd(gWork[RcTrials(slot) + quadrant], found ? 65537u : 1u);
                if (rcStats != 0u || rcSampling == 1u)
                {
                    InterlockedAdd(gWork[RC_STAT_AIMED], 1u);
                    if (found) InterlockedAdd(gWork[RC_STAT_HITS], 1u);
                    if (guided) InterlockedAdd(gWork[RC_STAT_GUIDED], 1u);
                }
                if (found)
                {
                    // Balance heuristic: f / (q_nee + q_ray).
                    light = ScPackRgb9e5(em.emission / (aimed + rays));
                    direction = RcPackDirection(d);
                }
            }
        }
        // Without emitters RC_EMISSIVE needs the number of samples only (word 7 of the
        // probe sums): all of them are dark.
        const uint normal = RcPackDirection(n);
        [unroll] for (uint q = 0u; q < 2u; ++q)
            if (emitters > 0u && places[q] < RC_NEE_SAMPLES)
            {
                const uint at = RC_NEE_LIST + (probes[q] * RC_NEE_SAMPLES + places[q]) * 3u;
                gBins[at] = light;
                gBins[at + 1u] = direction;
                gBins[at + 2u] = normal;
            }
    }
    if (!sends)
        return;
    const int3 top = originCell >> 3;
    ray += (uint)(top.x * 7919 + top.y * 104729 + top.z * 1299709 + 40000000);
    float2 u0 = RcRayUv(ray, rcFrame);
    float ratio = 1.0f;
    [branch] if (previous != RC_NONE)
    {
        RcRayGuide guide;
        guide.total = 0u;
        [unroll] for (uint gw = 0u; gw < 16u; ++gw)
        {
            guide.words[gw] = gLast[RC_RAY_GUIDE + previous * 16u + gw];
            guide.total += RcByteSum(guide.words[gw]);
        }
        u0 = RcGuideUv(guide, u0, ratio);
    }
    float3 dir;
    const float2 u = RcFoldRay(u0, n, dir);
    const float3 o = P + n * max(0.005f, 0.002f * viewDepth);

    float3 light;
    float t = 1e30f;
    TraceHit hit;
    TraceStats stats = TraceStatsZero();
    if (rcStats != 0u || rcSampling == 1u)
        InterlockedAdd(gWork[RC_STAT_HEMISPHERE], 1u);
    if (TraceClosest(o, dir, 0.0f, 1e30f, scTlasNodeCount, hit, stats))
    {
        t = hit.t;
        const float m = t / (rcSpacing * (float)(1u << lod));
        uint at = 0u;
        [unroll] for (uint i = 0u; i < RC_CASCADES - 1u; ++i)
            at += m > RcEnd(i) ? 1u : 0u;
        light = RcHitRadiance(o, dir, hit, sqrt(4.0f * SC_PI / (float)RcDirections(at)), rayDensity, originSlot - 1u, P + n * RC_ORIGIN_LIFT, n);
    }
    else
        light = ScFarFieldIrradiance(o + dir * 1e4f, dir, true) * (1.0f / SC_PI);
    const uint3 add = (uint3)(clamp(light, 0.0f, RC_MOST) * RC_SCALE + 0.5f);

    const uint texel = id.y * rcSize.x + id.x;
    const uint record = RcRecord(texel);
    uint flags = 0u;
    const uint last = next > 0.0f ? lod + 1u : lod;
    [loop] for (uint l = lod; l <= last; ++l)
    {
        const int3 g = RcCoord(P, l);
        const float m = t / (rcSpacing * (float)(1u << l));
        // The depth goes into the probes of cascades 0-2 whether the ray ends there or
        // not: RC_MERGE tests their parents against it.
        const uint depth = (uint)(min(t, 655.0f) * 100.0f);
        // A ray always contributes depth to the first three cascades. Reuse
        // their table lookup and direction bin for light until the ray ends.
        bool passed = true;
        [unroll] for (uint c = 0u; c < RC_CASCADES; ++c)
        {
#ifdef KROM_OPT_CASCADES
            // Only the inner cascades store depth. A ray that has already
            // ended contributes nothing to the outermost bin, so do not
            // look up its probe or append an empty record to its list.
            [branch] if (c == RC_CASCADES - 1u && !passed)
                continue;
#endif
            const bool ends = c == RC_CASCADES - 1u || m <= RcEnd(c);
            const uint s = gState[RcTableIndex(g >> c, c, l)];
            if (s != 0u && s != RC_NONE)
            {
                const uint bin = RcBin(c, s - 1u, u);
                [branch] if (RcSparseBins())
                {
                    const uint secondary = l - lod;
                    const uint index = secondary * 4u + c;
                    uint prev;
                    // Zero terminates the list. Each (texel, LOD, cascade)
                    // owns one link, read only after the dispatch barrier.
                    InterlockedExchange(gBins[bin], (texel + 1u) * 2u + secondary, prev);
                    gBins[record + 4u + index] = prev;
                    flags |= RcContribution(index, passed, ends);
                    passed = passed && !ends;
                    continue;
                }
                if (c + 1u < RC_CASCADES)
                {
                    const uint depthAt = RC_FRAME_DEPTH + bin * 2u;
                    uint oldDepth;
                    InterlockedAdd(gBins[depthAt], depth, oldDepth);
                    InterlockedAdd(gBins[depthAt + 1u], 1u);
                    if (oldDepth > 0xFFFFFFFFu - depth)
                        InterlockedAdd(gWork[RC_STAT_DEPTH_OVERFLOW], 1u);
                }
                const uint at = bin * 4u;
                if (passed && ends)
                {
                    uint3 before;
                    InterlockedAdd(gBins[at], add.r, before.r);
                    InterlockedAdd(gBins[at + 1u], add.g, before.g);
                    InterlockedAdd(gBins[at + 2u], add.b, before.b);
                    InterlockedAdd(gBins[at + 3u], 1u);
                    if (any(before > 0xFFFFFFFFu - add))
                        InterlockedAdd(gWork[RC_STAT_LIGHT_OVERFLOW], 1u);
                }
                else if (passed)
                    InterlockedAdd(gBins[at + 3u], 0x10001u);   // passed, rays
            }
            passed = passed && !ends;
        }
    }
    if (RcSparseBins())
    {
        const uint2 weight = rcGuideRays != 0u ? RcPackRayWeight(ratio) : uint2(0u, 0u);
        gBins[record] = add.r | weight.x;
        gBins[record + 1u] = add.g | weight.y;
        gBins[record + 2u] = add.b;
        gBins[record + 3u] = (flags << 16u) | (uint)(min(t, 655.0f) * 100.0f);
    }
#endif
}

#elif defined(RC_ACCUMULATE)
// The sums of a direction over the last frames: the average light of its rays as
// RGB9E5, the share that passed and the number of rays as halves.
[numthreads(RC_BIN_THREADS, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
#if RC_BIN_THREADS == 32
    id.x = RcBinIndex32(id.xy);
#endif
#ifdef RC_BATCH_BINS
    const uint rcCascade = RcBinCascade(id.x);
#endif
    const uint directions = RcDirections(rcCascade);
    const uint slot = RcBinSlot(id.x, rcCascade);
    if (slot >= min(gWork[rcCascade], RC_POOL[rcCascade]))
        return;
    const uint bin = RC_BIN_BASE[rcCascade] + id.x;
    const bool withDepth = rcCascade + 1u < RC_CASCADES;
    uint4 sum = 0u;
    uint totalDepth = 0u, frameRays = 0u;
    // The same with the weights of the adaptive hemisphere (needs the records).
    float4 weighted = 0.0f;   // light, rays
    float weightedPassed = 0.0f;
    float2 weightedDepth = 0.0f;   // cm, rays
    [branch] if (RcSparseBins())
    {
        // Only this thread reads the list after the trace barrier.
        // Count wraps locally so the reduction loop has no UAV side effects
        // (FXC can flatten the per-ray branches). Publish once per bin.
        uint depthOverflows = 0u, lightOverflows = 0u;
        uint head = gBins[bin];
        [loop] while (head != 0u)
        {
            const uint record = RcRecord((head >> 1u) - 1u);
            const uint index = (head & 1u) * 4u + rcCascade;
            const uint info = gBins[record + 3u];
            const uint kind = RcContributionKind(info, index);
            head = gBins[record + 4u + index];
#ifdef KROM_OPT_CASCADES
            // Only the ending cascade needs radiance. Guided rays still
            // need the high bytes of the first two words for their weight.
            uint3 add = 0u;
            [branch] if (kind == 1u)
                add = uint3(gBins[record], gBins[record + 1u], gBins[record + 2u]) & 0xFFFFFFu;
#else
            const uint3 add = uint3(gBins[record], gBins[record + 1u], gBins[record + 2u]) & 0xFFFFFFu;
#endif
            if (rcGuideRays != 0u)
            {
                const float w = RcRayWeight(gBins[record], gBins[record + 1u]);
                weightedDepth += float2((float)(info & 65535u), 1.0f) * w;
                if (kind == 1u)
                    weighted.rgb += float3(add) * w;
                if (kind == 2u)
                    weightedPassed += w;
                if (kind != 0u)
                    weighted.w += w;
            }
            if (withDepth)
            {
                const uint depth = info & 65535u;
                totalDepth += depth;
                if (totalDepth < depth)
                    ++depthOverflows;
                ++frameRays;
            }
            if (kind == 1u)
            {
                sum.rgb += add;
                if (any(sum.rgb < add))
                    ++lightOverflows;
                ++sum.w;
            }
            else if (kind == 2u)
                sum.w += 0x10001u;
        }
        if (depthOverflows != 0u)
            InterlockedAdd(gWork[RC_STAT_DEPTH_OVERFLOW], depthOverflows);
        if (lightOverflows != 0u)
            InterlockedAdd(gWork[RC_STAT_LIGHT_OVERFLOW], lightOverflows);
    }
    else
    {
        sum = uint4(gBins[bin * 4u], gBins[bin * 4u + 1u], gBins[bin * 4u + 2u], gBins[bin * 4u + 3u]);
        frameRays = withDepth ? gBins[RC_FRAME_DEPTH + bin * 2u + 1u] : 0u;
        totalDepth = withDepth ? gBins[RC_FRAME_DEPTH + bin * 2u] : 0u;
    }
    float3 light = float3(sum.rgb) / RC_SCALE;
    float passed = (float)(sum.w >> 16u);
    float rays = (float)(sum.w & 0xFFFFu);
    float depthSum = (float)totalDepth * 0.01f;
    float depthWeight = (float)frameRays;
    if (rcGuideRays != 0u)
    {
        light = weighted.rgb / RC_SCALE;
        rays = weighted.w;
        passed = weightedPassed;
        depthSum = weightedDepth.x * 0.01f;
        depthWeight = weightedDepth.y;
    }
    if (rcStats != 0u)
    {
        InterlockedMax(gWork[RC_STAT_RAYS + rcCascade], sum.w & 0xFFFFu);
        InterlockedMax(gWork[RC_STAT_LIGHT], max(max(sum.r, sum.g), sum.b));
        if (withDepth)
            InterlockedMax(gWork[RC_STAT_DEPTH_RAYS], frameRays);
    }
    const uint old = gWork[RcInfo(rcCascade, slot) + 3u];
    if (old != RC_NONE)
    {
        const uint previousBin = RC_BIN_BASE[rcCascade] + old * directions + RcBinDirection(id.x, rcCascade);
        const uint at = RC_SUMS + previousBin * 2u;
        const uint counts = gLast[at + 1u];
        const float oldRays = f16tof32(counts >> 16u) * rcDecay;
        light += ScUnpackRgb9e5(gLast[at]) * oldRays;
        passed += f16tof32(counts) * oldRays;
        rays += oldRays;
        const uint oldDepth = withDepth ? gLast[RC_DEPTHS + previousBin] : 0u;
        const float oldWeight = f16tof32(oldDepth >> 16u) * rcDecay;
        depthSum += f16tof32(oldDepth) * oldWeight;
        depthWeight += oldWeight;
    }
    const float share = 1.0f / max(rays, 1e-6f);
    const uint to = RC_SUMS + bin * 2u;
    gState[to] = ScPackRgb9e5(light * share);
    gState[to + 1u] = f32tof16(passed * share) | (f32tof16(rays) << 16u);
    if (withDepth)
        gState[RC_DEPTHS + bin] = f32tof16(depthWeight > 1e-4f ? depthSum / depthWeight : 0.0f) |
                                  (f32tof16(min(depthWeight, 60000.0f)) << 16u);
}

#elif defined(RC_MERGE)
// The mean ray origin of a probe and the sum of its normals; count: its rays.
float3 RcProbeOrigin(uint c, int3 g, uint lod, uint slot, out float count, out float3 normal)
{
    const uint sums = RcProbeSums(c, slot);
    count = (float)gBins[sums + 3u];
    normal = float3((int)gBins[sums + 4u], (int)gBins[sums + 5u], (int)gBins[sums + 6u]);
    const float3 mean = float3((int)gBins[sums], (int)gBins[sums + 1u], (int)gBins[sums + 2u]) / (RC_SUM_SCALE * max(count, 1.0f));
    return ((float3)(g * (int)(1u << c)) + RC_SHIFT + mean) * (rcSpacing * (float)(1u << lod));
}
// Every probe has a multiple of 128 directions. One group therefore
// shares one probe and the same eight neighbours, even at cascade 0.
groupshared float4 gsParentOrigin[8];  // xyz, ray count
groupshared uint gsParentBase[8];
groupshared float4 gsOrigin;
groupshared float3 gsNormal;
groupshared float gsParentWeight[8];

// Cascades 1 and 2 have rows of 32 and 64 directions. Each 128-lane
// group contains whole row pairs, so all four children are already local.
groupshared uint gsMergedLight[128];

uint RcMergeLight(uint3 id, uint slot, uint key, bool hasParents)
{
    const uint bin = RC_BIN_BASE[rcCascade] + id.x;
    const uint counts = gState[RC_SUMS + bin * 2u + 1u];
    if (f16tof32(counts >> 16u) < 1e-3f)
    {
        return RC_NONE;
    }
    const uint packedLight = gState[RC_SUMS + bin * 2u];
    const float passed = f16tof32(counts);
    if (!hasParents || passed <= 1e-3f)
    {
        return packedLight;
    }
    float3 light = ScUnpackRgb9e5(packedLight);
    {
        const uint2 side = RcSides(rcCascade);
        const uint d = RcBinDirection(id.x, rcCascade);
        const uint2 texel = RcDirectionTexel(d, rcCascade);
        // Lumen's occlusion test (LumenRadianceCache.usf, spatial filter): a parent counts
        // only if this probe's own rays reach a point beside it along the direction. The
        // point lies half a parent cell diagonal out; further out, only parents with a
        // long free view along a corridor would pass, and those are the bright ones. With
        // no ray in that direction, the side of the surface decides. If no parent passes,
        // all are taken, as without the test.
        const uint lod = key & 3u;
        const float count = gsOrigin.w;
        const float3 normal = gsNormal;
        const float3 origin = gsOrigin.xyz;
        const float3 dir = RcDirection((float2(texel) + 0.5f) / float2(side));
        const float reach = 0.8660254f * (float)(2u << rcCascade) * rcSpacing * (float)(1u << lod);
        float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
        float4 seen = float4(0.0f, 0.0f, 0.0f, 0.0f);
        // Issue independent reads before the depth tests. A missing row
        // has zero coverage, exactly like an empty direction.
        uint2 parentBins[8];
        [unroll] for (uint j = 0u; j < 8u; ++j)
        {
            parentBins[j] = 0u;
            const uint base = gsParentBase[j];
            if (base != RC_NONE)
            {
                const uint r = base + 2u * d;
                parentBins[j] = uint2(gBins[r], gBins[r + 1u]);
            }
        }
        [unroll] for (uint i = 0u; i < 8u; ++i)
        {
            const float known = (float)parentBins[i].y;
            if (known == 0.0f)
                continue;
            const float w = gsParentWeight[i];
            bool visible = true;
            const float parentCount = gsParentOrigin[i].w;
            const float3 parent = gsParentOrigin[i].xyz;
            const float3 toPoint = parent + dir * reach - origin;
            const float distance = length(toPoint);
            if (count > 0.5f && parentCount > 0.5f && distance > 1e-4f)
            {
                const uint depth = gState[RC_DEPTHS + RcBin(rcCascade, slot, RcDirectionUv(toPoint / distance))];
                visible = f16tof32(depth >> 16u) > 1e-3f ? f16tof32(depth) >= distance : dot(toPoint, normal) >= 0.0f;
            }
            // The 4 directions of the parent in this one, as RC_REDUCE averaged them.
            const float4 add = float4(ScUnpackRgb9e5(parentBins[i].x) * known, known) * w;
            sum += add;
            seen += visible ? add : float4(0.0f, 0.0f, 0.0f, 0.0f);
        }
        if (seen.a > 1e-4f)
            sum = seen;
        if (sum.a > 1e-4f)
            light += passed * sum.rgb / sum.a;
        else if (passed < 0.95f)
            light /= 1.0f - passed;   // nothing known beyond: as much as what ended here
        else
        {
            return RC_NONE;
        }
    }
    return ScPackRgb9e5(light);
}

[numthreads(128, 1, 1)]
void main(uint3 id : SV_DispatchThreadID, uint thread : SV_GroupIndex)
{
    const uint slot = RcBinSlot(id.x, rcCascade);
    // A group never straddles a probe. FXC cannot prove that the UAV
    // read is uniform, so keep its inactive groups through both barriers.
#ifdef __spirv__
    if (slot >= min(gWork[rcCascade], RC_POOL[rcCascade]))
        return;
#else
    const bool used = slot < min(gWork[rcCascade], RC_POOL[rcCascade]);
#endif
    const bool hasParents = rcCascade + 1u < RC_CASCADES;
    uint key = 0u;
#ifdef __spirv__
    if (hasParents)
#else
    if (used && hasParents)
#endif
    {
        key = gState[RC_TABLE + RC_POOL_BASE[rcCascade] + slot];
        if (thread < 8u)
        {
            const int3 coord = RcKeyCoord(key);
            const int3 base = (coord - 1) >> 1;
            const int3 pg = base + int3(RcCorner(thread));
            const uint level = key & 3u;
            const uint up = gState[RcTableIndex(pg, rcCascade + 1u, level)];
            // Every direction in this group uses the same receiver and
            // parent rows. Resolve their bases only once per group.
            if (thread == 0u)
            {
                float samples; float3 normal;
                const float3 p = RcProbeOrigin(rcCascade, coord, level, slot, samples, normal);
                gsOrigin = float4(p, samples);
                gsNormal = normal;
            }
            gsParentBase[thread] = RC_NONE;
            if (up != 0u && up != RC_NONE)
            {
                gsParentBase[thread] = RcReducedIndex(rcCascade + 1u, up - 1u, 0u);
                const float3 f = float3(coord - base * 2) * 0.5f - 0.25f;
                gsParentWeight[thread] = RcCornerWeight(f, thread);
                float rays; float3 unusedNormal;
                const float3 parent = RcProbeOrigin(rcCascade + 1u, pg, level, up - 1u, rays, unusedNormal);
                gsParentOrigin[thread] = float4(parent, rays);
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();

#ifdef __spirv__
    const uint light = RcMergeLight(id, slot, key, hasParents);
    if (rcCascade == 0u || rcStats != 0u)
#else
    uint light = RC_NONE;
    if (used)
        light = RcMergeLight(id, slot, key, hasParents);
    if (used && (rcCascade == 0u || rcStats != 0u))
#endif
        gBins[RC_MERGED + RC_BIN_BASE[rcCascade] + id.x] = light;
    if (rcCascade == 0u || !hasParents)
        return;

    gsMergedLight[thread] = light;
    GroupMemoryBarrierWithGroupSync();
#ifndef __spirv__
    if (!used)
        return;
#endif
    if (thread >= 32u)
        return;

    // Keep RC_REDUCE's packed precision, child order and coverage.
    const uint width = RcSides(rcCascade).x;
    const uint first = 2u * thread + (thread / (width >> 1u)) * width;
    float4 sum = 0.0f;
    [unroll] for (uint k = 0u; k < 4u; ++k)
    {
        const uint v = gsMergedLight[first + (k & 1u) + (k >> 1u) * width];
        if (v != RC_NONE)
            sum += float4(ScUnpackRgb9e5(v), 1.0f);
    }
    const uint direction = RcBinDirection((id.x - thread) / 4u + thread, rcCascade - 1u);
    const uint at = RcReducedIndex(rcCascade, slot, direction);
    gBins[at] = sum.a > 0.0f ? ScPackRgb9e5(sum.rgb / sum.a) : RC_NONE;
    gBins[at + 1u] = (uint)sum.a;
}

#elif defined(RC_REDUCE)
// Outermost cascade from RC_SUMS: a thread per probe and direction of the cascade
// below, the mean of the probe's 4 merged directions in it (RC_REDUCED).
[numthreads(32, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint directions = RcDirections(rcCascade - 1u);
    const uint slot = RcBinSlot(id.x, rcCascade - 1u);
    if (slot >= min(gWork[rcCascade], RC_POOL[rcCascade]))
        return;
    const uint2 side = RcSides(rcCascade - 1u);
    const uint d = RcBinDirection(id.x, rcCascade - 1u);
    const uint2 texel = RcDirectionTexel(d, rcCascade - 1u);
    const uint first = RC_BIN_BASE[rcCascade] + slot * directions * 4u;
    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    [unroll] for (uint k = 0u; k < 4u; ++k)
    {
        const uint2 child = texel * 2u + uint2(k & 1u, k >> 1u);
        const uint bin = first + child.y * side.x * 2u + child.x;
        uint v;
        if (rcCascade == RC_CASCADES - 1u)
        {
            const uint at = RC_SUMS + bin * 2u;
            v = f16tof32(gState[at + 1u] >> 16u) < 1e-3f ? RC_NONE : gState[at];
        }
        else
            v = gBins[RC_MERGED + bin];
        if (v != RC_NONE)
            sum += float4(ScUnpackRgb9e5(v), 1.0f);
    }
    const uint at = RcReducedIndex(rcCascade, slot, d);
    gBins[at] = sum.a > 0.0f ? ScPackRgb9e5(sum.rgb / sum.a) : RC_NONE;
    gBins[at + 1u] = (uint)sum.a;
}

#elif defined(RC_IRRADIANCE)
// RC_IRR (in gBins) per probe of cascade 0 and texel of an 8 x 8 octahedron of normals: the
// irradiance as RGB9E5 and the share of the hemisphere known. The 128 directions of the
// probe and their light are the same for all 64 normals: the group loads them once.
groupshared float3 gsDirection[128];
groupshared uint gsMerged[128];
// Per pair of opposite directions the light it brings the surfaces of the probe, for
// RcGuideUv of the next frame; -1: not known. By the light, not by its cosine alone,
// and never without the cosine: a direction along the surface is worth few rays.
groupshared float gsPairLight[64];
float RcPairLight(uint slot, uint2 cell)
{
    const uint sums = RcProbeSums(0u, slot);
    const float3 normal = float3((int)gBins[sums + 4u], (int)gBins[sums + 5u], (int)gBins[sums + 6u]) /
                          (RC_SUM_SCALE * max((float)gBins[sums + 3u], 1.0f));
    float light = -1.0f;
    [unroll] for (uint side = 0u; side < 2u; ++side)
    {
        const uint2 at = side == 0u ? cell : uint2(cell.x + 8u, 7u - cell.y);
        const uint v = gBins[RC_MERGED + slot * 128u + at.y * 16u + at.x];
        if (v != RC_NONE)
            light = max(light, 0.0f) + dot(ScUnpackRgb9e5(v), float3(0.2126f, 0.7152f, 0.0722f)) *
                    (saturate(dot(normal, RcDirection((float2(at) + 0.5f) / float2(16.0f, 8.0f)))) + 0.1f);
    }
    return light;
}
void RcWriteRayGuide(uint slot, uint word)
{
    float sum = 0.0f, known = 0.0f, largest = 0.0f;
    [loop] for (uint i = 0u; i < 64u; ++i)
        if (gsPairLight[i] >= 0.0f)
        {
            sum += gsPairLight[i];
            known += 1.0f;
            largest = max(largest, gsPairLight[i]);
        }
    uint bytes = 0x01010101u;   // dark: even
    if (sum > 1e-8f)
    {
        // An unknown pair counts as the average one.
        const float mean = sum / known;
        const float scale = 1.0f / (mean * 64.0f);
        bytes = 0u;
        [unroll] for (uint k = 0u; k < 4u; ++k)
        {
            const float light = gsPairLight[word * 4u + k];
            bytes |= RcGuideByte((light >= 0.0f ? light : mean) * scale, largest * scale) << (k * 8u);
        }
    }
    gState[RC_RAY_GUIDE + slot * 16u + word] = bytes;
}

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID, uint texel : SV_GroupIndex)
{
    // No return before the barrier (FXC).
    const uint slot = id.x / 64u;
    const bool used = slot < min(gWork[0], RC_POOL[0]);
    [unroll] for (uint h = 0u; h < 2u; ++h)
    {
        const uint i = texel + h * 64u;
        gsDirection[i] = RcDirection((float2(i & 15u, i >> 4u) + 0.5f) / float2(16.0f, 8.0f));
        gsMerged[i] = used ? gBins[RC_MERGED + slot * 128u + i] : RC_NONE;
    }
    gsPairLight[texel] = -1.0f;
    if (used && rcGuideLearn != 0u)
        gsPairLight[texel] = RcPairLight(slot, uint2(texel & 7u, texel >> 3u));
    GroupMemoryBarrierWithGroupSync();
    if (!used)
        return;   // after the barrier
    if (rcGuideLearn != 0u && texel < 16u)
        RcWriteRayGuide(slot, texel);
    const float2 oct = (float2(texel & 7u, texel >> 3u) + 0.5f) / 4.0f - 1.0f;
    float3 n = float3(oct, 1.0f - abs(oct.x) - abs(oct.y));
    if (n.z < 0.0f)
        n.xy = (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    n = normalize(n);
    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float all = 0.0f;
    [loop] for (uint i = 0u; i < 128u; ++i)
    {
        const float c = saturate(dot(n, gsDirection[i]));
        const uint v = gsMerged[i];
        all += c;
        if (v != RC_NONE && c > 0.0f)
            sum += float4(ScUnpackRgb9e5(v), 1.0f) * c;
    }
    const float3 aimed = ScUnpackRgb9e5(gState[RC_NEE + id.x * 2u]);   // RC_EMISSIVE: slot * 64 + texel
    gBins[RC_IRR + id.x * 2u] = ScPackRgb9e5(sum.rgb * (SC_PI / max(sum.a, 1e-4f)) + aimed);
    gBins[RC_IRR + id.x * 2u + 1u] = asuint(sum.a / all);
}

#elif defined(RC_OUTPUT)
#include "gi_texel.hlsl"
// Outside probe coverage interpolate along the surface, never blindly
// across both depth layers of the old eight-corner volume.
float4 RcCellIrradiance(float3 P, float3 n)
{
    const uint level = ScLevel(P);
    const float size = ScCellSizeOfLevel(level);
    const uint bucket = ScNormalBucket(n);
    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    // A single ray hitting an occluder is a poor estimate for a whole
    // distant cell. Grow the filter only until the four taps have enough
    // samples. The plane and normal tests apply to every additional tap.
    float extra = 1.0f;
    [loop] for (uint i = 0u; i < 16u; ++i)
    {
        if (i == 4u)
        {
            if (sum.a >= 0.999f)
                break;
            extra = 1.0f - sum.a;
        }
        float w;
        const int3 q = ScSurfaceTap(P, n, size, bucket, i, w);
        const uint slot = RcFindCell(ScMakeKeyAt(q, level, bucket));
        if (slot == SC_NONE || gCellA[slot].w == 0u)
            continue;
        const float confidence = saturate(float(gCellA[slot].w) / 8.0f);
        w *= extra * confidence * ScSurfaceWeight(P, n, size, gCellB[slot]);
        const uint word = slot * SC_ACCUM_WORDS + SC_ACCUM_DISPLAY;
        const float3 light = asfloat(uint3(gCellAccum[word], gCellAccum[word + 1u], gCellAccum[word + 2u]));
        sum += float4(light, 1.0f) * w;
    }
    return sum;
}

uint RcOctTexel(int2 t)
{
    if (t.x < 0 || t.x > 7) { t.x = clamp(t.x, 0, 7); t.y = 7 - t.y; }
    if (t.y < 0 || t.y > 7) { t.y = clamp(t.y, 0, 7); t.x = 7 - t.x; }
    return (uint)(t.y * 8 + t.x);
}
// The irradiance of the 8 probes of a level of detail around P, weighted by how much
// of their hemisphere they know; a = 0 where none of them exists.
float4 RcIrradiance(float3 P, float3 n, uint lod)
{
    const float3 m = n / (abs(n.x) + abs(n.y) + abs(n.z));
    const float2 oct = m.z >= 0.0f ? m.xy : (1.0f - abs(m.yx)) * float2(m.x >= 0.0f ? 1.0f : -1.0f, m.y >= 0.0f ? 1.0f : -1.0f);
    const float2 at = (oct * 0.5f + 0.5f) * 8.0f - 0.5f;
    const float2 fo = frac(at);
    const int2 o = int2(floor(at));
    const uint4 texels = uint4(RcOctTexel(o), RcOctTexel(o + int2(1, 0)), RcOctTexel(o + int2(0, 1)), RcOctTexel(o + int2(1, 1)));
    const float4 tw = float4((1.0f - fo.x) * (1.0f - fo.y), fo.x * (1.0f - fo.y), (1.0f - fo.x) * fo.y, fo.x * fo.y);
    const float3 c = P / (rcSpacing * (float)(1u << lod)) - RC_SHIFT - 0.5f;
    const int3 base = (int3)floor(c);
    const float3 f = c - float3(base);
    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    [loop] for (uint i = 0u; i < 8u; ++i)
    {
        const uint slot = gState[RcTableIndex(base + int3(RcCorner(i)), 0u, lod)];
        if (slot == 0u || slot == RC_NONE)
            continue;
        const float w = RcCornerWeight(f, i);
        [unroll] for (uint k = 0u; k < 4u; ++k)
        {
            const uint word = ((slot - 1u) * 64u + texels[k]) * 2u;
            const float known = asfloat(gIrr[RC_IRR + word + 1u]);
            sum += float4(ScUnpackRgb9e5(gIrr[RC_IRR + word]), 1.0f) * (w * tw[k] * known * known);
        }
    }
    return sum;
}

float4 main(float4 pos : SV_POSITION) : SV_Target
{
    RcInitDepthSize();
    float3 P, n; float viewDepth;
    if (!RcSurface(uint2(pos.xy), P, n, viewDepth))
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    uint lod; float next;
    float4 a = float4(0.0f, 0.0f, 0.0f, 0.0f);
    if (rcSpacing > 0.0f && RcLod(P, lod, next))
    {
        a = RcIrradiance(P, n, lod);
        [branch] if (next > 0.0f)
        {
            const float4 b = RcIrradiance(P, n, lod + 1u);
            if (b.a > 1e-6f)
                a = a.a > 1e-6f ? lerp(a / a.a, b / b.a, next) : b;
        }
    }
    // Only the outer band needs both lookups. Keep probe-only pixels
    // when the surface has not been registered in the cache yet.
    const float weight = a.a > 1e-6f ? ScCacheWeight(ScProbeDistance(P - rcCamera), scProbeReach) : 1.0f;
    float4 cells = float4(0.0f, 0.0f, 0.0f, 0.0f);
    [branch] if (weight > 0.0f)
        cells = RcCellIrradiance(P, n);
    return RcResolveLight(a, cells, weight, GiTexelEncode(viewDepth, n));
}

#elif defined(RC_BLUR_X) || defined(RC_BLUR_Y) || defined(RC_TEMPORAL) || defined(RC_UPSAMPLE)

#include "gi_texel.hlsl"

// The rays of 8 x 8 texels together cover the hemisphere; see RC_BLUR_X.
static const uint RC_PATTERN = 8u;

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
    const float depth = RcDepth(pixel);
    if (depth <= 0.0f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);   // sky (reversed depth: far = 0)
    const float3 P = RcPositionFromDepth(pixel, depth);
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
#ifdef RC_EDGE_ROWS
        // Issue the four independent reads of a row together. Keep the
        // original tap order, clamping, depth tests and exponential weights.
        [loop] for (uint row = 0u; row < 4u; ++row)
        [unroll] for (uint col = 0u; col < 4u; ++col)
#else
        [loop] for (i = 0u; i < 16u; ++i)
#endif
        {
#ifdef RC_EDGE_ROWS
            const int2 offset = int2(col, row);
#else
            const int2 offset = int2(i & 3u, i >> 2u);
#endif
            const int2 q = clamp(base + offset - 1, int2(0, 0), last);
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
