#include "renderer/RenderSystem.hpp"
#include "ecs/Components.hpp"

namespace engine::renderer {

void RenderSystem::SetJobSystem(jobs::JobSystem* jobSystem) noexcept
{
    m_jobSystem = jobSystem;
    m_environmentSystem.SetJobSystem(jobSystem);
}

bool RenderSystem::Initialize(DeviceFactory::BackendType backend,
                              platform::IWindow& window,
                              const platform::WindowDesc& windowDesc,
                              events::EventBus* eventBus,
                              const IDevice::DeviceDesc& deviceDesc)
{
    m_eventBus = eventBus;

    m_device = m_deviceFactoryRegistry.Create(backend);
    if (!m_device || !m_device->Initialize(deviceDesc))
        return false;

    IDevice::SwapchainDesc scDesc;
    scDesc.windowHandle = window.GetNativeWindowHandle();
    scDesc.width      = window.GetWidth();
    scDesc.height     = window.GetHeight();
    scDesc.bufferCount = 2u;
    scDesc.vsync      = platform::IsVSync(windowDesc.presentMode);
    scDesc.windowMode = windowDesc.windowMode;
    scDesc.debugName  = "MainSwapchain";

    m_swapchain = m_device->CreateSwapchain(scDesc);
    m_graphicsCommandList = m_device->CreateCommandList(QueueType::Graphics);
    const QueueCapabilities computeCaps = m_device->GetQueueCapabilities(QueueType::Compute);
    const QueueCapabilities transferCaps = m_device->GetQueueCapabilities(QueueType::Transfer);
    if (computeCaps.supported)
        m_computeCommandList = m_device->CreateCommandList(QueueType::Compute);
    if (transferCaps.supported)
        m_transferCommandList = m_device->CreateCommandList(QueueType::Transfer);
    m_frameFence = m_device->CreateFence(0u);
    m_presentVsync = scDesc.vsync;
    SetPresentMode(windowDesc.presentMode);
    m_gpuRuntime.Initialize(*m_device, std::max(3u, scDesc.bufferCount));
    m_shaderRuntime.SetGpuResourceRuntime(&m_gpuRuntime);
    if (!m_shaderRuntime.Initialize(*m_device))
    {
        Shutdown();
        return false;
    }
    m_environmentSystem.SetGpuResourceRuntime(&m_gpuRuntime);
    m_environmentSystem.SetJobSystem(m_jobSystem);
    if (!m_environmentSystem.Initialize(*m_device, m_shaderRuntime.GetAssetRegistry()))
    {
        Shutdown();
        return false;
    }
    m_initialized = (m_swapchain != nullptr && m_graphicsCommandList != nullptr && m_frameFence != nullptr);
    if (!m_initialized)
    {
        Shutdown();
        return false;
    }

    FeatureInitializationContext featureInit{*m_device, m_shaderRuntime, m_eventBus};
    if (!m_featureRegistry.InitializeAll(featureInit))
    {
        Shutdown();
        return false;
    }
    return true;
}

void RenderSystem::Shutdown()
{
    if (m_device)
        m_device->WaitIdle();

    // The pool is not ours to stop. Every job the renderer starts is waited for
    // inside the frame, so none of them is still running here.
    m_featureRegistry.ShutdownAll(FeatureShutdownContext{m_eventBus});
    m_environmentSystem.Shutdown();
    m_shaderRuntime.Shutdown();
    m_gpuRuntime.Shutdown();
    m_transferCommandList.reset();
    m_computeCommandList.reset();
    m_graphicsCommandList.reset();
    m_frameFence.reset();
    m_swapchain.reset();
    if (m_device)
    {
        m_device->Shutdown();
        m_device.reset();
    }
    m_initialized = false;
}

void RenderSystem::HandleResize(uint32_t width, uint32_t height)
{
    if (!m_swapchain)
        return;
    m_swapchain->Resize(width, height);
    if (m_eventBus)
        m_eventBus->Publish(events::WindowResizedEvent{width, height});
}


bool RenderSystem::RenderFrame(const ecs::World& world,
                               const MaterialSystem& materials,
                               const RenderView& view,
                               const platform::IPlatformTiming& timing,
                               const FramePipelineCallbacks& callbacks)
{
    return RenderFrame(world, materials, view, timing, callbacks, {});
}

bool RenderSystem::RenderFrame(const ecs::World& world,
                               const MaterialSystem& materials,
                               const RenderView& view,
                               const platform::IPlatformTiming& timing,
                               const FramePipelineCallbacks& callbacks,
                               std::span<const OffscreenRenderRequest> offscreenRequests)
{
    if (!m_initialized || !m_device || !m_swapchain || !m_graphicsCommandList || m_device->IsDeviceLost())
        return false;

    if (m_swapchain->GetWidth() == 0u || m_swapchain->GetHeight() == 0u)
        return true;

    m_shaderRuntime.SetEnvironmentState(m_environmentSystem.ResolveRuntimeState());

    // Results of earlier frames; the device returns only finished ones.
    if (m_gpuPassProfiler.IsEnabled())
        m_gpuPassProfiler.Collect(*m_device, timing.GetRawTimestampSeconds());

    // Offscreen views and the main view share one frame slot and run in queue
    // order, without a full GPU wait in between. A command list that records
    // again in the same slot waits for its previous submission itself (Vulkan),
    // frame buffers come from separate slot allocations or rings, and CPU writes
    // into a buffer still in use wait for that buffer in UploadBufferData.
    bool allOffscreenOk = true;
    bool frameBegun = false;
    float extractAllViewsMs = 0.0f;
    uint32_t extractViews = 0u;
    for (const OffscreenRenderRequest& request : offscreenRequests)
    {
        if (!request.view || (!request.outputRT.IsValid() && !request.outputTex.IsValid()) ||
            request.viewportWidth == 0u || request.viewportHeight == 0u)
        {
            continue;
        }

        RenderFrameExecutionState offscreenState{};
        const FramePipelineCallbacks emptyCallbacks;
        const RenderFrameOrchestratorContext offscreenContext{
            world,
            materials,
            *request.view,
            timing,
            request.callbacks ? *request.callbacks : emptyCallbacks,
            0u,
            request.viewportWidth,
            request.viewportHeight,
            *m_device,
            *m_swapchain,
            *m_graphicsCommandList,
            m_computeCommandList.get(),
            m_transferCommandList.get(),
            m_frameFence.get(),
            m_gpuRuntime,
            m_shaderRuntime,
            m_renderPassRegistry,
            m_featureRegistry,
            Jobs(),
            m_eventBus,
            m_stats,
            m_defaultTonemapMat,
            m_tonemapMaterialSystem,
            m_nextFenceValue,
            m_presentVsync,
            request.outputRT,
            request.outputTex,
            !frameBegun,
            false,
            false,
            !frameBegun,
            false,
            &m_gpuPassProfiler
        };

        const bool ok = m_frameOrchestrator.Execute(offscreenContext, offscreenState) && !m_device->IsDeviceLost();
        extractAllViewsMs += offscreenState.execution.stats.extractMs;
        ++extractViews;
        frameBegun = true;
        allOffscreenOk = allOffscreenOk && ok;
        if (request.result)
        {
            request.result->rendered = ok;
            request.result->shadersPending = m_shaderRuntime.HasPendingShaderCompiles();
            request.result->draws = offscreenState.execution.stats.sceneDraws;
        }
        if (m_device->IsDeviceLost())
            return false;
    }

    RenderFrameExecutionState frameState{};
    const RenderFrameOrchestratorContext context{
        world,
        materials,
        view,
        timing,
        callbacks,
        m_swapchain->GetCurrentBackbufferIndex(),
        m_swapchain->GetWidth(),
        m_swapchain->GetHeight(),
        *m_device,
        *m_swapchain,
        *m_graphicsCommandList,
        m_computeCommandList.get(),
        m_transferCommandList.get(),
        m_frameFence.get(),
        m_gpuRuntime,
        m_shaderRuntime,
        m_renderPassRegistry,
        m_featureRegistry,
        Jobs(),
        m_eventBus,
        m_stats,
        m_defaultTonemapMat,
        m_tonemapMaterialSystem,
        m_nextFenceValue,
        m_presentVsync,
        RenderTargetHandle::Invalid(),
        TextureHandle::Invalid(),
        !frameBegun,
        true,
        true,
        !frameBegun,
        true,
        &m_gpuPassProfiler
    };

    const bool ok = m_frameOrchestrator.Execute(context, frameState) && !m_device->IsDeviceLost();
    m_stats.extractAllViewsMs = extractAllViewsMs + frameState.execution.stats.extractMs;
    m_stats.extractViews = extractViews + 1u;
    if (ok)
        m_lastRenderSnapshot = std::move(frameState.extraction.snapshot);
    return allOffscreenOk && ok;
}

void RenderSystem::SetPresentMode(platform::PresentMode mode)
{
    m_presentMode = mode;
    // The swapchain switches its present mode with the next Present (vsync flag).
    m_presentVsync = platform::IsVSync(mode);
    if (m_swapchain)
        m_swapchain->SetPresentPacing(mode == platform::PresentMode::SmoothVSync);
}

void RenderSystem::SetGpuPassTimingEnabled(bool enabled)
{
    if (m_device)
        m_gpuPassProfiler.SetEnabled(*m_device, enabled);
}

GpuPassTimingReport RenderSystem::GetGpuPassTimings() const
{
    GpuPassTimingReport report = m_gpuPassProfiler.GetReport();
    report.supported = m_device && m_device->GetGpuTimestampCapacity() > 0u;
    return report;
}

} // namespace engine::renderer
