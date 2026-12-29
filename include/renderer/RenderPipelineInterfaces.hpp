#pragma once

#include "core/Types.hpp"
#include "renderer/BackgroundMode.hpp"
#include "renderer/RenderFeatureInterfaces.hpp"
#include "renderer/RenderPipelineFeatureTypes.hpp"
#include <array>
#include <cstdint>
#include <vector>

namespace engine::events {
class EventBus;
}

namespace engine::rendergraph {
class RenderGraph;
}

namespace engine::renderer {

class FramePipelineCallbacks;
class MaterialSystem;
class ShaderRuntime;
struct FrameGraphRuntimeBindings;
struct RenderQueue;

// Tells the views of a frame apart whose add-ons keep data from frame to frame
// (PassFrameView::viewKey): the target their scene goes to, 0 for the one drawn
// into the backbuffer. An offscreen view has no scene target of its own, its
// output is that (a request may name only its texture); views without a depth
// prepass (previews, captures) keep nothing.
[[nodiscard]] inline uint64_t RenderViewKey(RenderTargetHandle sceneOutputRT, RenderTargetHandle outputRT,
                                            TextureHandle outputTex, bool present, bool enableDepthPrepass) noexcept
{
    if (sceneOutputRT.IsValid())
        return static_cast<uint64_t>(sceneOutputRT.value);
    if (present || !enableDepthPrepass)
        return 0u;
    if (outputRT.IsValid())
        return static_cast<uint64_t>(outputRT.value);
    // Texture and target handles count on their own: a bit above both tells them apart.
    return outputTex.IsValid() ? (1ull << 32u) | static_cast<uint64_t>(outputTex.value) : 0u;
}

// Format of the target the finished image of a view goes to: its scene target if
// it has one, else its output. The window and the offscreen targets of an
// application may differ (RGBA/BGRA), and a pipeline must match its target.
// `fallback` where the backend does not report the format.
[[nodiscard]] inline Format ViewOutputFormat(const IDevice& device,
                                             RenderTargetHandle sceneOutputRT, TextureHandle sceneOutputTex,
                                             RenderTargetHandle outputRT, TextureHandle outputTex,
                                             Format fallback) noexcept
{
    const bool ownScene = sceneOutputRT.IsValid() || sceneOutputTex.IsValid();
    const RenderTargetHandle target = ownScene ? sceneOutputRT : outputRT;
    const TextureHandle texture = target.IsValid() ? device.GetRenderTargetColorTexture(target)
                                                   : (ownScene ? sceneOutputTex : outputTex);
    const Format format = device.GetTextureFormat(texture);
    return format != Format::Unknown ? format : fallback;
}

struct RenderPipelineBuildContext
{
    rendergraph::RenderGraph& renderGraph;
    uint32_t viewportWidth = 0u;
    uint32_t viewportHeight = 0u;
    RenderTargetHandle backbufferRT;
    TextureHandle backbufferTex;
    bool presentOutput = true;
    const RenderQueue& renderQueue;
    ShaderRuntime& shaderRuntime;
    const MaterialSystem& materials;
    BufferHandle perFrameCB;
    MaterialHandle defaultTonemapMaterial;
    const MaterialSystem* tonemapMaterialSystem = nullptr;
    events::EventBus* eventBus = nullptr;
    const FramePipelineCallbacks& externalCallbacks;
    std::shared_ptr<FrameGraphRuntimeBindings> runtimeBindings;
    BackgroundMode backgroundMode = BackgroundMode::ClearColor;
    bool enableBloom = true;
    std::array<float, 4> clearColor{0.3f, 0.3f, 0.3f, 1.f};
    std::vector<const IPassContributor*> passContributors{};
    bool enableAmbientOcclusion = true;
    // Eigenes Szenen-Ziel (siehe RenderView::sceneOutputRT).
    uint32_t backbufferWidth  = 0u;
    uint32_t backbufferHeight = 0u;
    RenderTargetHandle sceneOutputRT;
    TextureHandle sceneOutputTex;
    bool enableSelectionOutline = true;
    // Screen-space reflections (SSR add-on); off for captures and previews.
    bool enableScreenSpaceReflections = true;
    // View allows a depth prepass (RenderView::enableDepthPrepass).
    bool enableDepthPrepass = false;
    bool useSceneExposure = true;   // RenderView::useSceneExposure
};

struct RenderPipelineBuildResult
{
    uint32_t backbuffer = UINT32_MAX;
};

} // namespace engine::renderer
