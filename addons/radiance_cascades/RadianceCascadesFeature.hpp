#pragma once
// =============================================================================
// KROM Engine - addons/radiance_cascades/RadianceCascadesFeature.hpp
//
// Experiment: indirect diffuse light from radiance cascades in world space
// (shaders/radiance_cascades.hlsl) instead of the surface cache's final gather
// with screen probes. Probes and ray directions are fixed in the world, nothing
// is random; only the light of the probes and the pixels is smoothed over about 0.1 s.
//
// Up to four volumes of probes (levels) lie inside each other around the camera,
// each with twice the probe distance of the one before. The finest is computed
// every other frame, the others in turn in the frames between, a quarter of one each.
// The finest has all cascades, the others only two.
//
// Builds on the surface cache add-on, which keeps the scene BVH and the light of
// the surfaces, and delivers the GI texture in its place (SurfaceCacheGather.hpp).
// The host sets the settings and calls TickRadianceCascades() once per frame,
// between frames. Off by default; while off it holds no GPU data.
// =============================================================================
#include "addons/surface_cache/SurfaceCacheTypes.hpp"
#include "renderer/RenderFeatureInterfaces.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <chrono>
#include <vector>

namespace engine::renderer::addons::radiance_cascades {

struct RadianceCascadesSettings
{
    bool  enabled = false;
    float spacing = 0.5f;    // m between the probes of cascade 0 in the finest level; its volume is kDim times that
    uint32_t levels = 4u;    // 1..kLevels volumes; beyond the last one a pixel reads the cell of the surface cache
    float interval = 1.5f;   // length of the rays of cascade 0, in probe distances
    // m a pixel looks around itself, with rays from its surface; what is farther away
    // comes from the probes. Shorter than about two probe distances, soft shadows
    // become coarse.
    float nearRange = 2.0f;
    float overlap = 0.87f;   // how much earlier the rays of the next cascade start, in its probe distances
    float smoothing = 0.1f;        // s a probe, and then a pixel, takes to follow a change (time constant); 0: at once
    float outerSmoothing = 0.3f;   // the same for the outer levels, which are computed less often
};

// GPU layout of RadianceCascadeParams (shaders/radiance_cascades.hlsl).
struct RadianceCascadesConstants
{
    float    origin[3] = {};
    float    spacing = 0.5f;
    uint32_t dim[3] = {};
    uint32_t cascade = 0u;
    float    interval = 0.75f;   // m
    float    overlap = 0.87f;
    float    nearRange = 2.0f;   // m
    float    blend = 1.0f;       // share of this frame in the probes' light; 1: no history
    int32_t  historyShift[3] = {};   // probe of the last frame at the place of probe 0 (cascade 0)
    uint32_t level = 0u;         // kNoLevel: nothing to read yet (output pass)
    uint32_t firstRay = 0u;      // of the dispatch (trace pass)
    uint32_t pad[3] = {};
};
static_assert(sizeof(RadianceCascadesConstants) == 80u, "RadianceCascadesConstants layout");

struct RadianceCascadesResources
{
    static constexpr uint32_t kCascades = 4u;                 // RC_CASCADES
    static constexpr uint32_t kLevels = 4u;                   // RC_LEVELS
    static constexpr uint32_t kNoLevel = 0xFFFFFFFFu;         // RC_NO_LEVEL
    static constexpr uint32_t kDim[3] = { 48u, 24u, 48u };    // probes of cascade 0, multiples of 8
    enum Kernel : uint32_t { kLinks = 0, kTrace, kIntegrate, kKernelCount };

    RadianceCascadesSettings settings;
    IDevice* device = nullptr;
    std::weak_ptr<surface_cache::SurfaceCacheGpuResources> surfaceCache;

    bool ready = false;    // programs and buffers exist: the add-on gathers
    bool failed = false;   // do not try again until it is switched off and on
    std::array<ShaderHandle, kKernelCount>   shaders{};
    std::array<PipelineHandle, kKernelCount> pipelines{};
    ShaderHandle                  vsFullscreen;
    static constexpr uint32_t kOutputCount = 7u;   // enum Output in the .cpp
    std::array<ShaderHandle, kOutputCount>   psOutput{};
    std::array<PipelineHandle, kOutputCount> outputPipelines{};
    // What a level needs while it is computed.
    struct Work
    {
        BufferHandle links;      // uint per probe, all cascades
        BufferHandle radiance;   // uint per ray, all cascades
    };
    Work frameWork;   // for what starts and ends in the same frame
    // The light of the probes, one per view (scene, game). They stand still in
    // the world, so no camera movement smears it. And the image of the last frame.
    struct View
    {
        struct Level
        {
            float origin[3] = {};
            float spacing = 0.0f;    // 0: not computed yet
            uint32_t current = 0u;   // the newest of histories
            std::chrono::steady_clock::time_point time{};
        };
        BufferHandle light;                        // RC_PROBE_WORDS per probe of cascade 0, all levels
        std::array<BufferHandle, 2> histories{};   // RC_HISTORY_WORDS per probe of cascade 0, all levels
        Work work;                                 // for the job
        std::array<Level, kLevels> levels{};
        // An outer level is computed over kJobSteps frames for the place it had
        // at the first one; its result replaces the old one at the last.
        RadianceCascadesConstants job;
        bool outerTurn = false;                    // whether the last frame computed outer levels
        uint32_t jobStep = 0u;                     // 0: the next level starts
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
    static constexpr uint32_t kJobSteps = 4u;
    std::array<View, 2> views{};     // the second gets its buffers when a second view asks
    uint32_t viewsWanted = 1u;
    std::vector<BufferHandle> constants;   // used round-robin
    uint32_t constantIndex = 0u;
    std::array<BufferHandle, 8> lastViews{};   // gLastView, used round-robin
    uint32_t lastViewIndex = 0u;
};

// Shader sources (also compiled by the tests).
extern const char* const kRadianceCascadesKernelHlsl[RadianceCascadesResources::kKernelCount];
extern const char* const kRadianceCascadesKernelNames[RadianceCascadesResources::kKernelCount];
extern const char* const kRadianceCascadesOutputHlsl[RadianceCascadesResources::kOutputCount];
extern const char* const kRadianceCascadesOutputNames[RadianceCascadesResources::kOutputCount];

// The volume of a level around a camera. Its corner moves in steps of the level's
// coarsest probe distance, so the probes stay where they are in the world.
[[nodiscard]] RadianceCascadesConstants MakeRadianceCascadesConstants(const RadianceCascadesSettings& settings,
                                                                      const float camera[3], uint32_t level = 0u);

std::unique_ptr<IEngineFeature> CreateRadianceCascadesFeature(
    std::shared_ptr<surface_cache::SurfaceCacheGpuResources> surfaceCache,
    std::shared_ptr<RadianceCascadesResources>* outResources);

// Creates or releases the GPU data as the settings ask for. Between frames.
void TickRadianceCascades(RadianceCascadesResources& res);

} // namespace engine::renderer::addons::radiance_cascades
