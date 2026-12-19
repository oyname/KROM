#include "renderer/FrameExtractionStage.hpp"
#include "core/Debug.hpp"
#include <algorithm>
#include <chrono>

namespace engine::renderer {

bool FrameExtractionStage::Execute(const FrameExtractionStageContext& context,
                                   FrameExtractionStageResult& result) const
{
    context.snapshot.Clear();
    result.totalMs = 0.0f;
    result.steps = {};

    if (context.extractionSteps.empty())
    {
        Debug::LogWarning("FrameExtractionStage: no extraction steps registered");
        return true;
    }

    SceneExtractionContext stepCtx(context.world, context.snapshot, context.view, context.jobSystem);
    stepCtx.assetRegistry = context.assetRegistry;
    stepCtx.materials = context.materials;
    stepCtx.frameId = context.frameId;
    stepCtx.timeSeconds = context.timeSeconds;

    using Clock = std::chrono::steady_clock;
    size_t timingIndex = 0u;
    for (const ISceneExtractionStep* step : context.extractionSteps)
    {
        if (!step)
        {
            Debug::LogError("FrameExtractionStage: encountered null extraction step");
            return false;
        }
        const auto start = Clock::now();
        step->Extract(stepCtx);
        const float ms = std::chrono::duration<float, std::milli>(Clock::now() - start).count();
        result.totalMs += ms;
        if (timingIndex < result.steps.size())
        {
            ExtractStepTiming& timing = result.steps[timingIndex++];
            const std::string_view name = step->GetName();
            const size_t n = std::min(name.size(), timing.name.size() - 1u);
            std::copy_n(name.data(), n, timing.name.data());
            timing.name[n] = '\0';
            timing.cpuMs = ms;
        }
    }

    Debug::LogVerbose("FrameExtractionStage: %u proxies extracted",
        context.snapshot.TotalProxyCount());

    return true;
}

} // namespace engine::renderer
