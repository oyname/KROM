// =============================================================================
// KROM Engine - shaders/surface_cache_update.hlsl
// Kernels of the radiance cache (doc/PLAN_GI.md, package 3). The includer
// defines exactly one SC_KERNEL_* before including this file:
//
//   SC_KERNEL_BEGIN     1 thread: keeps last frame's counters, clears them
//   SC_KERNEL_REGISTER  camera rays on a jittered grid (one per scRegisterStep^2
//                       pixels) insert their cells and append them to the
//                       active list; new cells start with the probe/IBL value
//   SC_KERNEL_PENDING   appends the cells last frame's cache rays hit outside
//                       the view (pending list) to the active list (package 4)
//   SC_KERNEL_TRACE     scRayBudget cosine rays from the active cells; shading
//                       at the hit: emission + albedo / pi * (sun + lights +
//                       cache of the hit cell); miss: far field (the sky only if
//                       nothing lies beyond scRayLength either). A hit without a
//                       cell inserts it; a hit cell not active this frame goes
//                       to the pending list, so the cache also knows surfaces
//                       outside the view (walls behind the camera). A few more
//                       rays look around from the camera (ScLookAround)
//   SC_KERNEL_RESOLVE   per active cell: mean of this frame's rays blended into
//                       the stored irradiance (weight capped at scMaxSamples)
//   SC_KERNEL_AGE       per slot: frees inactive cells after at most scMaxAge
//                       frames, lowers the weight in changed regions
//   SC_KERNEL_MATERIAL  one group: mean albedo/emission of one material from
//                       the smallest mips of its textures and its graph
//
// UAVs of the cache kernels: u0 keys, u1 cellA, u2 cellB, u3 cellFrame,
// u4 accum (22 uint per slot: rgb sums, sample count, change detector, display value, anchor distance, direct light,
// far part), u5 active list,
// u6 counters (SC_COUNTER_*; 16..31 hold the previous frame's values),
// u7 pending list (cells hit by cache rays, registered next frame).
// =============================================================================

#define SC_COUNTER_ACTIVE    0u
#define SC_COUNTER_NEW       1u
#define SC_COUNTER_FULL      2u   // insert failed: probing range full
#define SC_COUNTER_RAYS      3u
#define SC_COUNTER_OCCUPIED  4u
#define SC_COUNTER_EVICTED   5u
#define SC_COUNTER_CHANGE    6u   // sum of |dE| / E over resolved cells, x 1000
#define SC_COUNTER_RESOLVED  7u
#define SC_COUNTER_RADIANCE  8u   // sum of the resolved cells' luminance of E / pi, x 1000
#define SC_COUNTER_SUN_CSM   9u   // sun visibility taken from the cascades
#define SC_COUNTER_SUN_RAYS  10u  // sun visibility from an occlusion ray
#define SC_COUNTER_SUN_LIT   11u  // sum of the sun visibility of both, x 1000
#define SC_COUNTER_PENDING   12u  // cells put on the pending list by cache rays
#define SC_COUNTER_FROM_HITS 13u  // cells activated from the pending list
// Measurement: new cells whose key is still stored further along their probing chain.
// The age kernel freed a slot before it, so the search stopped there and the cell
// starts anew while its old copy (and its light) stays until it ages out.
#define SC_COUNTER_CHAIN_BREAK 14u
#define SC_COUNTER_PREVIOUS  16u

#if defined(SC_KERNEL_MATERIAL)

// ─── Mean albedo and emission of one material ───────────────────────────────

#include "surface_cache_common.hlsl"

Texture2D<float4> tMaterialAlbedo   : register(t8);
Texture2D<float4> tMaterialEmission : register(t10);   // t9: graph texture
RWStructuredBuffer<float4> gMaterials : register(u0);   // 2 per material: albedo, emission

SamplerState sLinear : register(s0);
#define KROM_MATERIAL_GRAPH 1
#define KROM_GRAPH_COMPUTE 1
#include "pbr_material_graph.hlsl"

groupshared float4 gsSum[64];

