// =============================================================================
// KROM Engine - shaders/surface_cache_common.hlsl
// Radiance cache of the surface cache GI (doc/PLAN_GI.md, package 3): the
// PerFrame block, the dispatch constants and the hash grid in world space.
//
// The cache stores irradiance E (W/m^2 like the IBL irradiance cube) per cell.
// A cell is (position quantised to the cell size, level, dominant normal axis);
// the cell size doubles with each doubling of the camera distance beyond
// scLevelDistance. Open addressing with linear probing: the start slot comes
// from one hash, a second 32-bit hash (never 0 or SC_TOMBSTONE) is stored as the key.
//
// Buffers (UAV slots of the cache kernels, BufSRV slots of the overlay):
//   gCellKeys   uint  per slot, 0 = empty, SC_TOMBSTONE = freed (the search goes on)
//   gCellA      uint4 per slot: irradiance rgb (float bits), w = sample weight
//   gCellB      uint4 per slot: position xyz (float bits), w = octahedral normal
//   gCellFrame  uint  per slot: frame of the last registration (0 = new)
// =============================================================================
#ifndef KROM_SURFACE_CACHE_COMMON_HLSL
#define KROM_SURFACE_CACHE_COMMON_HLSL

#include "krom_platform.hlsl"

struct GpuLightData
{
    float4 positionWS;
    float4 directionWS;
    float4 colorIntensity;
    float4 params;
};

// Same layout as shaders/pbr_lit.ps.hlsl (FrameConstants, RenderFrameConstants.hpp).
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
    float4       featureParams[9];
};

// Dispatch constants of every cache kernel and the overlay (SurfaceCacheConstants).
cbuffer SurfaceCacheParams : register(b3)
{
    uint   scCapacityMask;    // slot count - 1 (power of two)
    uint   scFrame;           // 1-based frame counter of the cache
    uint   scRayBudget;       // rays per frame
    uint   scTlasNodeCount;
    float  scCellSize;        // cell size of level 0 (m)
    float  scLevelDistance;   // camera distance covered by level 0 (m)
    float  scRayLength;       // m, 0 = unbounded
    uint   scMaxRaysPerCell;
    uint   scViewportWidth;
    uint   scViewportHeight;
    uint   scRegisterStep;    // one registration ray per scRegisterStep^2 pixels
    uint   scDirtyBoxCount;
    uint   scMaxAge;          // frames without registration until a cell is freed
    uint   scFlags;           // SC_FLAG_*
    uint   scMaxSamples;      // sample weight cap (history length)
    uint   scMaterialCount;
    // Material kernel and overlay
    uint   scMaterialIndex;
    uint   scView;            // overlay: SurfaceCacheDebugView
    float  scOverlayAlpha;
    float  scViewScale;       // overlay: metres shown white (distance) or exposure (irradiance)
    float4 scAlbedoFactor;    // material kernel: w = 1 if an albedo texture is bound
    float4 scEmissionFactor;  // material kernel: w = 1 if an emission texture is bound
    // Final gather (surface_cache_gather.hlsl): the view of the last frame.
    float4x4 scPrevViewProj;
    float4x4 scPrevInvViewProj;
    float4 scPrevCamera;      // xyz position, w = 1 if the last frame has a history
    float4 scPrevForward;     // xyz view direction, normalised
    uint   scGatherFrame;     // frame counter of the view
    uint   scGatherMaxHistory;   // frames a pixel averages over
    float  scMaterialMetallic;    // material kernel: metallicFactor
    float  scMaterialSpecular;    // material kernel: specularFactor (0.5 = dielectric F0 0.04)
    float  scGatherMaxRayRadiance;   // final gather: bound of a ray's radiance
    float  scGatherPlaceSpacing;     // adaptive probe placement: the grid of this pass (0 = clear the lists)
    uint   scGatherProbeSpacing;     // pixels per screen probe tile (16, or 8 for the quality 'very high')
    float  scGatherPad;
    float  scFarShadowDistance;   // far shadows: shadow distance of the light (m)
    float  scFarShadowStrength;   // far shadows: shadow strength of the light
    float2 scFarShadowPad;
};

