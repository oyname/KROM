#pragma once
#include <atomic>
#include "addons/lighting/ShadowTypes.hpp"
#include "ecs/World.hpp"
#include "renderer/RenderExtractionContext.hpp"
#include <memory>
#include <vector>

namespace engine::renderer::addons::scene_bvh { struct SceneBvhWorld; }

namespace engine::addons::shadow {

// Shadow-map quality of the render quality level (project / player setting).
// When set, it replaces resolution and filter of every light: lights keep only
// scene values such as distance, cascades, bias and strength (as in Unreal).
// The application owns it and may change it between frames.
struct ShadowQualitySettings
{
    uint32_t     directionalResolution = 2048u;   // tile edge of each sun cascade
    uint32_t     localResolution = 1024u;         // tile edge of each point/spot view
    ShadowFilter filter = ShadowFilter::Tent5x5;
};

// Ray-traced point/spot shadows (ShadowMethod::Ray), shared by the shadow
// feature and its extraction step. All views of a frame share it, so nothing
// in it may describe a single view: whether the BVH can be traced is decided
// per view from that view's SceneBvhFrameData (ShadowRayBvhUsable).
struct ShadowRayState
{
    static constexpr uint64_t kNever = UINT64_MAX;
    // Set once by the feature: compute pipelines and Forward+ are there.
    std::atomic<bool> capable{ false };
    // Written by the extraction of every view: the newest frame seen, and the
    // last frame in which a view had a light asking for Ray. A view without
    // one (material preview) must not cancel the request of another view.
    std::atomic<uint64_t> latestFrame{ 0u };
    std::atomic<uint64_t> requestFrame{ kNever };
    // Shader readiness, written before the draws of every view with a light
    // asking for Ray (ShadowFeature.cpp) and read by the next extraction: until
    // the ray variants of the drawn materials are built the lights keep their
    // shadow maps. Without checkShaders (no shader runtime) they always count
    // as ready.
    std::atomic<bool> checkShaders{ false };
    std::atomic<bool> shadersFailed{ false };          // a variant cannot be built: maps for good
    std::atomic<uint64_t> shadersReadyFrame{ kNever };
    std::atomic<uint64_t> shadersPendingFrame{ kNever };
};

// Frames without a missing variant before Ray lights leave their shadow maps
// (again): a scene that streams materials in does not switch back and forth.
inline constexpr uint64_t kShadowRayReadyHoldFrames = 10u;
// A readiness result older than this says nothing about the current materials.
inline constexpr uint64_t kShadowRayReadyMaxAge = 120u;

// The ray variants of the materials drawn lately can be used in this frame.
[[nodiscard]] bool ShadowRayShadersReady(const ShadowRayState* state, uint64_t frameId) noexcept;

// Frames a Ray request outlives its last light (all views together): the
// scene BVH extraction runs before the shadow extraction and reads the
// request of the previous frame.
inline constexpr uint64_t kShadowRayRequestHoldFrames = 2u;

// Some view of the last frames has a light asking for Ray: keep the scene BVH.
[[nodiscard]] bool ShadowRayRequested(const ShadowRayState* state) noexcept;

// The scene BVH of a view can draw ray-traced shadows: uploaded, not empty,
// and no shadow caster left out while its BLAS builds (it would cast none).
// Otherwise Ray lights take their shadow maps in that view.
[[nodiscard]] bool ShadowRayBvhUsable(const renderer::addons::scene_bvh::SceneBvhWorld* world) noexcept;

struct ShadowExtractionConfig
{
    uint32_t maxShadowLights = 16u;
    uint32_t maxShadowViews = 64u;
    // Square atlas cap in texels. 6144 (D32, about 150 MB) holds four 2048 sun
    // cascades next to the tiles of local lights; the atlas only grows that
    // large when the lights need it.
    uint32_t maxShadowAtlasResolution = 6144u;
    uint32_t hysteresisFrames = 3u;
    std::shared_ptr<const ShadowQualitySettings> quality;   // null: per-light values
    std::shared_ptr<ShadowRayState> ray;                    // null: Ray lights use Map
};

// Ray-traced shadows can be drawn in a view: capable, and the view's scene BVH
// (null: none, as in previews) is usable. With the shadow mask the mask pass
// traces them, otherwise the Forward+ passes.
[[nodiscard]] bool ShadowRayTracingAvailable(const ShadowRayState* state,
                                             const renderer::addons::scene_bvh::SceneBvhWorld* world) noexcept;

// Frames the atlas must be larger than needed before it shrinks.
inline constexpr uint32_t kShadowAtlasShrinkDelayFrames = 120u;

// Lights that held a shadow mask channel while not all of them fitted, per
// world and view: they keep it unless another light is clearly more important.
struct ShadowMaskChannelHistory
{
    uint64_t world = 0u;
    uint64_t view = 0u;
    uint64_t lastFrame = 0u;
    std::vector<EntityID> lights;
};

struct ShadowExtractionTemporalState
{
    std::vector<ShadowMaskChannelHistory> maskChannels;
    std::vector<std::pair<EntityID, uint32_t>> localShadowRetention;
    uint32_t stableAtlasSize = 0u;
    uint32_t framesAtlasTooLarge = 0u;
};

// Baut einen gemeinsamen Shadow-Plan fuer alle relevanten Schattenlichter.
// Der aktuelle Renderpfad verwendet daraus einen ausgewaehlten Request, die
// CPU-Datenhaltung bleibt aber bereits lichttyp-uebergreifend.
void ExtractShadow(const renderer::SceneExtractionContext& context,
                   ShadowExtractionConfig config = {},
                   ShadowExtractionTemporalState* temporalState = nullptr);

} // namespace engine::addons::shadow