// Sum of the values of the group.
float4 GroupSum(float4 value, uint gi)
{
    gsSum[gi] = value;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint stride = 32u; stride > 0u; stride >>= 1u)
    {
        if (gi < stride)
            gsSum[gi] += gsSum[gi + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    const float4 total = gsSum[0];
    GroupMemoryBarrierWithGroupSync();
    return total;
}

// Mean of the mip with at most 8 x 8 texels (Load: no sampler, BC formats
// decode in the texture unit; sRGB views return linear values).
float4 MeanOfSmallestMip(Texture2D<float4> tex, uint2 gtid, uint gi)
{
    uint w, h, levels;
    tex.GetDimensions(0u, w, h, levels);
    uint mip = 0u;
    [loop] while (mip + 1u < levels && max(w >> mip, h >> mip) > 8u)
        ++mip;
    const uint mw = max(w >> mip, 1u);
    const uint mh = max(h >> mip, 1u);
    float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    [loop] for (uint y = gtid.y; y < mh; y += 8u)
        [loop] for (uint x = gtid.x; x < mw; x += 8u)
            sum += float4(tex.Load(int3(int(x), int(y), int(mip))).rgb, 1.0f);
    const float4 total = GroupSum(sum, gi);
    return total.w > 0.0f ? float4(total.rgb / total.w, 1.0f) : float4(1.0f, 1.0f, 1.0f, 1.0f);
}

// The diffuse reflectance of the surface as Lumen stores it in its surface
// cache (UE 5.3, LumenCardPixelShader.usf and BRDF.ush EnvBRDFApproxFullyRough):
// base colour without the metallic share plus the specular colour of a fully
// rough surface, at most 0.99 (LumenSurfaceCache.ush DecodeSurfaceCacheAlbedo:
// "don't allow it to reach 1 as multi-bounce would explode"). The base colour
// alone (the version before) let a white wall (1.0) give back all its light at
// every bounce, metallic or not.
float3 MaterialReflectance(float3 baseColor, float metallic, float specular)
{
    metallic = saturate(metallic);
    const float3 specularColor = lerp((0.08f * saturate(specular)).xxx, saturate(baseColor), metallic);
    return min(saturate(baseColor) * (1.0f - metallic) + specularColor * 0.45f, 0.99f);
}

// Extent of the world positions a graph with a position node is averaged over.
#define SC_MATERIAL_WORLD_EXTENT 64.0f

// The graph at one of 8 x 8 points spread over the mesh coordinates. In world
// space every plane (xz, xy, zy) gets its own complete set of points.
void EvaluateGraphAt(uint2 cell)
{
    [loop] for (int step = 0; step < 3; ++step)
    {
        const uint2 c = cell + uint2(step == 0 ? 1u : 0u, step == 1 ? 1u : 0u);
        const float2 uv = (float2(c) + 0.5f) / 8.0f;
        const float z = (float((cell.x + cell.y) & 7u) + (step < 2 ? 1.5f : 0.5f)) / 8.0f;
        gKromGraphPass = step;
        EvaluateMaterialGraph(uv, float3(uv, z) * SC_MATERIAL_WORLD_EXTENT);
    }
}

[numthreads(8, 8, 1)]
void main(uint3 gtid : SV_GroupThreadID, uint gi : SV_GroupIndex)
{
    // Both means always (barriers in uniform flow); unbound textures are ignored.
    const float3 albedoMean = MeanOfSmallestMip(tMaterialAlbedo, gtid.xy, gi).rgb;
    const float3 emissionMean = MeanOfSmallestMip(tMaterialEmission, gtid.xy, gi).rgb;
    const float3 baseColor = scAlbedoFactor.rgb * (scAlbedoFactor.w > 0.5f ? albedoMean : float3(1.0f, 1.0f, 1.0f));
    float3 albedo = MaterialReflectance(baseColor, scMaterialMetallic, scMaterialSpecular);
    float3 emission = scEmissionFactor.rgb * (scEmissionFactor.w > 0.5f ? emissionMean : float3(1.0f, 1.0f, 1.0f));

    // What the graph sets replaces the factors and maps, as in the material
    // shaders (ApplyMaterialGraph, KromGraphMetallic, KromGraphSpecular).
    const bool graph = graphOutputs.z > 0.0f;
    float3 graphAlbedo = albedo;
    float3 graphEmission = emission;
    if (graph)
    {
        EvaluateGraphAt(gtid.xy);
        const float3 color = graphOutputs.x >= 0.0f ? gKromGraphValues[max((int)graphOutputs.x, 0)].rgb : baseColor;
        graphAlbedo = MaterialReflectance(color, KromGraphMetallic(scMaterialMetallic), KromGraphSpecular(scMaterialSpecular));
        if (graphOutputs.y >= 0.0f)
            graphEmission = scEmissionFactor.rgb * gKromGraphValues[max((int)graphOutputs.y, 0)].rgb;
    }
    // Finite, so that one bad point cannot spoil the mean.
    const float3 albedoSum = GroupSum(float4(saturate(graphAlbedo), 0.0f), gi).rgb;
    const float3 emissionSum = GroupSum(float4(clamp(graphEmission, 0.0f, 65504.0f), 0.0f), gi).rgb;
    if (graph)
    {
        albedo = albedoSum / 64.0f;
        emission = emissionSum / 64.0f;
    }
    if (gi == 0u)
    {
        gMaterials[scMaterialIndex * 2u + 0u] = float4(saturate(albedo), 1.0f);
        gMaterials[scMaterialIndex * 2u + 1u] = float4(max(emission, 0.0f), 0.0f);
    }
}

#else

// ─── Cache kernels ──────────────────────────────────────────────────────────

#define SC_WITH_ENVIRONMENT 1
#include "scene_bvh_trace.hlsl"
#include "surface_cache_common.hlsl"
#include "surface_cache_lighting.hlsl"

RWStructuredBuffer<uint>  gCellKeys   : register(u0);
RWStructuredBuffer<uint4> gCellA      : register(u1);
RWStructuredBuffer<uint4> gCellB      : register(u2);
RWStructuredBuffer<uint>  gCellFrame  : register(u3);
RWStructuredBuffer<uint>  gAccum      : register(u4);
RWStructuredBuffer<uint>  gActiveList : register(u5);
RWStructuredBuffer<uint>  gCounters   : register(u6);
RWStructuredBuffer<uint>  gPending    : register(u7);

KROM_BUFFER_SRV(StructuredBuffer<float4>, gMaterials,  10);   // 2 per material
KROM_BUFFER_SRV(StructuredBuffer<float4>, gDirtyBoxes, 11);   // 3 per box: min (w: shift), max, step and margin

SC_DEFINE_FIND(ScFind, gCellKeys)

// During a cold start the look-around rays depend only on frame and camera,
// unlike bounces whose order depends on the active list. Elect a real hit,
// preserving both position and normal even on curved or perforated surfaces.
static const uint SC_LOOK_AROUND_RAYS = 8192u;
static const uint SC_ELECT_FRAMES = 32u;
static const uint SC_ELECT_BIT = 0x40000000u;
static const uint SC_RAY_MASK = SC_LOOK_AROUND_RAYS - 1u;

// Four quadrants on the hit surface, independent of world orientation.
// The same chart serves for the existing direct-light samples and hits.
uint ScQuadrant(float3 delta, uint bucket)
{
    const uint axis = bucket / 2u;
    const float2 d = axis == 0u ? delta.yz : (axis == 1u ? delta.zx : delta.xy);
    return (d.x < 0.0f ? 1u : 0u) | (d.y < 0.0f ? 2u : 0u);
}

// Final gather does not need the four neighbour cuts. In their place
// keep four updates of obstruction evidence per direction. Ordinary
// resolve continues to use the original neighbour cuts as a coarse hint.
uint ScOcclusionHistory(uint packed, uint blocked)
{
    return ((packed << 4u) & 0xfff00000u) | (blocked << SC_WALL_SHIFT);
}

bool ScNeedsSegment(float3 toOrigin, float3 n, float3 toAnchor, uint bucket, uint packed, bool gather)
{
    if (dot(toAnchor - toOrigin, n) < -1e-4f)
        return true;
    const uint hints = packed >> SC_WALL_SHIFT;
    return gather ? (hints & (0x1111u << ScQuadrant(-toAnchor, bucket))) != 0u : hints != 0u;
}

// Extra slots are created only after a real obstruction. Opposite
// approaches to a cell must not fight for the same secondary anchor.
ScKey ScPartitionKey(int3 q, uint level, uint bucket, float3 side)
{
    const uint tagLevel = level + (SC_MAX_LEVEL + 1u) * (1u + ScNormalBucket(side));
    return ScMakeKeyAt(q, tagLevel, bucket);
}

// Visible cells normally take priority. Once they fill the budget a hit
// can keep a cell alive indefinitely without ever updating its lighting.
// Reserve at most 1/128 of the cell rays for progress, not extra rays.
// Spare capacity still goes to hits, up to their usual quarter rate.
uint2 ScRaySplit(uint budget, uint visible, uint hits, uint perCell)
{
    const uint demand = hits * max(perCell / 4u, 1u);
    const uint reserve = min(demand, budget / 128u);
    const uint screen = min(visible * perCell, budget - reserve);
    return uint2(screen, min(budget - screen, demand));
}

// The rotating window keeps at least seven eighths of the visible list.
uint ScWindowWidth(uint count, uint visible, uint perCell)
{
    return max((count + perCell - 1u) / perCell, visible - visible / 8u);
}

#ifdef SC_GROUP_CELL_RAYS
uint ScVisibleWidth(uint count, uint visible, uint hits, uint perCell)
{
    if (hits != 0u && count < visible * perCell && count > visible)
        return ScWindowWidth(count, visible, perCell);
    return visible;
}

// Transpose only complete rows. The last, short row stays in its original
// place. Logical ray IDs (including the seed and rotation phase) are unchanged.
uint ScGroupCellRay(uint thread, uint count, uint width)
{
    const uint rows = count / max(width, 1u);
    if (rows < 2u || thread >= rows * width)
        return thread;
    return (thread % rows) * width + thread / rows;
}

// Keep hit-only cells in their original order. Their reads can overlap
// registration of newly discovered surfaces during a camera turn.
uint ScDispatchRay(uint id, uint screenRays, uint visible, uint hits, uint perCell)
{
    if (id >= screenRays)
        return id;
    return ScGroupCellRay(id, screenRays, ScVisibleWidth(screenRays, visible, hits, perCell));
}
#endif

// A single sample also triggers a full resolve (including direct lighting).
// Pack partial hit allocations into whole cells and rotate the window.
// A pending cell may recur only every other frame, so advance after both
// parities have had a turn. List positions can change between frames.
uint ScRayListIndex(uint ray, uint frame, uint visible, uint hits, uint perCell, uint2 split)
{
    [branch] if (ray < split.x)
    {
        // With spare capacity preserve the original assignment. Under
        // pressure, rotate a gap in the visible list as well. Limit it
        // to one eighth and never exceed the per-cell sample cap. The
        // skipped cells keep their history until their next turn.
        [branch] if (hits != 0u && split.x < visible * perCell && split.x > visible)
        {
#ifdef SC_GROUP_CELL_RAYS
            const uint width = ScVisibleWidth(split.x, visible, hits, perCell);
#else
            const uint width = ScWindowWidth(split.x, visible, perCell);
#endif
            const uint start = (frame * (visible - width)) % visible;
            const uint index = start + ray % width;
            return index < visible ? index : index - visible;
        }
        return (ray + frame * split.x) % visible;
    }
    const uint localRay = ray - split.x;
    const uint perHit = max(perCell / 4u, 1u);
    if (split.y == hits * perHit)
        return visible + (localRay + frame * split.y) % hits;
    const uint width = (split.y + perHit - 1u) / perHit;
    return visible + ((frame / 2u) * width + localRay / perHit) % hits;
}

// The active list is read-only during trace/resolve. Only use its unused
// tail when all 8192 four-word records fit above the last active index.
uint ScHitRecord(uint index)
{
    return scCapacityMask + 1u - 4u * (index + 1u);
}

// Slot of the cell, inserted if missing; SC_NONE if the probing range is full.
// inserted: true if this call created the key.
uint ScFindOrInsert(ScKey k, out bool inserted)
{
    inserted = false;
    // Remember the first reusable place while looking past tombstones.
    // Avoid a second walk with atomic writes on already occupied slots.
    uint first = SC_MAX_PROBE;
    [loop] for (uint probe = 0u; probe < SC_MAX_PROBE; ++probe)
    {
        const uint slot = ScProbeSlot(k.start, probe, scCapacityMask);
        const uint stored = gCellKeys[slot];
        if (stored == k.key)
            return slot;
        if (stored == SC_TOMBSTONE || stored == 0u)
            first = min(first, probe);
        if (stored == 0u)
            break;
    }
    // A competing insertion can take our candidate. No slots are freed
    // during registration or tracing, so retry only from that place on.
    [loop] for (uint i = first; i < SC_MAX_PROBE; ++i)
    {
        const uint slot = ScProbeSlot(k.start, i, scCapacityMask);
        uint previous;
        InterlockedCompareExchange(gCellKeys[slot], 0u, k.key, previous);
        if (previous == SC_TOMBSTONE)
            InterlockedCompareExchange(gCellKeys[slot], SC_TOMBSTONE, k.key, previous);
        if (previous == 0u || previous == SC_TOMBSTONE)
        {
            inserted = true;
            [loop] for (uint j = i + 1u; j < SC_MAX_PROBE; ++j)
                if (gCellKeys[ScProbeSlot(k.start, j, scCapacityMask)] == k.key)
                {
                    uint counted;
                    InterlockedAdd(gCounters[SC_COUNTER_CHAIN_BREAK], 1u, counted);
                    break;
                }
            return slot;
        }
        if (previous == k.key)
            return slot;
    }
    return SC_NONE;
}

// Level of the cell in a slot whose anchor is p. In the band before a level
// boundary (SC_LEVEL_BLEND) a point has a cell of its own level and one of the
// next; the stored key tells which of the two this is.
uint ScLevelOfCell(uint slot, float3 p, uint bucket)
{
    const uint level = ScLevel(p);
    if (level >= SC_MAX_LEVEL)
        return level;
    const uint stored = gCellKeys[slot];
    if (ScMakeKeyAt(ScCellOf(p, bucket, ScCellSizeOfLevel(level)), level, bucket).key == stored)
        return level;
    const uint next = level + 1u;
    return ScMakeKeyAt(ScCellOf(p, bucket, ScCellSizeOfLevel(next)), next, bucket).key == stored ? next : level;
}

#if defined(SC_KERNEL_BEGIN)

[numthreads(1, 1, 1)]
void main()
{
    [unroll] for (uint i = 0u; i < 16u; ++i)
    {
        gCounters[SC_COUNTER_PREVIOUS + i] = gCounters[i];
        gCounters[i] = 0u;
    }
}

#elif defined(SC_KERNEL_REGISTER)

// Registers the cell of a level at the camera hit p (normal n): alive and
// active this frame, created if missing.
void ScRegisterCell(float3 p, float3 n, uint level)
{
    bool inserted;
    const ScKey key = ScMakeKeyAt(ScCellOf(p, ScNormalBucket(n), ScCellSizeOfLevel(level)), level, ScNormalBucket(n));
    const uint slot = ScFindOrInsert(key, inserted);
    uint previous;
    if (slot == SC_NONE)
    {
        InterlockedAdd(gCounters[SC_COUNTER_FULL], 1u, previous);
        return;
    }
    uint lastFrame;
    InterlockedExchange(gCellFrame[slot], scFrame, lastFrame);
    if (lastFrame == scFrame)
        return;   // another ray registered this cell already
    uint index;
    InterlockedAdd(gCounters[SC_COUNTER_ACTIVE], 1u, index);
    gActiveList[index] = slot;
    // The anchor (the point the cell's rays start from and the resolve and
    // the neighbour average weight the cell by) stays where it is: only a
    // hit clearly closer to the centre of the cell replaces it, so it comes
    // to rest after a few frames. Taking this frame's jittered hit every
    // time moved it every frame; where a cell holds more than one surface
    // or a curved one (a ramp over the floor, a small box, a detailed mesh)
    // those weights then jumped from frame to frame and the image flickered.
    const uint anchor = slot * SC_ACCUM_WORDS + SC_ACCUM_ANCHOR;
    const float anchorDistance = ScAnchorDistance(p, level);
    float stored = asfloat(gAccum[anchor]);
    bool replace = lastFrame == 0u;
    if (!replace && ScAnchorInDoubt(stored))
    {
        // An anchor in doubt (geometry moved around it): the surface is still
        // there when this hit lies on the anchor's plane and faces alike. It
        // then stays; otherwise this hit is the new one.
        const uint4 old = gCellB[slot];
        const float3 oldNormal = ScOctDecode(old.w);
        if (abs(dot(p - asfloat(old.xyz), oldNormal)) < 0.05f * ScCellSizeOfLevel(level) && dot(oldNormal, n) > 0.9f)
        {
            stored = -stored;
            gAccum[anchor] = asuint(stored);
        }
        else
            replace = true;
    }
    if (replace || anchorDistance < 0.8f * stored)
    {
        // The walls stay until the resolve kernel sets them anew.
        const uint walls = lastFrame == 0u ? 0u : (gCellB[slot].w & SC_WALL_MASK);
        gCellB[slot] = uint4(asuint(p), ScOctEncode(n) | walls);
        gAccum[anchor] = asuint(anchorDistance);
    }
    if (lastFrame == 0u)
    {
        gCellA[slot] = uint4(asuint(ScFarFieldIrradiance(p, n)), SC_START_WEIGHT);
        gAccum[slot * SC_ACCUM_WORDS + SC_ACCUM_DIRECT] = 0u;
        InterlockedAdd(gCounters[SC_COUNTER_NEW], 1u, previous);
    }
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    const uint step = max(scRegisterStep, 1u);
    const uint gridW = (scViewportWidth + step - 1u) / step;
    const uint gridH = (scViewportHeight + step - 1u) / step;
    if (dtid.x >= gridW || dtid.y >= gridH)
        return;
    // One jittered pixel per block, a new one every frame.
    const uint jitter = ScPcg((dtid.y * gridW + dtid.x) ^ ScPcg(scFrame * 0x9E3779B9u));
    const uint2 pixel = dtid.xy * step + uint2(jitter % step, (jitter / step) % step);
    if (pixel.x >= scViewportWidth || pixel.y >= scViewportHeight)
        return;

    const float2 uv = (float2(pixel) + 0.5f) / float2(scViewportWidth, scViewportHeight);
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    const float4 h = mul(invViewProjMatrix, float4(ndc, 0.5f, 1.0f));
    const float3 origin = cameraPositionWS.xyz;
    const float3 dir = normalize(h.xyz / h.w - origin);

    TraceStats stats = TraceStatsZero();
    TraceHit hit;
    if (!TraceClosest(origin, dir, 0.0f, 1e30f, scTlasNodeCount, hit, stats))
        return;
    float3 n = hit.normalWS;
    if (dot(n, dir) > 0.0f)
        n = -n;
    const float3 p = origin + dir * hit.t;

    // In the band before a level boundary the next level is kept alive as
    // well: the resolve for shading fades between the two (SC_LEVEL_BLEND).
    const uint level = ScLevel(p);
    ScRegisterCell(p, n, level);
    if (ScNextLevelWeight(p, level) > 0.0f)
        ScRegisterCell(p, n, level + 1u);
}

#elif defined(SC_KERNEL_PENDING)
#ifdef SC_RELIGHT
// CacheLightChange::Mode in scMaterialIndex. The pending queue reads keys
// and stamps, while each slot's own thread exclusively updates light data.
float ScLightDistance(float3 p, float4 area)
{
    if (area.w < 0.0f)
        return -1.0f;
    return area.w == 0.0f ? 1e30f : length(p - area.xyz) - area.w;
}

// No shadow query here. Only reject provably unreachable light sources.
bool ScMayReceiveLight(float3 p, float pad, float3 n)
{
    [loop] for (uint i = 0u; i < min(lightCount, 7u); ++i)
    {
        if (lights[i].colorIntensity.w <= 0.0f)
            continue;
        if (lights[i].params.w < 0.5f)
        {
            if (dot(n, -lights[i].positionWS.xyz) > 0.0f)
                return true;
        }
        else if (length(lights[i].positionWS.xyz - p) <= max(lights[i].params.z, 0.001f) + pad)
            return true;
    }
    return false;
}

void ScRelightSlot(uint slot)
{
    if (slot > scCapacityMask)
        return;
    const uint key = gCellKeys[slot];
    if (key == 0u || key == SC_TOMBSTONE)
        return;
    const uint4 cell = gCellA[slot];
    const uint a = slot * SC_ACCUM_WORDS;
    const float3 p = asfloat(gCellB[slot].xyz);
    // The four R2 points lie within half the diagonal of the tangent square.
    // Use the largest level, including for dormant cells at an old camera LOD.
    const float pad = 0.73f * ScCellSizeOfLevel(SC_MAX_LEVEL) + 0.002f + 0.0002f * length(p - cameraPositionWS.xyz);
    const float d = min(ScLightDistance(p, scAlbedoFactor), ScLightDistance(p, scEmissionFactor)) - pad;
    if (d > 0.0f || scMaterialIndex == 1u)
    {
        // A nearby bounce or a continuous change: cap the old confidence.
        // Receivers in the outer volume can read a more distant lit cell.
        if (scRayLength == 0.0f || d <= scRayLength ||
            ScRemoteWeight(ScProbeDistance(p - cameraPositionWS.xyz), scProbeReach) > 0.0f)
        {
            const uint limit = SC_SHORT_HISTORY_FRAMES * scMaxRaysPerCell;
            if (cell.w > limit)
                gCellA[slot] = uint4(cell.xyz, limit);
        }
        return;
    }

    // Zero weight already gates BOUNCE, DISPLAY, noise and the long mean in
    // all readers. No need to clear those words. Keep anchors and wall masks.
    gCellA[slot] = uint4(0u, 0u, 0u, 0u);
    // When other lights remain we have only their combined RGB. Keep it
    // until the next regular resolve replaces it without blending. With no
    // light, write known black now, including for never-sampled slots. A
    // zero word would request an extra shadow trace at every hit.
    [branch] if (scMaterialIndex == 3u)
        gAccum[a + SC_ACCUM_DIRECT] = 1u << 27u;
    else if (!ScMayReceiveLight(p, pad, ScOctDecode(gCellB[slot].w)))
        gAccum[a + SC_ACCUM_DIRECT] = 1u << 27u;
}
#endif


// Cells last frame's cache rays hit outside the view (count in the previous
// counters, the begin kernel moved it there): active from this frame on,
// unless a camera ray registered them already.
[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
#ifdef SC_RELIGHT
    ScRelightSlot(dtid.x);
#endif
    if (dtid.x >= gCounters[SC_COUNTER_PREVIOUS + SC_COUNTER_PENDING] || dtid.x > scCapacityMask)
        return;
    const uint slot = gPending[dtid.x];
    const uint key = gCellKeys[slot];
    if (key == 0u || key == SC_TOMBSTONE)
        return;   // freed meanwhile
    uint lastFrame;
    InterlockedExchange(gCellFrame[slot], scFrame, lastFrame);
    if (lastFrame == scFrame)
        return;
    uint index, previous;
    InterlockedAdd(gCounters[SC_COUNTER_ACTIVE], 1u, index);
    gActiveList[index] = slot;
    InterlockedAdd(gCounters[SC_COUNTER_FROM_HITS], 1u, previous);
}

#elif defined(SC_KERNEL_TRACE)

#define KROM_SHADOW_CSM_LOAD 1
Texture2D<float> shadowMap : register(t4);
#include "shadow_csm_lookup.hlsl"

// Direct irradiance at p (normal n): every directional light (an occlusion
// ray) and one local light with an occlusion ray, picked in proportion to its
// share (ScLocalLightsSampled).
float3 ScDirectIrradiance(float3 p, float3 n, inout uint seed, inout TraceStats stats)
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
        // The sun's visibility comes from an occlusion ray, never from the
        // shadow cascades (SC_SUN_FROM_CASCADES). In Room 0 the cascade
        // lookup called points inside a sealed niche between solid blocks
        // lit: the sun (and everything it bounced off) filled a room that
        // no ray can leave. A ray is exact for the geometry the cache
        // traces anyway, and costs little (Room 0: cache total 1.38 ms
        // Vulkan, 1.68 ms DX11 on a GTX 1660).
        float visibility = 1.0f;
        bool inside = false;
        if (SC_SUN_FROM_CASCADES && (scFlags & SC_FLAG_SHADOW_MAP) != 0u)
            visibility = KromCsmVisibilityLoad(p, n, L, i, inside);
        uint previous;
        if (!inside)
        {
            visibility = TraceAny(p, L, 0.0f, 1e30f, scTlasNodeCount, stats) ? 0.0f : 1.0f;
            InterlockedAdd(gCounters[SC_COUNTER_SUN_RAYS], 1u, previous);
        }
        else
        {
            InterlockedAdd(gCounters[SC_COUNTER_SUN_CSM], 1u, previous);
        }
        InterlockedAdd(gCounters[SC_COUNTER_SUN_LIT], (uint)(visibility * 1000.0f + 0.5f), previous);
        e += lights[i].colorIntensity.rgb * lights[i].colorIntensity.w * NoL * visibility;
    }
    return e + ScLocalLightsSampled(p, n, seed, stats);
}