static const uint SC_FLAG_IBL        = 1u << 0;   // tIBLIrradiance is bound
static const uint SC_FLAG_SHADOW_MAP = 1u << 1;   // shadowMap holds this frame's cascades
static const bool SC_SUN_FROM_CASCADES = false;   // see ScDirectIrradiance (surface_cache_update.hlsl)
static const uint SC_FLAG_PROBES     = 1u << 2;   // tFeatureTexture holds the local probes
static const uint SC_FLAG_APPLY_HALF = 1u << 3;   // resolve for shading in half resolution
static const uint SC_FLAG_FINAL_GATHER = 1u << 4; // the image gathers (surface_cache_gather.hlsl): no walls, no display average needed

static const uint  SC_NONE        = 0xFFFFFFFFu;
static const uint  SC_MAX_PROBE   = 16u;          // linear probing steps
// A slot the age kernel freed. The search goes past it (only an empty slot ends a
// chain), so cells behind it in their chain stay found; a new cell takes it again.
static const uint  SC_TOMBSTONE   = 0xFFFFFFFFu;
// Largest level: cells of at most 8 times the smallest size (4 m with 0.5 m
// cells). Without a bound the cells doubled with the distance for ever: from
// 250 m a cell (32 m) held a whole room and the sunlit ground in front of it,
// its light was the mean of both and the room turned bright.
static const uint  SC_MAX_LEVEL   = 3u;
static const float SC_PI          = 3.14159265358979323846f;
// Fixed point of the radiance sums (uint atomics). 2^16 with dithered rounding:
// with 1024 and +0.5 a dark cell kept itself lit (E = 0.003 gave a radiance of
// 0.5/1024 per sample, rounded up to 1/1024, which is E = pi/1024 again).
// Headroom: SC_MAX_RADIANCE * 2^16 = 2^24 per sample, so at most 255 samples
// per cell and frame (the trace kernel caps the rays per cell).
static const float SC_ACCUM_SCALE = 65536.0f;
static const float SC_MAX_RADIANCE = 256.0f;      // per sample (fireflies)
// Weight of the probe/IBL start value of a new cell: 0, so the first rays of
// the cell replace it completely. With a weight it stayed in the running mean
// (4 of 100 samples = 4 % sky after 100 rays), and in an enclosed room every
// cell that came into view brought some of the sky in.
static const uint  SC_START_WEIGHT = 0u;
// History of a cell in frames of its rays. A resting cell averages over
// SC_LONG_HISTORY_FRAMES (the flicker of a resting image falls with the square
// root of it: measured in Room 2, 16 -> 64 frames halves it). A cell whose
// light changed (resolve kernel: its short mean leaves the long one by more
// than the noise) falls back to SC_SHORT_HISTORY_FRAMES and settles within
// that time.
static const uint  SC_LONG_HISTORY_FRAMES  = 256u;
static const uint  SC_SHORT_HISTORY_FRAMES = 8u;
// History left to a cell whose surroundings moved (dirty boxes), every frame
// they do: the frames the mover takes to cross a quarter of the cell, between
// SC_DIRTY_HISTORY_MIN and _MAX. Something that keeps moving holds the cells on
// and around it at that length for good. With a fixed 4 frames a slowly turning
// mask flickered all over next to bright point lights (share of pixels changing
// by 6 or more of 255: 8.4 %, 16 frames 5.5 %, 48 frames 4.2 %, no limit 4.3 %,
// of which 2.7 % are not GI); with a fixed 32 frames a character that had run
// kept a dark top and old light on its side for more than a second.
static const uint  SC_DIRTY_HISTORY_MIN = 4u;
static const uint  SC_DIRTY_HISTORY_MAX = 48u;
static const float SC_CHANGE_EVIDENCE = 10.0f;     // cumulative sum of the change detector from which the history shortens
static const uint  SC_ACCUM_WORDS = 22u;          // gAccum words per slot: 0-2 sums, 3 count, 4-5 change sums, 6 bounce value, 7 noise power,
                                                  // 8-10 display value (irradiance averaged with the neighbours), 11 anchor, 12 direct light,
                                                  // 13-15 far sums, 16-18 far irradiance, 19 far weight,
                                                  // 20 open sum, 21 open share
