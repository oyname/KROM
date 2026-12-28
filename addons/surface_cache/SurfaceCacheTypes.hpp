#pragma once
// =============================================================================
// KROM Engine - addons/surface_cache/SurfaceCacheTypes.hpp
//
// Surface cache GI (doc/PLAN_GI.md): the scene BVH on the GPU, a compute trace
// kernel (shaders/scene_bvh_trace.hlsl), a debug view and a measuring mode
// (package 2); the radiance cache in world space (package 3,
// shaders/surface_cache_update.hlsl); its resolve into a half-resolution
// texture the PBR shaders take as indirect diffuse light (package 4,
// shaders/surface_cache_apply.hlsl, shaders/pbr_gi.hlsl).
//
// Off by default. While off nothing is built, uploaded or added to the frame
// graph; switching it off releases every GPU object again.
// =============================================================================
#include "addons/scene_bvh/SceneBvhFeature.hpp"
#include "SurfaceCacheLights.hpp"
#include "renderer/FrameRingBuffer.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderFrameConstants.hpp"
#include "renderer/RenderPipelineTypes.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace engine::ecs { class World; }

namespace engine::renderer::addons::surface_cache {

enum class SurfaceCacheDebugView : uint32_t
{
    None = 0,
    Normal,        // world normal of the primary hit
    Distance,      // hit distance
    InstanceColor, // one colour per instance
    NodeHeatmap,   // BVH nodes visited by the primary ray
    CacheCells,    // one colour per cache cell
    CacheIrradiance, // irradiance stored in the cell (/ pi, tonemapped)
    CacheSamples,  // sample weight of the cell (blue: new, red: full history)
    // Package 4: drawn by the PBR shaders (pbr_gi.hlsl), not by the overlay.
    ShadedIrradiance, // GI irradiance at the pixel (/ pi)
    ShadedIndirect,   // indirect diffuse light as shaded (with AO and GTAO)
    ShadedCoverage,   // green: cache, red: far field, blue: GI not applied
    ShadedSpecularScale, // factor on the environment reflection (white 1, black 0)
    Count,
};

struct SurfaceCacheSettings
{
    bool                  enabled   = false;
    SurfaceCacheDebugView debugView = SurfaceCacheDebugView::Normal;
    float                 overlay   = 1.0f;   // 1 = debug view only, 0 = scene only
    float                 distanceRange = 50.0f;   // metres shown white in the distance view

    // Radiance cache (package 3).
    uint32_t rayBudget      = 128000u;  // cache rays per frame
    float    rayLength      = 0.0f;     // m, 0 = unbounded; beyond it local probes, the sky only if nothing lies behind
    float    cellSize       = 0.5f;     // m, cell size near the camera
    float    levelDistance  = 8.0f;     // m from the camera with the smallest cells; doubles per level
    uint32_t maxSamples     = 256u;     // history length (sample weight cap, at least SC_LONG_HISTORY_FRAMES frames)
    uint32_t maxRaysPerCell = 32u;      // per visible cell and frame (cells outside the view: a quarter)
    bool     useCascades    = true;     // sun visibility from the CSM where it covers the hit (else rays)
    uint32_t registerStep   = 4u;       // one registration ray per 4 x 4 pixels
    uint32_t maxAge         = 3600u;    // frames without registration until a cell is freed (a freed cell that
                                        // comes back starts without history and breaks the probing chain behind it)

    // Shading (package 4).
    bool     apply          = true;     // the PBR shaders take the cache as indirect diffuse light
    float    strength       = 1.0f;     // 0 = probe/IBL only, 1 = GI, > 1 exaggerates the difference
    float    depthTolerance = 0.1f;     // upsampling: relative view-depth difference still taken
    // The resolve for shading in half resolution: a quarter of its cost, but the
    // upsampling assigns 2 x 2 pixel blocks to the wrong surface along edges
    // (frayed silhouettes, steps in room corners).
    bool     applyHalfResolution = false;