// Start of a cell a ray created at p (normal n). The far field is its value for
// the display until its own rays arrive (weight 0).
void ScStartHitCell(uint slot, float3 p, float3 n)
{
    gCellA[slot] = uint4(asuint(ScFarFieldIrradiance(p, n)), SC_START_WEIGHT);
    gCellB[slot] = uint4(asuint(p), ScOctEncode(n));
    // A point the camera may not see: the first camera ray replaces it.
    gAccum[slot * SC_ACCUM_WORDS + SC_ACCUM_ANCHOR] = asuint(SC_ANCHOR_FREE);
    gAccum[slot * SC_ACCUM_WORDS + SC_ACCUM_DIRECT] = 0u;
    uint created;
    InterlockedAdd(gCounters[SC_COUNTER_NEW], 1u, created);
}

// Stamps the cell with this frame: it stays alive while rays hit it, and is
// queued for the next frame once.
void ScQueueHitCell(uint slot, uint stamp)
{
    // One atomic as before. A bounce must not overwrite an elected ray.
    // Age restores the real timestamp before the next registration.
    uint lastFrame;
    InterlockedMax(gCellFrame[slot], stamp, lastFrame);
    if (lastFrame >= scFrame)
        return;
    uint index;
    InterlockedAdd(gCounters[SC_COUNTER_PENDING], 1u, index);
    if (index <= scCapacityMask)
        gPending[index] = slot;
}

