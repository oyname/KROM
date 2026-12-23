#pragma once
#include "events/EventBus.hpp"
#include "jobs/JobSystem.hpp"
#include "platform/IWindow.hpp"
#include "platform/IPlatformTiming.hpp"
#include "renderer/FeatureRegistry.hpp"
#include "renderer/EnvironmentSystem.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/GpuResourceRuntime.hpp"
#include "renderer/RenderPipelineTypes.hpp"
#include "renderer/RenderPassRegistry.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/ShaderRuntime.hpp"
#include "renderer/RenderSceneSnapshot.hpp"
#include "renderer/RenderFrameOrchestrator.hpp"
#include "renderer/RenderFrameTypes.hpp"
#include <memory>
#include <span>

namespace engine::renderer {

// What an offscreen view really drew (OffscreenRenderRequest::result).
struct OffscreenRenderResult
{
    bool rendered = false;
    // Shader variants compile in the background after this view asked for its
    // own: its image may miss materials or show a fallback variant.
    bool shadersPending = false;
    SceneDrawCounts draws{};
};

struct OffscreenRenderRequest
{
    const RenderView* view = nullptr;
    RenderTargetHandle outputRT;
    TextureHandle outputTex;
    uint32_t viewportWidth = 0u;
    uint32_t viewportHeight = 0u;
    const FramePipelineCallbacks* callbacks = nullptr;
    OffscreenRenderResult* result = nullptr;   // optional, written by RenderFrame
};

class RenderSystem
{
public:
    bool Initialize(DeviceFactory::BackendType backend,
                    platform::IWindow& window,
                    const platform::WindowDesc& windowDesc = {},
                    events::EventBus* eventBus = nullptr,
                    const IDevice::DeviceDesc& deviceDesc = {});
    void Shutdown();

    // The worker pool belongs to the engine host (application, editor, tool), not to
    // the renderer. Hand it over before Initialize(); it has to be running before the
    // first frame and has to stay alive until after Shutdown(). Without a pool the
    // renderer runs all of its jobs on the calling thread.
    void SetJobSystem(jobs::JobSystem* jobSystem) noexcept;

    void HandleResize(uint32_t width, uint32_t height);
    bool RenderFrame(const ecs::World& world,
                     const MaterialSystem& materials,
                     const RenderView& view,
                     const platform::IPlatformTiming& timing,
                     const FramePipelineCallbacks& callbacks = {});
    bool RenderFrame(const ecs::World& world,
                     const MaterialSystem& materials,
                     const RenderView& view,
                     const platform::IPlatformTiming& timing,
                     const FramePipelineCallbacks& callbacks,
                     std::span<const OffscreenRenderRequest> offscreenRequests);

    // Optionales Default-Tonemap-Material.
    // Wird automatisch für den TonemapPass genutzt wenn kein onTonemap-Callback gesetzt ist.
    // Erwartet einen Fullscreen-Passthrough-Shader (kein Vertex-Buffer, kein Depth-Test).
    // Muss vor dem ersten RenderFrame gesetzt werden.
    void SetDefaultTonemapMaterial(MaterialHandle h, const MaterialSystem& ms) noexcept
    {
        m_defaultTonemapMat = h;
        m_tonemapMaterialSystem = &ms;
    }

    [[nodiscard]] bool IsInitialized() const noexcept { return m_device != nullptr; }
    // Frames are presented with vsync (shown on refresh boundaries).
    [[nodiscard]] bool IsPresentVsync() const noexcept { return m_presentVsync; }
    // VSync / Smooth VSync / Unlimited; takes effect with the next frame.
    void SetPresentMode(platform::PresentMode mode);
    [[nodiscard]] platform::PresentMode GetPresentMode() const noexcept { return m_presentMode; }
    [[nodiscard]] const RenderStats& GetStats() const noexcept { return m_stats; }
    [[nodiscard]] const RenderSceneSnapshot& GetRenderSnapshot() const noexcept { return m_lastRenderSnapshot; }
    [[nodiscard]] IDevice* GetDevice() const noexcept { return m_device.get(); }
    [[nodiscard]] ISwapchain* GetSwapchain() const noexcept { return m_swapchain.get(); }
    [[nodiscard]] ShaderRuntime& GetShaderRuntime() noexcept { return m_shaderRuntime; }
    [[nodiscard]] const ShaderRuntime& GetShaderRuntime() const noexcept { return m_shaderRuntime; }
    [[nodiscard]] const GpuResourceRuntime& GetGpuRuntime() const noexcept { return m_gpuRuntime; }