    // Final gather (package 5, shaders/surface_cache_gather.hlsl): the image
    // takes the light from far away from a cell and gathers what is close with a
    // short ray of its own (one per 4 x 4 pixels and frame, spread over time)
    // that reads the cache where it hits, instead of reading the cache at the
    // visible point. Off: the resolve of package 4 (for comparison).
    bool     finalGather = true;
    uint32_t gatherMaxHistory = 20u;    // frames a pixel averages over (at most 63). Lumen takes 10
                                        // (Temporal.MaxFramesAccumulated) because TSR averages again
                                        // afterwards; without TSR 10 flickered in Room 2 and 48 followed
                                        // a change of the light for 70 frames. Editor: "GI: history (frames)".
    float    exposureEv = 0.0f;         // exposure of the image (HDR colour *= 2^EV) for the bound per ray
    // Pixels per screen probe tile: 16 (Lumen High/Epic) or 8 (Cinematic; 4 times
    // the probes and rays). Car scene, seen from 50 m: 8 flickers 27 % less at
    // 2.5 times the cost of the gather. Editor: "GI: quality".
    uint32_t probeSpacing = 16u;

    // Far shadows of the sun (shaders/surface_cache_far_shadow.hlsl), after Unreal's
    // distance field shadows: beyond the shadow distance of the cascades an
    // occlusion ray through the cache's scene BVH, per pixel. Without
    // them the sun shines into enclosed rooms seen from further away than the
    // shadow distance. Editor: "GI: far shadows".
    bool     farShadows = true;

