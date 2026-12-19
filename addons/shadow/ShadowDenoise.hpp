#pragma once
// =============================================================================
// KROM Engine - addons/shadow/ShadowDenoise.hpp
// Denoiser of the soft ray-traced shadows (ShadowMethod::Ray with a light size)
// in the shadow mask: one ray per pixel goes to a random point of the light,
// two blurs as wide as the penumbra and a reprojected history turn that into a
// soft shadow. Shaders: shaders/shadow_denoise.hlsl.
// =============================================================================
#include "addons/shadow/ShadowMaskChannels.hpp"
#include "addons/shadow/ShadowShaderCompile.hpp"
#include "core/Types.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RendererTypes.hpp"
#include "renderer/ShaderRuntime.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace engine::addons::shadow {

// Kernel sources, also compiled by the tests.
inline constexpr const char* kShadowDenoiseBlurPs = "#define KROM_SHADOW_DENOISE_BLUR 1\n#include \"shadow_denoise.hlsl\"\n";
inline constexpr const char* kShadowDenoiseResolvePs = "#define KROM_SHADOW_DENOISE_RESOLVE 1\n#include \"shadow_denoise.hlsl\"\n";

// Outputs of the mask pass beside the mask: soft light and penumbra width per
// channel (shaders/shadow_penumbra_code.hlsl), and depth with the packed face normal.
inline constexpr renderer::Format kShadowPenumbraFormat = renderer::Format::RGBA16_FLOAT;
inline constexpr renderer::Format kShadowSurfaceFormat = renderer::Format::RG32_FLOAT;
// History: the mask (8 bits would stop a tenth of a step short of the target),
// and the depth it belongs to with the lights and the number of frames in it.
inline constexpr renderer::Format kShadowHistoryFormat = renderer::Format::RGBA16_FLOAT;
inline constexpr renderer::Format kShadowHistorySurfaceFormat = renderer::Format::RG32_FLOAT;
// The frame number in the noise wraps here.
inline constexpr uint32_t kShadowDenoiseFrames = 64u;
// Rays per pixel for a soft light the denoiser does not reach (no shadow mask
// in this view, or no free channel).
inline constexpr uint32_t kShadowRaysWithoutDenoiser = 4u;
// A history that was not written for more frames than this is dropped.
inline constexpr uint64_t kShadowHistoryMaxAge = 8u;

// What a ray-traced light puts into its entry of the light buffer.
struct ShadowRaySampling
{
    float directRays = 1.0f;   // passes that shade directly: noise that stands still
    float maskRays = 1.0f;     // shadow mask pass
    float noiseFrame = 0.0f;   // mask pass only
};
// One ray per pixel only where the denoiser follows; hard shadows need no more.
[[nodiscard]] ShadowRaySampling SelectShadowRaySampling(float lightSize, bool denoised, uint64_t frame) noexcept;

// Position of sample 0 from the pixel centre, in pixels (the standard sample
// patterns of D3D and Vulkan): where the mask pass reads an MSAA depth.
[[nodiscard]] std::array<float, 2> ShadowMaskSampleOffset(uint32_t samples) noexcept;

// Frames the history of each channel holds the lights of `keys`: one more than
// before, 0 for a channel whose lights changed, after a pause or without a history.
[[nodiscard]] std::array<float, kShadowMaskChannelCount> NextShadowChannelAges(
    const std::array<float, kShadowMaskChannelCount>& ages, const ShadowMaskChannelKeys& previousKeys,
    const ShadowMaskChannelKeys& keys, bool valid, uint64_t lastFrame, uint64_t frame) noexcept;

struct ShadowDenoiseConstants
{
    float previousViewProj[16] = {};
    float previousInvViewProj[16] = {};
    float channelAge[kShadowMaskChannelCount] = {};
    float pad0 = 0.0f;
    float frame = 0.0f;
    float currentWeight = 0.1f;
    float boxWidth = 1.5f;
    float sampleOffset[2] = {};
    float previousSampleOffset[2] = {};
};
static_assert(sizeof(ShadowDenoiseConstants) == 176u, "must match ShadowDenoise in shaders/shadow_denoise.hlsl");

