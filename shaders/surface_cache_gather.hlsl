// =============================================================================
// KROM Engine - shaders/surface_cache_gather.hlsl
// Final gather of the surface cache GI (doc/PLAN_GI.md, package 5): the indirect
// diffuse light of the image, gathered through screen probes instead of read
// from the cache at the pixel itself.
//
// Read at the visible point, every weakness of a cell showed in the image: its
// edges, the cuts where a wall parts two cells, cells a mover left behind, and
// the noise of single cells next to a bright lamp. Now the image traces rays
// of its own and reads the cache only where they hit: what a cell gets wrong is
// one of many hits and averages out.
//
// One ray per pixel every 16 frames (the first version) was calm only after a
// long history: on a mover, behind it and on everything new in the image it was
// raw noise. The screen probes follow Lumen's layout (UE 5.3,
// LumenScreenProbeGather / LumenScreenProbeTracingCommon): one probe per tile
// of 16 x 16 pixels (r.Lumen.ScreenProbeGather.DownsampleFactor), its pixel
// jittered over 8 frames, 8 x 8 directions over the whole sphere
// (equal-area octahedral map, TracingOctahedronResolution 8): the ray count of
// one per 2 x 2 pixels. Every pixel interpolates the 4 probes around it and
// evaluates their SH3 with its own normal.
//
// The probes keep the light of each of their rays (one direction each) and
// filter it per direction over the probes around them before they sum it up, as
// Lumen does (UE 5.3, LumenScreenProbeFiltering.usf): a bright place that only
// some of a probe's rays meet is met in the same direction by the neighbours or
// not, and their mean is smooth. Summed up first and smoothed afterwards (the
// version before), every bright ray left a blotch the size of the smoothing.
//
// The passes, the includer defines exactly one:
//
//   SC_GATHER_PLACE     compute (Lumen: ScreenProbeAdaptivePlacementCS), run with
//                       a spacing of 0 (clears the lists), 8 and 4 pixels: where
//                       a pixel on that grid gets (almost) no weight from the
//                       probes there are, an adaptive probe is placed. They follow
//                       the uniform probes in every probe target (extra rows).
//   SC_GATHER_GENERATE  compute, one group per probe (Lumen:
//                       ScreenProbeGenerateRaysCS, structured importance
//                       sampling). PDF of each of the 8 x 8 directions = BRDF
//                       (cosine to the probe's normal) x incoming light (the
//                       probes of the last frame at this place); directions
//                       below SC_PROBE_MIN_PDF_TO_TRACE give their rays to the
//                       directions with the highest PDF, each split in 4.
//                       Out: gRayInfo, per ray its texel and level.
//   SC_GATHER_RAYS      SC_PROBE_RAYS_SIDE^2 texels per probe, one ray each in
//                       the direction gRayInfo gives (full length). Radiance at
//                       the hit: emission + albedo / pi * (direct + indirect
//                       light of the hit cell). Out: rgb = radiance, a = hit
//                       distance (SC_PROBE_NO_HIT without a hit, -1 for a probe
//                       on the sky, -2 for a direction below the probe's plane).
//   SC_GATHER_COMPOSITE the rays back into the 8 x 8 directions (Lumen:
//                       ScreenProbeCompositeTracesWithScatterCS): a split
//                       direction is the sum of its 4 rays with weight 1/4.
//                       Out: as the ray pass.
//   SC_GATHER_RAY_FILTER  the same texels, run SC_GATHER_RAY_FILTER_PASSES times.
//                       The mean of the texel and the texels of the same
//                       direction of the 3 x 3 probes around that lie on its
//                       surface and whose hit it sees in about the same
//                       direction (SC_PROBE_FILTER_MAX_ANGLE: keeps contact
//                       shadows). Out: as the ray pass.
//   SC_GATHER_PROBE_INTEGRATE  3 x 3 texels per probe: the SH3 of the probe's
//                       radiance (Lumen: ScreenProbeConvertToIrradianceCS).
//                       Out: rgb = one coefficient, a = view depth and normal.
//   SC_GATHER_TEMPORAL  full resolution. The 4 probes around the pixel that lie
//                       on its surface (SH3 evaluated with the pixel's normal),
//                       blended into the history found at the
//                       pixel's position in the last frame (reprojected with
//                       last frame's view projection; taken only where it lies on
//                       the pixel's surface).
//                       Out: rgb = irradiance, a = view depth and history length;
//                       second target: the same over SC_GATHER_FAST_FRAMES only.
//   SC_GATHER_FILTER    full resolution. Averages with the neighbours on the
//                       same surface and holds the result near the fast
//                       history (ScGatherClampToFast); it is next frame's history.
//   SC_GATHER_OUTPUT    full resolution. The texture the PBR shaders read
//                       (TexSlots::GlobalIllumination, shaders/pbr_gi.hlsl).
//
// No motion vectors: a pixel on something that moved finds another surface at
// its old place; the probes on the mover give it fresh light every frame.
// =============================================================================

#if defined(SC_GATHER_RAYS)
#define SC_GATHER_TRACES 1
#define SC_WITH_ENVIRONMENT 1
#include "scene_bvh_trace.hlsl"
#endif
#include "surface_cache_common.hlsl"
#if defined(SC_GATHER_TRACES)
#include "surface_cache_lighting.hlsl"
#endif
#include "gi_texel.hlsl"

#ifdef SC_APPLY_MSAA
Texture2DMS<float> tGatherDepth : register(t8);
#else
Texture2D<float>   tGatherDepth : register(t8);
#endif

static int2 gDepthSize;

bool ScGatherCameraRests()
{
    return scPrevCamera.w > 0.5f &&
        all(abs(cameraPositionWS.xyz - scPrevCamera.xyz) < 1e-4f) &&
        all(abs(normalize(cameraForwardWS.xyz) - scPrevForward.xyz) < 1e-4f);
}

void ScGatherInit()
{
#ifdef SC_APPLY_MSAA
    uint w, h, samples;
    tGatherDepth.GetDimensions(w, h, samples);
#else
    uint w, h;
    tGatherDepth.GetDimensions(w, h);
#endif
    gDepthSize = int2(w, h);
}

float ScGatherLoadDepth(int2 pixel)
{
    const int2 p = clamp(pixel, int2(0, 0), gDepthSize - 1);
#ifdef SC_APPLY_MSAA
    return tGatherDepth.Load(p, 0);
#else
    return tGatherDepth.Load(int3(p, 0));
#endif
}

float3 ScGatherWorldPosition(int2 pixel, float depth)
{
    const float2 uv = (float2(pixel) + 0.5f) / float2(gDepthSize);
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    const float4 h = mul(invViewProjMatrix, float4(ndc, depth, 1.0f));
    return h.xyz / h.w;
}

// Hardware depth is affine across a projected plane. At a floor/wall
// junction the closest depth may belong to the other plane. Prefer the
// side whose two depths extrapolate back to this pixel. With only one
// valid neighbour per side (thin surfaces / screen edges), use its step.
float3 ScGatherTangent(int2 pixel, int2 axis, float depth, float3 P)
{
    const float l = ScGatherLoadDepth(pixel - axis);
    const float r = ScGatherLoadDepth(pixel + axis);
    const float ll = ScGatherLoadDepth(pixel - 2 * axis);
    const float rr = ScGatherLoadDepth(pixel + 2 * axis);
    const bool left = all(pixel >= axis) && l > 0.0f;
    const bool right = all(pixel + axis < gDepthSize) && r > 0.0f;
    if (!left && !right)
        return float3(0.0f, 0.0f, 0.0f);
    const float dl = abs(l - depth);
    const float dr = abs(r - depth);
    const float el = ll > 0.0f && all(pixel >= 2 * axis) ? min(dl, abs((l - ll) + (l - depth))) : dl;
    const float er = rr > 0.0f && all(pixel + 2 * axis < gDepthSize) ? min(dr, abs((r - rr) + (r - depth))) : dr;
    const bool forward = !left || (right && er < el);
    const int2 tap = forward ? pixel + axis : pixel - axis;
    const float3 offset = ScGatherWorldPosition(tap, forward ? r : l) - P;
    return forward ? offset : -offset;
}

float3 ScGatherNormal(int2 pixel, float depth, float3 P)
{
    const float3 toCamera = cameraPositionWS.xyz - P;
    const float3 viewDir = normalize(toCamera);
    const float3 dx = ScGatherTangent(pixel, int2(1, 0), depth, P);
    const float3 dy = ScGatherTangent(pixel, int2(0, 1), depth, P);
    float3 n = cross(dx, dy);
    const float len = length(n);
    n = len > 1e-12f ? n / len : viewDir;
    return dot(n, toCamera) < 0.0f ? -n : n;
}

float ScGatherViewDepth(float3 P)
{
    return max(dot(P - cameraPositionWS.xyz, normalize(cameraForwardWS.xyz)), 1e-4f);
}

// World position of a pixel of this frame from its linear view depth.
float3 ScGatherPositionFromViewDepth(int2 pixel, float viewDepth)
{
    const float3 ray = normalize(ScGatherWorldPosition(pixel, 0.5f) - cameraPositionWS.xyz);
    return cameraPositionWS.xyz + ray * (viewDepth / max(dot(ray, normalize(cameraForwardWS.xyz)), 1e-4f));
}