    // GPU time per render-graph pass (backend timestamps). Off by default; while
    // off no queries are recorded. Values lag a few frames and are smoothed.
    void SetGpuPassTimingEnabled(bool enabled);
    [[nodiscard]] bool IsGpuPassTimingEnabled() const noexcept { return m_gpuPassProfiler.IsEnabled(); }
    [[nodiscard]] GpuPassTimingReport GetGpuPassTimings() const;
    [[nodiscard]] EnvironmentHandle CreateEnvironment(const EnvironmentDesc& desc) { return m_environmentSystem.CreateEnvironment(desc); }
    void SetEnvironmentCacheDirectory(std::string directory) { m_environmentSystem.SetCacheDirectory(std::move(directory)); }
    void DestroyEnvironment(EnvironmentHandle handle) { m_environmentSystem.DestroyEnvironment(handle); }
    void SetActiveEnvironment(EnvironmentHandle handle) noexcept
    {
        m_environmentSystem.SetActiveEnvironment(handle);
        m_shaderRuntime.SetEnvironmentState(m_environmentSystem.ResolveRuntimeState());
    }
    [[nodiscard]] EnvironmentHandle GetActiveEnvironment() const noexcept { return m_environmentSystem.GetActiveEnvironment(); }
    [[nodiscard]] FeatureRegistry& GetFeatureRegistry() noexcept { return m_featureRegistry; }
    [[nodiscard]] const FeatureRegistry& GetFeatureRegistry() const noexcept { return m_featureRegistry; }
    bool RegisterFeature(std::unique_ptr<IEngineFeature> feature) { return m_featureRegistry.AddFeature(std::move(feature)); }
    void SetAssetRegistry(assets::AssetRegistry* registry) noexcept { m_shaderRuntime.SetAssetRegistry(registry); m_environmentSystem.SetAssetRegistry(registry); }

private:
    std::unique_ptr<IDevice> m_device;
    std::unique_ptr<ISwapchain> m_swapchain;
    std::unique_ptr<ICommandList> m_graphicsCommandList;
    std::unique_ptr<ICommandList> m_computeCommandList;
    std::unique_ptr<ICommandList> m_transferCommandList;
    std::unique_ptr<IFence> m_frameFence;
    GpuResourceRuntime m_gpuRuntime;
    ShaderRuntime m_shaderRuntime;
    EnvironmentSystem m_environmentSystem;
    uint64_t m_nextFenceValue = 1u;
    RenderSceneSnapshot m_lastRenderSnapshot;
    events::EventBus* m_eventBus = nullptr;
    RenderStats m_stats{};
    bool m_initialized = false;
    bool m_presentVsync = true;
    platform::PresentMode m_presentMode = platform::PresentMode::SmoothVSync;
    MaterialHandle        m_defaultTonemapMat;
    const MaterialSystem* m_tonemapMaterialSystem = nullptr;
    FeatureRegistry m_featureRegistry;
    RenderPassRegistry m_renderPassRegistry;
    DeviceFactory::Registry m_deviceFactoryRegistry;
    [[nodiscard]] jobs::JobSystem& Jobs() noexcept { return m_jobSystem ? *m_jobSystem : m_inlineJobs; }

    jobs::JobSystem* m_jobSystem = nullptr;   // not owned
    jobs::JobSystem  m_inlineJobs;            // never started: runs jobs on the calling thread
    RenderFrameOrchestrator m_frameOrchestrator;
    GpuPassProfiler m_gpuPassProfiler;
};

} // namespace engine::renderer