// Rays from the camera in all directions, whatever it looks at: the surfaces
// around it have cells with rays of their own before they come into view.
// Cells outside the view were known only where a ray of a cell in the view
// happened to hit them, so a wall seen for the first time changed its
// brightness while the camera turned. Room 2, first look at the white wall:
// change within a second 3.6 -> 1.2 of 255 (slow turn), 2.1 -> 0.8 (fast turn),
// flicker 0.37 -> 0.31; a known room stays as it was. GTX 1660, Vulkan: 0.12 ms
// more in the trace pass in Room 2, 0.3 ms in car and Room 0.

void ScLookAround(uint ray)
{
    uint seed = ScPcg(ray ^ ScPcg(scFrame * 0x9E3779B9u));
    const float z = ScRandom(seed) * 2.0f - 1.0f;
    const float phi = 6.28318530718f * ScRandom(seed);
    const float3 dir = float3(sqrt(max(1.0f - z * z, 0.0f)) * float2(cos(phi), sin(phi)), z);
    TraceStats stats = TraceStatsZero();
    TraceHit hit;
    if (!TraceClosest(cameraPositionWS.xyz, dir, 0.0f, 1e30f, scTlasNodeCount, hit, stats))
        return;
    const float3 p = cameraPositionWS.xyz + dir * hit.t;
    const float3 n = dot(hit.normalWS, dir) > 0.0f ? -hit.normalWS : hit.normalWS;
    bool inserted;
    const uint slot = ScFindOrInsert(ScMakeKey(p, n), inserted);
    if (slot == SC_NONE)
    {
        uint full;
        InterlockedAdd(gCounters[SC_COUNTER_FULL], 1u, full);
        return;
    }
    if (inserted)
        ScStartHitCell(slot, p, n);
    uint stamp = scFrame;
    [branch] if (scFrame <= SC_ELECT_FRAMES &&
                 gCounters[SC_COUNTER_ACTIVE] + 4u * SC_LOOK_AROUND_RAYS <= scCapacityMask + 1u)
    {
        const uint index = ray & SC_RAY_MASK;
        const uint offset = ScHitRecord(index);
        gActiveList[offset] = asuint(p.x);
        gActiveList[offset + 1u] = asuint(p.y);
        gActiveList[offset + 2u] = asuint(p.z);
        gActiveList[offset + 3u] = ScOctEncode(n);

        // ScCellOf uses the normal bucket to shift the cell by 1/4 cell.
        // Match that grid, including negative positions and all levels.
        const float size = ScCellSizeOfLevel(ScLevel(p));
        const uint bucket = ScNormalBucket(n);
        const int3 q = ScCellOf(p, bucket, size);
        const float3 d = p / size - (float3(q) + 0.5f);
        // d is bounded by (0.75, 0.5, 0.5) up to permutation.
        const uint distCode = (uint)round(saturate(dot(d, d) * (16.0f / 17.0f)) * 131071.0f);
        // 17 bits for distance, 13 for a stable tie break. Max selects
        // the closest hit and then the smallest ray index.
        stamp = SC_ELECT_BIT | ((131071u - distCode) << 13u) | (SC_RAY_MASK - index);
    }
    ScQueueHitCell(slot, stamp);
}