// The same for a pixel of the last frame (its camera and view projection).
float3 ScGatherPreviousPosition(int2 pixel, float viewDepth)
{
    const float2 uv = (float2(pixel) + 0.5f) / float2(gDepthSize);
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    const float4 h = mul(scPrevInvViewProj, float4(ndc, 0.5f, 1.0f));
    const float3 ray = normalize(h.xyz / h.w - scPrevCamera.xyz);
    return scPrevCamera.xyz + ray * (viewDepth / max(dot(ray, scPrevForward.xyz), 1e-4f));
}

// How far off the pixel's tangent plane another point may lie and still count
// as the same surface (m).
float ScGatherPlaneTolerance(float viewDepth)
{
    return 0.01f + 0.01f * viewDepth;
}

// Alpha of the history: the linear view depth (16 bit, logarithmic, steps of
// 0.02 %) and the history length in frames (0..63) in one whole number; 0 for
// the sky.
static const float SC_GATHER_DEPTH_MIN_LOG2 = -7.0f;            // 0.0078 m
static const float SC_GATHER_DEPTH_STEPS_PER_OCTAVE = 3120.0f;   // 65535 steps over 21 octaves

// Screen probes as Lumen places them: one per tile of SC_PROBE_SPACING^2
// pixels with SC_PROBE_RAYS_SIDE^2 directions, 64 rays per 256 pixels (the ray
// count of one per 2 x 2 pixels; GTX 1660, Vulkan, Room 2, 1181 x 720: 1.5 ms
// for the trace pass with full-length rays). The spacing is a setting, as
// r.Lumen.ScreenProbeGather.DownsampleFactor is (16 for High and Epic, 8 for
// Cinematic): 8 has 4 times the probes and rays.
// Anything but 8 counts as 16 (an editor built before the setting sends 0).
#define SC_PROBE_SPACING (scGatherProbeSpacing == 8u ? 8 : 16)
static const int SC_PROBE_RAYS_SIDE = 8;
static const uint SC_PROBE_RAYS = 64u;
// SH3 of a probe: 9 coefficients in 3 x 3 texels.
static const int SC_PROBE_SH_SIDE = 3;

// The pixel of its tile a probe sits on this frame (the same for all probes):
// Lumen's GetScreenTileJitter, Hammersley over 8 frames.
uint ScGatherReverse3(uint v)
{
    return ((v & 1u) << 2u) | (v & 2u) | ((v >> 2u) & 1u);
}

int2 ScProbeOffsetOf(uint frame)
{
    const uint k = frame & 7u;
    const uint step = (uint)SC_PROBE_SPACING / 8u;
    return int2(k * step, ScGatherReverse3(k) * step);
}

int2 ScProbeOffset()
{
    return ScProbeOffsetOf(scGatherFrame);
}

// The jitter can put the first pixel just before probe zero. Clamp before
// unsigned division so this still selects the first tile.
int2 ScProbeTile(int2 fromProbes)
{
    return int2(uint2(max(fromProbes, int2(0, 0))) / (uint)SC_PROBE_SPACING);
}

// Uniform probes of the image (one per tile) and the rows of adaptive probes
// below them in every probe target: at most half as many adaptive probes as
// uniform ones (r.Lumen.ScreenProbeGather.AdaptiveProbeAllocationFraction 0.5).
int2 ScUniformProbes()
{
    return ScProbeTile(gDepthSize + SC_PROBE_SPACING - 1);
}

uint ScAdaptiveCapacity()
{
    const int2 uniformProbes = ScUniformProbes();
    return (uint)uniformProbes.x * (((uint)uniformProbes.y + 1u) / 2u);
}

// Adaptive probes per tile at most (r.Lumen.ScreenProbeGather.AdaptiveProbeMinDownsampleFactor 4:
// 3 at the spacing of 8 and 12 at 4 within a tile of 16 x 16).
static const uint SC_PROBE_ADAPTIVE_PER_TILE = 16u;

// The adaptive probes: [0] their count, [1 + i] the pixel of probe i (x | y << 16).
// The lists per tile: [tile] count, [tiles * (1 + k) + tile] adaptive probe k.
#if defined(SC_GATHER_PLACE)
RWStructuredBuffer<uint> gGatherAdaptiveRW  : register(u0);
RWStructuredBuffer<uint> gGatherTileListsRW : register(u1);
uint ScAdaptiveData(uint i) { return gGatherAdaptiveRW[i]; }
uint ScTileListData(uint i) { return gGatherTileListsRW[i]; }
#elif !defined(SC_GATHER_OUTPUT) && !defined(SC_GATHER_FILTER) && !defined(SC_GATHER_COMPOSITE)
KROM_BUFFER_SRV(StructuredBuffer<uint>, gGatherAdaptive,  6);
KROM_BUFFER_SRV(StructuredBuffer<uint>, gGatherTileLists, 7);
uint ScAdaptiveData(uint i) { return gGatherAdaptive[i]; }
uint ScTileListData(uint i) { return gGatherTileLists[i]; }
#else
uint ScAdaptiveData(uint i) { return 0u; }
uint ScTileListData(uint i) { return 0u; }
#endif

// Atlas coordinate of adaptive probe i.
int2 ScAdaptiveProbeAtlas(uint i)
{
    const int2 uniformProbes = ScUniformProbes();
    return int2((int)(i % (uint)uniformProbes.x), uniformProbes.y + (int)(i / (uint)uniformProbes.x));
}

// The pixel of a probe (uniform or adaptive); false for an unused adaptive slot.
bool ScProbePixelOf(int2 probe, out int2 pixel)
{
    const int2 uniformProbes = ScUniformProbes();
    if (probe.y < uniformProbes.y)
    {
        pixel = min(probe * SC_PROBE_SPACING + ScProbeOffset(), gDepthSize - 1);
        return true;
    }
    const uint index = (uint)((probe.y - uniformProbes.y) * uniformProbes.x + probe.x);
    pixel = int2(0, 0);
    if (index >= min(ScAdaptiveData(0u), ScAdaptiveCapacity()))
        return false;
    const uint v = ScAdaptiveData(1u + index);
    pixel = int2((int)(v & 0xFFFFu), (int)(v >> 16u));
    return true;
}

int2 ScProbePixel(int2 probe)
{
    int2 pixel;
    ScProbePixelOf(probe, pixel);
    return pixel;
}

// Equal-area mapping of [0, 1]^2 onto the sphere (Lumen: MonteCarlo.ush
// EquiAreaSphericalMapping, Clarberg 2008).
float3 ScEquiAreaDirection(float2 uv)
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

// Real SH3 basis (Sloan's order) for a unit direction.
void ScSh3Basis(float3 v, out float b[9])
{
    b[0] = 0.282095f;
    b[1] = 0.488603f * v.y;
    b[2] = 0.488603f * v.z;
    b[3] = 0.488603f * v.x;
    b[4] = 1.092548f * v.x * v.y;
    b[5] = 1.092548f * v.y * v.z;
    b[6] = 0.315392f * (3.0f * v.z * v.z - 1.0f);
    b[7] = 1.092548f * v.x * v.z;
    b[8] = 0.546274f * (v.x * v.x - v.y * v.y);
}

// Alpha of a probe: the view depth as in the history (16 bit) and its normal
// (octahedral, 4 bit per axis) in one whole number below 2^24; 0 for the sky.
float ScProbeEncode(float viewDepth, float3 n)
{
    const float depthCode = clamp(floor((log2(max(viewDepth, 1e-6f)) - SC_GATHER_DEPTH_MIN_LOG2) *
                                        SC_GATHER_DEPTH_STEPS_PER_OCTAVE + 0.5f), 0.0f, 65535.0f);
    const float3 a = n / (abs(n.x) + abs(n.y) + abs(n.z));
    float2 o = a.xy;
    if (a.z < 0.0f)
        o = (1.0f - abs(a.yx)) * float2(a.x >= 0.0f ? 1.0f : -1.0f, a.y >= 0.0f ? 1.0f : -1.0f);
    const float2 q = clamp(floor((o * 0.5f + 0.5f) * 15.0f + 0.5f), 0.0f, 15.0f);
    return 1.0f + depthCode + 65536.0f * (q.x + 16.0f * q.y);
}

void ScProbeDecode(float alpha, out float viewDepth, out float3 n)
{
    const uint code = (uint)(alpha + 0.5f) - 1u;
    viewDepth = exp2((float)(code & 65535u) / SC_GATHER_DEPTH_STEPS_PER_OCTAVE + SC_GATHER_DEPTH_MIN_LOG2);
    const uint q = code >> 16u;
    const float2 o = float2((float)(q & 15u), (float)(q >> 4u)) / 15.0f * 2.0f - 1.0f;
    float3 v = float3(o.x, o.y, 1.0f - abs(o.x) - abs(o.y));
    if (v.z < 0.0f)
        v.xy = (1.0f - abs(v.yx)) * float2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f);
    n = normalize(v);
}

