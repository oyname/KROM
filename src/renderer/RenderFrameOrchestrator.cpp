#include "renderer/RenderFrameOrchestrator.hpp"
#include "renderer/CommandSubmissionPlan.hpp"
#include "core/Debug.hpp"
#include <chrono>
#include <utility>

namespace engine::renderer {
namespace {

FrameConstantStageContext MakeFrameConstantContext(const RenderFrameOrchestratorContext& context,
                                                     const RenderSceneSnapshot& snapshot,
                                                     uint32_t viewportWidth,
                                                     uint32_t viewportHeight)
{
    return FrameConstantStageContext{
        &context.device,
        context.device.GetClipSpaceAdjustment(),
        context.device.GetShadowClipSpaceAdjustment(),
        viewportWidth,
        viewportHeight,
        context.view,
        context.timing,
        context.shaderRuntime.GetEnvironmentState(),
        snapshot,
        context.featureRegistry.GetFrameConstantsContributors()
    };
}

FrameShaderStageContext MakeFrameShaderContext(const RenderFrameOrchestratorContext& context)
{
    return FrameShaderStageContext{
        context.materials,
        context.shaderRuntime
    };
}

FrameUploadStageContext MakeFrameUploadContext(const RenderFrameOrchestratorContext& context,
                                               RenderSceneSnapshot& snapshot,
                                               const FrameConstantsResult& frameData)
{
    return FrameUploadStageContext{
        snapshot,
        context.view,
        frameData,
        context.gpuRuntime,
        context.materials,
        context.shaderRuntime,
        context.renderPassRegistry,
        &context.jobSystem
    };
}

} // namespace

bool RenderFrameOrchestrator::Execute(const RenderFrameOrchestratorContext& context,
                                      RenderFrameExecutionState& state)
{
    state.execution.stats = {};

    if (context.emitFrameBeginEvent && context.eventBus)
    {
        context.eventBus->Publish(
            events::FrameBeginEvent{context.timing.GetDeltaSecondsF(), context.timing.GetFrameCount()});
    }

    if (context.beginFrame)
    {
        context.device.BeginFrame();
        const uint64_t completedFenceValue = context.frameFence ? context.frameFence->GetValue() : 0u;
        context.gpuRuntime.BeginFrame(completedFenceValue, context.frameFence);
    }

    uint32_t viewportWidth = context.viewportWidth;
    uint32_t viewportHeight = context.viewportHeight;
    RenderTargetHandle backbufferRT = context.outputRT;
    TextureHandle backbufferTex = context.outputTex;
    bool hasRenderableBackbuffer = backbufferRT.IsValid() || backbufferTex.IsValid();
    const bool useSwapchainOutput = !hasRenderableBackbuffer;

    if (useSwapchainOutput)
    {
        const SwapchainFrameStatus swapchainStatus = context.swapchain.QueryFrameStatus();
        const uint32_t backbufferIndex = swapchainStatus.currentBackbufferIndex;
        viewportWidth = context.swapchain.GetWidth();
        viewportHeight = context.swapchain.GetHeight();
        backbufferRT = context.swapchain.GetBackbufferRenderTarget(backbufferIndex);
        backbufferTex = context.swapchain.GetBackbufferTexture(backbufferIndex);
        hasRenderableBackbuffer = swapchainStatus.hasRenderableBackbuffer && (backbufferRT.IsValid() || backbufferTex.IsValid());

        if (swapchainStatus.resizePending || viewportWidth == 0u || viewportHeight == 0u || !hasRenderableBackbuffer)
        {
            if (context.endFrame)
            {
                context.gpuRuntime.EndFrame(0u);
                context.device.EndFrame();
            }
            if (context.emitFrameEndEvent && context.eventBus)
            {
                context.eventBus->Publish(
                    events::FrameEndEvent{context.timing.GetDeltaSecondsF(), context.timing.GetFrameCount()});
            }
            return true;
        }
    }
    else if (viewportWidth == 0u || viewportHeight == 0u || !hasRenderableBackbuffer)
    {
        if (context.endFrame)
        {
            context.gpuRuntime.EndFrame(0u);
            context.device.EndFrame();
        }
        if (context.emitFrameEndEvent && context.eventBus)
        {
            context.eventBus->Publish(
                events::FrameEndEvent{context.timing.GetDeltaSecondsF(), context.timing.GetFrameCount()});
        }
        return true;
    }

    // Editor-Viewport: Szene in eigenes Ziel (eigene Groesse), Backbuffer nur fuer die UI.
    const bool sceneToOwnTarget = useSwapchainOutput && context.present &&
        (context.view.sceneOutputRT.IsValid() || context.view.sceneOutputTex.IsValid()) &&
        context.view.sceneOutputWidth > 0u && context.view.sceneOutputHeight > 0u;
    const uint32_t backbufferWidth = viewportWidth;
    const uint32_t backbufferHeight = viewportHeight;
    if (sceneToOwnTarget)
    {
        viewportWidth = context.view.sceneOutputWidth;
        viewportHeight = context.view.sceneOutputHeight;
    }

    FrameExtractionStage extractionStage;
    FrameConstantStage frameConstantStage;
    FrameShaderStage frameShaderStage;
    FrameUploadStage frameUploadStage;
    FrameExecutionStage executionStage;

    context.world.BeginReadPhase();
    FrameExtractionStageContext extractionContext{
        context.world,
        context.featureRegistry.GetSceneExtractionSteps(),
        state.extraction.snapshot,
        &context.view,
        &context.jobSystem,
        context.shaderRuntime.GetAssetRegistry()
    };
    extractionContext.materials = &context.materials;
    extractionContext.frameId = context.timing.GetFrameCount();
    extractionContext.timeSeconds = static_cast<float>(context.timing.GetTimeSeconds());
    const FrameShaderStageContext frameShaderContext = MakeFrameShaderContext(context);
    if (!extractionStage.Execute(extractionContext, state.extraction))
    {
        state.extractionStatus.MarkFailed("Extract failed");
        context.world.EndReadPhase();
        return false;
    }
    state.extractionStatus.MarkSucceeded();
    context.world.EndReadPhase();
    state.execution.stats.extractMs = state.extraction.totalMs;
    state.execution.stats.extractSteps = state.extraction.steps;

    const FrameConstantStageContext frameConstantContext =
        MakeFrameConstantContext(context, state.extraction.snapshot, viewportWidth, viewportHeight);

    // Safe multicore win: both collection steps are read-only over material/shader metadata.
    // PrepareFrameData is snapshot-only and independent from shader/material request collection.
    // World extraction/queue building remain serial because the current ECS read phase only
    // protects structural mutations, not arbitrary component writes.
    using Clock = std::chrono::steady_clock;

    context.jobSystem.ResetPeakActiveWorkers();
    const auto parallelStart = Clock::now();

    // PrepareFrameData stays on the calling (render) thread: frame-constant
    // contributors may create or update GPU buffers, and device calls belong
    // on the render thread. It still overlaps with the two
    // collection jobs below, which run on the workers meanwhile.
    const auto prepareFrame = [&frameConstantStage, &frameConstantContext, &state]() {
        const auto start = Clock::now();
        const bool ok = frameConstantStage.PrepareFrameData(frameConstantContext, state.frameConstants);
        const auto end = Clock::now();
        return std::pair<jobs::TaskResult, float>{
            ok ? jobs::TaskResult::Ok() : jobs::TaskResult::Fail("PrepareFrame failed"),
            std::chrono::duration<float, std::milli>(end - start).count()
        };
    };
    auto shaderFuture = context.jobSystem.DispatchReturn([&frameShaderStage, &frameShaderContext, &state]() {
        const auto start = Clock::now();
        const bool ok = frameShaderStage.CollectShaderRequests(frameShaderContext, state.shaderPrep);
        const auto end = Clock::now();
        return std::pair<jobs::TaskResult, float>{
            ok ? jobs::TaskResult::Ok() : jobs::TaskResult::Fail("CollectShaderRequests failed"),
            std::chrono::duration<float, std::milli>(end - start).count()
        };
    });
    auto materialFuture = context.jobSystem.DispatchReturn([&frameShaderStage, &frameShaderContext, &state]() {
        const auto start = Clock::now();
        const bool ok = frameShaderStage.CollectMaterialRequests(frameShaderContext, state.shaderPrep);
        const auto end = Clock::now();
        return std::pair<jobs::TaskResult, float>{
            ok ? jobs::TaskResult::Ok() : jobs::TaskResult::Fail("CollectMaterialRequests failed"),
            std::chrono::duration<float, std::milli>(end - start).count()
        };
    });

    const std::pair<jobs::TaskResult, float> prepareFrameValue = prepareFrame();
    const auto shaderCollectValue = shaderFuture.get();
    const auto materialCollectValue = materialFuture.get();
    const auto parallelEnd = Clock::now();

    state.execution.stats.prepareFrameMs = prepareFrameValue.second;
    state.execution.stats.collectShadersMs = shaderCollectValue.value->second;
    state.execution.stats.collectMaterialsMs = materialCollectValue.value->second;
    state.execution.stats.parallelSectionMs =
        std::chrono::duration<float, std::milli>(parallelEnd - parallelStart).count();
    state.execution.stats.peakActiveWorkers = context.jobSystem.PeakActiveWorkers();

    const jobs::TaskResult prepareFrameResult = prepareFrameValue.first;
    if (!prepareFrameResult.Succeeded())
    {
        state.prepareFrameStatus.MarkFailed("PrepareFrame failed");
        return false;
    }
    state.prepareFrameStatus.MarkSucceeded();

    const jobs::TaskResult shaderCollectResult = shaderCollectValue.value->first;
    if (!shaderCollectResult.Succeeded())
    {
        state.collectShadersStatus.MarkFailed("CollectShaderRequests failed");
        return false;
    }
    state.collectShadersStatus.MarkSucceeded();

    const jobs::TaskResult materialCollectResult = materialCollectValue.value->first;
    if (!materialCollectResult.Succeeded())
    {
        state.collectMaterialsStatus.MarkFailed("CollectMaterialRequests failed");
        return false;
    }
    state.collectMaterialsStatus.MarkSucceeded();

    const FrameUploadStageContext frameUploadContext =
        MakeFrameUploadContext(context, state.extraction.snapshot, state.frameConstants);

    const auto collectUploadsStart = Clock::now();
    if (!frameUploadStage.BuildRenderQueues(frameUploadContext))
    {
        state.buildQueuesStatus.MarkFailed("BuildQueues failed");
        return false;
    }
    state.buildQueuesStatus.MarkSucceeded();
    state.execution.stats.buildQueuesMs =
        std::chrono::duration<float, std::milli>(Clock::now() - collectUploadsStart).count();

    if (!frameUploadStage.CollectUploadRequests(frameUploadContext, state.upload))
    {
        state.collectUploadsStatus.MarkFailed("CollectUploadRequests failed");
        return false;
    }
    state.collectUploadsStatus.MarkSucceeded();
    const auto collectUploadsEnd = Clock::now();
    state.execution.stats.collectUploadsMs =
        std::chrono::duration<float, std::milli>(collectUploadsEnd - collectUploadsStart).count();

    if (!frameShaderStage.CommitShaderRequests(frameShaderContext, state.shaderPrep))
    {
        state.commitShadersStatus.MarkFailed("CommitShaderRequests failed");
        return false;
    }
    state.commitShadersStatus.MarkSucceeded();

    if (!frameShaderStage.CommitMaterialRequests(frameShaderContext, state.shaderPrep))
    {
        state.commitMaterialsStatus.MarkFailed("CommitMaterialRequests failed");
        return false;
    }
    state.commitMaterialsStatus.MarkSucceeded();

    const auto commitUploadsStart = Clock::now();
    if (!frameUploadStage.CommitUploads(frameUploadContext, state.upload))
    {
        state.commitUploadsStatus.MarkFailed("CommitUploads failed");
        return false;
    }
    state.commitUploadsStatus.MarkSucceeded();
    const auto commitUploadsEnd = Clock::now();
    state.execution.stats.commitUploadsMs =
        std::chrono::duration<float, std::milli>(commitUploadsEnd - commitUploadsStart).count();

    FrameGraphStageContext graphContext{
        context.device,
        viewportWidth,
        viewportHeight,
        backbufferRT,
        backbufferTex,
        context.present,
        state.extraction.snapshot.GetFrameDataView(),
        state.extraction.snapshot.GetQueue(),
        context.featureRegistry.GetActiveRenderPipeline(),
        context.shaderRuntime,
        context.materials,
        context.callbacks,
        context.eventBus,
        context.gpuRuntime,
        state.upload.perFrameCB,
        &state.frameConstants.frameConstants,
        state.upload.perObjectArena,
        state.upload.perObjectStructured,
        state.upload.perObjectStride,
        context.defaultTonemapMaterial,
        context.tonemapMaterialSystem,
        context.view.backgroundMode,
        context.view.enableBloom,
        context.view.clearColor,
        context.featureRegistry.GetPassContributors(),
        context.view.enableAmbientOcclusion,
        backbufferWidth,
        backbufferHeight,
        sceneToOwnTarget ? context.view.sceneOutputRT : RenderTargetHandle::Invalid(),
        sceneToOwnTarget ? context.view.sceneOutputTex : TextureHandle::Invalid(),
        context.view.enableSelectionOutline,
        context.view.enableScreenSpaceReflections,
        context.view.enableDepthPrepass,
        context.view.useSceneExposure
    };
    graphContext.overlayFrameConstantsData = &state.frameConstants.overlayFrameConstants;
    const auto buildGraphStart = Clock::now();
    if (!m_frameGraphStage.Execute(graphContext, state.graph))
    {
        state.buildGraphStatus.MarkFailed("BuildGraph failed");
        Debug::LogError("RenderFrameOrchestrator: BuildGraph failed");
        return false;
    }
    state.buildGraphStatus.MarkSucceeded();
    const auto buildGraphEnd = Clock::now();
    state.execution.stats.buildGraphMs =
        std::chrono::duration<float, std::milli>(buildGraphEnd - buildGraphStart).count();

    CommandSubmissionPlan submissionPlan =
        BuildDefaultFrameSubmissionPlan(context.device, state.graph.compiledFrame);
    if (!context.present)
    {
        // Zusatzansicht (Offscreen) im selben Frame wie das Hauptbild: Das Swapchain-Bild
        // gehoert dem Hauptbild. Sonst verbraucht die Zusatzansicht das Acquire-Semaphor
        // und signalisiert "fertig" doppelt (Vulkan VUID-vkQueueSubmit-03238/-00067).
        for (CommandSubmissionDesc& submission : submissionPlan.submissions)
        {
            submission.waitForSwapchainAcquire = false;
            submission.signalSwapchainReady = false;
        }
    }

    FrameExecutionStageContext executionContext{
        context.device,
        context.swapchain,
        context.graphicsCommandList,
        context.computeCommandList,
        context.transferCommandList,
        context.frameFence,
        context.gpuRuntime,
        state.extraction.snapshot,
        context.timing,
        state.upload.perFrameCB,
        state.upload.perObjectArena,
        state.upload.perObjectStructured,
        state.upload.perObjectStride,
        *state.graph.renderGraph,
        state.graph.compiledFrame,
        state.graph.runtimeBindings,
        context.nextFenceValue,
        context.presentVsync,
        context.endFrame,
        context.present,
        std::move(submissionPlan),
        context.gpuPassProfiler
    };
    const auto executeStart = Clock::now();
    if (!executionStage.Execute(executionContext, state.execution))
    {
        state.executeStatus.MarkFailed("Execute failed");
        Debug::LogError("RenderFrameOrchestrator: Execute failed");
        return false;
    }
    const auto executeEnd = Clock::now();
    state.execution.stats.executeMs =
        std::chrono::duration<float, std::milli>(executeEnd - executeStart).count();

    state.executeStatus.MarkSucceeded();
    state.execution.stats.prepareFrameMs = state.execution.stats.prepareFrameMs;
    state.execution.stats.collectShadersMs = state.execution.stats.collectShadersMs;
    state.execution.stats.collectMaterialsMs = state.execution.stats.collectMaterialsMs;
    state.execution.stats.parallelSectionMs = state.execution.stats.parallelSectionMs;
    state.execution.stats.peakActiveWorkers = state.execution.stats.peakActiveWorkers;
    context.stats = state.execution.stats;
    context.nextFenceValue = state.execution.submittedFenceValue + 1u;

    if (context.emitFrameEndEvent && context.eventBus)
    {
        context.eventBus->Publish(
            events::FrameEndEvent{context.timing.GetDeltaSecondsF(), context.timing.GetFrameCount()});
    }

    return state.Succeeded();
}

} // namespace engine::renderer