[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    // The last rays of the budget look around (at most an eighth of it).
    const uint cellBudget = scRayBudget - min(SC_LOOK_AROUND_RAYS, scRayBudget / 8u);
    if (dtid.x >= cellBudget)
    {
        if (dtid.x < scRayBudget)
            ScLookAround(dtid.x);
        return;
    }

    // The pending pass appends the hit-only cells after the visible ones.
    const uint active = gCounters[SC_COUNTER_ACTIVE];
    if (active == 0u)
        return;
    const uint fromHits = min(gCounters[SC_COUNTER_FROM_HITS], active);
    const uint onScreen = active - fromHits;
    const uint raysPerCell = clamp(scMaxRaysPerCell, 1u, 255u);   // fixed-point headroom (SC_ACCUM_SCALE)
    const uint2 split = ScRaySplit(cellBudget, onScreen, fromHits, raysPerCell);
    const uint onScreenRays = split.x;
    const uint hitRays = split.y;
    // Every cell ray below contributes exactly once. The begin pass
    // already zeroed this counter for the empty-list case. Look-around
    // rays are excluded, as before.
    if (dtid.x == 0u)
        gCounters[SC_COUNTER_RAYS] = onScreenRays + hitRays;
    if (dtid.x >= onScreenRays + hitRays)
        return;
#ifdef SC_GROUP_CELL_RAYS
    const uint ray = ScDispatchRay(dtid.x, onScreenRays, onScreen, fromHits, raysPerCell);
#else
    // Transpose complete allocations so adjacent lanes trace from the same
    // cell. Keep the original logical ray for the seed and the rotating
    // window. A partial allocation has no rectangular layout.
    uint ray = dtid.x;
    if (ray < onScreenRays && onScreenRays == onScreen * raysPerCell)
        ray = (ray % raysPerCell) * onScreen + ray / raysPerCell;
#endif
    const uint listIndex = ScRayListIndex(ray, scFrame, onScreen, fromHits, raysPerCell, split);
    const uint slot = gActiveList[listIndex];
    const uint4 cell = gCellB[slot];
    const float3 origin = asfloat(cell.xyz);
    const float3 n = ScOctDecode(cell.w);
    uint seed = ScPcg(ray ^ ScPcg(scFrame * 0x9E3779B9u + slot));
    const float3 dir = ScCosineDirection(n, seed);
#ifdef KROM_EXPERIMENT_RAY_OFFSET
    const float3 o = KromOffsetRayOrigin(origin, n);
#else
    const float dist = length(origin - cameraPositionWS.xyz);
    const float3 o = origin + n * (2e-3f + 2e-4f * dist);
#endif
    const float tMax = scRayLength > 0.0f ? scRayLength : 1e30f;

    // A single closest-hit query also answers sky visibility. Keep the
    // local radius for registration and for cells outside the far gather.
    // Look-around and visible rays update the same irradiance history.
    // Keep the same distance response when a cell leaves the screen, or
    // pending updates erase its distant bounce until it is visible again.
    // Remote hits still only read existing cells (see fromScreen below).
    const float reachWeight = ScRemoteWeight(ScProbeDistance(origin - cameraPositionWS.xyz), scProbeReach);
    TraceStats stats = TraceStatsZero();
    TraceHit hit;
    float3 radiance;
    const bool found = TraceClosest(o, dir, 0.0f, 1e30f, scTlasNodeCount, hit, stats);
    if (found && (hit.t <= tMax || reachWeight > 0.0f))
    {
        const BvhInstance inst = gInstances[hit.instance];
        float3 albedo = float3(0.5f, 0.5f, 0.5f);
        float3 emission = float3(0.0f, 0.0f, 0.0f);
        if (inst.materialId < scMaterialCount)
        {
            albedo = gMaterials[inst.materialId * 2u + 0u].rgb;
            emission = gMaterials[inst.materialId * 2u + 1u].rgb;
        }
        float3 hn = hit.normalWS;
        if (dot(hn, dir) > 0.0f)
            hn = -hn;
        const float3 hp = o + dir * hit.t;
#ifdef KROM_EXPERIMENT_RAY_OFFSET
        const float3 hpo = KromOffsetRayOrigin(hp, hn);
#else
        const float3 hpo = hp + hn * (2e-3f + 2e-4f * length(hp - cameraPositionWS.xyz));
#endif
        // Next bounce from the cache (last frame's value). Rays of cells on
        // screen: a surface without a cell gets one (start value: the far
        // field) and, like every hit cell not active this frame, goes to the
        // pending list: next frame it gets rays of its own. Rays of cells that
        // came from the pending list only look up (one step out of the view;
        // otherwise chains of such cells spread through the scene and keep
        // themselves alive inside closed meshes).
        const bool remote = hit.t > tMax;
        // Beyond the local radius, read existing cells without registration,
        // pending work or shadow rays. Never turn a blocked ray into sky.
        const bool fromScreen = listIndex < onScreen && !remote;
        bool inserted = false;
        const ScKey hitKey = ScMakeKey(hp, hn);
        uint hitSlot = fromScreen ? ScFindOrInsert(hitKey, inserted) : ScFind(hitKey);
        bool partitioned = false;
        [branch] if (!inserted && hitSlot != SC_NONE)
        {
            const uint bucket = ScNormalBucket(hn);
            const bool gather = (scFlags & SC_FLAG_FINAL_GATHER) != 0u;
            const uint4 candidate = gCellB[hitSlot];
            const float3 way = asfloat(candidate.xyz) - hp;
            [branch] if (ScNeedsSegment(origin - hp, n, way, bucket, candidate.w, gather))
            {
                const float span = length(way);
                // Not one condition: FXC evaluates both sides of &&, and way / 0 is a NaN ray.
                bool parted = false;
                [branch] if (span > 1e-4f)
                    parted = TraceAny(hpo, way / span, 0.0f, span, scTlasNodeCount, stats);
                [branch] if (parted)
                {
                    partitioned = true;
                    const uint level = ScLevel(hp);
                    const int3 q = ScCellOf(hp, bucket, ScCellSizeOfLevel(level));
                    const float3 facing = dot(asfloat(candidate.xyz) - origin, n) < -1e-4f ? n : -way;
                    const ScKey side = ScPartitionKey(q, level, bucket, facing);
                    hitSlot = fromScreen ? ScFindOrInsert(side, inserted) : ScFind(side);
                    if (!inserted && hitSlot != SC_NONE)
                    {
                        const uint4 other = gCellB[hitSlot];
                        const float3 next = asfloat(other.xyz) - hp;
                        [branch] if (ScNeedsSegment(origin - hp, n, next, bucket, other.w, gather))
                        {
                            const float distToOther = length(next);
                            // Nested for the same reason: no NaN ray.
                            [branch] if (distToOther > 1e-4f)
                            {
                                if (TraceAny(hpo, next / distToOther, 0.0f, distToOther, scTlasNodeCount, stats))
                                    hitSlot = SC_NONE;
                            }
                        }
                    }
                }
            }
        }
        float3 indirect;
        // The direct light of the hit: what its cell has stored (SC_ACCUM_DIRECT),
        // else this ray's own sample.
        uint storedDirect = 0u;
        if (hitSlot == SC_NONE)
        {
            // A surface the cache does not know: only its emission and direct
            // light count, no further bounce. Never the far field: the ray hit
            // geometry, and in an enclosed room the far field (sky, probes) is
            // light from outside (biased dark rather than leaking light in).
            // The far field stays only for a full probing range.
            indirect = float3(0.0f, 0.0f, 0.0f);
            uint full;
            if (fromScreen && !partitioned)
            {
                indirect = ScFarFieldIrradiance(hp, hn);
                InterlockedAdd(gCounters[SC_COUNTER_FULL], 1u, full);
            }
        }
        else
        {
            if (inserted)
            {
                // This ray takes no bounce from the start value, like a surface
                // without a cell, so no sky enters an enclosed room this way.
                indirect = float3(0.0f, 0.0f, 0.0f);
                ScStartHitCell(hitSlot, hp, hn);
            }
            else
            {
                // A cell without rays of its own yet (weight 0) holds only its
                // start value, the far field: no bounce from it either.
                // The bounce value (SC_ACCUM_BOUNCE), not the long mean.
                indirect = gCellA[hitSlot].w > 0u
                    ? ScUnpackRgb9e5(gAccum[hitSlot * SC_ACCUM_WORDS + SC_ACCUM_BOUNCE])
                    : float3(0.0f, 0.0f, 0.0f);
                if (!remote || gCellA[hitSlot].w > 0u)
                    storedDirect = gAccum[hitSlot * SC_ACCUM_WORDS + SC_ACCUM_DIRECT];
            }
            if (fromScreen)
                ScQueueHitCell(hitSlot, scFrame);
        }
        float3 direct = 0.0f;
        [branch] if (storedDirect != 0u)
            direct = ScUnpackRgb9e5(storedDirect);
        else if (!remote)
            direct = ScDirectIrradiance(hpo, hn, seed, stats);
        radiance = emission + albedo * (1.0f / SC_PI) * (direct + indirect);
        if (remote)
        {
            // Crossfade the previous local-probe fallback, never add both.
            float3 local = 0.0f;
            if ((scFlags & SC_FLAG_PROBES) != 0u)
                local = ScFarFieldIrradiance(o + dir * min(tMax, 1e4f), dir, false) * (1.0f / SC_PI);
            radiance = lerp(local, radiance, reachWeight);
        }
    }
    else
    {
        // A distant blocker still excludes global sky even when this
        // receiver only uses the bounded, local gather.
        const bool seesSky = !found;
        radiance = ScFarFieldIrradiance(o + dir * min(tMax, 1e4f), dir, seesSky) * (1.0f / SC_PI);
    }
    radiance = min(max(radiance, 0.0f), SC_MAX_RADIANCE);
    const uint3 fixedPoint = (uint3)(radiance * SC_ACCUM_SCALE + ScRandom(seed));   // dithered: unbiased
    uint previous;
    InterlockedAdd(gAccum[slot * SC_ACCUM_WORDS + 0u], fixedPoint.x, previous);
    InterlockedAdd(gAccum[slot * SC_ACCUM_WORDS + 1u], fixedPoint.y, previous);
    InterlockedAdd(gAccum[slot * SC_ACCUM_WORDS + 2u], fixedPoint.z, previous);
    InterlockedAdd(gAccum[slot * SC_ACCUM_WORDS + 3u], 1u, previous);
}