static const uint  SC_ACCUM_DISPLAY = 8u;
// Word 6: the irradiance the cache rays read as the next bounce (RGB9E5), a mean
// over SC_BOUNCE_FRAMES frames only. The bounces feed each other: with the long
// mean in that loop a change took one long history per bounce, and what a
// bright sealed room held of a light that had gone faded for minutes (the walls
// lit each other with their stored values). The long mean stays what is shown.
static const uint  SC_ACCUM_BOUNCE = 6u;
static const uint  SC_BOUNCE_FRAMES = 2u;
// Word 11: squared distance of the cell's anchor (position in cellB) to the
// centre of the cell, SC_ANCHOR_FREE while any camera ray may replace it.
static const uint  SC_ACCUM_ANCHOR = 11u;
static const float SC_ANCHOR_FREE = 1e30f;
// Word 12: the direct irradiance of the cell's surface (RGB9E5; 0: not known
// yet), set by the resolve kernel from occlusion rays to every light. Rays
// that hit the cell (cache rays, the final gather) take it as the direct light
// of their hit. One shadow ray of their own to one light picked at random was
// the noisiest part of a ray: next to a bright lamp a cell saw that lamp's
// light on a neighbouring surface in a few of its rays only, many times over.
static const uint  SC_ACCUM_DIRECT = 12u;
// Words 13 to 15 and 16 to 18: the far part of the cell's irradiance, this
// frame's sums and the long mean (float). It is what the cell's rays bring in
// from beyond the near radius, and of closer hits what is too bright for a
// single ray (ScNearShare; a ray that hits nothing counts in full). The final gather takes it for a pixel as it is: light from
// far away changes little within a cell, and the cell knows it from thousands
// of rays. What is closer the pixel gathers itself with a short ray (the crate
// next to it, the corner it lies in), where a cell's single point of view is
// wrong. One full-length ray per pixel instead showed every small bright spot
// in the room (the floor under a lamp) as sparks on all walls.
static const uint  SC_ACCUM_FAR_SUM = 13u;
static const uint  SC_ACCUM_FAR = 16u;
// Word 19: sample weight of the far part, like the cell's own (gCellA.w) but
// not shortened where something moved (dirty boxes). What moves next to a cell
// is closer than the near radius and no part of its far field; with the
// shortened history the far field of every cell around a walking character
// was a mean of a few frames, and the image (which takes it as it is) showed
// that as restless patches following the character.
static const uint  SC_ACCUM_FAR_WEIGHT = 19u;
// Words 20 and 21: the open share of the cell, this frame's sum (fixed point,
// SC_OPEN_SCALE) and the long mean (float): the share of the cell's rays that
// nothing close by stopped (the mean of ScFarWeight; a ray that hits nothing
// counts 1). The far part divided by it is the light from far away per open
// direction. That is what a pixel takes, times the share of its own short rays
// that stay free. Taken as it is, the far part carried the shadow of whatever
// stood next to the cell's anchor to every pixel of the cell: a cell whose
// anchor lay under a character was dark, around its feet and for seconds after
// it had walked on.
static const uint  SC_ACCUM_OPEN_SUM = 20u;
static const uint  SC_ACCUM_OPEN = 21u;
static const float SC_OPEN_SCALE = 256.0f;
// The near radius in cells of level 0, for cells of every level. With the
// radius growing with the cell (2 m for the 1 m cells from 8 m on) the short
// rays of a far wall reached the bright floor under a lamp a metre from it and
// the wall sparkled; that light belongs to the cells, which know it well.
static const float SC_NEAR_CELLS = 2.0f;
// Points per cell and frame. With 2 the ceiling over a sunlit floor (car)
// flickered: the gather rays read the cells on the edge of the sunlit patch.
// 4 halved that part (8 gave no more); about 0.13 ms more in the resolve
// pass (Debug, Vulkan, GTX 1660).
static const uint  SC_DIRECT_POINTS = 4u;
static const uint  SC_DIRECT_FRAMES = 4u;         // frames the stored value averages over
static const float SC_MAX_DIRECT = 4096.0f;
// Geometry moved, came or went around the cell (the age kernel): its anchor may
// lie on a surface that is gone, in the air or inside what stands there now.
// The distance is then stored negative: the anchor is in doubt. Until a camera
// ray finds the surface still there (it then stays where it is) or sets a new
// one, nobody may conclude anything from the position (no wall towards it, no
// neighbour average with it). A character that walked left such cells behind;
// the lines from the cells on its surface to them ended in the character
// itself, and the walls taken from that cut its faces into hard blocks until
// the cells behind it aged out.
// Not simply SC_ANCHOR_FREE: on something that keeps moving (a turning mesh, a
// bobbing pickup and the floor under it) every frame's jittered hit then became
// the anchor, the weights jumped with it and the surface flickered.
bool ScAnchorInDoubt(float stored)
{
    return stored < 0.0f;
}
// Sample weight from which a cell counts in full, in the display average and in
// the resolve for shading.
static const float SC_CONFIDENT_SAMPLES = 1024.0f;