    // Fast mode: half the ray budget, and the radiance cascades spread their work over
    // two frames while something moves (RadianceCascadesResources::NextPhase) with a
    // bound of rays per probe. Faster, but light follows a change more slowly.
    bool     fast = false;
    [[nodiscard]] uint32_t FrameRays() const noexcept { return std::max(fast ? rayBudget / 2u : rayBudget, 1u); }
    bool     movingReceiversOnly = false;
    bool operator==(const SurfaceCacheSettings&) const = default;
};

// The debug views the PBR shaders draw themselves (giDebugView, pbr_gi.hlsl).
[[nodiscard]] constexpr bool IsShadedDebugView(SurfaceCacheDebugView view) noexcept
{
    return static_cast<uint32_t>(view) >= static_cast<uint32_t>(SurfaceCacheDebugView::ShadedIrradiance) &&
           view != SurfaceCacheDebugView::Count;
}

// FrameConstants::featureParams[8] (shaders/pbr_gi.hlsl).
struct SurfaceCacheFrameParams
{
    uint32_t flags = 0u;           // kSurfaceCacheShadeFlag*
    float    strength = 1.0f;
    uint32_t debugView = 0u;       // 0 none, 1 irradiance, 2 indirect diffuse, 3 coverage, 4 specular scale
    float    depthTolerance = 0.1f;
};
static_assert(sizeof(SurfaceCacheFrameParams) == 16u, "SurfaceCacheFrameParams layout");
inline constexpr uint32_t kSurfaceCacheShadeFlagEnabled = 1u << 0u;
// The opaque pass reads the far shadow (engine::renderer::bindings::surface_cache::kFarShadowTexture) for the light in
// bits kSurfaceCacheShadeFarLightShift.. (8 bits). Independent of Enabled.
inline constexpr uint32_t kSurfaceCacheShadeFlagFarShadow = 1u << 1u;
inline constexpr uint32_t kSurfaceCacheShadeFarLightShift = 8u;
inline constexpr FrameParameterBlockDesc kSurfaceCacheFrameParameterBlock{ "krom-surface-cache", 8u, 1u };

// GPU layout of the dispatch constants of the cache kernels and the overlay
// (cbuffer SurfaceCacheParams, shaders/surface_cache_common.hlsl).
struct SurfaceCacheConstants
{
    uint32_t capacityMask = 0u;
    uint32_t frame = 0u;
    uint32_t rayBudget = 0u;
    uint32_t tlasNodeCount = 0u;
    float    cellSize = 0.5f;
    float    levelDistance = 8.0f;
    float    rayLength = 0.0f;
    uint32_t maxRaysPerCell = 0u;
    uint32_t viewportWidth = 0u;
    uint32_t viewportHeight = 0u;
    uint32_t registerStep = 4u;
    uint32_t dirtyBoxCount = 0u;
    uint32_t maxAge = 0u;
    uint32_t flags = 0u;          // kSurfaceCacheFlag*
    uint32_t maxSamples = 0u;
    uint32_t materialCount = 0u;
    uint32_t materialIndex = 0u;
    uint32_t view = 0u;           // overlay
    float    overlayAlpha = 1.0f;
    float    viewScale = 50.0f;   // overlay: distance range or irradiance exposure
    float    albedoFactor[4] = { 1.0f, 1.0f, 1.0f, 0.0f };    // w: albedo texture bound
    float    emissionFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };  // w: emission texture bound
    // Final gather: the view of the last frame (layout as FrameConstants).
    float    prevViewProj[16] = {};
    float    prevInvViewProj[16] = {};
    float    prevCamera[4] = {};    // w: 1 if the last frame has a history
    float    prevForward[4] = {};
    uint32_t gatherFrame = 0u;
    uint32_t gatherMaxHistory = 32u;
    float    materialMetallic = 0.0f;    // material kernel: metallicFactor
    float    materialSpecular = 0.5f;    // material kernel: specularFactor (0.5 = dielectric F0 0.04)
    float    gatherMaxRayRadiance = 1e30f;   // final gather: bound of a ray's radiance (Lumen MaxRayIntensity / exposure)
    float    gatherPlaceSpacing = 0.0f;    // adaptive probe placement: the grid of this pass (0 = clear the lists)
    uint32_t gatherProbeSpacing = 16u;     // pixels per screen probe tile (SC_PROBE_SPACING)
    float    probeReach = 0.0f;          // XZ extent of the external gather, half that vertically
    // Far shadows (surface_cache_far_shadow.hlsl): the light's shadow distance
    // and strength (also when its cascades have nothing to draw this frame).
    float    farShadowDistance = 0.0f;
    float    farShadowStrength = 0.0f;
    float    farShadowPad[2] = {};
};
static_assert(sizeof(SurfaceCacheConstants) == 320u, "SurfaceCacheConstants layout");

// The material kernel also gets the graph of the material.
struct SurfaceCacheMaterialConstants : SurfaceCacheConstants
{
    float graphOutputs[4] = { -1.0f, -1.0f, 0.0f, 0.0f };
    float graphNodes[16][4] = {};
    float graphUV[8][4] = {};
};
static_assert(sizeof(SurfaceCacheMaterialConstants) == 720u, "SurfaceCacheMaterialConstants layout");

inline constexpr uint32_t kSurfaceCacheFlagIbl       = 1u << 0u;
inline constexpr uint32_t kSurfaceCacheFlagShadowMap = 1u << 1u;
inline constexpr uint32_t kSurfaceCacheFlagProbes    = 1u << 2u;
inline constexpr uint32_t kSurfaceCacheFlagApplyHalf = 1u << 3u;   // resolve for shading in half resolution
inline constexpr uint32_t kSurfaceCacheFlagFinalGather = 1u << 4u; // the image gathers its light (package 5)

