#pragma once

#include "renderer/BackgroundMode.hpp"
#include "renderer/RenderFeatureDataViews.hpp"
#include "renderer/RendererTypes.hpp"
#include "rendergraph/CompiledFrame.hpp"
#include "rendergraph/RenderGraph.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace engine::events { class EventBus; }

namespace engine::renderer {

class FramePipelineCallbacks;
class GpuResourceRuntime;
class IDevice;
class IFramePass;
class IRenderPipelineFeature;
class MaterialSystem;
class ShaderRuntime;
struct FrameConstants;
struct FrameGraphRuntimeBindings;

using IRenderPipeline = IRenderPipelineFeature;
using IPassContributor = IFramePass;

struct FrameGraphStageResult
{
    const rendergraph::RenderGraph* renderGraph = nullptr;
    rendergraph::CompiledFrame compiledFrame;
    std::shared_ptr<FrameGraphRuntimeBindings> runtimeBindings;
};

struct FrameGraphStageContext
{
    IDevice& device;
    uint32_t viewportWidth  = 0u;
    uint32_t viewportHeight = 0u;
    RenderTargetHandle backbufferRT;
    TextureHandle backbufferTex;
    bool presentOutput = true;
    RenderFrameDataView frameData{};
    const RenderQueue& renderQueue;
    const IRenderPipeline* activePipeline = nullptr;
    ShaderRuntime& shaderRuntime;
    const MaterialSystem& materials;
    const FramePipelineCallbacks& callbacks;
    events::EventBus* eventBus             = nullptr;
    GpuResourceRuntime& gpuRuntime;
    BufferHandle perFrameCB;
    const FrameConstants* perFrameConstantsData = nullptr;
    BufferHandle perObjectArena;
    BufferHandle perObjectStructured;
    uint32_t     perObjectStride           = 0u;
    MaterialHandle defaultTonemapMaterial;
    const MaterialSystem* tonemapMaterialSystem = nullptr;
    BackgroundMode backgroundMode = BackgroundMode::ClearColor;
    bool enableBloom = true;
    std::array<float, 4> clearColor{0.3f, 0.3f, 0.3f, 1.f};
    // Vom FeatureRegistry eingesammelte Pass-Contributors (leer = kein Contributor aktiv).
    std::vector<const IPassContributor*> passContributors{};
    bool enableAmbientOcclusion = true;
    // Eigenes Szenen-Ziel (siehe RenderView::sceneOutputRT). viewportWidth/-Height
    // sind dann die Szenengroesse, backbufferWidth/-Height die Groesse fuer die UI.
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
    // Frame constants without the sub-pixel offset of temporal AA (overlay passes).
    const FrameConstants* overlayFrameConstantsData = nullptr;
};

class FrameGraphStage
{
public:
    // Compiled graphs kept at once. The editor renders the scene view and the
    // game view through one stage every frame; with a single cached graph the
    // two views alternated structure keys and rebuilt the graph every frame.
    static constexpr size_t kMaxCachedGraphs = 4u;
    // A graph not used for this many Execute calls is dropped (view closed).
    // Must stay below ShadowAtlasCache::kStaleUses (one atlas use per
    // execution of a view), so a cached graph never outlives its shadow atlas.
    static constexpr uint64_t kStaleExecutes = 120u;

    FrameGraphStage();

    [[nodiscard]] bool Execute(const FrameGraphStageContext& context,
                               FrameGraphStageResult& result);

    [[nodiscard]] size_t CachedGraphCount() const noexcept { return m_cache.size(); }

private:
    struct StructuralCache
    {
        uint64_t structureKey                              = 0ull;
        uint64_t lastUse                                   = 0ull;
        // Per graph, not per stage: executors capture these bindings at build
        // time, and persistent per-view state in pass contributors (shadow
        // atlases) is owned by them, so it lives exactly as long as the graph.
        std::shared_ptr<FrameGraphRuntimeBindings> runtimeBindings;
        rendergraph::RenderGraph renderGraph;
        rendergraph::RGResourceID backbufferResource       = rendergraph::RG_INVALID_RESOURCE;
        bool compileValid                                  = false;
    };

    [[nodiscard]] uint64_t ComputeStructureKey(const FrameGraphStageContext& context) const noexcept;
    static void UpdateRuntimeBindings(const FrameGraphStageContext& context,
                                      FrameGraphRuntimeBindings& bindings);
    // Drops graphs unused for kStaleExecutes calls.
    void EvictStale() noexcept;
    // Entry for a new structure key; evicts the least recently used one when full.
    [[nodiscard]] StructuralCache& AddEntry(uint64_t structureKey);

    // unique_ptr: result.renderGraph points into an entry, so entries never move.
    std::vector<std::unique_ptr<StructuralCache>> m_cache;
    uint64_t m_executeCounter = 0ull;
};

} // namespace engine::renderer