uint ScPcg(uint v)
{
    const uint state = v * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float ScRandom(inout uint seed)
{
    seed = ScPcg(seed);
    return (seed & 0xFFFFFFu) / 16777216.0f;
}

// RGB9E5: three 9-bit mantissas with one 5-bit exponent, values >= 0.
uint ScPackRgb9e5(float3 c)
{
    c = clamp(c, 0.0f, 65408.0f);
    const float largest = max(max(c.r, c.g), c.b);
    float exponent = max(-16.0f, floor(log2(max(largest, 1e-30f)))) + 1.0f + 15.0f;
    float scale = exp2(exponent - 15.0f - 9.0f);
    if (floor(largest / scale + 0.5f) >= 512.0f)
    {
        exponent += 1.0f;
        scale *= 2.0f;
    }
    const uint3 m = (uint3)floor(c / scale + 0.5f);
    return m.r | (m.g << 9u) | (m.b << 18u) | ((uint)exponent << 27u);
}

float3 ScUnpackRgb9e5(uint v)
{
    const float scale = exp2((float)(v >> 27u) - 15.0f - 9.0f);
    return float3((float)(v & 511u), (float)((v >> 9u) & 511u), (float)((v >> 18u) & 511u)) * scale;
}

// gCellB.w: the octahedral normal in the low 16 bits (2 x 8, about half a
// degree), above it the walls of the cell: 4 bits per in-plane neighbour
// i = 0..3 (in-plane axis (normal axis + 1 + (i >> 1)) % 3, towards - for an
// even i, towards + for an odd one). 0: the line from this cell's anchor to
// that neighbour's is free. Otherwise something stands between them, at the
// coordinate ScWallDecode along that axis inside this cell (0..1). The resolve
// kernel sets them; the resolve for shading takes from beyond a wall nothing
// for a pixel in front of it. Without that a cell behind a wall on the same
// plane (the outer part of a wall that runs past a room, lit by the sky) put
// its light into the corner of the room.
static const uint SC_NORMAL_MASK = 0x0000FFFFu;
static const uint SC_WALL_SHIFT  = 16u;
static const uint SC_WALL_MASK   = 0xFFFF0000u;

// towardsPlus: the neighbour lies towards +. The coordinate is rounded away
// from the anchor, so a pixel just in front of the wall stays in front of it.
uint ScWallEncode(float coordinate, bool towardsPlus)
{
    const float c = saturate(coordinate) * 14.0f;
    return 1u + (uint)(towardsPlus ? ceil(c) : floor(c));
}

float ScWallDecode(uint wall)
{
    return (float)(wall - 1u) / 14.0f;
}

uint ScOctEncode(float3 n)
{
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6f);
    float2 e = n.z >= 0.0f ? n.xy : (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    const uint2 q = (uint2)round(saturate(e * 0.5f + 0.5f) * 255.0f);
    return q.x | (q.y << 8u);
}

float3 ScOctDecode(uint packed)
{
    const float2 e = float2(packed & 0xFFu, (packed >> 8u) & 0xFFu) / 255.0f * 2.0f - 1.0f;
    float3 n = float3(e, 1.0f - abs(e.x) - abs(e.y));
    if (n.z < 0.0f)
        n.xy = (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    return normalize(n);
}

float3 ScCosineDirection(float3 n, inout uint seed)
{
    const float u1 = ScRandom(seed);
    const float u2 = ScRandom(seed);
    const float r = sqrt(u1);
    const float phi = 6.28318530718f * u2;
    const float3 t = normalize(abs(n.x) > 0.5f ? cross(n, float3(0.0f, 1.0f, 0.0f)) : cross(n, float3(1.0f, 0.0f, 0.0f)));
    const float3 b = cross(n, t);
    return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(0.0f, 1.0f - u1)));
}