struct ShadowDenoiseView
{
    RenderTargetHandle history[2];
    RenderTargetHandle surface[2];
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t parity = 0u;   // history[parity] holds the last result
    bool     valid = false;
    bool     failed = false;   // no targets of this size, not tried again
    uint64_t lastFrame = 0u;   // asked for last
    uint64_t historyFrame = 0u;   // written last
    float    previousViewProj[16] = {};
    float    previousInvViewProj[16] = {};
    std::array<float, 2> previousSampleOffset{};   // another MSAA level may follow
    ShadowMaskChannelKeys channelKeys{};
    std::array<float, kShadowMaskChannelCount> channelAges{};
};

struct ShadowDenoiseGpu
{
    ShaderHandle   blurShader, resolveShader;
    PipelineHandle blur, resolve;
    std::shared_ptr<ShaderCompileJob> blurCompile, resolveCompile;
    bool failed = false;
    std::vector<BufferHandle> constants;
    uint32_t constantIndex = 0u;
    BufferHandle viewConstants;   // of the view being drawn (PrepareShadowDenoise)
    // Key: PassFrameView::viewKey.
    std::unordered_map<uint64_t, ShadowDenoiseView> views;

    [[nodiscard]] bool Ready() const noexcept { return blur.IsValid() && resolve.IsValid(); }
};

// Compiles in the background with a pool: Pending until both passes are there.
renderer::ShaderVariantSetStatus EnsureShadowDenoise(renderer::IDevice& device, ShadowDenoiseGpu& gpu,
                                                     ShaderHandle fullscreenVs, jobs::JobSystem* pool);
// Gives histories back that no view used for a while; every view's frame calls it.
void TrimShadowDenoiseViews(renderer::IDevice& device, ShadowDenoiseGpu& gpu, uint64_t frame);
void ReleaseShadowDenoiseViews(renderer::IDevice& device, ShadowDenoiseGpu& gpu);
void ReleaseShadowDenoise(renderer::IDevice& device, ShadowDenoiseGpu& gpu);

struct ShadowDenoiseInputs
{
    TextureHandle mask, radius, surface;   // blur: raw mask and penumbra; resolve: outputs of the blur
    BufferHandle  perFrame;
    const float*  viewProj = nullptr;      // FrameConstants::viewProjMatrix
    const float*  invViewProj = nullptr;   // FrameConstants::invViewProjMatrix
    ShadowMaskChannelKeys channelKeys{};
    uint32_t      samples = 1u;            // of the scene depth
    uint64_t      viewKey = 0u;
    uint32_t      width = 0u;
    uint32_t      height = 0u;
    uint64_t      frame = 0u;
};
// Everything both passes need beside the frame graph's targets. Called before
// the mask is drawn: without it the view must not use the one ray per pixel.
[[nodiscard]] bool PrepareShadowDenoise(renderer::IDevice& device, ShadowDenoiseGpu& gpu, const ShadowDenoiseInputs& in);
// Draws the first blur into the open render pass. False: nothing was drawn.
[[nodiscard]] bool DrawShadowDenoiseBlur(renderer::IDevice& device, renderer::ICommandList& cmd, ShadowDenoiseGpu& gpu,
                           const ShadowDenoiseInputs& in);
// Second blur and history, written together with the mask; opens its own render
// pass. False: the mask was not written.
[[nodiscard]] bool DrawShadowDenoiseResolve(renderer::IDevice& device, renderer::ICommandList& cmd, ShadowDenoiseGpu& gpu,
                              const ShadowDenoiseInputs& in, RenderTargetHandle mask);

} // namespace engine::addons::shadow
