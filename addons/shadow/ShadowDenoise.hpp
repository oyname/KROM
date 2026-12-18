#pragma once
// =============================================================================
// KROM Engine - addons/shadow/ShadowDenoise.hpp
// Denoiser of the soft ray-traced shadows (ShadowMethod::Ray with a light size)
// in the shadow mask: one ray per pixel goes to a random point of the light,
// two blurs as wide as the penumbra and a reprojected history turn that into a
// soft shadow. Shaders: shaders/shadow_denoise.hlsl.
// =============================================================================
#include "core/Types.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RendererTypes.hpp"
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace engine::addons::shadow {

// Kernel sources, also compiled by the tests.
inline constexpr const char* kShadowDenoiseBlurPs = "#define KROM_SHADOW_DENOISE_BLUR 1\n#include \"shadow_denoise.hlsl\"\n";
inline constexpr const char* kShadowDenoiseResolvePs = "#define KROM_SHADOW_DENOISE_RESOLVE 1\n#include \"shadow_denoise.hlsl\"\n";

// Outputs of the mask pass beside the mask: penumbra width per channel (world
// units, -1 without a hit, 0 without a soft light), and depth with the packed face normal.
inline constexpr renderer::Format kShadowPenumbraFormat = renderer::Format::RGBA16_FLOAT;
inline constexpr renderer::Format kShadowSurfaceFormat = renderer::Format::RG32_FLOAT;
// The frame number in the noise wraps here.
inline constexpr uint32_t kShadowDenoiseFrames = 64u;
// Rays per pixel for a soft light the denoiser does not reach (no shadow mask
// in this view, or no free channel).
inline constexpr uint32_t kShadowRaysWithoutDenoiser = 4u;
// A history that was not written for more frames than this is dropped.
inline constexpr uint64_t kShadowHistoryMaxAge = 8u;

struct ShadowDenoiseConstants
{
    float previousViewProj[16] = {};
    float historyValid = 0.0f;
    float frame = 0.0f;
    float currentWeight = 0.1f;
    float boxWidth = 1.5f;
};
static_assert(sizeof(ShadowDenoiseConstants) == 80u, "must match ShadowDenoise in shaders/shadow_denoise.hlsl");

struct ShadowDenoiseView
{
    RenderTargetHandle history[2];
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t parity = 0u;   // history[parity] holds the last result
    bool     valid = false;
    uint64_t lastFrame = 0u;
    float    previousViewProj[16] = {};
};

struct ShadowDenoiseGpu
{
    ShaderHandle   blurShader, resolveShader;
    PipelineHandle blur, resolve;
    bool failed = false;
    std::vector<BufferHandle> constants;
    uint32_t constantIndex = 0u;
    // Key: PassFrameView::viewKey.
    std::unordered_map<uint64_t, ShadowDenoiseView> views;

    [[nodiscard]] bool Ready() const noexcept { return blur.IsValid() && resolve.IsValid(); }
};

bool EnsureShadowDenoise(renderer::IDevice& device, ShadowDenoiseGpu& gpu, ShaderHandle fullscreenVs);
// Gives histories back that no view used for a while; every view's frame calls it.
void TrimShadowDenoiseViews(renderer::IDevice& device, ShadowDenoiseGpu& gpu, uint64_t frame);
void ReleaseShadowDenoiseViews(renderer::IDevice& device, ShadowDenoiseGpu& gpu);
void ReleaseShadowDenoise(renderer::IDevice& device, ShadowDenoiseGpu& gpu);

struct ShadowDenoiseInputs
{
    TextureHandle mask, radius, surface;   // blur: raw mask and penumbra; resolve: outputs of the blur
    BufferHandle  perFrame;
    const float*  viewProj = nullptr;      // FrameConstants::viewProjMatrix
    uint64_t      viewKey = 0u;
    uint32_t      width = 0u;
    uint32_t      height = 0u;
    uint64_t      frame = 0u;
};
// Draws the first blur into the open render pass.
void DrawShadowDenoiseBlur(renderer::IDevice& device, renderer::ICommandList& cmd, ShadowDenoiseGpu& gpu,
                           const ShadowDenoiseInputs& in);
// Second blur and history, written together with the mask; opens its own render pass.
void DrawShadowDenoiseResolve(renderer::IDevice& device, renderer::ICommandList& cmd, ShadowDenoiseGpu& gpu,
                              const ShadowDenoiseInputs& in, RenderTargetHandle mask);

} // namespace engine::addons::shadow