// Level of the cell at p: 0 up to scLevelDistance from the camera, then one
// level per doubling of the distance.
uint ScLevel(float3 p)
{
    const float d = length(p - cameraPositionWS.xyz) / max(scLevelDistance, 1e-3f);
    return d <= 1.0f ? 0u : min((uint)floor(log2(d)) + 1u, SC_MAX_LEVEL);
}

float ScCellSizeOfLevel(uint level)
{
    return scCellSize * exp2((float)level);
}

// The levels meet on spheres around the camera. Shown as they are, the step in
// cell size there was an arc on every wall that moved with the camera. So over
// the outer SC_LEVEL_BLEND of a level's radius the next level exists as well
// (the register kernel keeps both alive) and the resolve for shading fades
// from one to the other.
static const float SC_LEVEL_BLEND = 0.25f;

// Weight of level + 1 at p, for the level ScLevel(p): 0 up to the band, 1 at
// the outer radius of the level.
float ScNextLevelWeight(float3 p, uint level)
{
    if (level >= SC_MAX_LEVEL)
        return 0.0f;
    const float outer = max(scLevelDistance, 1e-3f) * exp2((float)level);
    const float d = length(p - cameraPositionWS.xyz) / outer;
    const float t = saturate((d - (1.0f - SC_LEVEL_BLEND)) / SC_LEVEL_BLEND);
    return t * t * (3.0f - 2.0f * t);
}

float ScNearRadius()
{
    return SC_NEAR_CELLS * scCellSize;
}

// Share of a hit at distance t that belongs to the far part of a cell: 0 up to
// half the near radius, 1 from the near radius on. The final gather counts the
// rest (1 - this) of its own short ray.
float ScFarWeight(float t)
{
    const float radius = ScNearRadius();
    const float x = saturate((t - 0.5f * radius) / (0.5f * radius));
    return x * x * (3.0f - 2.0f * x);
}

// Share of a hit (distance t, radiance seen there) that the final gather takes
// from its own short ray; the rest belongs to the far part of the cell. Beyond
// the near radius nothing. And of a hit that is much brighter than the cell's
// surroundings on average (SC_NEAR_CAP times the mean radiance the cell
// receives) only that much: a small bright thing next to a wall (a glowing
// pickup, the floor right under a lamp) is hit by a pixel's rays once in a
// while and showed as sparks; the cell knows it from thousands of rays. Both
// sides use the irradiance of the same cell, so nothing counts twice.
static const float SC_NEAR_CAP = 4.0f;