// Counters of the cache kernels (SC_COUNTER_*, shaders/surface_cache_update.hlsl).
struct SurfaceCacheCounters
{
    uint32_t active = 0u;     // cells registered this frame
    uint32_t created = 0u;    // new cells
    uint32_t full = 0u;       // registrations that found no free slot
    uint32_t rays = 0u;
    uint32_t occupied = 0u;   // slots in use
    uint32_t evicted = 0u;
    float    change = 0.0f;   // mean relative change of the resolved cells (0..1)
    uint32_t resolved = 0u;
    float    meanRadiance = 0.0f;   // mean luminance of E / pi of the resolved cells
    uint32_t sunFromCascades = 0u;  // sun visibility lookups served by the CSM
    uint32_t sunRays = 0u;          // sun visibility from occlusion rays
    float    sunLit = 0.0f;         // mean sun visibility of those lookups (0..1)
    uint32_t fromHits = 0u;         // cells activated because cache rays hit them (outside the view)
    uint32_t chainBreaks = 0u;      // new cells whose key was still stored further along the chain
};

// Ray kinds of the measuring mode.
enum class SurfaceCacheRayKind : uint32_t
{
    Primary = 0,   // camera rays, closest hit (also feeds the others)
    Diffuse = 1,   // cosine-distributed ray from the primary hit, closest hit
    Occlusion = 2, // same rays, any hit
    Validate = 3,  // a 16 x 16 grid of camera rays, written out for the CPU check
};

// One timed dispatch of the measuring mode.
struct SurfaceCacheBenchPass
{
    std::string         name;         // render-graph pass name (GPU profiler)
    SurfaceCacheRayKind kind = SurfaceCacheRayKind::Primary;
    uint32_t            width = 0u;
    uint32_t            height = 0u;
    float               tMax = 0.0f;  // 0 = unbounded
};

// The world-space radiance cache of one output (package 3): an open-addressing hash grid in
// persistent buffers, held by the add-on (the render graph has no buffer
// import, doc/PLAN_GI.md finding 5).
struct SurfaceCacheGrid
{
    CacheLights previousLights{};
    static constexpr uint32_t kCapacity = 1u << 18u;   // slots (power of two)
    static constexpr uint32_t kMaxDirtyBoxes = 64u;
    static constexpr uint32_t kDirtyBoxFloats = 12u;   // three float4 per box (CollectDirtyBoxes)
    static constexpr uint32_t kCounterWords = 32u;
    static constexpr uint32_t kAccumWords = 13u;   // SC_ACCUM_WORDS (surface_cache_common.hlsl)
    static constexpr uint32_t kReadbackInterval = 16u;   // frames between counter readbacks
    static constexpr uint32_t kReadbackFrames = 4u;

    BufferHandle keys;        // uint per slot
    BufferHandle cellA;       // uint4 per slot: irradiance, weight
    BufferHandle cellB;       // uint4 per slot: position, normal
    BufferHandle cellFrame;   // uint per slot
    BufferHandle accum;       // kAccumWords uint per slot: this frame's sums and count, the change detector, the display
                              // value, the anchor distance, the direct light, the far part
    BufferHandle activeList;  // uint per slot
    BufferHandle pending;     // uint per slot: cells hit by cache rays, active next frame
    BufferHandle counters;    // kCounterWords uint
    BufferHandle readback;    // CPU copy of the counters
    FrameRingBuffer dirtyBoxes;   // 3 float4 per box
    uint32_t frame = 0u;      // 1-based, advanced per update
    bool     ready = false;

    // The dirty boxes the resolve step uploaded this frame (0: nothing moved); the
    // final gather shortens the history of the pixels around them.
    BufferHandle frameDirtyBoxes;
    uint32_t     frameDirtyBoxCount = 0u;

    // Changed regions (SceneBvh change list) waiting for the next update.
    std::vector<float> pendingBoxes;   // kDirtyBoxFloats per box

    uint32_t readbackWait = 0u;        // frames until the copied counters can be read
    uint32_t readbackFrameOfCopy = 0u;
    bool     readbackPending = false;
    SurfaceCacheCounters lastCounters;
    uint32_t lastCountersFrame = 0u;
};

