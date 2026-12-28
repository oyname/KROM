#pragma once
// =============================================================================
// KROM Engine - addons/forward/ForwardTaa.hpp
// Temporal anti-aliasing of the forward pipeline (PostAAMode::Taa): the camera
// projection is shifted by a sub-pixel offset every frame, and a pass before
// bloom blends the HDR image into a history that is reprojected with the scene
// depth and the last frame's camera. Objects whose world matrix changed are drawn
// once more into a motion target, so their history follows them; without any the
// target is not touched. Deformation by bones is not part of the motion: there the
// history is only clipped to the colours around the pixel.
// =============================================================================
#include "ForwardAntiAliasing.hpp"
#include "core/Types.hpp"
#include "renderer/RenderFeatureInterfaces.hpp"
#include "renderer/RendererTypes.hpp"
#include "rendergraph/RenderGraph.hpp"
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace engine::renderer {
class IDevice;
class ICommandList;
struct DrawItem;
struct FrameGraphRuntimeBindings;
}
namespace engine::rendergraph { struct RGExecContext; }

namespace engine::renderer::addons::forward {

// World matrices of the last resolved frame, per entity.
class TaaMotionTracker
{
public:
    void BeginFrame() noexcept { ++m_frame; }
    // Notes the matrix (16 floats) of this frame. Returns the one of the last frame
    // if the entity was drawn there and has moved since, else nullptr. The pointer
    // holds until the next call. Several submeshes of an entity get the same answer.
    [[nodiscard]] const float* Track(EntityID entity, const float* world);
    // Before this frame's Track calls: the matrix noted for the entity in the last
    // frame, nullptr if it was not drawn there.
    [[nodiscard]] const float* LastWorld(EntityID entity) const noexcept;
    void Clear() noexcept { m_entries.clear(); }

private:
    struct Entry
    {
        uint32_t entity = 0u;   // EntityID::value, with generation
        uint32_t frame = 0u;
        bool     moved = false;
        float    world[16] = {};
        float    previous[16] = {};
    };
    std::vector<Entry> m_entries;   // by entity index
    uint32_t m_frame = 1u;
};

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
    // Moved objects: screen-space motion of this frame (RG16F) and the buffers of the draws.
    RenderTargetHandle depthHistory[2]{}; // optional reversed depth matching the colour history
    TaaMotionTracker tracker;
    RenderTargetHandle motion;
    struct MotionBuffers
    {
        BufferHandle instances;   // two matrices per moved instance
        BufferHandle draws;       // DX11: first instance per draw (256 bytes each)
        uint32_t instanceCapacity = 0u;
        uint32_t drawCapacity = 0u;
    };
    static constexpr uint32_t kMotionBufferFrames = 3u;
    MotionBuffers motionBuffers[kMotionBufferFrames];

    // Motion written by the depth prepass (BeginTaaPrepassMotion, Vulkan): its
    // target has the scene's sample count; the draws of instanced shaders write
    // it, the TAA pass draws only the moved objects of the others.
    RenderTargetHandle prepassMotion;
    uint32_t prepassMotionWidth = 0u;
    uint32_t prepassMotionHeight = 0u;
    uint32_t prepassMotionSamples = 0u;
    BufferHandle previousWorld[kMotionBufferFrames];   // last world matrix per per-object entry
    uint32_t previousWorldCapacity[kMotionBufferFrames] = {};
    uint32_t previousWorldIndex = 0u;
    BufferHandle prepassConstants;
    bool prepassMotionActive = false;     // this frame's prepass writes prepassMotion
    bool movedLastFrame = false;          // the last TAA pass found moved objects
    std::unordered_set<uint64_t> prepassCovered;   // TaaPrepassItemKey of items written by the prepass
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
    ShaderHandle motionVertexShader;
    ShaderHandle motionSkinnedVertexShader;
    ShaderHandle motionPixelShader;
    ShaderHandle noMotionPixelShader;        // late prepass: "no object motion" for the other draws
    ShaderHandle resolvePrepassShader;       // resolve that also reads the prepass motion (1 sample)
    ShaderHandle resolvePrepassMsShader;     // ... multisampled
    PipelineHandle resolvePrepassPipeline;
    PipelineHandle resolvePrepassMsPipeline;
    std::unordered_map<uint64_t, PipelineHandle> motionPipelines;   // by vertex stride, skinning and culling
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
// Motion of moved objects; the vertex shader also with KROM_SKINNED.
[[nodiscard]] const char* TaaMotionVertexShaderHlsl() noexcept;
[[nodiscard]] const char* TaaMotionPixelShaderHlsl() noexcept;

// Shaders and pipelines, created once. False: TAA stays off.
bool EnsureTaaResources(IDevice& device, TaaGpuResources& res);
void DestroyTaaResources(IDevice& device, TaaGpuResources& res);

// Gives every main view (RenderView::enableDepthPrepass) its history state while TAA is selected.
SceneExtractionStepPtr CreateTaaExtractionStep(std::shared_ptr<TaaGpuResources> resources);
// Shifts the projection of such a view by the sub-pixel offset of this frame.
FrameConstantsContributorPtr CreateTaaFrameConstantsContributor(std::shared_ptr<TaaGpuResources> resources);

// Key of a draw item that survives the copies of the draw lists.
[[nodiscard]] uint64_t TaaPrepassItemKey(const DrawItem& item) noexcept;
// The view whose depth prepass writes the motion right now (between Begin and
// End), else nullptr.
[[nodiscard]] TaaViewState* TaaPrepassMotionView(const FrameGraphRuntimeBindings& bindings) noexcept;
// Around the draws of the depth prepass (late: GPU culling's second one). Ends
// the graph's depth-only pass, opens one with the motion target and the scene
// depth `sceneTarget`, binds the motion inputs and sets the shader runtime's
// motion pixel shader. False: the prepass draws as before. End restores the
// depth-only pass the graph closes.
bool BeginTaaPrepassMotion(ICommandList& cmd, IDevice& device, TaaGpuResources& res,
                           const FrameGraphRuntimeBindings& bindings, RenderTargetHandle sceneTarget,
                           uint32_t width, uint32_t height, uint32_t samples, bool late);
void EndTaaPrepassMotion(ICommandList& cmd, IDevice& device, const FrameGraphRuntimeBindings& bindings,
                         RenderTargetHandle sceneTarget, uint32_t width, uint32_t height);

// Body of the "frame.taa" executor: resolves `source` (the scene colour all
// scene passes have drawn into) with the history and writes the result back.
void ExecuteTaa(const rendergraph::RGExecContext& ec, TaaGpuResources& res,
                const FrameGraphRuntimeBindings& bindings,
                rendergraph::RGResourceID source, rendergraph::RGResourceID hdrSceneColor,
                uint32_t width, uint32_t height);

} // namespace engine::renderer::addons::forward
