#include "renderer/FrameGraphStage.hpp"
#include "core/Debug.hpp"
#include "renderer/GpuResourceRuntime.hpp"
#include "renderer/RenderFramePassInterfaces.hpp"
#include "renderer/RenderPipelineInterfaces.hpp"
#include "renderer/RenderPipelineTypes.hpp"
#include "renderer/RenderRuntimeFrameBindings.hpp"
#include <algorithm>

namespace engine::renderer {
namespace {

static inline void HashCombine(uint64_t& seed, uint64_t value) noexcept
{
    seed ^= value + 0x9e3779b97f4a7c15ull + (seed << 6u) + (seed >> 2u);
}

} // namespace

FrameGraphStage::FrameGraphStage() = default;

uint64_t FrameGraphStage::ComputeStructureKey(const FrameGraphStageContext& context) const noexcept
{
    uint64_t key = 14695981039346656037ull;
    HashCombine(key, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(context.activePipeline)));
    if (context.activePipeline)
        HashCombine(key, context.activePipeline->GetStructureRevision());
    HashCombine(key, static_cast<uint64_t>(context.viewportWidth));
    HashCombine(key, static_cast<uint64_t>(context.viewportHeight));
    HashCombine(key, context.presentOutput ? 1ull : 0ull);
    HashCombine(key, static_cast<uint64_t>(context.backgroundMode));
    HashCombine(key, context.enableBloom ? 1ull : 0ull);
    HashCombine(key, context.enableAmbientOcclusion ? 1ull : 0ull);
    HashCombine(key, context.callbacks.reuseSceneTarget ? 1ull : 0ull);
    HashCombine(key, context.enableSelectionOutline ? 1ull : 0ull);
    HashCombine(key, context.enableScreenSpaceReflections ? 1ull : 0ull);
    HashCombine(key, context.enableDepthPrepass ? 1ull : 0ull);
    HashCombine(key, context.useSceneExposure ? 1ull : 0ull);
    HashCombine(key, static_cast<uint64_t>(context.backbufferWidth));
    HashCombine(key, static_cast<uint64_t>(context.backbufferHeight));
    HashCombine(key, static_cast<uint64_t>(context.sceneOutputRT.value));
    HashCombine(key, static_cast<uint64_t>(context.sceneOutputTex.value));
    // The passes keep pipelines for the format of their target.
    HashCombine(key, static_cast<uint64_t>(ViewOutputFormat(context.device, context.sceneOutputRT, context.sceneOutputTex,
                                                            context.backbufferRT, context.backbufferTex, Format::Unknown)));
    // The passes of a graph keep the key of their view.
    HashCombine(key, RenderViewKey(context.sceneOutputRT, context.backbufferRT, context.backbufferTex, context.presentOutput,
                                   context.enableDepthPrepass));
    for (float c : context.clearColor)
        HashCombine(key, static_cast<uint64_t>(c * 100000.0f));
    for (const FramePipelineCallbackEntry& entry : context.callbacks.Entries())
    {
        HashCombine(key, std::hash<std::string>{}(entry.name));
        HashCombine(key, entry.callback ? 1ull : 0ull);
    }
    HashCombine(key, static_cast<uint64_t>(context.defaultTonemapMaterial.value));
    HashCombine(key, static_cast<uint64_t>(context.renderQueue.activeShadowResolution));
    for (const IPassContributor* c : context.passContributors)
    {
        HashCombine(key, static_cast<uint64_t>(c->GetContributorId()));
        HashCombine(key, static_cast<uint64_t>(c->GetPhase()));
        HashCombine(key, c->GetStructureRevision());
    }
    return key;
}

void FrameGraphStage::UpdateRuntimeBindings(const FrameGraphStageContext& context,
                                            FrameGraphRuntimeBindings& bindings)
{
    bindings.scene.renderQueue = &context.renderQueue;
    bindings.scene.frameData = context.frameData;
    bindings.scene.perFrameConstantsData = context.perFrameConstantsData;
    bindings.scene.overlayFrameConstantsData = context.overlayFrameConstantsData;
    bindings.resources.gpuRuntime = &context.gpuRuntime;
    bindings.resources.perFrameCB = context.perFrameCB;
    bindings.resources.perFrameBinding = {};
    bindings.resources.perObjectArena = context.perObjectArena;
    bindings.resources.perObjectStride = context.perObjectStride;
    bindings.resources.perObjectStructured = context.perObjectStructured;
    bindings.material.shaderRuntime = &context.shaderRuntime;
    bindings.material.materials = &context.materials;
    bindings.material.defaultTonemapMaterial = context.defaultTonemapMaterial;
    bindings.material.tonemapMaterialSystem = context.tonemapMaterialSystem;
}

void FrameGraphStage::EvictStale() noexcept
{
    m_cache.erase(std::remove_if(m_cache.begin(), m_cache.end(),
        [this](const std::unique_ptr<StructuralCache>& entry)
        {
            return entry->lastUse + kStaleExecutes < m_executeCounter;
        }),
        m_cache.end());
}