// Frames of the fast history and the width of the range it allows the slow one,
// in standard deviations of the fast history around the pixel. Room 2, white
// wall, crate at 1 m/s: delay of the light 0.57 -> 0.38 s (0.2 s of both is the
// measurement), flicker while moving unchanged, at rest 0.07 -> 0.10 of 255;
// lamp off: half dark after 0.8 instead of 1.7 s. Taking the local gradient out
// of the deviation was hardly faster and flickered 3 times as much at rest.
static const float SC_GATHER_FAST_FRAMES = 6.0f;
// The narrow range holds only where the probes' rays hit something that moves
// (from a share of SC_GATHER_CLAMP_MOVING of the rays on). Everywhere else a
// moving camera made the fast history leave it all the time and the wall
// flicker. Narrow everywhere -> this, second difference from frame to frame of
// points on the wall: turning 0.17 -> 0.09, walking 0.21 -> 0.15 of 255; delay
// behind the crate unchanged; price: lamp off, half dark after 1.1 instead of
// 0.7 s (no clamp at all: 1.2 s, and a longer delay behind the crate).
static const float SC_GATHER_CLAMP_SIGMA = 1.0f;
static const float SC_GATHER_CLAMP_SIGMA_STILL = 3.0f;
static const float SC_GATHER_CLAMP_MOVING = 0.05f;
static const int   SC_GATHER_CLAMP_STEP  = 12;   // pixels between the taps: about one probe each

float ScGatherEncode(float viewDepth, float historyLength)
{
    const float depthCode = clamp(floor((log2(max(viewDepth, 1e-6f)) - SC_GATHER_DEPTH_MIN_LOG2) *
                                        SC_GATHER_DEPTH_STEPS_PER_OCTAVE + 0.5f), 0.0f, 65535.0f);
    return 1.0f + depthCode + 65536.0f * clamp(floor(historyLength + 0.5f), 0.0f, 63.0f);
}

void ScGatherDecode(float alpha, out float viewDepth, out float historyLength)
{
    const uint code = (uint)(alpha + 0.5f) - 1u;
    viewDepth = exp2((float)(code & 65535u) / SC_GATHER_DEPTH_STEPS_PER_OCTAVE + SC_GATHER_DEPTH_MIN_LOG2);
    historyLength = (float)(code >> 16u);
}

// The probe of a probe texel: its pixel, position, normal, view depth and
// the point its rays start from. False for the sky.
bool ScProbeSurface(int2 probe, out int2 pixel, out float3 P, out float3 n, out float viewDepth, out float3 o)
{
    P = float3(0.0f, 0.0f, 0.0f);
    n = float3(0.0f, 0.0f, 1.0f);
    viewDepth = 0.0f;
    o = P;
    if (!ScProbePixelOf(probe, pixel))
        return false;
    const float depth = ScGatherLoadDepth(pixel);
    if (depth <= 0.0f)   // sky (reversed depth: far = 0)
        return false;
    P = ScGatherWorldPosition(pixel, depth);
    n = ScGatherNormal(pixel, depth, P);
    viewDepth = ScGatherViewDepth(P);
    // The position comes from the depth buffer: lifted further than a cache
    // ray, which starts from an exact hit.
    o = P + n * (4e-3f + 2e-3f * viewDepth);
    return true;
}

// The probes a pixel interpolates, as Lumen's CalculateUpsampleInterpolationWeights:
// the 4 uniform probes of its cell (bilinear, widened by one pixel, times the
// plane weight exp2(-10000 * (plane distance / depth)^2)); a corner with weight
// <= 0.01 takes the adaptive probe of that tile with the highest weight
// (plane weight x (1 - nearer axis distance / tile)).
void ScUpsampleWeights(int2 pixel, float3 P, float3 n, float viewDepth, out int2 atlas[4], out float4 weights)
{
    const int2 uniformProbes = ScUniformProbes();
    const int2 offset = ScProbeOffset();
    const int2 fromProbes = clamp(pixel - offset, int2(0, 0), gDepthSize - 1);
    const int2 tile00 = min(ScProbeTile(fromProbes), max(uniformProbes - 2, int2(0, 0)));
    // Beyond the last probe, extrapolation would give negative corner weights.
    const float2 bilinear = saturate((float2(fromProbes - tile00 * SC_PROBE_SPACING) + 1.0f) / (float)(SC_PROBE_SPACING + 2));
    float w4[4] = { (1.0f - bilinear.y) * (1.0f - bilinear.x), (1.0f - bilinear.y) * bilinear.x,
                    bilinear.y * (1.0f - bilinear.x), bilinear.y * bilinear.x };
    const uint tiles = (uint)(uniformProbes.x * uniformProbes.y);
    // Arrays, not a float4: FXC cannot write a vector component by a variable index.
    [loop] for (uint c = 0u; c < 4u; ++c)
    {
        const int2 tile = min(tile00 + int2(c % 2u, c / 2u), uniformProbes - 1);
        atlas[c] = tile;
        const int2 cornerPixel = min(tile * SC_PROBE_SPACING + offset, gDepthSize - 1);
        const float cornerDepth = ScGatherLoadDepth(cornerPixel);
        float w = 0.0f;
        if (cornerDepth > 0.0f)
        {
            const float relative = abs(dot(ScGatherWorldPosition(cornerPixel, cornerDepth) - P, n)) / max(viewDepth, 1e-4f);
            w = exp2(-10000.0f * relative * relative);
        }
        w4[c] *= w;
        if (w4[c] > 0.01f)
            continue;
        const uint tileIndex = (uint)(tile.y * uniformProbes.x + tile.x);
        const uint count = min(ScTileListData(tileIndex), SC_PROBE_ADAPTIVE_PER_TILE);
        [loop] for (uint k = 0u; k < count; ++k)
        {
            const uint index = ScTileListData(tiles * (1u + k) + tileIndex);
            if (index >= min(ScAdaptiveData(0u), ScAdaptiveCapacity()))
                continue;
            const uint v = ScAdaptiveData(1u + index);
            const int2 probePixel = int2((int)(v & 0xFFFFu), (int)(v >> 16u));
            const float probeDepth = ScGatherLoadDepth(probePixel);
            if (probeDepth <= 0.0f)
                continue;
            const float relative = abs(dot(ScGatherWorldPosition(probePixel, probeDepth) - P, n)) / max(viewDepth, 1e-4f);
            const float2 distance = abs(float2(probePixel - pixel));
            const float corner = 1.0f - saturate(min(distance.x, distance.y) / (float)SC_PROBE_SPACING);
            const float nw = exp2(-10000.0f * relative * relative) * corner;
            if (nw > w4[c])
            {
                w4[c] = nw;
                atlas[c] = ScAdaptiveProbeAtlas(index);
            }
        }
    }
    weights = float4(w4[0], w4[1], w4[2], w4[3]);
}

// Hit distance of a ray without a hit (fits RGBA16F).
static const float SC_PROBE_NO_HIT = 30000.0f;

// A ray whose hit moved this frame (Lumen: IsTraceMoving) is stored with the
// alpha -(SC_PROBE_MOVING_ALPHA + hit distance); -1 and -2 stay sky and below
// the plane.
static const float SC_PROBE_MOVING_ALPHA = 10.0f;

// Structured importance sampling (Lumen, LumenScreenProbeImportanceSampling.usf):
// a direction of the 8 x 8 map is traced at level 1 (one ray) or split into
// 4 rays at level 0 (the 16 x 16 map). r.Lumen.ScreenProbeGather.
// ImportanceSample.MinPDFToTrace = 0.1.
static const float SC_PROBE_MIN_PDF_TO_TRACE = 0.1f;
static const uint SC_PROBE_IS_RESOLUTION = 16u;   // MaxImportanceSamplingOctahedronResolution

// Rays of a row of the trace target (probesX * SC_PROBE_RAYS_SIDE).
uint ScProbeTraceWidth()
{
    return (uint)ScUniformProbes().x * (uint)SC_PROBE_RAYS_SIDE;
}

void ScUnpackRayInfo(uint info, out uint2 coord, out uint level)
{
    coord = uint2(info & 0xFFu, (info >> 8u) & 0xFFu);
    level = (info >> 16u) & 0xFFu;
}

#if defined(SC_GATHER_TRACES)

// ─── Helpers of the ray pass ───────────────────────────────────────────────

KROM_BUFFER_SRV(StructuredBuffer<float4>, gMaterials,   10);   // 2 per material
KROM_BUFFER_SRV(StructuredBuffer<uint>,   gGatherKeys,  12);
KROM_BUFFER_SRV(StructuredBuffer<uint4>,  gGatherCellA, 13);
KROM_BUFFER_SRV(StructuredBuffer<uint4>,  gGatherCellB, 14);
KROM_BUFFER_SRV(StructuredBuffer<uint>,   gGatherAccum, 15);   // SC_ACCUM_WORDS per slot

SC_DEFINE_FIND(ScFindGather, gGatherKeys)

// Radiance a ray sees at its hit: emission and what the surface reflects of the
// light its cell holds (the stored direct light and the long mean of the
// indirect light). The short-term value (SC_ACCUM_BOUNCE, 2 frames) was tried:
// the image followed a change of the light exactly as fast (the history of the
// image sets the pace), only less calm. A surface the cache does not know (or a cell without rays
// of its own yet) reflects no indirect light, like in the cache itself: dark
// rather than sky in an enclosed room. Like Lumen's screen probes, which only
// read the surface cache (its direct lighting is computed per card for all
// lights), a ray takes no light sample of its own: a cell without stored direct
// light yet gives none. One light picked per ray (the version before) made the
// rays that hit near a moving point light the bright spots on the walls.
float3 ScGatherHitRadiance(float3 o, float3 dir, TraceHit hit, inout uint seed, inout TraceStats stats)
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
    float3 indirect = float3(0.0f, 0.0f, 0.0f);
    uint storedDirect = 0u;
#ifdef SC_GATHER_HIT_CACHE
    uint hitSamples = 0u;
