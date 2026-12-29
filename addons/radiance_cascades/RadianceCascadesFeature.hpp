#pragma once
// =============================================================================
// KROM Engine - addons/radiance_cascades/RadianceCascadesFeature.hpp
//
// Indirect diffuse light from split radiance cascades (shaders/radiance_cascades.hlsl)
// instead of the surface cache's final gather with screen probes. Probes exist only
// where something visible is; one ray per 2 x 2 pixels feeds them, sorted by how
// far it went. Their sums, and then the image, are kept over about 0.1 s.
//
// Builds on the surface cache add-on, which keeps the scene BVH and the light of
// the surfaces, and delivers the GI texture in its place (SurfaceCacheGather.hpp).
// The host sets the settings and calls TickRadianceCascades() once per frame,
// between frames. Off by default; while off it holds no GPU data.
// =============================================================================
#include "addons/surface_cache/SurfaceCacheTypes.hpp"
#include "renderer/RenderFeatureInterfaces.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace engine::renderer::addons::radiance_cascades {

inline constexpr const char* kShaderExperiments[] = {
    "KROM_OPT_CASCADES", "KROM_OPT_RC_STABLE"
};

struct RadianceCascadesSettings
{
    bool  enabled = false;
    // m between the finest probes. A level of detail reaches 28 of its probe
    // distances from the camera, each next one twice as far, four in all; beyond
    // the last a pixel reads the cells of the surface cache.
    float spacing = 0.25f;
    float smoothing = 0.1f;   // s the probes, and then the image, take to follow a change (time constant); 0: at once
    float calmSmoothing = 0.3f;   // s for the probes while the scene rests (RadianceCascadesCalm)
    // Half of the rays of a probe go where its light came from in the last frame instead
    // of evenly over the hemisphere: less noise from as many rays. Without effect
    // above RadianceCascadesResources::RecordsFit.
    bool  adaptiveHemisphere = false;
    // 2, 4: with it a probe sends a half or a quarter of its rays (at least 32): faster
    // instead of calmer. The rays aimed at listed lamps stay.
    uint32_t rayDivisor = 1u;
};

// Averages the probes longer while nothing that lights the scene changes: less flicker
// from as many rays. A change is followed as fast as with the short time at once.
struct RadianceCascadesCalm
{
    static constexpr float kRest = 0.5f;   // s without a change before the long time

    uint64_t scene = 0u;    // of the last frame, see Decay
    float    rested = 0.0f;
    bool     known = false, calm = false;

    // The weight of the last frames after 'elapsed' s. 'now' names geometry, materials and
    // lights of this frame.
    [[nodiscard]] float Decay(uint64_t now, float elapsed, float shortTime, float longTime) noexcept
    {
        rested = known && now == scene ? std::min(rested + elapsed, kRest) : 0.0f;
        scene = now;
        known = true;
        const bool rests = rested >= kRest && longTime > shortTime;
        float decay = std::exp(-elapsed / (rests ? longTime : shortTime));
        if (calm && !rests)
            decay *= shortTime / longTime;   // the sums hold that many more frames
        calm = rests;
        return decay;
    }
};

// GPU layout of RadianceCascadeParams (shaders/radiance_cascades.hlsl).
struct RadianceCascadesConstants
{
    float    camera[3] = {};
    float    spacing = 0.0f;    // 0: no probes, the cells only
    uint32_t size[2] = {};      // half-resolution texels
    uint32_t cascade = 0u;
    uint32_t frame = 0u;
    float    decay = 0.0f;      // weight of the sums of the last frames
    uint32_t flags = 0u;        // Flags
    uint32_t emitterSampling = 0u; // 0: uniform, 1: measure only, 2: guide
    uint32_t rayCap = 0u;       // about so many rays per probe of cascade 0 and frame; 0: one per texel

    enum Flags : uint32_t
    {
        kStats = 1u,        // RC_ACCUMULATE measures the fullest bins (a diagnosis copy is taken)
        kGuideLearn = 2u,   // RC_IRRADIANCE keeps where the light came from (adaptive hemisphere)
        kGuideRays = 4u,    // RC_TRACE aims by what the last state kept
        kIndexLevelsShift = 4u,  // 4 bits: RadianceCascadesEmitterIndexLevels
        kRayDivisorShift = 8u,   // the bits above: RadianceCascadesSettings::rayDivisor
    };
};
static_assert(sizeof(RadianceCascadesConstants) == 48u, "RadianceCascadesConstants layout");

struct RadianceCascadesResources
{
    // The sizes of shaders/radiance_cascades.hlsl.
    static constexpr uint32_t kCascades = 4u;                                      // RC_CASCADES
    static constexpr uint32_t kPool[kCascades] = { 4096u, 2048u, 512u, 128u };     // RC_POOL
    static constexpr uint32_t kTableWords = 4u * (131072u + 16384u + 2048u + 256u);   // RC_TABLE
    static constexpr uint32_t kSlots = 4096u + 2048u + 512u + 128u;                // RC_SLOTS
    static constexpr uint32_t kBins = 3670016u;                                    // RC_BIN_BASE[3] + 128 * 8192
    static constexpr uint32_t kDepthBins = 2621440u;                               // RC_DEPTH_BINS: cascades 0-2
    static constexpr uint32_t Directions(uint32_t cascade) { return 128u << (2u * cascade); }