float ScNearShare(float t, float3 radiance, float3 cellIrradiance)
{
    const float3 luma = float3(0.2126f, 0.7152f, 0.0722f);
    const float cap = SC_NEAR_CAP * dot(cellIrradiance, luma) * (1.0f / SC_PI);
    const float lum = dot(radiance, luma);
    return (1.0f - ScFarWeight(t)) * (lum > cap ? cap / max(lum, 1e-9f) : 1.0f);
}

// Squared distance of p to the centre of its cell of a level.
float ScAnchorDistance(float3 p, uint level)
{
    const float size = ScCellSizeOfLevel(level);
    const float3 d = p - (floor(p / size) + 0.5f) * size;
    return dot(d, d);
}

// Dominant axis of the normal with sign: 0..5.
uint ScNormalBucket(float3 n)
{
    const float3 a = abs(n);
    if (a.x >= a.y && a.x >= a.z)
        return n.x >= 0.0f ? 0u : 1u;
    if (a.y >= a.z)
        return n.y >= 0.0f ? 2u : 3u;
    return n.z >= 0.0f ? 4u : 5u;
}

struct ScKey
{
    uint start;   // first slot (before masking)
    uint key;     // stored key, never 0
};

// Key of the cell q (integer cell coordinate) of a level and normal bucket.
// The resolve of package 4 uses it for the neighbours of a pixel's cell.
ScKey ScMakeKeyAt(int3 q, uint level, uint bucket)
{
    const uint tag = level * 8u + bucket;
    ScKey k;
    k.start = ScPcg(asuint(q.x) + ScPcg(asuint(q.y) + ScPcg(asuint(q.z) + ScPcg(tag))));
    uint h = ScPcg(tag ^ 0x68E31DA4u);
    h = ScPcg(h ^ asuint(q.z) * 0x1B873593u);
    h = ScPcg(h ^ asuint(q.y) * 0xCC9E2D51u);
    h = ScPcg(h ^ asuint(q.x) * 0x85EBCA6Bu);
    k.key = clamp(h, 1u, SC_TOMBSTONE - 1u);
    return k;
}

// Cell coordinate of a surface point for a normal bucket: of the point a
// quarter of a cell in front of the surface along the bucket's axis. A surface
// that lies on a cell boundary (a wall at x = -8 with 0.5 m cells) otherwise
// has its points on either side of it by rounding: its cells came in two
// layers that shared the registrations, and a lookup from a position with
// another rounding (the depth buffer) found the poorer one or none.
int3 ScCellOf(float3 p, uint bucket, float size)
{
    const float lift = ((bucket & 1u) != 0u ? -0.25f : 0.25f) * size;
    const uint axis = bucket / 2u;
    p += float3(axis == 0u ? lift : 0.0f, axis == 1u ? lift : 0.0f, axis == 2u ? lift : 0.0f);
    return (int3)floor(p / size);
}

ScKey ScMakeKey(float3 p, float3 n)
{
    const uint level = ScLevel(p);
    const uint bucket = ScNormalBucket(n);
    return ScMakeKeyAt(ScCellOf(p, bucket, ScCellSizeOfLevel(level)), level, bucket);
}

// Slot of an existing cell or SC_NONE. Works on RW and read-only key buffers.
#define SC_DEFINE_FIND(NAME, KEYS)                                                     \
uint NAME(ScKey k)                                                                     \
{                                                                                      \
    [loop] for (uint i = 0u; i < SC_MAX_PROBE; ++i)                                    \
    {                                                                                  \
        const uint slot = (k.start + i) & scCapacityMask;                              \
        const uint stored = KEYS[slot];                                                \
        if (stored == k.key)                                                           \
            return slot;                                                               \
        if (stored == 0u)                                                              \
            return SC_NONE;                                                            \
    }                                                                                  \
    return SC_NONE;                                                                    \
}

