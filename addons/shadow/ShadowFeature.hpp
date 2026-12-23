#pragma once
#include "addons/shadow/ShadowExtraction.hpp"
#include "renderer/RenderFeatureInterfaces.hpp"
#include "renderer/RenderFrameConstants.hpp"
#include <cstdint>
#include <memory>

namespace engine::renderer::addons::scene_bvh { class SceneBvhResources; }

namespace engine::addons::shadow {

struct ShadowFeatureConfig
{
    uint32_t maxShadowLights = 16u;
    uint32_t maxShadowViews = 64u;
    uint32_t maxShadowAtlasResolution = 6144u;   // see ShadowExtractionConfig
    // Resolution and filter of the quality level for all lights (see
    // ShadowQualitySettings); null keeps the values of each light.
    std::shared_ptr<const ShadowQualitySettings> quality;
    // Ray-traced point/spot shadows (ShadowMethod::Ray) trace this scene BVH;
    // null: Ray lights use shadow maps.
    std::shared_ptr<renderer::addons::scene_bvh::SceneBvhResources> sceneBvh;
    // The Forward+ renderer is active (only its shaders trace the rays).
    bool forwardPlus = true;
};

// Shadow filter parameters in the add-on's frame parameter block, slots 5 and 6.
// The PBR shaders read them (shaders/pbr_shadow_poisson.*); keep both in sync.
//   featureParams[5]   = lightSizes: ShadowSettings::lightSize per shadow light 0..3
//                        (constant-buffer order, shadowLightMeta)
//   featureParams[6].x = lightSize of the first shadow-casting light (legacy lit)
//   featureParams[6].y = filterModes: ShadowFilter per shadow light 0..3, 4 bits each
//   featureParams[6].z = mask channel + 1 per visible light 0..9, 3 bits each (0 = no shadow)
//   featureParams[6].w = shadow distance of the sun (sunShadowDistance)
// Forward+ reads filter and light size per light from GpuShadowLightData::params.
struct ShadowFilterFrameParams
{
    float    lightSizes[4] = { 0.f, 0.f, 0.f, 0.f };
    float    lightSize = 0.f;
    uint32_t filterModes = 0u;
    uint32_t maskChannels = 0u;
    // Shadow distance of the sun, for the fade at its end: 0 without a sun that
    // has cascades, negative with several (the shader then looks each one up).
    float    sunShadowDistance = 0.f;

    void AddSunShadowDistance(float distance) noexcept
    {
        sunShadowDistance = sunShadowDistance == 0.f ? distance : -1.f;
    }
    void SetMaskChannel(uint32_t lightIndex, int32_t channel) noexcept
    {
        if (lightIndex < 10u && channel >= 0 && channel < 4)
            maskChannels |= static_cast<uint32_t>(channel + 1) << (3u * lightIndex);
    }
};
static_assert(sizeof(ShadowFilterFrameParams) == 32u, "ShadowFilterFrameParams must fill two slots");
static_assert(renderer::kMaxShadowLightsPerFrame <= 4u, "filterModes and lightSizes hold 4 lights");
inline constexpr renderer::FrameParameterBlockDesc kShadowFilterFrameParameterBlock{ "krom-shadow-filter", 5u, 2u };

[[nodiscard]] std::unique_ptr<renderer::IEngineFeature> CreateShadowFeature(
    ShadowFeatureConfig config = {});

// Shadow mask (ShadowFeature.cpp): on by default, off with the
// environment variable KROM_SHADOW_MASK=0. Switchable at run time for A/B
// comparisons in the same session (MCP render_settings_set "shadowMask");
// the frame graphs are rebuilt on a change.
void SetShadowMaskEnabled(bool enabled) noexcept;
[[nodiscard]] bool IsShadowMaskEnabled() noexcept;
// The start value (environment variable).
[[nodiscard]] bool ShadowMaskEnabledByDefault() noexcept;

// What the mask did in the last main view (with a depth prepass); MCP frame_stats.
struct ShadowMaskStats
{
    uint32_t lights = 0u;      // drawn shadow lights
    uint32_t rayLights = 0u;   // of these, ray-traced
    uint32_t unmasked = 0u;    // of these, without a mask channel
    bool     active = false;   // the opaque pass reads the mask
    bool     partial = false;  // and shades the unmasked lights itself
    bool     rayOnly = false;  // no shadow atlas in this view
    bool     denoised = false; // soft ray-traced shadows go through the denoiser
    bool     compiling = false; // shaders of the mask or its denoiser are not there yet
};
[[nodiscard]] ShadowMaskStats GetShadowMaskStats() noexcept;

} // namespace engine::addons::shadow