#elif defined(SC_KERNEL_RESOLVE)

[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gCounters[SC_COUNTER_ACTIVE])
        return;
    const uint slot = gActiveList[dtid.x];
    const uint a = slot * SC_ACCUM_WORDS;
    const uint samples = gAccum[a + 3u];
    if (samples == 0u)
        return;
    // Cosine-weighted rays: E = pi * mean radiance.
    const float3 mean = float3(gAccum[a + 0u], gAccum[a + 1u], gAccum[a + 2u]) *
                        (SC_PI / (SC_ACCUM_SCALE * (float)samples));
    gAccum[a + 0u] = 0u;
    gAccum[a + 1u] = 0u;
    gAccum[a + 2u] = 0u;
    gAccum[a + 3u] = 0u;
    const uint4 cell = gCellA[slot];
    const float3 old = asfloat(cell.xyz);
    const float3 luma = float3(0.2126f, 0.7152f, 0.0722f);
    const float lumOld = dot(old, luma);
    const float lumMean = dot(mean, luma);

    // History: a running mean up to SC_LONG_HISTORY_FRAMES frames of this
    // cell's rays (scMaxSamples if that is more). What is left of the flicker
    // of a resting image is plain sampling noise, so it is set by the number
    // of rays in the history.
    const uint longCap = max(max(scMaxSamples, 1u), samples * SC_LONG_HISTORY_FRAMES);
    const uint shortCap = samples * SC_SHORT_HISTORY_FRAMES;
    uint weight = min(cell.w + samples, longCap);

    // Change detector: a two-sided cumulative sum. Every frame the deviation of
    // the frame value from the long mean, in standard deviations of the frame
    // values (limited to three), minus half a standard deviation of slack, adds
    // to the sum of its side (words 4 and 5); a sum never falls below zero.
    // Noise cancels out, a deviation that lasts to one side adds up, however
    // noisy the single frame is. From SC_CHANGE_EVIDENCE on the history shortens,
    // at twice that it is the short one, and it stays short while the deviation
    // lasts: the light of the cell has changed (a lamp switched, a door opened
    // further away) and the cell follows within a few frames. One outlier frame
    // (a few rays that hit a very bright spot) adds at most 2.5.
    //
    // The noise power (word 7) learns from the limited deviations, and slowly
    // while a sum is building up. Learning from the unlimited deviation, a real
    // change raised the noise estimate with it and was then read as noise: a
    // lamp switched off faded over the whole long history, and in a bright
    // enclosed room over one long history per bounce (minutes).
    float power = 0.25f * lumMean * lumMean;   // a new cell: half its value, until it has learned
    float sumAbove = 0.0f;
    float sumBelow = 0.0f;
    if (cell.w > 0u)
    {
        const float oldPower = asfloat(gAccum[a + 7u]);
        sumAbove = asfloat(gAccum[a + 4u]);
        sumBelow = asfloat(gAccum[a + 5u]);
        const float sigma = sqrt(oldPower) + 0.03f * lumOld + 1e-5f;
        const float z = clamp((lumMean - lumOld) / sigma, -3.0f, 3.0f);
        sumAbove = clamp(sumAbove + z - 0.5f, 0.0f, 4.0f * SC_CHANGE_EVIDENCE);
        sumBelow = clamp(sumBelow - z - 0.5f, 0.0f, 4.0f * SC_CHANGE_EVIDENCE);
        const float evidence = max(sumAbove, sumBelow);
        const float running = min((float)samples / (float)weight, 1.0f);
        const float rate = evidence < 2.0f ? 1.0f / (2.0f * (float)SC_SHORT_HISTORY_FRAMES)
                                           : 1.0f / (8.0f * (float)SC_SHORT_HISTORY_FRAMES);
        power = lerp(oldPower, z * z * sigma * sigma, max(rate, running));
        if (cell.w >= 2u * shortCap)
        {
            const float changed = saturate((evidence - SC_CHANGE_EVIDENCE) / SC_CHANGE_EVIDENCE);
            weight = (uint)lerp((float)weight, (float)min(weight, shortCap), changed);
        }
    }
    // What the cache rays read as the next bounce: a mean over a few frames.
    const float3 bounce = cell.w > 0u
        ? lerp(ScUnpackRgb9e5(gAccum[a + SC_ACCUM_BOUNCE]), mean, 1.0f / (float)SC_BOUNCE_FRAMES)
        : mean;
    gAccum[a + SC_ACCUM_BOUNCE] = ScPackRgb9e5(bounce);
    gAccum[a + 4u] = asuint(sumAbove);
    gAccum[a + 5u] = asuint(sumBelow);
    gAccum[a + 7u] = asuint(power);

    const float alpha = min((float)samples / (float)max(weight, 1u), 1.0f);
    const float3 e = lerp(old, mean, alpha);
    gCellA[slot] = uint4(asuint(e), weight);

    // Display and direct lighting use the same surface point. Resolve its
    // level once, before writing the neighbour flags back to the slot.
    const uint4 cellB = gCellB[slot];
    const float3 p = asfloat(cellB.xyz);
    const float3 n = ScOctDecode(cellB.w);
    const uint bucket = ScNormalBucket(n);
    const uint level = ScLevelOfCell(slot, p, bucket);
    const float size = ScCellSizeOfLevel(level);