// --- Far field: local probes, then IBL or the ambient colour ----------------

#if defined(SC_WITH_ENVIRONMENT)

TextureCube       tIBLIrradiance  : register(t5);
Texture2D<float4> tFeatureTexture : register(t19);
SamplerState      sClamp          : register(s1);

#define scProbeCount (asuint(featureParams[1].x))

float4 ScProbeTexel(uint probe, uint texel)
{
    return tFeatureTexture.Load(int3(int(texel), int(probe), 0));
}

float3 ScProbeIrradianceSH(uint probe, float3 n)
{
    const float basis[9] = {
        0.282095f,
        0.488603f * n.y, 0.488603f * n.z, 0.488603f * n.x,
        1.092548f * n.x * n.y, 1.092548f * n.y * n.z,
        0.315392f * (3.0f * n.z * n.z - 1.0f),
        1.092548f * n.x * n.z, 0.546274f * (n.x * n.x - n.y * n.y)
    };
    float3 e = float3(0.0f, 0.0f, 0.0f);
    [unroll] for (uint k = 0u; k < 9u; ++k)
        e += ScProbeTexel(probe, 6u + k).rgb * basis[k];
    return max(e, 0.0f);
}

// Irradiance of a surface at p facing n without the cache: the local probes
// blended as in EvaluateLocalProbes (pbr_local_probe.hlsl), the rest from the
// IBL irradiance cube, or the ambient colour without IBL (pbr_lit: albedo *
// ambient, so E = pi * ambient). Start value of new cells and the far field
// of rays that leave the scene or end at scRayLength.
// withGlobal false: the local probes only. For a ray that ended at scRayLength
// with geometry still ahead of it: it has not left the scene, so the sky (IBL,
// ambient colour) must not count (an enclosed room larger than the ray length
// would fill with sky light).
float3 ScFarFieldIrradiance(float3 p, float3 n, bool withGlobal)
{
    float3 global = float3(0.0f, 0.0f, 0.0f);
    if (withGlobal)
    {
        global = ambientColor.rgb * ambientColor.a * SC_PI;
        if ((scFlags & SC_FLAG_IBL) != 0u)
            global = tIBLIrradiance.SampleLevel(sClamp, n, 0.0f).rgb;
    }
    if ((scFlags & SC_FLAG_PROBES) == 0u)
        return global;
    float3 probes = float3(0.0f, 0.0f, 0.0f);
    float remaining = 1.0f;
    uint used = 0u;
    [loop] for (uint i = 0u; i < scProbeCount && i < 64u; ++i)
    {
        const float4 r0 = ScProbeTexel(i, 0u);
        const float4 r1 = ScProbeTexel(i, 1u);
        const float4 r2 = ScProbeTexel(i, 2u);
        const float4 eb = ScProbeTexel(i, 3u);
        const float3 pl = float3(dot(r0.xyz, p) + r0.w, dot(r1.xyz, p) + r1.w, dot(r2.xyz, p) + r2.w);
        const float3 d = eb.xyz - abs(pl);
        const float inside = min(d.x, min(d.y, d.z));
        if (inside <= 0.0f)
            continue;
        float w = saturate(inside / eb.w);
        w = w * w * (3.0f - 2.0f * w);
        const float share = w * remaining;
        probes += ScProbeIrradianceSH(i, n) * (ScProbeTexel(i, 4u).w * share);
        remaining *= (1.0f - w);
        if (++used >= 2u || remaining < 0.01f)
            break;
    }
    return probes + global * remaining;
}

float3 ScFarFieldIrradiance(float3 p, float3 n)
{
    return ScFarFieldIrradiance(p, n, true);
}

#endif // SC_WITH_ENVIRONMENT

#endif // KROM_SURFACE_CACHE_COMMON_HLSL