// Shared by the three grid passes and the external gather. Only world-space
// data can be reused. Depth, shading and the image history advance every frame.
struct SurfaceCacheReuse
{
    struct Camera
    {
        std::array<float, 12> orientation{};
        std::array<float, 16> projection{};
        std::array<float, 4> ambient{};
        uint32_t layers = 0u;
        float lodError = 0.f;
        bool shadows = false;
        bool operator==(const Camera&) const = default;
    };
    struct Inputs
    {
        Camera camera;
        std::array<std::byte, kFrameFeaturePayloadBytes> lights{};
        uint32_t lightCount = 0u, shadowCount = 0u, shadowFilter = 0u, debug = 0u;
        float shadowStrength = 0.f, shadowBias = 0.f, shadowNormalBias = 0.f;
        SurfaceCacheSettings settings;
        uint64_t geometry = 0u, instances = 0u, materials = 0u;
        uint32_t width = 0u, height = 0u, samples = 0u, shadowSize = 0u;
        uint32_t irradiance = 0u, probes = 0u;
        float intensity = 0.f, reach = 0.f, smoothing = 0.f;
        bool operator==(const Inputs&) const = default;
    };
    Inputs previous{};
    math::Vec3 gridOrigin{}, probeOrigin{}, pendingOrigin{};
    uint32_t lastFrame = 0u;
    uint32_t stable = 0u;
    bool updateGrid = true, updateProbes = true;

    // Start with full-rate history. A stride coprime to the eight TAA offsets
    // visits all subpixel positions. Separate the two costly updates by one
    // frame, so each new probe field reads the newly resolved grid.
    // The gather publishes it two frames after tracing (accumulate, merge).
    static constexpr float kMaxRelativeChange = 0.01f;
    static constexpr uint32_t kWarmup = 96u;
    static constexpr uint32_t kPeriod = 5u;
    [[nodiscard]] bool Staggered() const noexcept { return stable >= kWarmup; }
    void Plan(const Inputs& inputs, uint32_t frame, bool eligible, const math::Vec3& eye, float radius)
    {
        // Both fields are in world space. Bound displacement from each actual
        // update, not just from the preceding frame. As in ScProbeDistance,
        // vertical motion counts twice.
        const auto close = [&](const math::Vec3& origin)
        {
            const math::Vec3 d = eye - origin;
            return std::abs(d.x) <= radius && std::abs(d.y) <= radius * 0.5f && std::abs(d.z) <= radius;
        };
        if (!eligible || frame != lastFrame + 1u || inputs != previous || !close(gridOrigin) || !close(probeOrigin))
            stable = 0u;
        else if (++stable == kWarmup + kPeriod)
            stable = kWarmup;
        previous = inputs;
        lastFrame = frame;
        updateGrid = stable <= kWarmup;
        updateProbes = stable < kWarmup || stable == kWarmup + 1u;
        if (updateGrid)
            gridOrigin = eye;
        if (updateProbes)
            pendingOrigin = eye;
        if (stable < kWarmup || stable == kWarmup + 3u)
            probeOrigin = pendingOrigin;
    }
};

struct SurfaceCacheWorldState
{
    SurfaceCacheReuse reuse;
    bool movingReceiversOnly = false;
    bool resetRequested = false;
    std::shared_ptr<const scene_bvh::SceneBvhWorld> scene;
    uint64_t collectedUpdate = 0u;
    SurfaceCacheGrid            grid;
    uint32_t                    idleExtractions = 0u;
};

// Mean albedo and emission per material (doc/PLAN_GI.md, finding 7), filled on
// the GPU from the smallest mips. The uploaded instance table carries the index
// into this table instead of the material handle.
struct SurfaceCacheMaterialTable
{
    struct Entry
    {
        uint32_t materialId = 0u;      // MaterialHandle value (MaterialSystem)
        uint64_t revision = UINT64_MAX;
        bool     dirty = true;
        bool     animated = false;     // its graph changes colour with the time
    };
    static constexpr uint32_t kUpdatesPerFrame = 64u;
    // Animated entries take turns: they would keep the others from their update.
    static constexpr uint32_t kAnimatedUpdatesPerFrame = 16u;