    static constexpr uint32_t kRayGuideWords = 16u;                                // per probe of cascade 0, RC_RAY_GUIDE

    // RcRecordsFit: a record per half-resolution texel fits into the bins. The adaptive
    // hemisphere keeps the weight of a ray there. Up to 1.35 million texels, so not in 4K.
    static constexpr bool RecordsFit(uint32_t width, uint32_t height)
    {
        return uint64_t(width) * height <= (3ull * kBins + 2ull * kDepthBins) / 12u;
    }

    enum Kernel : uint32_t
    {
        kClear = 0, kMark, kMarkMs, kCount, kCountMs, kGather, kChain, kClearBins, kTrace, kTraceMs,
        kAccumulate, kMerge, kIrradiance, kEmitters, kEmissive, kReduce, kEmitterPower, kEmitterSelect, kEmitterSort,
        kTraceOpaque, kTraceOpaqueMs, kArgs, kBuildList, kBuildListMs, kRankList,
        kListTrace, kListTraceMs, kListOpaque, kListOpaqueMs, kKernelCount
    };
    // The records RC_ARGS writes (DispatchIndirectArgs): the directions of the probes a
    // cascade has, in groups of 64 and of 128, and a group per probe of cascade 0.
    enum IndirectArgs : uint32_t
    {
        kArgsBins64 = 0, kArgsBins128 = kCascades, kArgsProbes = 2u * kCascades, kArgsCount
    };
    static constexpr uint32_t kArgsList = kArgsCount;
    static constexpr bool ListFits(uint32_t w, uint32_t h)
    {
        return uint64_t(w) * h <= (3ull * kBins + 2ull * kDepthBins - 1u) / 13u;
    }
    enum Output : uint32_t
    {
        kOutput = 0, kOutputMs, kBlurX, kBlurY, kUpsample, kUpsampleMs, kTemporal, kOutputCount
    };

    RadianceCascadesSettings settings;
    IDevice* device = nullptr;
    std::weak_ptr<surface_cache::SurfaceCacheGpuResources> surfaceCache;

    bool ready = false;    // programs and buffers exist: the add-on gathers
    bool failed = false;   // do not try again until it is switched off and on
    std::array<ShaderHandle, kKernelCount>   shaders{};
    std::array<PipelineHandle, kKernelCount> pipelines{};
    ShaderHandle                             vsFullscreen;
    std::array<ShaderHandle, kOutputCount>   psOutput{};
    std::array<PipelineHandle, kOutputCount> outputPipelines{};
    // What starts and ends in one frame of a view, shared by the views.
    BufferHandle args;         // IndirectArgs of the traced probes, as work; invalid: every pass covers the whole pools
    BufferHandle work, bins;   // bins: after RC_ACCUMULATE also the merged light and the irradiance
    // What a view keeps from frame to frame (scene, game).
    struct View
    {
        std::array<BufferHandle, 2> states{};   // table, keys and sums of the probes, this frame's and the last
        uint32_t current = 0u;                  // the newest of states
        uint32_t frame = 0u;
        bool known = false;                     // the other state holds the last frame of this view
        bool guided = false;                    // and where its light came from (kGuideLearn)
        float spacing = 0.0f;                   // of the probes in the states: a key means another place under another one
        float camera[3] = {};                   // of the last frame: a jump beyond the probes drops what they kept
        float raysCamera[3] = {};               // of the newest rays, and where it looked (SeesProbes)
        float raysForward[3] = {};
        std::chrono::steady_clock::time_point traced{};
        RadianceCascadesCalm calm;
        // Half-resolution light of the last frames, made by TickRadianceCascades in
        // the size the passes asked for.
        struct Image
        {
            std::array<RenderTargetHandle, 2> targets{};
            uint32_t width = 0u, height = 0u;
            uint32_t wantedWidth = 0u, wantedHeight = 0u;
            uint32_t current = 0u;   // the newest of targets
            bool valid = false;      // it holds the last frame, seen from lastView
            surface_cache::SurfaceCacheViewState::View lastView;
            std::chrono::steady_clock::time_point time{};
        };
        Image image;
        std::weak_ptr<surface_cache::SurfaceCacheViewState>  view;
        std::weak_ptr<surface_cache::SurfaceCacheWorldState> world;
        std::chrono::steady_clock::time_point time{};   // last use
    };
    std::array<View, 2> views{};     // the second gets its buffers when a second view asks
    uint32_t viewsWanted = 1u;
    // Pending work uses the other state. Only completion publishes it.
    RadianceCascadesConstants pending{};
    // Finish: Accumulate and Merge. Skip: no work, the probes stay as they are.
    enum class Phase { Full, Rays, Accumulate, Merge, Finish, Skip };
    // What a frame does. usable: this view has complete probes in the shared buffers.
    // staggered, updateProbes: the plan of a resting scene (SurfaceCacheReuse).
    // spread: fast mode, and the camera still sees what the newest rays saw: rays in
    // one frame, the rest in the next, about the same cost each. pending: what the
    // work begun waits for (Full: nothing).
    [[nodiscard]] static constexpr Phase NextPhase(bool usable, bool staggered, bool updateProbes, bool spread, Phase pending)
    {
        if (!usable || (!staggered && !spread))
            return Phase::Full;
        if (staggered)
            return updateProbes ? Phase::Rays : pending != Phase::Full ? pending : Phase::Skip;
        return pending == Phase::Full ? Phase::Rays : pending == Phase::Accumulate ? Phase::Finish : pending;
    }
    static constexpr uint32_t kFastRayCap = 512u;   // rays per probe of cascade 0 in the fast mode
    Phase nextPhase = Phase::Full;
    const View* traced = nullptr;    // whose probes the shared buffers hold
    std::array<BufferHandle, 128> constants{};   // used round-robin
    uint32_t constantIndex = 0u;
    std::array<BufferHandle, 8> lastViews{};      // gLastView, used round-robin
    uint32_t lastViewIndex = 0u;