#ifdef KROM_EXPERIMENT_RAY_OFFSET
    const float lift = KromRayLift(p, n);
#else
    const float lift = 2e-3f + 2e-4f * length(p - cameraPositionWS.xyz);
#endif

    uint walls = 0u;
    uint blockedDirections = 0u;
    // Display value (read by the resolve for shading, not by the cache rays):
    // this cell averaged with its four neighbours in the plane of the surface,
    // each at half weight. The cells' noise is independent, so this about
    // halves the patches of a resting image, at the price of indirect light
    // that is half a cell softer. A neighbour counts only on the same surface
    // (near this cell's tangent plane, facing alike) and with a free line to
    // it: no light through a wall that stands between two floor cells.
    {
        const int3 q = ScCellOf(p, bucket, size);
        const uint axis = bucket / 2u;
        const float3 po = p + n * lift;
        const float self = min((float)weight, SC_CONFIDENT_SAMPLES);
        float3 sum = e * self;
        float total = self;
        TraceStats stats = TraceStatsZero();
        // An anchor in doubt says nothing about walls or neighbours, this
        // cell's or the other's.
        // Neither is needed while the image gathers its light (the final gather
        // asks a ray whether it may take a cell): the rays here cost more than
        // the rest of the kernel.
        const uint sides = (ScAnchorInDoubt(asfloat(gAccum[a + SC_ACCUM_ANCHOR])) || (scFlags & SC_FLAG_FINAL_GATHER) != 0u) ? 0u : 4u;
        [loop] for (uint i = 0u; i < sides; ++i)
        {
            const uint inPlane = (axis + 1u + (i >> 1u)) % 3u;
            const int3 step = int3(inPlane == 0u ? 1 : 0, inPlane == 1u ? 1 : 0, inPlane == 2u ? 1 : 0) * ((i & 1u) != 0u ? 1 : -1);
            const uint other = ScFind(ScMakeKeyAt(q + step, level, bucket));
            if (other == SC_NONE)
                continue;
            const uint4 otherA = gCellA[other];
            if (otherA.w == 0u)
                continue;
            if (ScAnchorInDoubt(asfloat(gAccum[other * SC_ACCUM_WORDS + SC_ACCUM_ANCHOR])))
                continue;
            const uint4 otherB = gCellB[other];
            const float3 op = asfloat(otherB.xyz);
            // The line to the neighbour, for every neighbour the resolve for
            // shading may take (off the plane by less than a cell): where it is
            // not free, that resolve needs to know where the wall stands
            // (SC_WALL_*).
            const float plane = abs(dot(op - p, n));
            if (plane >= size)
                continue;
            // A quarter of a cell above the surface: a step or a ledge lower
            // than that is no wall (the same surface goes on behind it).
            const float3 from = p + n * (0.25f * size);
            const float3 toOther = op + n * (0.25f * size) - from;
            const float dist = length(toOther);
            TraceHit wall;
            // Geometry alone: which cells a wall parts does not hang on the holes in a fence.
            gBvhIgnoreAlpha = true;
            // Not one condition: FXC evaluates both sides of &&, and toOther / 0 is a NaN ray.
            bool blocked = false;
            [branch] if (dist > 1e-4f)
                blocked = TraceClosest(from, toOther / dist, 0.0f, dist, scTlasNodeCount, wall, stats);
            if (blocked)
            {
                // A wall is only what parts the cell over its whole width. The
                // resolve for shading cuts the cell along a line at the wall's
                // coordinate; a crate on the floor, a character or the side
                // of a ramp stands in the line between two anchors as well but
                // leaves the floor beside it open, and the cut then showed as
                // hard rectangles on the floor around its foot. So the way to
                // the neighbour has to be blocked along both edges of the cell
                // too, straight along the axis the cut is made on. Where an
                // edge cannot be reached from the anchor (a side wall in the
                // cell) the open part of the cell ends there, and the line
                // runs just in front of that.
                const uint across = 3u - axis - inPlane;
                // (No write to a component picked at run time: FXC then wants to unroll the loop.)
                const float3 acrossDir = float3(across == 0u ? 1.0f : 0.0f, across == 1u ? 1.0f : 0.0f, across == 2u ? 1.0f : 0.0f);
                const float3 along = toOther * (1.0f - acrossDir);
                const float alongDist = length(along);
                bool parts = alongDist > 1e-4f;
                [loop] for (uint side = 0u; side < 2u && parts; ++side)
                {
                    const float edge = (dot((float3)q, acrossDir) + (side != 0u ? 0.98f : 0.02f)) * size;
                    const float shift = edge - dot(from, acrossDir);
                    const float3 sideways = acrossDir * (shift >= 0.0f ? 1.0f : -1.0f);
                    TraceHit sideHit;
                    float reach = abs(shift);
                    if (reach > 1e-4f && TraceClosest(from, sideways, 0.0f, reach, scTlasNodeCount, sideHit, stats))
                        reach = max(sideHit.t - 0.02f * size, 0.0f);
                    parts = TraceClosest(from + sideways * reach, along / alongDist, 0.0f, alongDist, scTlasNodeCount, sideHit, stats);
                }
                if (parts)
                {
                    const float coordinate = (from + toOther * (wall.t / dist))[inPlane] / size - (float)q[inPlane];
                    walls |= ScWallEncode(coordinate, (i & 1u) != 0u) << (SC_WALL_SHIFT + 4u * i);
                }
                continue;
            }
            if (plane > 0.25f * size || dot(ScOctDecode(otherB.w), n) < 0.9f)
                continue;
            const float w = 0.5f * min((float)otherA.w, SC_CONFIDENT_SAMPLES);
            sum += asfloat(otherA.xyz) * w;
            total += w;
        }
        const float3 display = sum / max(total, 1e-6f);
        gAccum[a + SC_ACCUM_DISPLAY + 0u] = asuint(display.x);
        gAccum[a + SC_ACCUM_DISPLAY + 1u] = asuint(display.y);
        gAccum[a + SC_ACCUM_DISPLAY + 2u] = asuint(display.z);
    }

#ifdef SC_UNLIT
    // No contributing analytic light. Skip all four offset visibility tests.
    gAccum[a + SC_ACCUM_DIRECT] = 1u << 27u;