    BufferHandle buffer;               // 2 float4 per entry
    uint64_t     capacity = 0u;        // float4 elements
    std::vector<Entry> entries;
    uint64_t revision = 0u;
    uint32_t nextAnimated = 0u;
};

// Final gather of one view (package 5, screen probes): the textures that outlive the frame
// and the view of the last frame. The add-on owns the targets and renders into
// them itself; the frame graph only sees the finished GI texture.
struct SurfaceCacheViewState
{
    RenderTargetHandle probeTraces;  // 8 x 8 texels per screen probe: the radiance of each of its rays
    BufferHandle       probeRayInfo; // per ray of probeTraces: its texel and level (importance sampling)
    BufferHandle       probeAdaptive;  // adaptive probes: [0] count, [1 + i] pixel
    BufferHandle       probeTileLists; // adaptive probes per tile: count, then the indices
    RenderTargetHandle probeRays;    // 8 x 8 texels per screen probe: the radiance of each of its directions
    RenderTargetHandle probeRaysB;   // the same, the other side of the ray filter's ping-pong
    RenderTargetHandle probes;       // 3 x 3 texels per screen probe: its SH3, view depth and normal
    RenderTargetHandle temporal;   // this frame's rays blended into the history
    std::array<RenderTargetHandle, 2> history{};   // filtered result, [parity] is the last frame's
    std::array<RenderTargetHandle, 2> fastHistory{};   // mean of the last few frames only, same parity
    uint32_t width = 0u;
    uint32_t probeSpacing = 0u;   // the spacing the probe targets were made for
    uint32_t height = 0u;
    uint32_t parity = 0u;
    uint32_t frame = 0u;
    bool     historyValid = false;

    // The view the frame constants of this frame were built for.
    struct View
    {
        float viewProj[16] = {};
        float invViewProj[16] = {};
        float camera[4] = {};
        float forward[4] = {};
    };
    View current;                  // set by the frame constants contributor
    View previous;                 // the view of the frame history[parity] was gathered in
    SurfaceCacheReuse::Camera camera;
    bool currentKnown = false;
    uint32_t idleExtractions = 0u;
};

// What the extraction step hands to the passes of this view.
struct SurfaceCacheFrameData
{
    std::shared_ptr<SurfaceCacheWorldState> world;   // null: nothing to trace in this view
    std::shared_ptr<SurfaceCacheViewState>  view;    // final gather state of this view
};

// Measuring mode: averages the GPU time of the bench passes over kFrames frames.
struct SurfaceCacheBench
{
    enum class State : uint8_t { Idle, Warmup, Measuring, Readback };
    static constexpr uint32_t kWarmupFrames = 30u;
    static constexpr uint32_t kFrames = 200u;
    static constexpr uint32_t kReadbackFrames = 4u;

    State    state = State::Idle;
    uint32_t frame = 0u;
    std::vector<SurfaceCacheBenchPass> passes;
    std::vector<double>  sumMs;     // per pass
    std::vector<uint32_t> samples;  // per pass
    std::string backend;
    std::string label;              // e.g. scene name, written into the log line
    uint32_t instances = 0u;
    uint64_t triangles = 0u;
    std::vector<std::string> results;   // finished log lines of the last run

    // Radiance cache passes (package 3), averaged like the bench passes.
    // Plus the resolve for shading (package 4).
    static constexpr size_t kCachePassCount = 4u;
    static constexpr const char* kCachePassNames[kCachePassCount] = {
        "SurfaceCacheRegister", "SurfaceCacheRayTrace", "SurfaceCacheResolve", "SurfaceCacheApply" };
    std::array<double, kCachePassCount>   cacheSumMs{};
    std::array<uint32_t, kCachePassCount> cacheSamples{};
    // Opaque pass (MainOpaquePass) with or without GI in the PBR shaders.
    double   opaqueSumMs = 0.0;
    uint32_t opaqueSamples = 0u;
    double   resultApplyMs = 0.0;    // of the last finished run
    double   resultOpaqueMs = 0.0;
    struct CacheSample { uint32_t frame; float change; uint32_t active; uint32_t occupied; };
    std::vector<CacheSample> cacheTimeline;   // counter readbacks during the run
};