#endif
    const uint slot = ScFindGather(ScMakeKey(hp, hn));
    if (slot != SC_NONE)
    {
        const uint4 cell = gGatherCellA[slot];
#ifdef SC_GATHER_HIT_CACHE
        hitSamples = cell.w;
#endif
        if (cell.w > 0u)
            indirect = asfloat(cell.xyz);
        storedDirect = gGatherAccum[slot * SC_ACCUM_WORDS + SC_ACCUM_DIRECT];
    }
#ifdef SC_GATHER_HIT_CACHE
    // Only the diffuse indirect term can be supplied by a secondary cache.
    indirect = SC_GATHER_HIT_CACHE(hp, hn, indirect, hitSamples);
#endif
    const float3 direct = storedDirect != 0u ? ScUnpackRgb9e5(storedDirect) : float3(0.0f, 0.0f, 0.0f);
    return min(max(emission + albedo * (1.0f / SC_PI) * (direct + indirect), 0.0f), SC_MAX_RADIANCE);
}

// Per probe a sequence that fills its range evenly over the frames of the
// history, each probe with its own start. Plain random numbers left the mean of
// 48 frames visibly uneven: slow blotches the size of a cell on a wall next to
// a lamp.
uint ScProbeSeed(int2 probe)
{
    return ScPcg((uint)probe.x + ScPcg((uint)probe.y));
}

// Point of that sequence this frame takes. While the camera rests the sequence
// repeats every SC_PROBE_REST_CYCLE frames (the period of ScProbeOffset): the
// history then always averages over the same rays and the image stands still.
// Without the cycle the mean kept drifting, slow soft blotches on a smooth wall
// (Room 2, white wall, deviation of 16 x 16 pixel blocks over 20 s: 0.47 -> 0.06
// of 255; a cycle of 16: 0.11, of 32: 0.25). What the few directions get wrong
// stays in place on the screen, so a moving camera takes the endless sequence:
// with the cycle that error moved along with the view (0.61 -> 1.05 of 255).
static const uint SC_PROBE_REST_CYCLE = 8u;   // a power of two

#ifdef SC_PROBE_SOBOL
// Interleave the three low bits of the two screen-probe coordinates.
// XOR with time permutes the 64 samples within a tile without collisions.
uint ScSpread3(uint x)
{
    return (x & 1u) | ((x & 2u) << 1u) | ((x & 4u) << 2u);
}

float2 ScSobolOffset(uint2 probe, uint frame)
{
    const uint order = ScSpread3(probe.x) | (ScSpread3(probe.y) << 1u);
    const uint index = (frame << 6u) | (order ^ (frame & 63u));
    const uint x = reversebits(index);
    // Second Sobol dimension, direction numbers v[i+1] = v[i] ^ (v[i] >> 1).
    // The five masked shifts apply the binary Pascal matrix in parallel.
    uint y = x;
    y ^= (y & 0x55555555u) << 1u;
    y ^= (y & 0x33333333u) << 2u;
    y ^= (y & 0x0f0f0f0fu) << 4u;
    y ^= (y & 0x00ff00ffu) << 8u;
    y ^= (y & 0x0000ffffu) << 16u;
    const uint tile = ScPcg((probe.x >> 3u) ^ ScPcg(probe.y >> 3u));
    const uint2 shifted = uint2(x, y) ^ uint2(tile, ScPcg(tile ^ 0x82ca1379u));
    return float2(shifted >> 8u) * (1.0f / 16777216.0f);
}
#endif

uint ScProbeSequenceIndex()
{
    return scGatherFrame & (ScGatherCameraRests() ? SC_PROBE_REST_CYCLE - 1u : 4095u);
}

#endif

#if defined(SC_GATHER_RAYS)

// ─── One ray per texel, SC_PROBE_RAYS per probe ────────────────────────────

KROM_BUFFER_SRV(StructuredBuffer<uint>, gGatherRayInfo, 9);   // SC_GATHER_GENERATE
KROM_BUFFER_SRV(StructuredBuffer<float4>, gGatherRayMovers, 11);   // the dirty boxes, as in SC_GATHER_TEMPORAL

// Lumen's IsTraceMoving (without accurate velocities): the hit moves if its
// speed relative to the probe's, over the probe's depth (at least 1 m), is above
// r.Lumen.ScreenProbeGather.Temporal.RelativeSpeedDifferenceToConsiderLightingMoving
// (0.005). The hit's speed: the shift per frame of the mover whose bounds hold it.
bool ScGatherHitMoving(float3 hp, float viewDepth)
{
    [loop] for (uint i = 0u; i < scDirtyBoxCount; ++i)
    {
        const float4 lo = gGatherRayMovers[i * 3u + 0u];
        const float4 hi = gGatherRayMovers[i * 3u + 1u];
        if (hi.w > 0.5f && all(hp >= lo.xyz) && all(hp <= hi.xyz) &&
            lo.w / max(viewDepth, 1.0f) > 0.005f)
            return true;
    }
    return false;
}

float4 main(float4 pos : SV_POSITION) : SV_Target
{
    ScGatherInit();
    const int2 texel = int2(pos.xy);
    const int2 probe = int2(uint2(texel) / (uint)SC_PROBE_RAYS_SIDE);
    int2 pixel;
    float3 P, n, o;
    float viewDepth;
    if (!ScProbeSurface(probe, pixel, P, n, viewDepth, o))
        return float4(0.0f, 0.0f, 0.0f, -1.0f);   // sky
    uint2 rayCoord;
    uint rayLevel;
    ScUnpackRayInfo(gGatherRayInfo[(uint)texel.y * ScProbeTraceWidth() + (uint)texel.x], rayCoord, rayLevel);
    const float mipSize = (float)(SC_PROBE_IS_RESOLUTION >> rayLevel);

    uint seed = ScPcg((uint)texel.x + ScPcg((uint)texel.y + ScPcg(scGatherFrame * 0x9E3779B9u)));
    // The direction within its texel (of the 8 x 8 or, split, the 16 x 16 map),
    // the same for all texels of a probe and new every frame (Lumen:
    // GetProbeTexelCenter, blue noise per tile; here the R2 sequence from a
    // start per probe, repeated while the camera rests: ScProbeSequenceIndex).
#ifdef SC_PROBE_SOBOL
    const float2 even2 = ScSobolOffset(uint2(probe), ScProbeSequenceIndex());
#else
    uint probeSeed = ScProbeSeed(probe) ^ 0x68E31DA4u;
    const float2 start2 = float2(ScRandom(probeSeed), ScRandom(probeSeed));
    const float index = (float)ScProbeSequenceIndex();
    const float2 even2 = frac(start2 + index * float2(0.7548777f, 0.5698403f));
#endif
    const float3 dir = ScEquiAreaDirection((float2(rayCoord) + even2) / mipSize);
    // Below the probe's plane: no ray (Lumen's BRDF PDF culls these directions).
    if (dot(dir, n) <= 0.0f)
        return float4(0.0f, 0.0f, 0.0f, -2.0f);
    TraceStats stats = TraceStatsZero();

    // A ray of full length; at its hit the light the cache knows there
    // (ScGatherHitRadiance). A split into the far part of a cell around the
    // probe and short rays for what is near (the first version) showed the
    // cells: the far part differed from cell to cell by up to a factor of two,
    // and cells a probe could not take cut the lookup.
    TraceHit hit;
    const float tMax = scRayLength > 0.0f ? scRayLength : 1e30f;
    float3 radiance;
    float hitDistance = SC_PROBE_NO_HIT;
    if (TraceClosest(o, dir, 0.0f, tMax, scTlasNodeCount, hit, stats))
    {
        radiance = ScGatherHitRadiance(o, dir, hit, seed, stats);
        hitDistance = clamp(hit.t, 1e-3f, SC_PROBE_NO_HIT);
        if (ScGatherHitMoving(o + dir * hit.t, viewDepth))
            hitDistance = -(SC_PROBE_MOVING_ALPHA + hitDistance);
    }
    else
    {
        // Only a ray that is free all the way sees the sky.
#ifdef KROM_OPT_SKIP_SKY
        // A nonzero residual, however small, still needs exact visibility.
        float remaining;
        const float3 probes = ScLocalProbeIrradiance(o + dir * min(tMax, 1e4f), dir, remaining);
        float3 sky = 0.0f;
        [branch] if (remaining > 0.0f)
        {
            sky = ScGlobalIrradiance(dir);
            [branch] if (scRayLength > 0.0f && any(sky != 0.0f))
            {
                if (TraceAny(o, dir, tMax, 1e30f, scTlasNodeCount, stats))
                    sky = 0.0f;
            }
        }
        radiance = min((probes + sky * remaining) * (1.0f / SC_PI), SC_MAX_RADIANCE);
#else
        bool seesSky = true;
        if (scRayLength > 0.0f)
            seesSky = !TraceAny(o, dir, tMax, 1e30f, scTlasNodeCount, stats);
        radiance = min(ScFarFieldIrradiance(o + dir * min(tMax, 1e4f), dir, seesSky) * (1.0f / SC_PI), SC_MAX_RADIANCE);
#endif
    }
    // Bounded like Lumen bounds its screen probe rays (LumenScreenProbeFiltering.usf,
    // MaxRayIntensity 40 in pre-exposed units): the brightest component of the
    // radiance at most scGatherMaxRayRadiance, the colour kept.
    const float brightest = max(radiance.r, max(radiance.g, radiance.b));
    if (brightest > scGatherMaxRayRadiance)
        radiance *= scGatherMaxRayRadiance / brightest;
    return float4(max(radiance, 0.0f), hitDistance);
}

