#pragma once
// =============================================================================
// KROM Engine - addons/forward/ForwardTaa.hpp
// Temporal anti-aliasing of the forward pipeline (PostAAMode::Taa): the camera
// projection is shifted by a sub-pixel offset every frame, and a pass before
// bloom blends the HDR image into a history that is reprojected with the scene
// depth and the last frame's camera. Moving objects have no motion vectors yet;
// the history is clipped to the colours around the pixel instead.
// =============================================================================
#include "ForwardAntiAliasing.hpp"
#include "renderer/RenderFeatureInterfaces.hpp"
#include "renderer/RendererTypes.hpp"
#include "rendergraph/RenderGraph.hpp"
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace engine::renderer {
class IDevice;
struct FrameGraphRuntimeBindings;
}
namespace engine::rendergraph { struct RGExecContext; }

namespace engine::renderer::addons::forward {

// History of one view (scene view, game view): two targets written in turn.
struct TaaViewState
{
    RenderTargetHandle history[2];
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t parity = 0u;            // history[parity] holds the last result
    bool     historyValid = false;
    bool     currentKnown = false;   // currentViewProj was written this frame
    uint32_t jitterIndex = 0u;
    // View-projection without the sub-pixel offset, this frame and the last resolved one.
    float    currentViewProj[16] = {};
    float    previousViewProj[16] = {};
    uint32_t idleExtractions = 0u;
};

// Frame data of a view that is resolved temporally this frame.
struct TaaFrameData
{
    std::shared_ptr<TaaViewState> view;
};

struct TaaGpuResources
{
    std::shared_ptr<PostAASettings> settings;
    IDevice* device = nullptr;
    bool attempted = false;
    ShaderHandle vertexShader;
    ShaderHandle resolveShader;
    ShaderHandle copyShader;
    PipelineHandle resolvePipeline;   // -> history (RGBA16F, no depth)
    PipelineHandle copyPipeline;      // -> scene target (RGBA16F + D24S8)
    std::vector<BufferHandle> constants;
    uint32_t constantIndex = 0u;
    // Key: RenderView::sceneOutputRT (0 = the view drawn into the backbuffer).
    std::unordered_map<uint64_t, std::shared_ptr<TaaViewState>> views;

    [[nodiscard]] bool Wanted() const noexcept { return settings && settings->mode == PostAAMode::Taa; }
    [[nodiscard]] bool Ready() const noexcept { return resolvePipeline.IsValid() && copyPipeline.IsValid(); }
};

// HLSL of the two pixel shaders (resolve, copy back), for tests.
[[nodiscard]] const char* TaaResolvePixelShaderHlsl() noexcept;
[[nodiscard]] const char* TaaCopyPixelShaderHlsl() noexcept;

// Shaders and pipelines, created once. False: TAA stays off.
bool EnsureTaaResources(IDevice& device, TaaGpuResources& res);
void DestroyTaaResources(IDevice& device, TaaGpuResources& res);

// Gives every main view (RenderView::enableDepthPrepass) its history state while TAA is selected.
SceneExtractionStepPtr CreateTaaExtractionStep(std::shared_ptr<TaaGpuResources> resources);
// Shifts the projection of such a view by the sub-pixel offset of this frame.
FrameConstantsContributorPtr CreateTaaFrameConstantsContributor(std::shared_ptr<TaaGpuResources> resources);

// Body of the "frame.taa" executor: resolves `source` (the scene colour all
// scene passes have drawn into) with the history and writes the result back.
void ExecuteTaa(const rendergraph::RGExecContext& ec, TaaGpuResources& res,
                const FrameGraphRuntimeBindings& bindings,
                rendergraph::RGResourceID source, rendergraph::RGResourceID hdrSceneColor,
                uint32_t width, uint32_t height);

} // namespace engine::renderer::addons::forward