// GPU-against-CPU check of a grid of camera rays.
struct SurfaceCacheValidation
{
    static constexpr uint32_t kGrid = 16u;
    static constexpr uint32_t kRays = kGrid * kGrid;
    static constexpr uint32_t kWordsPerRay = 12u;
    static constexpr uint32_t kReadbackFrames = 4u;

    enum class State : uint8_t { Idle, Requested, Dispatched };
    State    state = State::Idle;
    uint32_t waitFrames = 0u;
    std::weak_ptr<SurfaceCacheWorldState> world;
    uint64_t version = 0u;          // SceneBvh::Version() the GPU traced: offsets into its tables too
    // The instances it traced, while animated holes move on before the readback.
    std::vector<collision::GpuBvhInstance> instances;
    std::string result;             // last result line

    void Capture(const collision::SceneBvh& scene)
    {
        version = scene.Version();
        // The first MoveAlpha can happen during readback, without changing Version().
        instances = scene.WideInstances();
    }
    [[nodiscard]] bool Matches(const collision::SceneBvh& scene) const
    {
        return version == scene.Version() && instances.size() == scene.WideInstances().size();
    }
};

class ISurfaceCacheGather;   // SurfaceCacheGather.hpp

struct SurfaceCacheGpuResources
{
    IDevice*             device = nullptr;
    SurfaceCacheSettings settings;
    bool                 supported = false;   // compute available on this backend
    // Register, select and remove providers only between frames. Screen
    // probes are built in. Projects may request a provider before initialization.
    [[nodiscard]] bool RegisterGather(std::string id, std::shared_ptr<ISurfaceCacheGather> provider,
                                      bool asDefault = false);
    void RequestGather(const std::string& id);
    void TickGather();
    void ResetGatherHistory();
    [[nodiscard]] uint64_t GatherRevision() const noexcept { return m_gatherRevision; }
    [[nodiscard]] const std::string& SelectedGatherId() const noexcept { return m_selectedId; }
    [[nodiscard]] std::vector<std::string> GatherIds() const;
    [[nodiscard]] bool UnregisterGather(const std::string& id, const ISurfaceCacheGather& owner);
    [[nodiscard]] const ISurfaceCacheGather* SelectedGather() const noexcept { return m_selectedGather.get(); }

    // Programs, created on first use while enabled.
    bool           programsReady = false;
    bool           programsFailed = false;
    ShaderHandle   csTrace;
    ShaderHandle   vsFullscreen;
    ShaderHandle   psOverlay;
    PipelineHandle traceCompute;
    // Resolve for shading (shaders/surface_cache_apply.hlsl): [0] depth, [1] MSAA depth.
    std::array<ShaderHandle, 2>   psApply{};
    std::array<PipelineHandle, 2> applyPipelines{};
    // Far shadows (shaders/surface_cache_far_shadow.hlsl): [0] depth, [1] MSAA depth.
    std::array<ShaderHandle, 2>   psFarShadow{};
    std::array<PipelineHandle, 2> farShadowPipelines{};
    // Final gather (shaders/surface_cache_gather.hlsl): GatherPass * 2 + (MSAA depth ? 1 : 0).
    enum GatherPass : uint32_t { kGatherRays = 0, kGatherComposite, kGatherRayFilter, kGatherProbeIntegrate,
                                 kGatherTemporal, kGatherFilter, kGatherOutput, kGatherPassCount };
    // Ray generation of the final gather (compute): [0] depth, [1] MSAA depth.
    std::array<ShaderHandle, 2>   csGatherGenerate{};
    std::array<PipelineHandle, 2> gatherGeneratePipelines{};
    // Placement of the adaptive probes (compute): [0] depth, [1] MSAA depth.
    std::array<ShaderHandle, 2>   csGatherPlace{};
    std::array<PipelineHandle, 2> gatherPlacePipelines{};
    std::array<ShaderHandle, kGatherPassCount * 2u>   psGather{};
    std::array<PipelineHandle, kGatherPassCount * 2u> gatherPipelines{};
    // Radiance cache kernels (shaders/surface_cache_update.hlsl).
    enum CacheKernel : uint32_t { kBegin = 0, kRegister, kTrace, kResolve, kAge, kMaterial, kPending, kRegisterOpaque, kTraceOpaque,
                                  kPendingRelight, kResolveUnlit, kCacheKernelCount };
    std::array<ShaderHandle, kCacheKernelCount>   cacheShaders{};
    std::array<PipelineHandle, kCacheKernelCount> cachePipelines{};
    SurfaceCacheMaterialTable materials;
    std::unordered_map<uint32_t, PipelineHandle> overlayPipelines;   // by output Format