#elif defined(SC_GATHER_PLACE)

// ─── Adaptive probes where the uniform ones do not reach ───────────────────

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    ScGatherInit();
    const int spacing = (int)(scGatherPlaceSpacing + 0.5f);
    const int2 uniformProbes = ScUniformProbes();
    if (spacing <= 0)
    {
        // Clear: the count and the list length of every tile.
        const uint i = dtid.y * 256u + dtid.x;
        if (i < (uint)(uniformProbes.x * uniformProbes.y))
            gGatherTileListsRW[i] = 0u;
        if (i == 0u)
            gGatherAdaptiveRW[0] = 0u;
        return;
    }
    // Only the pixels of this grid that are not on the coarser one.
    if (all((dtid.xy & 1u) == 0u))
        return;
    const int2 pixel = int2(dtid.xy) * spacing + ScProbeOffset();
    if (any(pixel >= gDepthSize))
        return;
    const float depth = ScGatherLoadDepth(pixel);
    if (depth <= 0.0f)   // sky (reversed depth: far = 0)
        return;
    const float3 P = ScGatherWorldPosition(pixel, depth);
    const float3 n = ScGatherNormal(pixel, depth, P);
    int2 atlas[4];
    float4 weights;
    ScUpsampleWeights(pixel, P, n, ScGatherViewDepth(P), atlas, weights);
    // Lumen: valid if the weights, normalised by max(sum, 0.01), sum to 1.
    if (dot(weights, 1.0f) >= 0.01f)
        return;
    uint index;
    InterlockedAdd(gGatherAdaptiveRW[0], 1u, index);
    if (index >= ScAdaptiveCapacity())
        return;
    gGatherAdaptiveRW[1u + index] = (uint)pixel.x | ((uint)pixel.y << 16u);
    const int2 tile = min(ScProbeTile(pixel - ScProbeOffset()), uniformProbes - 1);
    const uint tileIndex = (uint)(tile.y * uniformProbes.x + tile.x);
    uint k;
    InterlockedAdd(gGatherTileListsRW[tileIndex], 1u, k);
    if (k < SC_PROBE_ADAPTIVE_PER_TILE)
        gGatherTileListsRW[(uint)(uniformProbes.x * uniformProbes.y) * (1u + k) + tileIndex] = index;
}

#elif defined(SC_GATHER_GENERATE)

// ─── Per probe: the directions to trace (structured importance sampling) ───

Texture2D<float4> tGatherHistoryRadiance : register(t9);    // last frame: filtered radiance per direction
Texture2D<float4> tGatherHistoryProbes   : register(t10);   // last frame: SH3 atlas (alpha: depth, normal)
RWStructuredBuffer<uint> gRayInfo : register(u0);

groupshared uint2 gsRays[SC_PROBE_RAYS * 2u];
groupshared float gsLighting[SC_PROBE_RAYS];
groupshared uint gsNumToSubdivide;

uint2 ScPackRaySort(uint2 coord, uint level, float pdf)
{
    return uint2((coord.x & 0xFFu) | ((coord.y & 0xFFu) << 8u) | ((level & 0xFFu) << 16u), asuint(pdf));
}

void ScUnpackRaySort(uint2 v, out uint2 coord, out uint level, out float pdf)
{
    ScUnpackRayInfo(v.x, coord, level);
    pdf = asfloat(v.y);
}

// Luminance of the light that came from this direction last frame at the
// probe's place (Lumen: ScreenProbeComputeLightingProbabilityDensityFunctionCS):
// the 2 x 2 probes of the last frame around the reprojected position that lie
// on the probe's plane. Fewer than all 4 (and no radiance cache): 1, every
// direction alike.
float ScHistoryLighting(float3 P, float3 n, float viewDepth, uint2 direction)
{
    if (scPrevCamera.w < 0.5f)
        return 1.0f;
    const float4 clip = mul(scPrevViewProj, float4(P, 1.0f));
    if (clip.w <= 1e-4f)
        return 1.0f;
    const float2 uv = float2(clip.x / clip.w * 0.5f + 0.5f, 0.5f - clip.y / clip.w * 0.5f);
    if (any(uv < 0.0f) || any(uv > 1.0f))
        return 1.0f;
    const int2 prevOffset = ScProbeOffsetOf(scGatherFrame - 1u);
    const float2 grid = (uv * float2(gDepthSize) - 0.5f - float2(prevOffset)) / (float)SC_PROBE_SPACING;
    const int2 base = int2(floor(grid));
    const int2 probeSize = ScUniformProbes();
    const float3 luma = float3(0.2126f, 0.7152f, 0.0722f);
    float sum = 0.0f;
    float count = 0.0f;
    [unroll] for (int k = 0; k < 4; ++k)
    {
        const int2 probe = base + int2(k & 1, k >> 1);
        if (any(probe < 0) || any(probe >= probeSize))
            continue;
        const float alpha = tGatherHistoryProbes.Load(int3(probe * SC_PROBE_SH_SIDE, 0)).a;
        if (alpha <= 0.0f)
            continue;
        float prevDepth;
        float3 prevNormal;
        ScProbeDecode(alpha, prevDepth, prevNormal);
        const float3 prevP = ScGatherPreviousPosition(min(probe * SC_PROBE_SPACING + prevOffset, gDepthSize - 1), prevDepth);
        const float relative = abs(dot(prevP - P, n)) / max(viewDepth, 1e-4f);
        if (exp2(-10000.0f * relative * relative) <= 0.1f)
            continue;
        const float4 r = tGatherHistoryRadiance.Load(int3(probe * SC_PROBE_RAYS_SIDE + int2(direction), 0));
        sum += r.a >= 0.0f ? dot(r.rgb, luma) : 0.0f;
        count += 1.0f;
    }
    return count >= 4.0f ? sum / count : 1.0f;
}

