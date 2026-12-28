#ifdef _WIN32
#   ifndef WIN32_LEAN_AND_MEAN
#       define WIN32_LEAN_AND_MEAN
#   endif
#   ifndef NOMINMAX
#       define NOMINMAX
#   endif
#   ifndef VK_USE_PLATFORM_WIN32_KHR
#       define VK_USE_PLATFORM_WIN32_KHR
#   endif
#   include <windows.h>
#endif

#include <vulkan/vulkan.h>

#include "renderer/IDevice.hpp"
#include "renderer/IndependentDispatches.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/FramePacer.hpp"
#include "VulkanGpuTimeline.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace engine::renderer::vulkan {

    template<typename HandleT, typename EntryT>
    class VulkanStore
    {
        struct Slot { EntryT data{}; uint32_t generation = 0u; bool alive = false; };
        std::vector<Slot> m_slots;
        std::vector<uint32_t> m_free;
    public:
        VulkanStore() { m_slots.emplace_back(); }

        HandleT Add(EntryT entry)
        {
            uint32_t idx = 0u;
            if (!m_free.empty())
            {
                idx = m_free.back();
                m_free.pop_back();
            }
            else
            {
                idx = static_cast<uint32_t>(m_slots.size());
                m_slots.emplace_back();
            }
            auto& slot = m_slots[idx];
            slot.data = std::move(entry);
            slot.alive = true;
            slot.generation = (slot.generation + 1u) & HandleT::GEN_MASK;
            if (slot.generation == 0u)
                slot.generation = 1u;
            return HandleT::Make(idx, slot.generation);
        }

        EntryT* Get(HandleT handle) noexcept
        {
            const uint32_t idx = handle.Index();
            if (idx == 0u || idx >= m_slots.size())
                return nullptr;
            auto& slot = m_slots[idx];
            return (slot.alive && (slot.generation & HandleT::GEN_MASK) == handle.Generation()) ? &slot.data : nullptr;
        }

        const EntryT* Get(HandleT handle) const noexcept { return const_cast<VulkanStore*>(this)->Get(handle); }

        bool Remove(HandleT handle) noexcept
        {
            const uint32_t idx = handle.Index();
            if (idx == 0u || idx >= m_slots.size())
                return false;
            auto& slot = m_slots[idx];
            if (!slot.alive || (slot.generation & HandleT::GEN_MASK) != handle.Generation())
                return false;
            slot.alive = false;
            slot.data = EntryT{};
            m_free.push_back(idx);
            return true;
        }

        template<typename Fn>
        void ForEach(Fn&& fn)
        {
            for (auto& slot : m_slots)
                if (slot.alive)
                    fn(slot.data);
        }

        void Clear()
        {
            m_slots.clear();
            m_free.clear();
            m_slots.emplace_back();
        }
    };

    struct VulkanBufferEntry
    {
        VkBuffer       buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize   byteSize = 0;
        uint32_t       stride = 0u;
        VkBufferUsageFlags usage = 0u;
        VkMemoryPropertyFlags memoryFlags = 0u;
        MemoryAccess   access = MemoryAccess::GpuOnly;
        void* mapped = nullptr;
        ResourceStateRecord stateRecord{};
        uint32_t       owningQueueFamily = VK_QUEUE_FAMILY_IGNORED;
    };

    struct VulkanTextureEntry
    {
        VkImage        image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView    view = VK_NULL_HANDLE;
        VkImageView    sampleView = VK_NULL_HANDLE;
        VkFormat       format = VK_FORMAT_UNDEFINED;
        Format         descFormat = Format::Unknown;
        uint32_t       width = 0u;
        uint32_t       height = 0u;
        uint32_t       depth = 1u;
        uint32_t       mipLevels = 1u;
        uint32_t       arraySize = 1u;
        VkImageLayout  layout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImageAspectFlags aspect = 0u;
        VkImageUsageFlags usage = 0u;
        bool           ownsImage = true;
        bool           contentsUndefined = false;
        bool           reuseBarrierPending = false;   // see ICommandList::BeginTransientReuse
        // Written as an attachment since its last barrier: the next use needs one,
        // also in the same layout (a second pass that loads or blends onto it).
        bool           attachmentWritten = false;
        // Stand-in backbuffer of a mailbox swapchain (VulkanSwapchain): its
        // "Present" state is TRANSFER_SRC (PRESENT_SRC is for swapchain images only).
        bool           presentProxy = false;
        uint32_t       uploadedMipMask = 0u;   // bit N set = at least one subresource of mip N has been uploaded
        uint32_t       uploadedSubresourceCount = 0u; // uploaded (mip,layer) pairs, each counted once
        std::vector<bool> uploadedSubresources;       // [layer * mipLevels + mip]
        ResourceStateRecord stateRecord{};
        uint32_t       owningQueueFamily = VK_QUEUE_FAMILY_IGNORED;
    };

    struct VulkanRenderTargetEntry
    {
        TextureHandle colorHandle;
        TextureHandle depthHandle;
        uint32_t      width = 0u;
        uint32_t      height = 0u;
        bool          hasColor = false;
        bool          hasDepth = false;
        bool          isBackbuffer = false;
    };

    struct VulkanShaderEntry
    {
        VkShaderModule module = VK_NULL_HANDLE;
        std::optional<std::vector<uint32_t>> vertexInputLocations;
        ShaderStageMask stage = ShaderStageMask::None;
        std::string debugName;
    };

    struct VulkanPipelineEntry
    {
        VkPipeline pipeline = VK_NULL_HANDLE;
        PrimitiveTopology topology = PrimitiveTopology::TriangleList;
        PipelineClass pipelineClass = PipelineClass::Graphics;
        bool hasColor = true;
        bool hasDepth = true;
    };

    struct VulkanSamplerEntry
    {
        VkSampler sampler = VK_NULL_HANDLE;
    };

    struct VulkanDeviceResources
    {
        VulkanStore<BufferHandle, VulkanBufferEntry> buffers;
        VulkanStore<TextureHandle, VulkanTextureEntry> textures;
        VulkanStore<RenderTargetHandle, VulkanRenderTargetEntry> renderTargets;
        VulkanStore<ShaderHandle, VulkanShaderEntry> shaders;
        VulkanStore<PipelineHandle, VulkanPipelineEntry> pipelines;
        std::vector<VulkanSamplerEntry> samplers;
    };

    class VulkanDevice;

    class VulkanSwapchain final : public ISwapchain
    {
        friend class VulkanDevice;
    public:
        VulkanSwapchain(VulkanDevice& device, const IDevice::SwapchainDesc& desc);
        ~VulkanSwapchain() override;

        bool Initialize();
        bool AcquireForFrame() override;
        void Present(bool vsync) override;
        void SetPresentPacing(bool enabled) override;
        void Resize(uint32_t width, uint32_t height) override;
        void AcquireNextImage();

        [[nodiscard]] uint32_t GetCurrentBackbufferIndex() const override { return HasUsableBackbuffer() && !UsesProxy() ? m_currentImageIndex : 0u; }
        [[nodiscard]] TextureHandle GetBackbufferTexture(uint32_t index) const override;
        [[nodiscard]] RenderTargetHandle GetBackbufferRenderTarget(uint32_t index) const override;
        [[nodiscard]] uint32_t GetWidth() const override { return m_width; }
        [[nodiscard]] uint32_t GetHeight() const override { return m_height; }
        [[nodiscard]] bool CanRenderFrame() const override { return HasUsableBackbuffer(); }
        [[nodiscard]] bool NeedsRecreate() const override { return m_recreatePending; }
        [[nodiscard]] SwapchainFrameStatus QueryFrameStatus() const override;
        [[nodiscard]] SwapchainRuntimeDesc GetRuntimeDesc() const override;
        [[nodiscard]] Format GetBackbufferFormat() const override { return m_engineColorFormat; }

        [[nodiscard]] VkSurfaceKHR GetSurface() const noexcept { return m_surface; }
        [[nodiscard]] VkSwapchainKHR GetSwapchain() const noexcept { return m_swapchain; }
        [[nodiscard]] VkSemaphore GetImageAvailableSemaphore() const noexcept;
        [[nodiscard]] VkSemaphore GetRenderFinishedSemaphore() const noexcept;
        [[nodiscard]] VkCommandBuffer PrepareDeferredCopy(uint32_t& timelineSpan);
        [[nodiscard]] bool HasDeferredAcquire() const noexcept { return m_deferredAcquire; }
        void NotifyCurrentImageSubmitted(uint64_t fenceValue) noexcept;
        [[nodiscard]] VkFormat GetColorFormat() const noexcept { return m_colorFormat; }
        [[nodiscard]] uint32_t GetBufferCount() const noexcept { return m_bufferCount; }
        [[nodiscard]] bool HasAcquiredImage() const noexcept { return m_hasAcquiredImage; }
        // Heavy load (mailbox): the frame's submit first waits for the previous frame
        // on the GPU, see VulkanCommandList::Submit.
        [[nodiscard]] bool DrainsBeforeSubmit() const noexcept { return m_presentWaitBypassed || (m_heavyLoadMailbox && m_presentMode == VK_PRESENT_MODE_MAILBOX_KHR); }
        uint64_t m_lastFrameSubmitFence = 0u;   // fence value of the last frame submission

    private:
        static constexpr uint32_t kInvalidImageIndex = UINT32_MAX;
        [[nodiscard]] bool HasUsableBackbuffer() const noexcept
        {
            if (UsesProxy())
                return m_swapchain != VK_NULL_HANDLE && m_proxyRT.IsValid() && m_proxyTexture.IsValid();
            return m_swapchain != VK_NULL_HANDLE
                && m_hasAcquiredImage
                && m_currentImageIndex != kInvalidImageIndex
                && m_currentImageIndex < m_backbufferTextures.size()
                && m_currentImageIndex < m_backbufferRTs.size();
        }
        void InvalidateCurrentImage() noexcept
        {
            m_deferredAcquire = false;
            m_currentImageIndex = kInvalidImageIndex;
            m_hasAcquiredImage = false;
        }

        // Frame pacing with VK_KHR_present_wait (FIFO only), see VulkanSwapchain.cpp.
        // Presents that may be queued. 1 was measured worse (GPU 9 ms at 144 Hz:
        // ~58 fps, 2-3 refreshes per frame); 2 gives a steady 72 fps there.
        static constexpr uint64_t kPresentPacingLatency = 2u;
        [[nodiscard]] bool IsPresentPacingActive() const noexcept;
        void WaitForPresentPacing();

        void Destroy();
        bool CreateSurface();
        bool CreateSwapchainResources(VkSwapchainKHR oldSwapchain = VK_NULL_HANDLE);
        bool RecreateSwapchainResources();
        void DestroySwapchainResources();
        void DestroyBackbufferResources();
        void DestroySyncObjects();

        VulkanDevice* m_device = nullptr;
        IDevice::SwapchainDesc m_desc{};
        VkSurfaceKHR m_surface = VK_NULL_HANDLE;
        VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
        std::vector<VkSemaphore> m_imageAvailableSemaphores;
        std::vector<VkSemaphore> m_renderFinishedSemaphores;
        std::vector<uint64_t> m_imageFenceValues;
        uint32_t m_currentAcquireSemaphoreIndex = 0u;
        VkFormat m_colorFormat         = VK_FORMAT_B8G8R8A8_SRGB;
        Format   m_engineColorFormat   = Format::BGRA8_UNORM_SRGB;
        VkPresentModeKHR m_presentMode = VK_PRESENT_MODE_FIFO_KHR;
        std::vector<VkImage> m_images;
        std::vector<TextureHandle> m_backbufferTextures;
        std::vector<RenderTargetHandle> m_backbufferRTs;
        uint32_t m_width = 0u;
        uint32_t m_height = 0u;
        uint32_t m_bufferCount = 2u;
        uint32_t m_currentImageIndex = kInvalidImageIndex;
        bool m_hasAcquiredImage = false;
        bool m_recreatePending = false;
        uint64_t m_lastPresentId = 0u;   // per VkSwapchainKHR; 0 = none yet
        FramePacer m_pacer;
        // Smooth VSync (default): present wait and pacer. Off: plain FIFO (VSync).
        bool m_pacingEnabled = true;
        double m_refreshMs = 0.0;          // one refresh of the window's monitor; 0 = unknown
        uint32_t m_refreshQueryCountdown = 0u;
        bool m_hasPacingTimes = false;
        // Frames longer than the pacer can hold (kMaxRefreshesPerFrame): no present wait.
        bool m_presentWaitBypassed = false;
        uint64_t m_presentWaitTimeouts = 0u;
        uint32_t m_presentWaitSwitchFrames = 0u;   // frames in a row towards the other state
        bool m_heavyLoadMailbox = false;   // heavy load: mailbox instead of FIFO (kept across recreation)
        // Heavy load (mailbox): the renderer draws into a stand-in backbuffer; Present
        // acquires the swapchain image only then, copies the stand-in into it and
        // presents. A blocking acquire then waits while the GPU already has the frame,
        // instead of before the frame is recorded (stress scene: 50 ms GPU gaps).
        bool m_acquireAtPresent = false;
        // Unlimited mailbox: use the stand-in only when a nonblocking acquire misses.
        bool m_deferredAcquire = false;
        [[nodiscard]] bool UsesProxy() const noexcept { return m_acquireAtPresent || m_deferredAcquire; }
        void AcquireBackbuffer(bool tryOnly);
        bool RecordProxyCopy(uint32_t imageIndex, uint32_t& timelineSpan);
        RenderTargetHandle m_proxyRT = RenderTargetHandle::Invalid();
        TextureHandle m_proxyTexture = TextureHandle::Invalid();
        VkCommandPool m_blitPool = VK_NULL_HANDLE;
        std::vector<VkCommandBuffer> m_blitCommands;   // per swapchain image
        std::vector<VkFence> m_blitFences;             // per swapchain image, signaled when free
        uint32_t m_proxyAcquireCounter = 0u;
        bool CreatePresentProxy();
        void DestroyPresentProxy();
        void PresentFromProxy();
        bool m_mailboxSupported = false;
        void UpdateHeavyLoadMailbox();
        std::chrono::steady_clock::time_point m_lastFrameStart{};
        std::chrono::steady_clock::time_point m_lastPacingEnd{};
        void* m_pacingTimer = nullptr;     // Windows high-resolution waitable timer
    };

    class VulkanFence final : public IFence
    {
    public:
        VulkanFence(VulkanDevice& device, uint64_t initialValue);
        void Signal(uint64_t value) override;
        void Wait(uint64_t value, uint64_t timeoutNs) override;
        [[nodiscard]] uint64_t GetValue() const override;

    private:
        VulkanDevice* m_device = nullptr;
        uint64_t m_lastSubmittedValue = 0u;
        uint64_t m_completedValue = 0u;
    };

    class VulkanCommandList final : public ICommandList, public IndependentDispatches, public EarlyCompute
    {
    public:
        VulkanCommandList(VulkanDevice& device, VulkanDeviceResources& resources, QueueType queueType);
        ~VulkanCommandList() override;

        void Begin() override;
        uint32_t WriteGpuTimestamp() override;
        void End() override;
        void BeginRenderPass(const RenderPassBeginInfo& info) override;
        void EndRenderPass() override;
        void SetPipeline(PipelineHandle pipeline) override;
        void SetVertexBuffer(uint32_t slot, BufferHandle buffer, uint32_t offset = 0u) override;
        void SetIndexBuffer(BufferHandle buffer, bool is32bit = true, uint32_t offset = 0u) override;
        void SetConstantBuffer(uint32_t slot, BufferHandle buffer, ShaderStageMask stages) override;
        void SetConstantBufferRange(uint32_t slot, BufferBinding binding, ShaderStageMask stages) override;
        void SetPushConstants(uint32_t offset, const void* data, uint32_t size, ShaderStageMask stages) override;
        void SetShaderResource(uint32_t slot, TextureHandle texture, ShaderStageMask stages) override;
        void SetShaderResource(uint32_t slot, BufferHandle buffer, ShaderStageMask stages) override;
        void SetUnorderedAccess(uint32_t slot, TextureHandle texture, ShaderStageMask stages) override;
        void SetUnorderedAccess(uint32_t slot, BufferHandle buffer, ShaderStageMask stages) override;
        void SetSampler(uint32_t slot, uint32_t samplerIndex, ShaderStageMask stages) override;
        void SetViewport(float x, float y, float width, float height, float minDepth = 0.f, float maxDepth = 1.f) override;
        void SetScissor(int32_t x, int32_t y, uint32_t width, uint32_t height) override;
        void Draw(uint32_t vertexCount, uint32_t instanceCount = 1u, uint32_t firstVertex = 0u, uint32_t firstInstance = 0u) override;
        void DrawIndexed(uint32_t indexCount, uint32_t instanceCount = 1u, uint32_t firstIndex = 0u, int32_t vertexOffset = 0, uint32_t firstInstance = 0u) override;
        void DrawIndirect(BufferHandle args, uint64_t byteOffset, uint32_t drawCount, uint32_t stride) override;
        void DrawMeshTasks(uint32_t groups) override;
        void DrawIndexedIndirect(BufferHandle args, uint64_t byteOffset, uint32_t drawCount, uint32_t stride) override;
        void Dispatch(uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ) override;
        void DispatchIndirect(BufferHandle args, uint64_t byteOffset) override;
        void BarrierAfterDispatch();
        void TransitionResource(BufferHandle buffer, ResourceState before, ResourceState after) override;
        void TransitionResource(TextureHandle texture, ResourceState before, ResourceState after) override;
        void TransitionRenderTarget(RenderTargetHandle rt, ResourceState before, ResourceState after) override;
        void BeginTransientReuse(RenderTargetHandle rt) override;
        void CopyBuffer(BufferHandle dst, uint64_t dstOffset, BufferHandle src, uint64_t srcOffset, uint64_t size) override;
        void CopyTexture(TextureHandle dst, uint32_t dstMip, TextureHandle src, uint32_t srcMip) override;
        void Submit(const CommandSubmissionDesc& submission) override;
        void Submit(QueueType queue = QueueType::Graphics) override;
        void ReleaseQueueOwnership(BufferHandle buffer, QueueType dstQueue, ResourceState state) override;
        void AcquireQueueOwnership(BufferHandle buffer, QueueType srcQueue, ResourceState state) override;
        void ReleaseQueueOwnership(TextureHandle texture, QueueType dstQueue, ResourceState state) override;
        void AcquireQueueOwnership(TextureHandle texture, QueueType srcQueue, ResourceState state) override;
        void ReleaseQueueOwnership(RenderTargetHandle rt, QueueType dstQueue, ResourceState state) override;
        void AcquireQueueOwnership(RenderTargetHandle rt, QueueType srcQueue, ResourceState state) override;
        [[nodiscard]] QueueType GetQueueType() const override { return m_queueType; }
        [[nodiscard]] uint64_t GetLastSubmittedFenceValue() const override { return m_lastSubmittedFenceValue; }
        [[nodiscard]] void* GetNativeCommandBuffer() const noexcept override;

    private:
        bool CanInitialize(BufferHandle first, BufferHandle second) const override;
        bool TryInitialize(uint32_t groups) override;
        void BeginGroup() override { ++m_dispatchGroupDepth; }
        void EndGroup() override
        {
            if (--m_dispatchGroupDepth == 0u)
                BarrierAfterDispatch();
        }
        uint32_t m_dispatchGroupDepth = 0u;

        struct DescriptorArena
        {
            uint64_t allocationEpoch = 0u;
            uint64_t lastCompletedFenceValue = 0u;
            uint64_t lastSubmittedFenceValue = 0u;
        };

        // Descriptor sets are written once and kept across frames, keyed by the
        // materialized binding state. A set is never rewritten, so the same set can
        // be bound by several frames in flight. Sets unused for a while are retired
        // and freed once the GPU has finished the submission after their last use.
        struct PersistentDescriptorSet
        {
            DescriptorMaterializationState state{};
            VkDescriptorSet set = VK_NULL_HANDLE;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            uint64_t hash = 0u;
            uint64_t lastUsedFrame = 0u;
        };

        struct RetiredDescriptorSet
        {
            VkDescriptorSet set = VK_NULL_HANDLE;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            // 0 until the next submission of this command list, which is the last
            // one that can still use the set.
            uint64_t retireAfterFence = 0u;
        };

        struct DescriptorPoolEntry
        {
            VkDescriptorPool pool = VK_NULL_HANDLE;
            bool exhausted = false;
        };

        struct FrameContext
        {
            VkCommandPool commandPool = VK_NULL_HANDLE;
            VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
            VkCommandBuffer early = VK_NULL_HANDLE;
            VkSemaphore priorGraphics = VK_NULL_HANDLE, initialized = VK_NULL_HANDLE;
            bool earlyRecorded = false;
            DescriptorArena descriptorArena;
            VkDescriptorSet materializedDescriptorSet = VK_NULL_HANDLE;
            uint64_t materializedAllocationEpoch = 0u;
            DescriptorBindingState bindingState = BuildDefaultDescriptorBindingState();
            DescriptorMaterializationState materializationState = BuildDefaultDescriptorMaterializationState();
            DescriptorBindingInvalidationReason lastInvalidationReason = DescriptorBindingInvalidationReason::ExplicitDirty;
            bool descriptorsDirty = true;

            // Vulkan-native command recording cache. Descriptor sets are valid until the
            // materialized set, pipeline layout, bind point, or dynamic offsets change.
            // This keeps Draw/DrawIndexed from re-binding the same full descriptor state
            // as if Vulkan were an immediate-mode API. The DX11 backend is untouched.
            VkDescriptorSet lastBoundDescriptorSet = VK_NULL_HANDLE;
            VkPipelineLayout lastBoundPipelineLayout = VK_NULL_HANDLE;
            VkPipelineBindPoint lastBoundDescriptorBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            std::array<uint32_t, CBSlots::COUNT> lastBoundDynamicOffsets{};
            uint32_t lastBoundDynamicOffsetCount = 0u;
            bool hasBoundDescriptorSet = false;

            // Pending dynamic UBO offsets are maintained by SetConstantBuffer*().
            // Draw/DrawIndexed can skip descriptor flushing when neither descriptor
            // contents nor dynamic offsets changed.
            std::array<uint32_t, CBSlots::COUNT> pendingDynamicOffsets{};
            bool dynamicOffsetsDirty = true;

            // Vulkan command-buffer binding cache. These mirrors prevent redundant
            // bind commands during command recording without changing renderer API.
            VkPipeline lastBoundPipeline = VK_NULL_HANDLE;
            VkPipelineBindPoint lastBoundPipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            bool hasBoundPipeline = false;
            std::array<VkBuffer, 8u> lastBoundVertexBuffers{};
            std::array<VkDeviceSize, 8u> lastBoundVertexOffsets{};
            std::array<bool, 8u> hasBoundVertexBuffer{};
            VkBuffer lastBoundIndexBuffer = VK_NULL_HANDLE;
            VkDeviceSize lastBoundIndexOffset = 0u;
            VkIndexType lastBoundIndexType = VK_INDEX_TYPE_UINT32;
            bool hasBoundIndexBuffer = false;
        };

        struct BoundCB
        {
            BufferHandle buffer;
            uint32_t offset = 0u;
            uint32_t size = 0u;
        };

        void FlushDescriptors();
        VkDescriptorPool CreateDescriptorPool();
        VkDescriptorSet AllocateDescriptorSet(VkDescriptorPool& outPool);
        VkDescriptorSet FindPersistentDescriptorSet(const DescriptorMaterializationState& state, uint64_t hash);
        void AddPersistentDescriptorSet(const DescriptorMaterializationState& state, uint64_t hash,
                                        VkDescriptorSet set, VkDescriptorPool pool);
        void RetireUnusedDescriptorSets();
        void FreeRetiredDescriptorSets();
        void BuildDescriptorBindingState(DescriptorBindingState& state) const;
        void BuildDescriptorMaterializationState(DescriptorMaterializationState& state);
        [[nodiscard]] VkImageLayout ResolveDescriptorImageLayout(TextureHandle texture) const;
        void ResetDescriptorState(FrameContext& frame);
        void TransitionTexture(TextureHandle texture, VkImageLayout newLayout, VkAccessFlags dstAccess, VkPipelineStageFlags dstStage, ResourceState targetState);
        VkImageLayout EnsureSampledTextureLayout(TextureHandle texture, const VulkanTextureEntry& entry);
        void MarkTextureUsage(TextureHandle texture);
        void MarkRenderTargetUsage(RenderTargetHandle rt);
        void MarkBufferUsage(BufferHandle buffer);
        void StampSubmittedUsage(uint64_t submittedFenceValue);

        FrameContext& GetCurrentFrameContext();
        const FrameContext& GetCurrentFrameContext() const;

        VulkanDevice* m_device = nullptr;
        VulkanDeviceResources* m_resources = nullptr;
        QueueType m_queueType = QueueType::Graphics;
        std::vector<FrameContext> m_frames;
        uint32_t m_frameCount = 0u;
        bool m_recording = false;
        uint32_t m_timelineSpan = UINT32_MAX;   // VulkanGpuTimeline span of the open command buffer
        bool m_insideRendering = false;
        uint32_t m_draws = 0u;
        RenderTargetHandle m_currentRenderTarget;
        PipelineHandle m_currentPipeline;
        BoundCB m_constantBuffers[CBSlots::COUNT]{};
        TextureHandle m_textures[TexSlots::COUNT]{};
        uint32_t m_samplers[SamplerSlots::COUNT]{};
        BufferHandle m_unorderedAccessBuffers[UAVSlots::COUNT]{};
        BufferHandle m_bufferSRVs[BufSRVSlots::COUNT]{};
        BufferHandle m_vertexBuffers[8]{};
        VkDeviceSize m_vertexOffsets[8]{};
        BufferHandle m_indexBuffer;
        VkDeviceSize m_indexOffset = 0u;
        BufferHandle m_fallbackCB;
        // Bound to buffer-SRV slots nothing set: an unwritten storage-buffer
        // descriptor read by a shader loses the device. Identity matrices, so an
        // unbound bone palette renders the bind pose.
        BufferHandle m_fallbackBufferSRV;
        TextureHandle m_fallbackTexture;
        TextureHandle m_fallbackCubeTexture;
        TextureHandle m_fallbackCubeArrayTexture;
        TextureHandle m_fallback2DArrayTexture;   // opaque white, one layer
        uint32_t m_fallbackSampler = 0u;
        VkIndexType m_indexType = VK_INDEX_TYPE_UINT32;
        VkViewport m_viewport{};
        VkRect2D m_scissor{};
        uint64_t m_lastSubmittedFenceValue = 0u;
        std::vector<DescriptorPoolEntry> m_descriptorPools;
        std::vector<PersistentDescriptorSet> m_persistentSets;
        std::vector<uint32_t> m_freePersistentSetSlots;
        std::unordered_multimap<uint64_t, uint32_t> m_persistentSetLookup;
        std::vector<RetiredDescriptorSet> m_retiredDescriptorSets;
        // Set by BuildDescriptorMaterializationState: a bound texture or UAV handle
        // no longer exists. Such a state is written into a one-off set and never
        // cached, so a cached set can only match handles that are still alive.
        bool m_materializedHasDeadHandle = false;
        std::vector<TextureHandle> m_touchedTextures;
        std::vector<RenderTargetHandle> m_touchedRenderTargets;
        std::vector<BufferHandle> m_touchedBuffers;
        // Sparse indices into the current recording's dense usage lists.
        std::vector<uint32_t> m_textureUsageIndex;
        std::vector<uint32_t> m_bufferUsageIndex;
    };

    class VulkanDevice final : public IDevice, public ComputeWaveSupport
    {
    public:
        VulkanDevice();
        ~VulkanDevice() override;

        bool Initialize(const DeviceDesc& desc) override;
        void Shutdown() override;
        void WaitIdle() override;
        [[nodiscard]] bool IsDeviceLost() const noexcept override { return m_deviceLost.load(); }
        VkResult TrackResult(VkResult result) noexcept;

        std::unique_ptr<ISwapchain> CreateSwapchain(const SwapchainDesc& desc) override;

        BufferHandle CreateBuffer(const BufferDesc& desc) override;
        void DestroyBuffer(BufferHandle handle) override;
        void* MapBuffer(BufferHandle handle) override;
        void UnmapBuffer(BufferHandle handle) override;

        TextureHandle CreateTexture(const TextureDesc& desc) override;
        void DestroyTexture(TextureHandle handle) override;

        RenderTargetHandle CreateRenderTarget(const RenderTargetDesc& desc) override;
        void DestroyRenderTarget(RenderTargetHandle handle) override;
        TextureHandle GetRenderTargetColorTexture(RenderTargetHandle handle) const override;
        TextureHandle GetRenderTargetDepthTexture(RenderTargetHandle handle) const override;

        ShaderHandle CreateShaderFromSource(const std::string& source, ShaderStageMask stage, const std::string& entryPoint = "main", const std::string& debugName = "") override;
        ShaderHandle CreateShaderFromBytecode(const void* data, size_t byteSize, ShaderStageMask stage, const std::string& debugName = "") override;
        void DestroyShader(ShaderHandle handle) override;

        PipelineHandle CreatePipeline(const PipelineDesc& desc) override;
        void DestroyPipeline(PipelineHandle handle) override;

        uint32_t CreateSampler(const SamplerDesc& desc) override;

        std::unique_ptr<ICommandList> CreateCommandList(QueueType queue = QueueType::Graphics) override;
        std::unique_ptr<IFence> CreateFence(uint64_t initialValue = 0u) override;
        [[nodiscard]] CommandListRuntimeDesc GetCommandListRuntime() const override;

        bool UploadBufferData(BufferHandle handle, const void* data, size_t byteSize, size_t dstOffset = 0u) override;
        void UploadTextureData(TextureHandle handle, const void* data, size_t byteSize, uint32_t mipLevel = 0u, uint32_t arraySlice = 0u) override;
        bool ReadTexturePixels(TextureHandle handle, std::vector<uint8_t>& outRgba,
                               uint32_t& outWidth, uint32_t& outHeight) override;

        void BeginFrame() override;
        void EndFrame() override;

        [[nodiscard]] uint32_t GetGpuTimestampCapacity() const noexcept override { return m_timestampSupported ? kPassTimestampCapacity : 0u; }
        void SetGpuTimestampsEnabled(bool enabled) override;
        [[nodiscard]] bool SupportsGpuTimeline() const noexcept override { return m_timeline.CanCalibrate(); }
        void SetGpuTimelineEnabled(bool enabled) override;
        void TakeGpuTimeline(std::vector<GpuTimelineFrame>& out) override { m_timeline.Take(out); }
        [[nodiscard]] VulkanGpuTimeline& GetTimeline() noexcept { return m_timeline; }
        [[nodiscard]] uint64_t GetGpuTimestampFrameId() const noexcept override { return m_frameIndex; }
        void TakeCompletedGpuTimestamps(std::vector<GpuTimestampFrame>& out) override;
        [[nodiscard]] uint32_t GetDrawCallCount() const override { return m_totalDrawCalls; }
        [[nodiscard]] uint32_t MaxMeshTaskGroups() const noexcept override { return m_maxMeshTaskGroups; }
        PFN_vkCmdDrawMeshTasksEXT DrawMeshTasksProc() const noexcept { return m_drawMeshTasks; }
        [[nodiscard]] bool SupportsDrawIndirect() const noexcept override { return m_drawIndirectFirstInstance; }
        bool HasWaveArithmetic() const override { return m_waveArithmetic; }
        VkQueue EarlyComputeQueue() const { return m_earlyQueue; }
        [[nodiscard]] bool SupportsDispatchIndirect() const noexcept override { return true; }   // core
        [[nodiscard]] uint64_t GetMaxShaderBufferBytes() const noexcept override { return m_maxStorageBufferRange; }
        [[nodiscard]] bool SupportsMultiDrawIndirect() const noexcept { return m_multiDrawIndirect; }
        [[nodiscard]] const char* GetBackendName() const override { return "Vulkan"; }
        [[nodiscard]] engine::renderer::AdapterInfo GetAdapterInfo() const noexcept override
        {
            engine::renderer::AdapterInfo info{};
            info.isDiscrete = true;
            for (uint32_t i = 0u; i < m_memoryProperties.memoryHeapCount; ++i)
            {
                if (m_memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                    info.dedicatedVRAM += m_memoryProperties.memoryHeaps[i].size;
            }
            return info;
        }
        [[nodiscard]] BackendFrameDiagnostics GetBackendFrameDiagnostics() const noexcept override
        {
            std::lock_guard<std::mutex> lock(m_backendDiagnosticsMutex);
            return m_backendDiagnostics;
        }
        void AddSubmittedDrawCalls(uint32_t count) noexcept { m_totalDrawCalls += count; }
        void ResetBackendFrameDiagnostics() noexcept;
        void AddBackendAcquireTime(float ms) noexcept;
        void AddBackendCpuStall(float ms) noexcept;
        // VK_KHR_present_id + VK_KHR_present_wait enabled (frame pacing).
        [[nodiscard]] bool IsPresentWaitSupported() const noexcept { return m_presentWaitSupported; }
        [[nodiscard]] float GetLastGpuFrameMs() const noexcept { return m_lastGpuFrameMs; }
        [[nodiscard]] float GetLastSlotWaitMs() const noexcept { return m_lastSlotWaitMs; }
        // Waits until the present with this id (or a later one) was shown. VK_TIMEOUT after timeoutNs.
        VkResult WaitForPresent(VkSwapchainKHR swapchain, uint64_t presentId, uint64_t timeoutNs) const
        {
            return m_vkWaitForPresent ? m_vkWaitForPresent(m_device, swapchain, presentId, timeoutNs)
                                      : VK_ERROR_EXTENSION_NOT_PRESENT;
        }
        void AddBackendQueueSubmitTime(float ms) noexcept;
        void SetBackendPresentTime(float ms) noexcept;
        void AddBackendDescriptorRematerialization() noexcept;
        void AddBackendDescriptorSetAllocation() noexcept;
        void AddBackendDescriptorSetUpdate() noexcept;
        void AddBackendDescriptorSetBind() noexcept;
        void SetBackendGpuFrameTime(float ms) noexcept;
        void WriteBeginTimestamp(VkCommandBuffer cmd, uint32_t frameSlot) noexcept;
        void WriteEndTimestamp(VkCommandBuffer cmd, uint32_t frameSlot) noexcept;
        // Per-pass timestamps (GPU timestamp interface). Reset runs once per
        // device frame at the first graphics Begin, outside any rendering.
        void ResetPassTimestampsIfNeeded(VkCommandBuffer cmd) noexcept;
        uint32_t WritePassTimestamp(VkCommandBuffer cmd) noexcept;
        [[nodiscard]] assets::ShaderTargetProfile GetShaderTargetProfile() const override
        {
            return assets::ShaderTargetProfile::Vulkan_SPIRV;
        }
        [[nodiscard]] math::Mat4 GetShadowClipSpaceAdjustment() const override;
        [[nodiscard]] bool SupportsFeature(const char* feature) const override;
        [[nodiscard]] bool SupportsTextureFormat(Format format, ResourceUsage usage = ResourceUsage::ShaderResource) const override;
        [[nodiscard]] QueueCapabilities GetQueueCapabilities(QueueType queue) const override;
        [[nodiscard]] SwapchainRuntimeDesc GetSwapchainRuntime() const override;
        [[nodiscard]] QueueType GetPreferredUploadQueue() const override;
        [[nodiscard]] ResourceStateRecord QueryBufferState(BufferHandle handle) const override;
        [[nodiscard]] ResourceStateRecord QueryTextureState(TextureHandle handle) const override;
        [[nodiscard]] ResourceStateRecord QueryRenderTargetState(RenderTargetHandle handle) const override;
        [[nodiscard]] VkImageLayout GetAuthoritativeImageLayout(ResourceState state) const noexcept;
        [[nodiscard]] VkImageLayout GetAuthoritativeTextureLayout(const VulkanTextureEntry& texture) const noexcept;
        void SetAuthoritativeTextureState(VulkanTextureEntry& texture,
            ResourceState state,
            ResourceStateAuthority owner,
            uint64_t lastSubmissionFenceValue = 0u) noexcept;

        // Direkter mutabler Zugriff auf den internen Texture-Eintrag.
        // Nur für Initialisierungspfade (Fallback-Ressourcen, ImmediateSubmit-Lambdas).
        [[nodiscard]] VulkanTextureEntry* GetTextureEntryMutable(TextureHandle handle) noexcept
        {
            return m_resources.textures.Get(handle);
        }

        static std::vector<AdapterInfo> EnumerateAdaptersImpl();

        [[nodiscard]] VkInstance GetInstance() const noexcept { return m_instance; }
        [[nodiscard]] VkPhysicalDevice GetPhysicalDevice() const noexcept { return m_physicalDevice; }
        [[nodiscard]] VkDevice GetVkDevice() const noexcept { return m_device; }
        [[nodiscard]] VkQueue GetGraphicsQueue() const noexcept { return m_graphicsQueue; }
        [[nodiscard]] uint32_t GetGraphicsQueueFamily() const noexcept { return m_graphicsQueueFamily; }
        [[nodiscard]] VkQueue GetComputeQueue() const noexcept { return m_computeQueue; }
        [[nodiscard]] uint32_t GetComputeQueueFamily() const noexcept { return m_computeQueueFamily; }
        [[nodiscard]] VkQueue GetTransferQueue() const noexcept { return m_transferQueue; }
        [[nodiscard]] uint32_t GetTransferQueueFamily() const noexcept { return m_transferQueueFamily; }
        [[nodiscard]] VkDescriptorSetLayout GetGlobalSetLayout() const noexcept { return m_globalSetLayout; }
        [[nodiscard]] VkPipelineLayout GetPipelineLayout() const noexcept { return m_pipelineLayout; }
        [[nodiscard]] const PipelineBindingLayoutDesc& GetBindingLayout() const noexcept { return m_bindingLayout; }
        [[nodiscard]] const FrameDescriptorArenaDesc& GetFrameDescriptorArenaDesc() const noexcept { return m_frameDescriptorArenaDesc; }
        [[nodiscard]] DescriptorRuntimeLayoutDesc GetDescriptorRuntimeLayout() const override { return m_descriptorRuntimeLayout; }
        [[nodiscard]] uint32_t GetCurrentFrameSlot() const noexcept { return m_currentFrameSlot; }
        // Counts BeginFrame calls; several recordings (offscreen views) can share one frame.
        [[nodiscard]] uint64_t GetFrameIndex() const noexcept { return m_frameIndex; }
        [[nodiscard]] VulkanDeviceResources& GetResources() noexcept { return m_resources; }
        [[nodiscard]] const VulkanDeviceResources& GetResources() const noexcept { return m_resources; }
        [[nodiscard]] VulkanSwapchain* GetActiveSwapchain() const noexcept { return m_activeSwapchain; }

        bool FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags properties, uint32_t& outMemoryTypeIndex) const;
        bool CreateImage(const TextureDesc& desc, VkFormat format,
            VkImageUsageFlags usage, VkImageAspectFlags aspect,
            VulkanTextureEntry& outEntry);
        bool EnsureImmediateUploadBuffer(VkDeviceSize requiredSize);
        bool CreateUploadStagingBuffer(VkDeviceSize capacity, VulkanBufferEntry& outEntry);
        void DestroyUploadStagingBuffer(VulkanBufferEntry& entry) noexcept;
        // Small upload into a GPU-only buffer without waiting for the queue.
        // False: not possible, the caller takes the waiting path.
        bool QueueBufferUpload(const VulkanBufferEntry& dst, const void* data, VkDeviceSize byteSize, VkDeviceSize dstOffset);
        void WaitForQueuedUploads(VkBuffer dst) noexcept;
        void DestroyQueuedUploads() noexcept;
        void DestroyImmediateUploadBuffer() noexcept;
        // False: the commands did not run (or not to the end).
        [[nodiscard]] bool ImmediateSubmit(const std::function<void(VkCommandBuffer)>& fn);
        [[nodiscard]] bool ImmediateSubmit(QueueType queueType, const std::function<void(VkCommandBuffer)>& fn);
        // Releases what m_unfinishedSubmits holds as soon as its queue is idle.
        // False: some of it may still run. deviceIdle: the caller knows that nothing does.
        bool ReleaseUnfinishedSubmits(bool deviceIdle = false) noexcept;
        // Objects of the graphics queue whose last use may still run.
        void ParkUnfinishedSubmit(VkCommandPool pool, std::vector<VkFence> fences);
        // Waits for all queues. False: it is not known whether they are done (the wait
        // failed, also when repeated), nothing in use may be destroyed. A lost device
        // counts as done.
        [[nodiscard]] bool WaitDeviceIdle(uint32_t attempts = 5u) noexcept;
        // The same, and marks all frames finished, but only if they are.
        bool TryWaitIdle(uint32_t attempts = 5u);
        void AbandonDevice() noexcept;
        void RetireSurface(VkSurfaceKHR surface);
        void SetActiveSwapchain(VulkanSwapchain* swapchain) noexcept { m_activeSwapchain = swapchain; }
        [[nodiscard]] uint32_t GetFramesInFlight() const noexcept { return m_framesInFlight; }
        void EnsureFrameContextsForSwapchainImages(uint32_t swapchainImageCount);
        [[nodiscard]] VkFence GetCurrentFrameFence(QueueType queue) const noexcept;
        uint64_t AllocateSubmittedFenceValue(QueueType queue) noexcept;
        void MarkCurrentFrameSubmitted(QueueType queue, uint64_t fenceValue) noexcept;
        void RefreshCompletedFrameFences() noexcept;
        void WaitForFenceValue(uint64_t value, uint64_t timeoutNs = UINT64_MAX);
        [[nodiscard]] uint64_t GetCompletedFenceValue() const noexcept { return m_completedFenceValue; }
        bool BeginQueueFrameRecording(QueueType queue, const void* owner, uint64_t* blockingFenceValue = nullptr);
        bool EndQueueFrameRecording(QueueType queue, const void* owner);
        bool CanSubmitQueueFrame(QueueType queue, const void* owner) const;
        void ProcessPendingBufferDestroys() noexcept;
        void ProcessPendingTextureDestroys() noexcept;
        void ProcessPendingObjectDestroys() noexcept;
        void DeferDestroyShaderModule(VkShaderModule module, uint64_t retireAfterFence);
        void DeferDestroyPipeline(VkPipeline pipeline, uint64_t retireAfterFence);
        void DeferDestroySampler(VkSampler sampler, uint64_t retireAfterFence);
        void DeferDestroyImageView(VkImageView view, uint64_t retireAfterFence);
        void DeferDestroySemaphore(VkSemaphore semaphore, uint64_t retireAfterFence);
        void DeferDestroySwapchain(VkSwapchainKHR swapchain, uint64_t retireAfterFence);
        void DeferDestroyDescriptorPool(VkDescriptorPool pool, uint64_t retireAfterFence);
        void DeferDestroyCommandPool(VkCommandPool pool, uint64_t retireAfterFence);

        // Submission-signal semaphore registry: cross-submission queue synchronization.
        // FindSubmissionSignalSemaphore returns VK_NULL_HANDLE when the id is unknown.
        // CreateSubmissionSignalSemaphore allocates a new semaphore on first call for a given id;
        // subsequent calls for the same id return the existing semaphore.
        [[nodiscard]] VkSemaphore FindSubmissionSignalSemaphore(uint32_t submissionId) const noexcept;
        [[nodiscard]] VkSemaphore CreateSubmissionSignalSemaphore(uint32_t submissionId, QueueType queue) noexcept;
        [[nodiscard]] uint64_t GetSafeRetireFenceValue() const noexcept;
        [[nodiscard]] VkQueue GetQueueHandle(QueueType queue) const noexcept;
        [[nodiscard]] uint32_t GetQueueFamilyIndex(QueueType queue) const noexcept;

    private:
        bool CreateInstance(const DeviceDesc& desc);
        bool PickPhysicalDevice(uint32_t adapterIndex);
        bool CreateLogicalDevice(const DeviceDesc& desc);
        bool CreateGlobalDescriptors();
        void DestroyGlobalDescriptors();
        bool InitializeFrameContexts(uint32_t framesInFlight);
        void DestroyFrameContexts() noexcept;

        // Pipeline cache: one VkPipelineCache for all pipelines, persisted as
        // <shader cache dir>/vulkan-pipelines.cache. The file follows
        // ShaderCompiler::GetCacheDirectory(), which the editor changes when a
        // project opens; SyncPipelineCacheFile() runs before each pipeline creation.
        bool CreatePipelineCache(const std::filesystem::path& file);
        void SyncPipelineCacheFile();
        void SavePipelineCache();
        void DestroyPipelineCache() noexcept;

        enum class QueueFrameLifecycleState : uint8_t
        {
            Idle = 0,
            Recording,
            Executable,
            Submitted,
        };

        struct QueueFrameContext
        {
            VkFence submitFence = VK_NULL_HANDLE;
            uint64_t submittedQueueFenceValue = 0u;
            uint64_t completedQueueFenceValue = 0u;
            uint64_t submittedExternalFenceValue = 0u;
            uint64_t frameIndexStamp = 0u;
            const void* owner = nullptr;
            QueueFrameLifecycleState lifecycleState = QueueFrameLifecycleState::Idle;
            bool inFlight = false;
        };

        struct FrameContext
        {
            std::array<QueueFrameContext, 3u> queues{};
        };

        struct ExternalFencePoint
        {
            QueueType queue = QueueType::Graphics;
            uint64_t queueFenceValue = 0u;
        };

        struct PendingBufferDestroy
        {
            VulkanBufferEntry entry{};
            uint64_t retireAfterFence = 0u;
        };

        struct PendingTextureDestroy
        {
            VulkanTextureEntry entry{};
            uint64_t retireAfterFence = 0u;
        };

        enum class PendingObjectKind : uint8_t
        {
            ShaderModule,
            Pipeline,
            Sampler,
            ImageView,
            Semaphore,
            Swapchain,
            DescriptorPool,
            CommandPool,
        };

        struct PendingObjectDestroy
        {
            PendingObjectKind kind = PendingObjectKind::ShaderModule;
            uint64_t retireAfterFence = 0u;
            uint64_t handle = 0u;
        };

        VkInstance m_instance = VK_NULL_HANDLE;
        VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
        VkDevice m_device = VK_NULL_HANDLE;
        bool m_waveArithmetic = false, m_requestEarlyQueue = false;
        VkQueue m_earlyQueue = VK_NULL_HANDLE;
        VkQueue m_graphicsQueue = VK_NULL_HANDLE;
        VkQueue m_computeQueue = VK_NULL_HANDLE;
        VkQueue m_transferQueue = VK_NULL_HANDLE;
        VkDebugUtilsMessengerEXT m_debugMessenger = VK_NULL_HANDLE;
        VkDescriptorSetLayout m_globalSetLayout = VK_NULL_HANDLE;
        VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
        VkPipelineCache m_pipelineCache = VK_NULL_HANDLE;
        std::filesystem::path m_pipelineCacheFile;  // empty until the first pipeline is created
        bool m_pipelineCacheDirty = false;           // pipelines created since the last load/save
        uint64_t m_pipelineCacheFileHash = 0u;       // content of the file as loaded/saved, to skip
        size_t m_pipelineCacheFileSize = 0u;         // rewriting it when nothing was added
        uint32_t m_pipelinesCreated = 0u;            // since startup, for the shutdown log
        // Growth limit of the cache file (see PipelineCacheFileHeader in the .cpp):
        uint32_t m_pipelineCacheSessionPipelines = 0u;    // pipelines created with the current file
        uint32_t m_pipelineCacheMaxSessionPipelines = 0u; // most any session needed, from the file
        uint64_t m_pipelineCacheBytesPerPipeline = 0u;    // from the file; 0 = measure on save
        double m_pipelineCreateMs = 0.0;
        PipelineBindingLayoutDesc m_bindingLayout = BuildEnginePipelineBindingLayout();
        FrameDescriptorArenaDesc m_frameDescriptorArenaDesc = BuildEngineFrameDescriptorArenaDesc();
        DescriptorRuntimeLayoutDesc m_descriptorRuntimeLayout = BuildEngineDescriptorRuntimeLayout();
        uint32_t m_graphicsQueueFamily = 0u;
        uint32_t m_computeQueueFamily = 0u;
        uint32_t m_transferQueueFamily = 0u;
        bool m_initialized = false;
        bool m_debugEnabled = false;
        std::atomic<bool> m_deviceLost{false};
        uint64_t m_frameIndex = 0u;
        uint32_t m_currentFrameSlot = 0u;
        static constexpr uint32_t kFramesInFlight = 2u;
        uint32_t m_framesInFlight = kFramesInFlight;
        uint32_t m_totalDrawCalls = 0u;
        mutable std::mutex m_backendDiagnosticsMutex;
        BackendFrameDiagnostics m_backendDiagnostics{};
        float m_lastGpuFrameMs = 0.0f;   // GPU time of the last finished frame (timestamps)
        uint64_t m_lastGpuFrameEndTick = 0u;   // its end timestamp, to leave out overlap with the next frame
        float m_lastSlotWaitMs = 0.0f;   // this frame's wait for its frame slot (BeginFrame)
        bool m_presentWaitSupported = false;
        PFN_vkWaitForPresentKHR m_vkWaitForPresent = nullptr;
        // KROM_VK_PIPELINE_STATS=1: driver statistics (registers, instructions)
        // of every graphics pipeline in the log (VK_KHR_pipeline_executable_properties).
        bool m_pipelineStatsEnabled = false;
        PFN_vkGetPipelineExecutablePropertiesKHR m_vkGetPipelineExecutableProperties = nullptr;
        PFN_vkGetPipelineExecutableStatisticsKHR m_vkGetPipelineExecutableStatistics = nullptr;
        void LogPipelineStatistics(VkPipeline pipeline, const char* name) const;
        float m_pendingCpuStallMs = 0.0f;
        uint32_t m_pendingCpuStalls = 0u;
        uint64_t m_completedFenceValue = 0u;
        uint64_t m_lastSubmittedFenceValue = 0u;
        uint64_t m_nextExternalFenceValue = 0u;
        std::array<uint64_t, 3u> m_lastSubmittedQueueFenceValues{};
        std::array<uint64_t, 3u> m_completedQueueFenceValues{};
        std::vector<ExternalFencePoint> m_externalFenceTimeline;
        VulkanSwapchain* m_activeSwapchain = nullptr;
        VulkanDeviceResources m_resources;
        std::vector<FrameContext> m_frameContexts;
        std::vector<PendingBufferDestroy> m_pendingBufferDestroys;
        std::vector<PendingTextureDestroy> m_pendingTextureDestroys;
        std::vector<PendingObjectDestroy> m_pendingObjectDestroys;
        std::unordered_map<uint32_t, VkSemaphore> m_submissionSignalSemaphores;
        VkPhysicalDeviceMemoryProperties m_memoryProperties{};
        VulkanBufferEntry m_immediateUploadBuffer{};
        VkDeviceSize m_immediateUploadCapacity = 0u;
        // Uploads of QueueBufferUpload still running on the graphics queue. One
        // slot per upload, used in turn; a slot is only waited for when all of
        // them are in flight.
        struct QueuedUpload
        {
            VulkanBufferEntry staging{};
            VkCommandPool     pool = VK_NULL_HANDLE;
            VkCommandBuffer   cmd = VK_NULL_HANDLE;
            VkFence           fence = VK_NULL_HANDLE;
            VkBuffer          dst = VK_NULL_HANDLE;
            bool              inFlight = false;
        };
        // Larger uploads wait for the queue to run empty (ImmediateSubmit), which
        // puts CPU and GPU work of a frame in a row. A scene's instance list (GI
        // TLAS) passes 256 KB from about 1800 instances.
        static constexpr VkDeviceSize kMaxQueuedUploadBytes = 16u * 1024u * 1024u;
        // A slot's staging buffer far larger than the upload in it is given back.
        static constexpr VkDeviceSize kQueuedUploadKeepBytes = 1u * 1024u * 1024u;
        std::array<QueuedUpload, 16u> m_queuedUploads{};
        // An ImmediateSubmit whose end could not be waited for (out of memory): the
        // GPU may still run it. Its pool and all it may read or write stay alive here.
        struct UnfinishedSubmit
        {
            VkQueue       queue = VK_NULL_HANDLE;
            VkCommandPool pool = VK_NULL_HANDLE;
            std::vector<VkFence> fences;
            std::vector<PendingBufferDestroy>  buffers;    // destroyed meanwhile
            std::vector<PendingTextureDestroy> textures;
        };
        std::vector<UnfinishedSubmit> m_unfinishedSubmits;
        std::vector<VkSurfaceKHR> m_retiredSurfaces;   // a swapchain of theirs was still pending
        bool m_abandoned = false;                      // see AbandonDevice
        uint32_t m_nextQueuedUpload = 0u;
        bool m_samplerAnisotropySupported = false;
        bool m_depthClampSupported = false;
        bool m_wireframeSupported = false;
        // Per-attachment blend states (MRT with masked extra targets).
        bool m_independentBlendSupported = false;
        bool m_imageCubeArraySupported = false;
        uint32_t m_maxMeshTaskGroups = 0u;
        PFN_vkCmdDrawMeshTasksEXT m_drawMeshTasks = nullptr;
        bool m_drawIndirectFirstInstance = false;
        bool m_multiDrawIndirect = false;
        bool m_geometryShaderSupported = false;
        VkQueryPool m_timestampQueryPool = VK_NULL_HANDLE;
        float m_timestampPeriod = 1.0f;
        uint64_t m_maxStorageBufferRange = 128ull << 20u;   // VkPhysicalDeviceLimits::maxStorageBufferRange
        uint32_t m_maxPerStageStorageBuffers = UINT32_MAX;  // VkPhysicalDeviceLimits::maxPerStageDescriptorStorageBuffers
        uint32_t m_maxSetStorageBuffers = UINT32_MAX;       // VkPhysicalDeviceLimits::maxDescriptorSetStorageBuffers
        bool m_timestampSupported = false;
        std::vector<bool> m_timestampWritten;

        static constexpr uint32_t kPassTimestampCapacity = 256u;
        struct PassTimestampSlot
        {
            uint64_t frameId = 0u;
            uint32_t written = 0u;
            bool     needsReset = true;
            bool     pending = false;
        };
        bool CreatePassQueryPool() noexcept;
        void DestroyPassQueryPool() noexcept;
        void ReadBackPassTimestamps(uint32_t frameSlot);
        bool m_passTimestampsEnabled = false;
        VkQueryPool m_passQueryPool = VK_NULL_HANDLE;
        std::vector<PassTimestampSlot> m_passSlots;
        std::vector<GpuTimestampFrame> m_completedPassFrames;
        VulkanGpuTimeline m_timeline;
        bool m_calibratedTimestampsEnabled = false;
        uint32_t m_queueTimestampBits[3] = { 0u, 0u, 0u };
    };

    VkFormat ToVkFormat(Format format) noexcept;
    VkSampleCountFlagBits ToVkSampleCount(uint32_t sampleCount) noexcept;
    VkImageAspectFlags ToVkAspectFlags(Format format) noexcept;
    VkPrimitiveTopology ToVkTopology(PrimitiveTopology topology) noexcept;
    VkShaderStageFlagBits ToVkShaderStage(ShaderStageMask stage) noexcept;
    VkSamplerAddressMode ToVkAddressMode(WrapMode mode) noexcept;
    VkFilter ToVkFilter(FilterMode mode) noexcept;
    VkSamplerMipmapMode ToVkMipmapMode(FilterMode mode) noexcept;
    VkCompareOp ToVkCompareOp(CompareFunc func) noexcept;
    VkCompareOp ToVkCompareOp(DepthFunc func) noexcept;
    VkBlendFactor ToVkBlendFactor(BlendFactor factor) noexcept;
    VkBlendOp ToVkBlendOp(BlendOp op) noexcept;
    VkCullModeFlags ToVkCullMode(CullMode mode) noexcept;
    VkFrontFace ToVkFrontFace(WindingOrder order) noexcept;
    VkBufferUsageFlags ToVkBufferUsage(const BufferDesc& desc) noexcept;
    VkImageUsageFlags ToVkImageUsage(const TextureDesc& desc) noexcept;
    VkImageLayout ToVkImageLayout(ResourceState state) noexcept;
    VkAccessFlags ToVkAccessFlags(ResourceState state) noexcept;
    VkPipelineStageFlags ToVkPipelineStage(ResourceState state) noexcept;

    inline bool MeshBufferRead(ResourceState state, bool mesh) noexcept
    {
        return mesh && (state == ResourceState::ShaderRead || state == ResourceState::VertexBuffer ||
                        state == ResourceState::IndirectArg || state == ResourceState::ConstantBuffer);
    }

    inline VkAccessFlags BufferAccess(ResourceState state, bool mesh) noexcept
    {
        return ToVkAccessFlags(state) | (MeshBufferRead(state, mesh) ? VK_ACCESS_SHADER_READ_BIT : 0u);
    }

    inline VkPipelineStageFlags BufferStages(ResourceState state, bool mesh) noexcept
    {
        return ToVkPipelineStage(state) | (MeshBufferRead(state, mesh)
            ? VK_PIPELINE_STAGE_TASK_SHADER_BIT_EXT | VK_PIPELINE_STAGE_MESH_SHADER_BIT_EXT : 0u);
    }

} // namespace engine::renderer::vulkan