    // Per-pixel results and statistics.
    BufferHandle primary;          // uint4 per pixel: t bits, octahedral normal, instance, nodes | stack << 16
    uint64_t     primaryCapacity = 0u;
    BufferHandle benchOut;         // uint per ray (keeps the bench dispatches alive)
    uint64_t     benchCapacity = 0u;
    // Statistics (kStatsWords uint): [0] max stack, [1] overflows, then per dispatch slot
    // (bench pass index; debug trace and check at the end) hits and dispatch count.
    static constexpr uint32_t kStatsWords = 64u;
    static constexpr uint32_t kDebugTraceSlot = 29u;
    static constexpr uint32_t kValidateSlot = 30u;
    BufferHandle stats;
    BufferHandle validate;         // kRays * kWordsPerRay uint
    std::array<BufferHandle, 2> readback{};   // 0: stats, 1: validation
    std::vector<BufferHandle> constants;      // per-dispatch constant buffers, used round-robin
    uint32_t     constantIndex = 0u;

    std::shared_ptr<scene_bvh::SceneBvhResources> sceneBvh;
    // PLAY and VIEW share scene geometry, but each output owns its light grid and history.
    struct ViewKey
    {
        const ecs::World* world = nullptr;
        uint32_t target = 0u;
        bool operator==(const ViewKey& o) const noexcept { return world == o.world && target == o.target; }
    };
    struct ViewKeyHash
    {
        size_t operator()(const ViewKey& k) const noexcept
        {
            return std::hash<const void*>()(k.world) ^ (std::hash<uint32_t>()(k.target) * 0x9E3779B97F4A7C15ull);
        }
    };
    std::unordered_map<ViewKey, std::shared_ptr<SurfaceCacheWorldState>, ViewKeyHash> worlds;
    std::unordered_map<ViewKey, std::shared_ptr<SurfaceCacheViewState>, ViewKeyHash> views;
    uint32_t frameCounter = 0u;

    SurfaceCacheBench      bench;
    SurfaceCacheValidation validation;
    bool                   statsReadbackPending = false;
    bool                   statsCopied = false;
    uint32_t               statsReadbackWait = 0u;
    uint32_t               lastMaxStack = 0u;
    uint32_t               lastOverflows = 0u;

    // Diagnostics for the editor (last extraction of a main view).
    uint32_t lastInstances = 0u;
    uint64_t lastTriangles = 0u;
    uint32_t lastPendingBlas = 0u;
    uint64_t lastVersion = 0u;
    uint32_t lastUploads = 0u;

private:
    std::unordered_map<std::string, std::shared_ptr<ISurfaceCacheGather>> m_gathers;
    std::shared_ptr<ISurfaceCacheGather> m_selectedGather;
    void ResolveGather();
    std::string m_requestedId;
    std::string m_defaultId;
    std::string m_selectedId = "screen_probes";
    bool m_missingGatherWarning = false;
    uint64_t m_gatherRevision = 0;
};

} // namespace engine::renderer::addons::surface_cache