    // Diagnosis only (MCP rc_probe_debug): the probe buffers of one traced frame,
    // copied to the CPU. Changes nothing in the frame.
    struct DebugCopy
    {
        enum class State : uint32_t { Idle, Requested, Copied, Ready };
        State state = State::Idle;
        uint32_t wait = 0u;                        // frames until the copies may be mapped
        std::array<BufferHandle, 4> readback{};    // state, work, merged, irradiance
        std::vector<uint32_t> stateWords, work, merged, irradiance;
        float camera[3] = {};
        float spacing = 0.0f;
        uint32_t size[2] = {};
    };
    DebugCopy debugCopy;
};

// Shader sources (also compiled by the tests).
extern const char* const kRadianceCascadesKernelHlsl[RadianceCascadesResources::kKernelCount];
extern const char* const kRadianceCascadesKernelNames[RadianceCascadesResources::kKernelCount];
extern const char* const kRadianceCascadesOutputHlsl[RadianceCascadesResources::kOutputCount];
extern const char* const kRadianceCascadesOutputNames[RadianceCascadesResources::kOutputCount];

// Index bytes of the emitter key (RcEmitterIndexLevels in the shader): enough for
// every instance index below the leaf slots of a TLAS of tlasNodeCount wide nodes and
// below instanceCount (a TLAS of the resting instances alone has fewer slots).
// The emitter selection runs RC_EMITTER_POWER and RC_EMITTER_SELECT once more per
// key level: 1 (strength within the class) + this many.
[[nodiscard]] constexpr uint32_t RadianceCascadesEmitterIndexLevels(uint32_t tlasNodeCount, uint32_t instanceCount = 0u)
{
    const uint64_t slots = std::max(uint64_t(tlasNodeCount) * 4u, uint64_t(instanceCount));
    uint32_t bits = 1u;
    while (bits < 32u && (uint64_t(1) << bits) < slots)
        ++bits;
    return (bits + 7u) / 8u;
}

// Do probes made from one camera still cover another one? Then they may be shown a
// frame later (fast mode). The levels of detail overlap by a tenth of their reach, so
// a smaller step finds its probes; a turn uncovers a strip at the edge of the image,
// which reads the cells of the surface cache until the next rays.
[[nodiscard]] bool RadianceCascadesSeesProbes(const float camera[3], const float forward[3],
                                              const float raysCamera[3], const float raysForward[3], float spacing);

// Bytes of GPU memory the add-on holds with the given number of views.
[[nodiscard]] uint64_t RadianceCascadesMemory(uint32_t views);

std::unique_ptr<IEngineFeature> CreateRadianceCascadesFeature(
    std::shared_ptr<surface_cache::SurfaceCacheGpuResources> surfaceCache,
    std::shared_ptr<RadianceCascadesResources>* outResources);

// Creates or releases the GPU data as the settings ask for. Between frames.
void TickRadianceCascades(RadianceCascadesResources& res);

// Diagnosis: asks for a copy of the probes of the next traced frame (between frames).
// False when the cascades are not running.
bool RequestRadianceCascadesDebugCopy(RadianceCascadesResources& res);
[[nodiscard]] bool RadianceCascadesDebugCopyReady(const RadianceCascadesResources& res);
// JSON report of the light the output pass gives a pixel at P with normal n, recomputed
// on the CPU from the copy: the probes around P, their rays, known share, light, weight,
// the light of their own rays against that merged from the next cascades, and the
// probes of cascade 1 the merge reads.
[[nodiscard]] std::string RadianceCascadesProbeReport(const RadianceCascadesResources& res,
                                                      const float P[3], const float n[3]);
// Writes the copy as raw files (state.bin, work.bin, merged.bin, irradiance.bin, meta.json)
// into a folder that exists. False on a write error.
bool RadianceCascadesDumpDebugCopy(const RadianceCascadesResources& res, const std::string& folderUtf8);

} // namespace engine::renderer::addons::radiance_cascades