[numthreads(8, 8, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    ScGatherInit();
    const int2 probe = int2(gid.xy);
    const uint2 direction = gtid.xy;
    const uint thread = direction.y * (uint)SC_PROBE_RAYS_SIDE + direction.x;
    int2 pixel;
    float3 P, n, o;
    float viewDepth;
    const bool onSurface = ScProbeSurface(probe, pixel, P, n, viewDepth, o);

    // PDF of the direction: Lumen's BRDF PDF (the largest cosine of the
    // tile's normals on the probe's plane; here the probe's normal) times the
    // lighting PDF (normalised over the probe, times the number of directions).
    const float3 centre = ScEquiAreaDirection((float2(direction) + 0.5f) / (float)SC_PROBE_RAYS_SIDE);
    const float brdf = onSurface ? max(dot(centre, n), 0.0f) : 1.0f;
    const float lighting = onSurface ? ScHistoryLighting(P, n, viewDepth, direction) : 1.0f;
    gsLighting[thread] = lighting;
    if (thread == 0u)
        gsNumToSubdivide = 0u;
    GroupMemoryBarrierWithGroupSync();
    float lightingSum = 0.0f;
    [loop] for (uint i = 0u; i < SC_PROBE_RAYS; ++i)
        lightingSum += gsLighting[i];
    const float lightingPdf = lighting / max(lightingSum, 1e-4f);
    float pdf = brdf;
    const bool notCulledByBrdf = pdf >= SC_PROBE_MIN_PDF_TO_TRACE;
    pdf *= lightingPdf * (float)SC_PROBE_RAYS;
    if (notCulledByBrdf)
        pdf = max(pdf, SC_PROBE_MIN_PDF_TO_TRACE);
    gsRays[thread] = ScPackRaySort(direction, 1u, pdf);
    GroupMemoryBarrierWithGroupSync();

    // Sort by ascending PDF (each ray counts the smaller ones).
    {
        uint2 coord;
        uint level;
        float key;
        ScUnpackRaySort(gsRays[thread], coord, level, key);
        uint smaller = 0u;
        [loop] for (uint j = 0u; j < SC_PROBE_RAYS; ++j)
        {
            uint2 otherCoord;
            uint otherLevel;
            float otherKey;
            ScUnpackRaySort(gsRays[j], otherCoord, otherLevel, otherKey);
            if (otherKey < key || (otherKey == key && j > thread))
                ++smaller;
        }
        gsRays[SC_PROBE_RAYS + smaller] = gsRays[thread];
    }
    GroupMemoryBarrierWithGroupSync();

    // For each 3 rays below the threshold, split the ray with the next highest
    // PDF in 4: the 3 rays take 3 of its quarters.
    {
        const uint mergeThread = thread % 3u;
        const uint mergeIndex = thread / 3u;
        const uint toRefine = (uint)max((int)SC_PROBE_RAYS - (int)mergeIndex - 1, 0);
        const uint toMerge2 = mergeIndex * 3u + 2u;
        if (toMerge2 < toRefine)
        {
            uint2 coord2;
            uint level2;
            float pdf2;
            ScUnpackRaySort(gsRays[SC_PROBE_RAYS + toMerge2], coord2, level2, pdf2);
            if (pdf2 < SC_PROBE_MIN_PDF_TO_TRACE)
            {
                uint2 coord;
                uint level;
                float refinePdf;
                ScUnpackRaySort(gsRays[SC_PROBE_RAYS + toRefine], coord, level, refinePdf);
                gsRays[SC_PROBE_RAYS + thread] =
                    ScPackRaySort(coord * 2u + uint2((mergeThread + 1u) % 2u, (mergeThread + 1u) / 2u), level - 1u, 0.0f);
                if (mergeThread == 0u)
                {
                    uint previous;
                    InterlockedAdd(gsNumToSubdivide, 1u, previous);
                }
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (thread < gsNumToSubdivide)
    {
        const uint toSubdivide = SC_PROBE_RAYS - thread - 1u;
        uint2 coord;
        uint level;
        float refinePdf;
        ScUnpackRaySort(gsRays[SC_PROBE_RAYS + toSubdivide], coord, level, refinePdf);
        gsRays[SC_PROBE_RAYS + toSubdivide] = ScPackRaySort(coord * 2u, level - 1u, 0.0f);
    }
    GroupMemoryBarrierWithGroupSync();

    const uint2 trace = uint2(probe) * (uint)SC_PROBE_RAYS_SIDE + uint2(thread % (uint)SC_PROBE_RAYS_SIDE, thread / (uint)SC_PROBE_RAYS_SIDE);
    if ((int)trace.x < (int)ScProbeTraceWidth())
        gRayInfo[trace.y * ScProbeTraceWidth() + trace.x] = gsRays[SC_PROBE_RAYS + thread].x & 0xFFFFFFu;
}

#elif defined(SC_GATHER_COMPOSITE)

// ─── The rays back into the 8 x 8 directions ───────────────────────────────

Texture2D<float4> tGatherTraces : register(t9);
KROM_BUFFER_SRV(StructuredBuffer<uint>, gGatherRayInfo, 11);

float4 main(float4 pos : SV_POSITION) : SV_Target
{
    ScGatherInit();
    const int2 texel = int2(pos.xy);
    const int2 probe = int2(uint2(texel) / (uint)SC_PROBE_RAYS_SIDE);
    const uint2 direction = uint2(texel - probe * SC_PROBE_RAYS_SIDE);
    const uint width = ScProbeTraceWidth();
    float3 sum = float3(0.0f, 0.0f, 0.0f);
    float weight = 0.0f;
    float hitDistance = SC_PROBE_NO_HIT;
    [loop] for (uint i = 0u; i < SC_PROBE_RAYS; ++i)
    {
        const int2 trace = probe * SC_PROBE_RAYS_SIDE + int2(i % (uint)SC_PROBE_RAYS_SIDE, i / (uint)SC_PROBE_RAYS_SIDE);
        const float4 r = tGatherTraces.Load(int3(trace, 0));
        if (r.a == -1.0f)
            return r;   // a probe on the sky
        uint2 coord;
        uint level;
        ScUnpackRayInfo(gGatherRayInfo[(uint)trace.y * width + (uint)trace.x], coord, level);
        const uint2 target = level == 0u ? coord / 2u : coord;
        if (any(target != direction))
            continue;
        // Lumen: SampleWeight = (gather resolution / ray map resolution)^2.
        const float w = level == 0u ? 0.25f : 1.0f;
        weight += w;
        if (r.a < 0.0f && r.a > -SC_PROBE_MOVING_ALPHA)
            continue;   // that part of the direction lies below the plane
        sum += r.rgb * w;
        hitDistance = min(hitDistance, r.a >= 0.0f ? r.a : -r.a - SC_PROBE_MOVING_ALPHA);
    }
    if (weight <= 0.0f)
        return float4(0.0f, 0.0f, 0.0f, -2.0f);
    return float4(sum, hitDistance);
}

#elif defined(SC_GATHER_RAY_FILTER)

// ─── Per probe texel: the same direction of the probes around ──────────────

Texture2D<float4> tGatherRays : register(t9);

// A neighbour's ray counts if its hit, seen from this probe, lies within this
// angle of the direction (Lumen: r.Lumen.ScreenProbeGather.
// SpatialFilterMaxRadianceHitAngle, 10 degrees). Its hit distance is bounded
// by the own one first, so a near occluder of this probe is not averaged away.
static const float SC_PROBE_FILTER_MAX_ANGLE = 0.1745f;

float4 main(float4 pos : SV_POSITION) : SV_Target
{
    ScGatherInit();
    const int2 texel = int2(pos.xy);
    const int2 probe = int2(uint2(texel) / (uint)SC_PROBE_RAYS_SIDE);
    const int2 direction = texel - probe * SC_PROBE_RAYS_SIDE;
    const float4 centre = tGatherRays.Load(int3(texel, 0));
    if (centre.a < 0.0f)
        return centre;   // sky, or a direction below the probe's plane
    int2 pixel;
    float3 P, n, o;
    float viewDepth;
    if (!ScProbeSurface(probe, pixel, P, n, viewDepth, o))
        return float4(0.0f, 0.0f, 0.0f, -1.0f);
    const float tolerance = 0.02f + 0.02f * viewDepth;
    // The middle of the texel (the rays vary within it); a texel is the same
    // direction for every probe.
    const float3 d = ScEquiAreaDirection((float2(direction) + 0.5f) / (float)SC_PROBE_RAYS_SIDE);
    // The uniform probes of the tiles around this probe's tile (an adaptive probe
    // filters with them too; Lumen's GatherNeighborRadiance without
    // FILTER_SEARCH_ADAPTIVE_PROBES).
    const int2 probeSize = ScUniformProbes();
    const int2 tile = ScProbeTile(pixel - ScProbeOffset());
    float3 sum = centre.rgb;
    float weight = 1.0f;
    [unroll] for (int i = 0; i < 9; ++i)
    {
        const int2 other = tile + int2(i % 3 - 1, i / 3 - 1);
        if (all(other == probe) || any(other < 0) || any(other >= probeSize))
            continue;
        const float4 t = tGatherRays.Load(int3(other * SC_PROBE_RAYS_SIDE + direction, 0));
        if (t.a < 0.0f)
            continue;
        int2 otherPixel;
        float3 otherP, otherN, otherO;
        float otherDepth;
        if (!ScProbeSurface(other, otherPixel, otherP, otherN, otherDepth, otherO))
            continue;
        const float plane = abs(dot(otherP - P, n));
        const float facing = dot(otherN, n);
        if (plane >= tolerance || facing < 0.8f)
            continue;
        const float hitDistance = min(t.a, centre.a);
        const float3 toHit = otherP + d * hitDistance - P;
        const float angle = acos(saturate(dot(toHit, d) * rsqrt(max(dot(toHit, toHit), 1e-12f))));
        const float w = (1.0f - plane / tolerance) * saturate((facing - 0.8f) * 10.0f) *
                        (1.0f - saturate(angle / SC_PROBE_FILTER_MAX_ANGLE));
        sum += t.rgb * w;
        weight += w;
    }
    return float4(sum / weight, centre.a);
}

#elif defined(SC_GATHER_PROBE_INTEGRATE)

// ─── Per probe: the SH3 of its filtered radiance ───────────────────────────

Texture2D<float4> tGatherRays   : register(t9);
Texture2D<float4> tGatherTraces : register(t10);   // the probe's rays this frame (moving: SC_PROBE_MOVING_ALPHA)

float4 main(float4 pos : SV_POSITION) : SV_Target
{
    ScGatherInit();
    const int2 texel = int2(pos.xy);
    const int2 probe = int2(uint2(texel) / (uint)SC_PROBE_SH_SIDE);
    const int2 within = texel - probe * SC_PROBE_SH_SIDE;
    const uint k = (uint)(within.x + within.y * SC_PROBE_SH_SIDE);
    int2 pixel;
    if (!ScProbePixelOf(probe, pixel))
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    const float depth = ScGatherLoadDepth(pixel);
    if (depth <= 0.0f)   // sky (reversed depth: far = 0)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    // Projection of the radiance: c_k = 4 pi / N * sum L(w) Y_k(w) over the
    // equal-area texels (their centres, as Lumen's ScreenProbeConvertToIrradianceCS).
    // Directions below the plane hold no light.
    float3 sum = float3(0.0f, 0.0f, 0.0f);
    [loop] for (uint i = 0u; i < SC_PROBE_RAYS; ++i)
    {
        const int2 direction = int2(i % (uint)SC_PROBE_RAYS_SIDE, i / (uint)SC_PROBE_RAYS_SIDE);
        const float4 r = tGatherRays.Load(int3(probe * SC_PROBE_RAYS_SIDE + direction, 0));
        if (r.a < 0.0f)
            continue;
        float b[9];
        ScSh3Basis(ScEquiAreaDirection((float2(direction) + 0.5f) / (float)SC_PROBE_RAYS_SIDE), b);
        sum += r.rgb * b[k];
    }
    const float3 P = ScGatherWorldPosition(pixel, depth);
    const float3 n = ScGatherNormal(pixel, depth, P);
    float alpha = ScProbeEncode(ScGatherViewDepth(P), n);
    if (k == 1u)
    {
        // Alpha of the second texel: the share of the probe's rays whose hit moved
        // (Lumen: ScreenProbeCalculateMovingCS). The others keep depth and normal.
        float moving = 0.0f;
        float traced = 0.0f;
        [loop] for (uint j = 0u; j < SC_PROBE_RAYS; ++j)
        {
            const float a = tGatherTraces.Load(int3(probe * SC_PROBE_RAYS_SIDE +
                                                    int2(j % (uint)SC_PROBE_RAYS_SIDE, j / (uint)SC_PROBE_RAYS_SIDE), 0)).a;
            if (a < 0.0f && a > -SC_PROBE_MOVING_ALPHA)
                continue;
            traced += 1.0f;
            moving += a <= -SC_PROBE_MOVING_ALPHA ? 1.0f : 0.0f;
        }
        alpha = moving / max(traced, 1.0f);
    }
    return float4(sum * (4.0f * SC_PI / (float)SC_PROBE_RAYS), alpha);
}

#elif defined(SC_GATHER_TEMPORAL)

// ─── This frame's rays blended into the reprojected history ────────────────

Texture2D<float4> tGatherProbes  : register(t9);   // SH3 per probe, 3 x 3 texels
Texture2D<float4> tGatherHistory : register(t10);
Texture2D<float4> tGatherFastHistory : register(t19);   // mean of the last SC_GATHER_FAST_FRAMES frames; a: share of rays with a moving hit

// Irradiance of a probe for the normal n: its SH3 convolved with the clamped
// cosine (A0 = pi, A1 = 2 pi / 3, A2 = pi / 4).
float3 ScProbeIrradiance(int2 probe, float3 n)
{
    float b[9];
    ScSh3Basis(n, b);
    const float a[9] = { SC_PI, 2.0943951f, 2.0943951f, 2.0943951f, 0.7853982f, 0.7853982f, 0.7853982f, 0.7853982f, 0.7853982f };
    float3 e = float3(0.0f, 0.0f, 0.0f);
    [unroll] for (uint k = 0u; k < 9u; ++k)
        e += tGatherProbes.Load(int3(probe * SC_PROBE_SH_SIDE + int2(k % 3u, k / 3u), 0)).rgb * (a[k] * b[k]);
    return max(e, 0.0f);
}
KROM_BUFFER_SRV(StructuredBuffer<float4>, gGatherMovers, 11);   // 3 per box: min (w: shift per frame in m), max (w: 1 = the
                                                                // bounds it has now), step of the centre (w: margin)

// What moved this frame (the dirty boxes of the cache). On a mover itself the
// history is looked up where its surface was (the step of its bounds: there are
// no motion vectors). The history next to a mover is no longer cut short (that
// let every bright ray near a bobbing light through as a spot): like Lumen the
// history is at most gatherMaxHistory (10) frames everywhere. `frames` below
// is not used for now.
static const float SC_GATHER_MOVER_FRAMES = 4.0f;

// True if P lies in the bounds a mover has now; step: how far it came this frame.
bool ScGatherMover(float3 P, out float3 step, out float frames)
{
    step = float3(0.0f, 0.0f, 0.0f);
    frames = 1e9f;
    bool onMover = false;
    const float reach = ScNearRadius();
    [loop] for (uint i = 0u; i < scDirtyBoxCount; ++i)
    {
        const float4 lo = gGatherMovers[i * 3u + 0u];
        const float4 hi = gGatherMovers[i * 3u + 1u];
        const float4 stepAndMargin = gGatherMovers[i * 3u + 2u];
        const float tight = stepAndMargin.w - 0.03f;
        if (hi.w > 0.5f && all(P >= lo.xyz + tight) && all(P <= hi.xyz - tight))
        {
            onMover = true;
            step = stepAndMargin.xyz;
        }
        if (all(P >= lo.xyz - reach) && all(P <= hi.xyz + reach))
            frames = min(frames, max(0.3f * reach / max(lo.w, 1e-6f), SC_GATHER_MOVER_FRAMES));
    }
    return onMover;
}

// The history (and the fast one) at the place the point `at` had in the last
// frame; false if what lay there is not on the surface (normal n) through `at`.
bool ScGatherHistory(float3 at, float3 n, float tolerance, out float3 history, out float4 fastHistory, out float historyLength)
{
    history = float3(0.0f, 0.0f, 0.0f);
    fastHistory = float4(0.0f, 0.0f, 0.0f, 0.0f);
    historyLength = 0.0f;
    const float4 clip = mul(scPrevViewProj, float4(at, 1.0f));
    if (clip.w <= 1e-4f)
        return false;
    const float2 uv = float2(clip.x / clip.w * 0.5f + 0.5f, 0.5f - clip.y / clip.w * 0.5f);
    const float2 where = uv * float2(gDepthSize) - 0.5f;
    const float2 baseF = floor(where);
    const float2 f = where - baseF;
    float3 historySum = float3(0.0f, 0.0f, 0.0f);
    float4 fastSum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float lengthSum = 0.0f, historyWeight = 0.0f;
    [unroll] for (int k = 0; k < 4; ++k)
    {
        const int2 o = int2(k & 1, k >> 1);
        const int2 tap = int2(baseF) + o;
        if (any(tap < 0) || any(tap >= gDepthSize))
            continue;
        const float4 h = tGatherHistory.Load(int3(tap, 0));
        if (h.a <= 0.0f)
            continue;
        float tapDepth, tapLength;
        ScGatherDecode(h.a, tapDepth, tapLength);
        const float plane = abs(dot(ScGatherPreviousPosition(tap, tapDepth) - at, n));
        if (plane >= tolerance)
            continue;
        const float2 b = lerp(1.0f - f, f, float2(o));
        const float w = max(b.x * b.y, 1e-3f) * (1.0f - plane / tolerance);
        historySum += h.rgb * w;
        fastSum += tGatherFastHistory.Load(int3(tap, 0)) * w;
        lengthSum += tapLength * w;
        historyWeight += w;
    }
    if (historyWeight <= 1e-4f)
        return false;
    history = historySum / historyWeight;
    fastHistory = fastSum / historyWeight;
    historyLength = lengthSum / historyWeight;
    return true;
}

struct GatherTemporalOutput
{
    float4 slow : SV_Target0;   // history of up to scGatherMaxHistory frames
    float4 fast : SV_Target1;   // of SC_GATHER_FAST_FRAMES; the filter pass holds the slow one near it
};

GatherTemporalOutput main(float4 pos : SV_POSITION)
{
    GatherTemporalOutput result;
    result.slow = float4(0.0f, 0.0f, 0.0f, 0.0f);
    result.fast = float4(0.0f, 0.0f, 0.0f, 0.0f);
    ScGatherInit();
    const int2 pixel = int2(pos.xy);
    const float depth = ScGatherLoadDepth(pixel);
    if (depth <= 0.0f)   // sky (reversed depth: far = 0)
        return result;

    const float3 P = ScGatherWorldPosition(pixel, depth);
    const float3 n = ScGatherNormal(pixel, depth, P);
    const float viewDepth = ScGatherViewDepth(P);
    const float tolerance = ScGatherPlaneTolerance(viewDepth);

    // The probes of this frame the pixel interpolates (ScUpsampleWeights, with
    // the adaptive probes), their SH3 evaluated with the pixel's normal. A probe
    // whose normal differs (stored with 4 bit per axis) does not count. If none
    // fits (thin geometry): the uniform probe of the 3 x 3 around that fits best.
    int2 atlas[4];
    float4 weights;
    ScUpsampleWeights(pixel, P, n, viewDepth, atlas, weights);
    float3 sum = float3(0.0f, 0.0f, 0.0f);
    float weight = 0.0f;
    float lightingMoving = 0.0f;
    [unroll] for (uint c = 0u; c < 4u; ++c)
    {
        if (weights[c] <= 1e-4f)
            continue;
        const float alpha = tGatherProbes.Load(int3(atlas[c] * SC_PROBE_SH_SIDE, 0)).a;
        if (alpha <= 0.0f)
            continue;
        float probeDepth;
        float3 probeNormal;
        ScProbeDecode(alpha, probeDepth, probeNormal);
        const float w = weights[c] * saturate((dot(probeNormal, n) - 0.8f) * 10.0f);
        if (w <= 1e-4f)
            continue;
        sum += ScProbeIrradiance(atlas[c], n) * w;
        weight += w;
        lightingMoving += tGatherProbes.Load(int3(atlas[c] * SC_PROBE_SH_SIDE + int2(1, 0), 0)).a * w;
    }
    float3 nearestValue = float3(0.0f, 0.0f, 0.0f);
    if (weight <= 1e-3f)
    {
        const int2 probeSize = ScUniformProbes();
        const int2 tile = ScProbeTile(pixel - ScProbeOffset());
        int2 nearest = int2(-1, -1);
        float nearestFit = 1e30f;
        [unroll] for (int i = 0; i < 9; ++i)
        {
            const int2 probe = tile + int2(i % 3 - 1, i / 3 - 1);
            if (any(probe < 0) || any(probe >= probeSize))
                continue;
            const float alpha = tGatherProbes.Load(int3(probe * SC_PROBE_SH_SIDE, 0)).a;
            if (alpha <= 0.0f)
                continue;
            float probeDepth;
            float3 probeNormal;
            ScProbeDecode(alpha, probeDepth, probeNormal);
            const int2 source = ScProbePixel(probe);
            const float plane = abs(dot(ScGatherPositionFromViewDepth(source, probeDepth) - P, n));
            const float2 dd = float2(source - pixel);
            const float fit = plane + 0.001f * dot(dd, dd) + (1.0f - dot(probeNormal, n));
            if (fit < nearestFit)
            {
                nearestFit = fit;
                nearest = probe;
            }
        }
        if (nearest.x >= 0)
            nearestValue = ScProbeIrradiance(nearest, n);
    }

    // The history at the place the pixel's point had in the last frame. If
    // nothing of this surface lay there and the pixel is on a mover: where the
    // mover was. A pixel that is not on a mover keeps less next to one.
    float3 history = float3(0.0f, 0.0f, 0.0f);
    float4 fastHistory = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float historyLength = 0.0f;
    [branch] if (scPrevCamera.w > 0.5f)
    {
        float3 step;
        float moverFrames;
        const bool onMover = ScGatherMover(P, step, moverFrames);
        bool found = ScGatherHistory(P, n, tolerance, history, fastHistory, historyLength);
        if (!found && onMover)
            found = ScGatherHistory(P - step, n, tolerance, history, fastHistory, historyLength);
    }

    float3 irradiance = history;
    float4 fastIrradiance = fastHistory;
    float newLength = historyLength;
    if (weight > 1e-3f)
    {
        newLength = min(historyLength + 1.0f, (float)max(scGatherMaxHistory, 1u));
        // Lumen's fast update mode: where the probes' rays hit something that
        // moves, the history is cut (FractionOfLightingMovingForFastUpdateMode
        // 0.1). MaxFastUpdateModeAmount is 0.5 here and not Lumen's 0.9, which
        // leaves 2 frames and relies on TSR behind it: a crate driving through
        // Room 2 made the wall next to it flicker 10 times as much as at rest
        // (0.90 against 0.09 of 255 from frame to frame; 0.5: 0.19, off: 0.14
        // with a longer dark trail behind the crate; 0.5 trails no more than 0.9).
        // Lumen also keeps the amount of the last frame (FastUpdateModeHistory);
        // not here.
        float fast = saturate(lightingMoving / weight / 0.1f);
        fast = saturate(min((fast - 0.2f) / 0.8f, 0.5f));
        newLength = min(newLength, max((1.0f - fast) * (float)max(scGatherMaxHistory, 1u), 1.0f));
        fastIrradiance = lerp(fastHistory, float4(sum, lightingMoving) / weight, 1.0f / min(newLength, SC_GATHER_FAST_FRAMES));
        // At rest use the short history to suppress the probe cycle, except
        // while the light changes or the history is still filling.
        float3 target = sum / weight;
        if (ScGatherCameraRests() && scDirtyBoxCount == 0u && newLength > SC_GATHER_FAST_FRAMES)
        {
            const float delta = length(fastIrradiance.rgb - history) / max(length(history), 1e-5f);
            target = lerp(fastIrradiance.rgb, target, smoothstep(0.05f, 0.2f, delta));
        }
        irradiance = lerp(history, target, 1.0f / newLength);
    }
    else if (historyLength < 0.5f)
    {
        // Neither a probe on this surface nor a history (thin geometry): the
        // probe that fits best, not counted as history.
        irradiance = nearestValue;
        fastIrradiance = float4(nearestValue, 0.0f);
    }
    result.slow = float4(max(irradiance, 0.0f), ScGatherEncode(viewDepth, newLength));
    result.fast = max(fastIrradiance, 0.0f);
    return result;
}

#elif defined(SC_GATHER_FILTER)

// ─── Average with the neighbours on the same surface ───────────────────────

Texture2D<float4> tGatherTemporal : register(t9);
Texture2D<float4> tGatherFast     : register(t19);

float ScGatherLuma(float3 c) { return dot(c, float3(0.2126f, 0.7152f, 0.0722f)); }

// Holds the slow history near the fast one (the principle of NVIDIA's NRD,
// "fast history clamping"; Lumen has no such step). The slow history keeps a
// resting image calm but trailed a dark veil behind everything that moved:
// where the light changed, it leaves the range the fast history spans around
// the pixel (mean +- deviation) and is moved back to its edge. Noise alone
// stays inside that range.
float3 ScGatherClampToFast(float3 slow, int2 pixel, float3 P, float3 n, float tolerance)
{
    float m1 = 0.0f, m2 = 0.0f, count = 0.0f;
    float3 mean = float3(0.0f, 0.0f, 0.0f);
    [unroll] for (int i = 0; i < 9; ++i)
    {
        const int2 tap = pixel + int2(i % 3 - 1, i / 3 - 1) * SC_GATHER_CLAMP_STEP;
        if (any(tap < 0) || any(tap >= gDepthSize))
            continue;
        const float alpha = tGatherTemporal.Load(int3(tap, 0)).a;
        if (alpha <= 0.0f)
            continue;
        float tapDepth, tapLength;
        ScGatherDecode(alpha, tapDepth, tapLength);
        if (abs(dot(ScGatherPositionFromViewDepth(tap, tapDepth) - P, n)) >= tolerance)
            continue;
        const float3 f = tGatherFast.Load(int3(tap, 0)).rgb;
        const float l = ScGatherLuma(f);
        mean += f;
        m1 += l;
        m2 += l * l;
        count += 1.0f;
    }
    if (count < 4.0f)
        return slow;
    mean /= count;
    m1 /= count;
    const float4 centreFast = tGatherFast.Load(int3(pixel, 0));
    const float moving = saturate(centreFast.a / SC_GATHER_CLAMP_MOVING);
    const float range = lerp(SC_GATHER_CLAMP_SIGMA_STILL, SC_GATHER_CLAMP_SIGMA, moving) * sqrt(max(m2 / count - m1 * m1, 0.0f));
    const float off = abs(ScGatherLuma(slow) - m1);
    if (off <= range)
        return slow;
    // At a plane boundary the set of valid taps can be small. A fast mean
    // driven by one phase of the jittered probe grid must not immediately
    // replace a converged pixel. Spread small corrections over two probe cycles.
    // Movers and large changes of illumination still get the full clamp.
    const float local = ScGatherLuma(centreFast.rgb);
    const float relative = abs(local - ScGatherLuma(slow)) / max(max(local, ScGatherLuma(slow)), 1e-5f);
    const float response = max(moving, smoothstep(0.2f, 0.5f, relative));
    return lerp(slow, mean, (1.0f - range / max(off, 1e-8f)) * lerp(0.0625f, 1.0f, response));
}

float4 main(float4 pos : SV_POSITION) : SV_Target
{
    ScGatherInit();
    const int2 pixel = int2(pos.xy);
    const float4 centre = tGatherTemporal.Load(int3(pixel, 0));
    if (centre.a <= 0.0f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    float centreDepth, centreLength;
    ScGatherDecode(centre.a, centreDepth, centreLength);

    const float depth = ScGatherLoadDepth(pixel);
    const float3 P = ScGatherWorldPosition(pixel, depth);
    const float3 n = ScGatherNormal(pixel, depth, P);
    const float tolerance = ScGatherPlaneTolerance(centreDepth);

    // Keep adjacent rows connected even when the diagonal taps reach
    // farther. A stride of two on both axes leaves alternating bright rows.
    const int step = centreLength < 4.0f ? 4 : (centreLength < 16.0f ? 3 : 2);
    // The reprojection tolerance spans corners. For spatial filtering, fade
    // out after a few steps of the encoded view depth instead.
    const float planeLimit = 0.0008f * centreDepth;
    float3 sum = centre.rgb;
    float weight = 1.0f;
    [unroll] for (int i = 0; i < 9; ++i)
    {
        if (i == 4)
            continue;
        const int2 o = int2(i % 3 - 1, i / 3 - 1);
        const int2 tap = pixel + o * ((o.x == 0 || o.y == 0) ? 1 : step);
        if (any(tap < 0) || any(tap >= gDepthSize))
            continue;
        const float4 t = tGatherTemporal.Load(int3(tap, 0));
        if (t.a <= 0.0f)
            continue;
        float tapDepth, tapLength;
        ScGatherDecode(t.a, tapDepth, tapLength);
        const float plane = abs(dot(ScGatherPositionFromViewDepth(tap, tapDepth) - P, n));
        if (plane >= tolerance)
            continue;
        // A neighbour with a longer history counts more.
        const float w = ((o.x != 0 && o.y != 0) ? 0.5f : 0.75f) * (1.0f - plane / tolerance) *
                        clamp((tapLength + 1.0f) / (centreLength + 1.0f), 0.25f, 4.0f) *
                        (1.0f - smoothstep(0.5f * planeLimit, planeLimit, plane));
#ifdef SC_DIFFUSE_FILTER
        // Filter irradiance before albedo. Limit cross-edge leakage of a
        // bright neighbour on new surfaces while keeping flat walls smooth.
        const float3 luma = float3(0.2126f, 0.7152f, 0.0722f);
        const float contrast = abs(dot(t.rgb - centre.rgb, luma)) /
                               max(0.05f, dot(t.rgb + centre.rgb, luma));
        const float diffuseWeight = w / (1.0f + 4.0f * contrast * contrast);
        sum += t.rgb * diffuseWeight;
        weight += diffuseWeight;
#else
        sum += t.rgb * w;
        weight += w;
#endif
    }
    return float4(ScGatherClampToFast(sum / weight, pixel, P, n, tolerance), centre.a);
}

#elif defined(SC_GATHER_OUTPUT)

// ─── The texture the PBR shaders read ──────────────────────────────────────

Texture2D<float4> tGatherResult : register(t9);

float4 main(float4 pos : SV_POSITION) : SV_Target
{
    ScGatherInit();
    const int2 pixel = int2(pos.xy);
    const float depth = ScGatherLoadDepth(pixel);
    if (depth <= 0.0f)   // sky (reversed depth: far = 0)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);   // sky
    const float4 result = tGatherResult.Load(int3(pixel, 0));
    if (result.a <= 0.0f)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    const float3 P = ScGatherWorldPosition(pixel, depth);
    const float3 n = ScGatherNormal(pixel, depth, P);
    return float4(max(result.rgb, 0.0f), GiTexelEncode(ScGatherViewDepth(P), n));
}

#endif