#else
    // Direct light of the cell (SC_ACCUM_DIRECT): what rays that hit this cell
    // take as its direct light, instead of a shadow ray of their own. Every
    // light with its own occlusion ray, at SC_DIRECT_POINTS points a frame
    // spread over the cell around its anchor and averaged over a few frames:
    // the mean over the cell's surface, without the noise of picking one light.
    // A point counts only with a free line from the anchor (not the floor on
    // the other side of a wall that crosses the cell); otherwise the anchor
    // itself stands in.
    {
        gBvhIgnoreAlpha = false;
        const float3 t = normalize(abs(n.x) > 0.5f ? cross(n, float3(0.0f, 1.0f, 0.0f)) : cross(n, float3(1.0f, 0.0f, 0.0f)));
        const float3 b = cross(n, t);
        const float3 from = p + n * (lift + 0.02f * size);
        // The points follow the R2 sequence from a start per cell, so the points of
        // the frames the value averages over cover the cell evenly. Plain random
        // points made a cell on the edge of a sunlit patch jump from frame to
        // frame (both points in the sun, then none), and every gather ray that
        // hit it carried the jump: the ceiling over a sunlit floor flickered.
        uint seed = ScPcg(slot ^ 0x51ED270Bu);
        const float2 start2 = float2(ScRandom(seed), ScRandom(seed));
        TraceStats stats = TraceStatsZero();
        float3 sum = float3(0.0f, 0.0f, 0.0f);
        // For a lone directional light, all four points share the same
        // normal. A back-facing patch needs no offset visibility tests.
        const bool darkSide = lightCount == 1u && lights[0].params.w < 0.5f &&
                              dot(n, -lights[0].positionWS.xyz) <= 0.0f;
        const uint points = ScDirectPointCount(ScProbeDistance(p - cameraPositionWS.xyz), scProbeReach,
                                                cell.w, samples, max(sumAbove, sumBelow));
#ifdef KROM_OPT_REUSE_DIRECT
        bool haveAnchor = false;
        float3 anchorLight = 0.0f;
#endif
        [loop] for (uint k = 0u; k < (darkSide ? 0u : points); ++k)
        {
            const float index = (float)((scFrame * points + k) & 65535u);
            const float2 even2 = frac(start2 + index * float2(0.7548777f, 0.5698403f));
            const float u = (even2.x - 0.5f) * size;
            const float v = (even2.y - 0.5f) * size;
            float3 at = from + t * u + b * v;
            const float3 way = at - from;
            const float dist = length(way);
            gBvhIgnoreAlpha = true;   // the same side of a wall, with or without holes
            // Not one condition: FXC evaluates both sides of &&, and way / 0 is a NaN ray.
            bool blocked = false;
            [branch] if (dist > 1e-4f)
                blocked = TraceAny(from, way / dist, 0.0f, dist, scTlasNodeCount, stats);
            if (blocked)
            {
                at = from;
                blockedDirections |= 1u << ScQuadrant(way, bucket);
            }
            gBvhIgnoreAlpha = false;
#ifdef KROM_OPT_REUSE_DIRECT
            // Only blocked offsets snap to the exact same anchor. Keep the
            // visibility tests, quadrant updates and order of additions intact.
            [branch] if (blocked && haveAnchor)
            {
                sum += anchorLight;
                continue;
            }
#endif
            const float3 contribution = ScSunIrradiance(at, n, stats) + ScLocalLightsAll(at, n, stats);
#ifdef KROM_OPT_REUSE_DIRECT
            if (blocked)
            {
                anchorLight = contribution;
                haveAnchor = true;
            }
#endif
            sum += contribution;
        }
        const float3 now = sum * (1.0f / (float)points);
        const uint stored = gAccum[a + SC_ACCUM_DIRECT];
        // A hard lighting change clears confidence even for cells skipped by
        // this frame's allocation. Their first regular update replaces stale RGB.
        float historyWeight = (float)points / (float)(SC_DIRECT_FRAMES * SC_DIRECT_POINTS);
#ifdef SC_MOVING_SHADOWS
        // Keep some history even on a moving shadow. The BVH's resting flag
        // also covers newly inserted objects and the settling period.
        if (scUnsettledBlocker) historyWeight = max(historyWeight, 0.35f);
#endif
        const float3 direct = cell.w != 0u && stored != 0u
            ? lerp(ScUnpackRgb9e5(stored), now, historyWeight) : now;
        // Never 0: that means "not known yet" (exponent 1 with no mantissa is black).
        const uint nextDirect = max(ScPackRgb9e5(min(direct, SC_MAX_DIRECT)), 1u << 27u);
#ifdef KROM_OPT_SURFACE_CACHE
        // Compare the stored representation, including the known-black sentinel.
        [branch] if (nextDirect != stored)
#endif
            gAccum[a + SC_ACCUM_DIRECT] = nextDirect;
    }

#endif
    if ((scFlags & SC_FLAG_FINAL_GATHER) != 0u)
        walls = ScOcclusionHistory(cellB.w, blockedDirections);
#ifdef KROM_OPT_SURFACE_CACHE
    // Resolve owns one slot per thread. The position never changes here.
    // Preserve all normal bits and only store a changed occlusion history.
    const uint nextPacked = (cellB.w & SC_NORMAL_MASK) | walls;
    [branch] if (nextPacked != cellB.w)
        gCellB[slot].w = nextPacked;
#else
    gCellB[slot] = uint4(cellB.xyz, (cellB.w & SC_NORMAL_MASK) | walls);
#endif
    const float lumNew = dot(e, luma);
    const float change = abs(lumNew - lumOld) / max(max(lumOld, lumNew), 1e-3f);
    uint previous;
    InterlockedAdd(gCounters[SC_COUNTER_CHANGE], (uint)(min(change, 1.0f) * 1000.0f + 0.5f), previous);
    InterlockedAdd(gCounters[SC_COUNTER_RESOLVED], 1u, previous);
    InterlockedAdd(gCounters[SC_COUNTER_RADIANCE], (uint)(min(lumNew / SC_PI, 10.0f) * 1000.0f + 0.5f), previous);
}

#elif defined(SC_KERNEL_AGE)

[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    const uint slot = dtid.x;
    if (slot > scCapacityMask)
        return;
    const uint key = gCellKeys[slot];
    if (key == 0u || key == SC_TOMBSTONE)
        return;
    uint previous;
    uint last = gCellFrame[slot];
    [branch] if (scFrame <= SC_ELECT_FRAMES && (last & 0xc0000000u) == SC_ELECT_BIT)
    {
        const uint anchor = slot * SC_ACCUM_WORDS + SC_ACCUM_ANCHOR;
        // Use the 131072 floats immediately below SC_ANCHOR_FREE for
        // off-screen ranks. They still yield to the first camera hit.
        // Leave camera distances and negative (dirty) anchors untouched.
        const uint rank = ((last ^ SC_ELECT_BIT) >> 13u) + 1u;
        const uint score = asuint(SC_ANCHOR_FREE) - rank;
        const uint old = gAccum[anchor];
        if (old <= asuint(SC_ANCHOR_FREE) && score < old)
        {
            const uint offset = ScHitRecord(SC_RAY_MASK - (last & SC_RAY_MASK));
            gCellB[slot] = uint4(gActiveList[offset], gActiveList[offset + 1u],
                                 gActiveList[offset + 2u], gActiveList[offset + 3u]);
            gAccum[anchor] = score;
        }
        last = scFrame;
        gCellFrame[slot] = last;
    }
    const uint occupied = gCounters[SC_COUNTER_PREVIOUS + SC_COUNTER_OCCUPIED] + gCounters[SC_COUNTER_NEW];
    const uint keep = ScRetention(scMaxAge, occupied, scCapacityMask + 1u);
    if (last != 0u && scFrame - last > keep)
    {
        // Free the slot. A tombstone, not an empty slot: an empty one would end
        // the search there, and cells behind it in their chain would start anew.
        gCellKeys[slot] = SC_TOMBSTONE;
        gCellFrame[slot] = 0u;
        gCellA[slot] = uint4(0u, 0u, 0u, 0u);
        InterlockedAdd(gCounters[SC_COUNTER_EVICTED], 1u, previous);
        return;
    }
    InterlockedAdd(gCounters[SC_COUNTER_OCCUPIED], 1u, previous);
    if (scDirtyBoxCount == 0u || last == 0u)
        return;
    // Geometry moved, came or went here: keep little of the old value so the
    // cell settles again quickly.
    const float3 p = asfloat(gCellB[slot].xyz);
    [loop] for (uint i = 0u; i < scDirtyBoxCount; ++i)
    {
        const float3 lo = gDirtyBoxes[i * 3u + 0u].xyz;
        const float3 hi = gDirtyBoxes[i * 3u + 1u].xyz;
        if (all(p >= lo) && all(p <= hi))
        {
            // The anchor may lie on a surface that is gone: in doubt until a camera ray confirms or replaces it.
            const uint anchor = slot * SC_ACCUM_WORDS + SC_ACCUM_ANCHOR;
            gAccum[anchor] = asuint(-abs(asfloat(gAccum[anchor])));
            const uint4 cell = gCellA[slot];
            // A shorter history, not none: the slower the mover against the
            // cell, the more stays (SC_DIRTY_HISTORY_*).
            const float cross = 0.25f * ScCellSizeOfLevel(ScLevel(p)) / max(gDirtyBoxes[i * 3u + 0u].w, 1e-6f);
            const uint dirtyFrames = (uint)clamp(cross, (float)SC_DIRTY_HISTORY_MIN, (float)SC_DIRTY_HISTORY_MAX);
            const uint dirtyWeight = max(scMaxRaysPerCell, 1u) * dirtyFrames;
            if (cell.w > dirtyWeight)
                gCellA[slot] = uint4(cell.xyz, dirtyWeight);
            break;
        }
    }
}

#endif

#endif // SC_KERNEL_MATERIAL