FrameGraphStage::StructuralCache& FrameGraphStage::AddEntry(uint64_t structureKey)
{
    if (m_cache.size() >= kMaxCachedGraphs)
    {
        auto oldest = std::min_element(m_cache.begin(), m_cache.end(),
            [](const std::unique_ptr<StructuralCache>& a, const std::unique_ptr<StructuralCache>& b)
            {
                return a->lastUse < b->lastUse;
            });
        m_cache.erase(oldest);
    }

    auto entry = std::make_unique<StructuralCache>();
    entry->structureKey = structureKey;
    entry->runtimeBindings = std::make_shared<FrameGraphRuntimeBindings>();
    m_cache.push_back(std::move(entry));
    return *m_cache.back();
}

bool FrameGraphStage::Execute(const FrameGraphStageContext& context,
                              FrameGraphStageResult& result)
{
    result.renderGraph = nullptr;
    result.compiledFrame.Reset();
    result.runtimeBindings.reset();

    if (!context.activePipeline)
    {
        Debug::LogError("FrameGraphStage: no active render pipeline registered");
        return false;
    }

    ++m_executeCounter;
    EvictStale();

    const uint64_t structureKey = ComputeStructureKey(context);
    StructuralCache* cached = nullptr;
    for (const std::unique_ptr<StructuralCache>& entry : m_cache)
    {
        if (entry->compileValid && entry->structureKey == structureKey)
        {
            cached = entry.get();
            break;
        }
    }

    if (!cached)
    {
        // Drop a failed entry with this key, so a retry starts clean.
        m_cache.erase(std::remove_if(m_cache.begin(), m_cache.end(),
            [structureKey](const std::unique_ptr<StructuralCache>& entry)
            {
                return entry->structureKey == structureKey;
            }),
            m_cache.end());

        StructuralCache& entry = AddEntry(structureKey);
        entry.lastUse = m_executeCounter;
        UpdateRuntimeBindings(context, *entry.runtimeBindings);

        RenderPipelineBuildContext pipelineContext{
            entry.renderGraph,
            context.viewportWidth,
            context.viewportHeight,
            context.backbufferRT,
            context.backbufferTex,
            context.presentOutput,
            context.renderQueue,
            context.shaderRuntime,
            context.materials,
            context.perFrameCB,
            context.defaultTonemapMaterial,
            context.tonemapMaterialSystem,
            context.eventBus,
            context.callbacks,
            entry.runtimeBindings,
            context.backgroundMode,
            context.enableBloom,
            context.clearColor,
            context.passContributors,
            context.enableAmbientOcclusion,
            context.backbufferWidth,
            context.backbufferHeight,
            context.sceneOutputRT,
            context.sceneOutputTex,
            context.enableSelectionOutline,
            context.enableScreenSpaceReflections,
            context.enableDepthPrepass,
            context.useSceneExposure
        };
        RenderPipelineBuildResult pipelineResult{};
        const auto available = context.activePipeline->Capabilities();
        std::erase_if(pipelineContext.passContributors, [&](const IPassContributor* pass) {
            return !pass || !available.Supports(pass->RequiredInputs());
        });
        if (!context.activePipeline->Build(pipelineContext, pipelineResult))
        {
            Debug::LogError("FrameGraphStage: render pipeline build failed: %s",
                            std::string(context.activePipeline->GetName()).c_str());
            return false;
        }

        entry.backbufferResource = pipelineResult.backbuffer;
        entry.renderGraph.SyncImportedResourceStates(context.device);
        if (!entry.renderGraph.Compile())
            return false;
        // With the pass order known, resources whose passes do not overlap can
        // share a transient target.
        if (!context.gpuRuntime.AllocateTransientTargets(entry.renderGraph))
            return false;
        if (!entry.renderGraph.ResolveCompiledFrame(result.compiledFrame))
        {
            context.gpuRuntime.CancelTransientTargets(entry.renderGraph);
            return false;
        }

        entry.compileValid = true;
        cached = &entry;
        Debug::LogVerbose("FrameGraphStage: Build - structureKey=0x%llx cached=%zu",
                   static_cast<unsigned long long>(structureKey), m_cache.size());
    }
    else
    {
        // The shared per-frame data (queue, frame buffers) of this view; the
        // graph's executors read it through the bindings they captured.
        cached->lastUse = m_executeCounter;
        UpdateRuntimeBindings(context, *cached->runtimeBindings);
        if (cached->backbufferResource != rendergraph::RG_INVALID_RESOURCE)
            cached->renderGraph.SetResourceBinding(cached->backbufferResource, context.backbufferRT, context.backbufferTex);
        cached->renderGraph.ClearTransientResourceBindings();
        if (!context.gpuRuntime.AllocateTransientTargets(cached->renderGraph))
            return false;
        cached->renderGraph.SyncImportedResourceStates(context.device);
        if (!cached->renderGraph.ResolveCompiledFrame(result.compiledFrame))
        {
            context.gpuRuntime.CancelTransientTargets(cached->renderGraph);
            return false;
        }
        Debug::LogVerbose("FrameGraphStage: Reuse - structureKey=0x%llx",
                   static_cast<unsigned long long>(structureKey));
    }

    result.renderGraph = &cached->renderGraph;
    result.runtimeBindings = cached->runtimeBindings;
    return true;
}

} // namespace engine::renderer
