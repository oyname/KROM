#pragma once
// =============================================================================
// KROM Engine - renderer/IDevice.hpp
// API-neutrale Renderer-Abstraktion.
// Keine DX11/DX12/GL/Vulkan-Headers hier oder in Implementierungsdateien die
// diesen Header includen. Backend-spezifisches lebt in addons/<name>/.
//
// Designprinzip: DX12/Vulkan-artiges explizites Modell als Schnittstelle,
// DX11 wird über einen kompatiblen Adapter angebunden.
// =============================================================================
#include "assets/AssetRegistry.hpp"
#include "platform/IWindow.hpp"
#include "renderer/CommandListRuntime.hpp"
#include "renderer/RendererTypes.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/UploadRuntime.hpp"
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace engine::renderer {

// Forward-Deklarationen
class ICommandList;
class ISwapchain;
class IFence;

struct BackendFrameDiagnostics
{
    float beginFrameMs = 0.0f;
    float acquireMs = 0.0f;
    float queueSubmitMs = 0.0f;
    float presentMs = 0.0f;
    float gpuFrameMs = 0.0f;
    // CPU blocked on the GPU outside the frame pacing: immediate submits that
    // wait for the queue, writes into buffers the GPU still reads.
    float cpuStallMs = 0.0f;
    uint32_t cpuStalls = 0u;
    uint32_t descriptorRematerializations = 0u;
    uint32_t descriptorSetAllocations = 0u;
    uint32_t descriptorSetUpdates = 0u;
    uint32_t descriptorSetBinds = 0u;
};

// =============================================================================
// GPU timestamps - optional capability, used for per-pass GPU timing.
// A command list writes a timestamp and gets its index within the current
// device frame (BeginFrame .. next BeginFrame). The device hands the results of
// a completed frame back later without waiting for the GPU.
// =============================================================================
inline constexpr uint32_t kInvalidGpuTimestamp = UINT32_MAX;

struct GpuTimestampFrame
{
    uint64_t            frameId = 0u;     // GetGpuTimestampFrameId() while it was recorded
    std::vector<double> timestampsMs;     // index = value returned by WriteGpuTimestamp; same origin
    std::vector<bool>   valid;            // false where the backend has no value
    // CPU time (steady_clock, ms since its epoch) of timestamp value 0 (the first
    // valid one); < 0 when the backend cannot relate GPU and CPU clocks.
    double              originCpuMs = -1.0;
};

// Frame timeline (diagnostics, IDevice::SetGpuTimelineEnabled). All times are
// steady_clock ms since its epoch, so CPU marks and GPU work share one axis.
struct GpuTimelineEvent
{
    const char* name = "";   // static string
    double      cpuMs = 0.0;
};

struct GpuTimelineSpan
{
    uint8_t queue = 0u;          // QueueType
    double  cpuRecordMs = -1.0;  // command buffer begun
    double  cpuSubmitMs = -1.0;  // vkQueueSubmit returned (< 0: not submitted)
    double  gpuBeginMs = -1.0;
    double  gpuEndMs = -1.0;
    bool    gpuValid = false;
};

struct GpuTimelineFrame
{
    uint64_t frameIndex = 0u;               // = GpuTimestampFrame::frameId of the same frame
    double   calibrationDeviationMs = 0.0;  // uncertainty of the GPU -> CPU clock mapping
    std::vector<GpuTimelineEvent> events;   // in order of recording
    std::vector<GpuTimelineSpan>  spans;    // one per command buffer
};

// =============================================================================
// AdapterInfo - plattformneutrale Beschreibung eines GPU-Adapters.
// Muss vor IDevice definiert sein (wird per Value zurückgegeben).
// =============================================================================
struct AdapterInfo
{
    uint32_t    index         = 0u;
    std::string name;
    size_t      dedicatedVRAM = 0u;   // Bytes; 0 = unbekannt (z.B. iGPU)
    bool        isDiscrete    = true; // false = integrierte GPU
    int         featureLevel  = 0;    // DX11: 100/101/110/111/120/121
};

// =============================================================================
// IDevice - Haupt-Geräte-Interface
// Erstellt Ressourcen, verwaltet Queues.
// =============================================================================
class IDevice
{
public:
    virtual ~IDevice() = default;

    // --- Lifecycle -----------------------------------------------------------
    struct DeviceDesc
    {
        bool        enableDebugLayer     = false;
        bool        enableGpuValidation  = false;
        uint32_t    adapterIndex         = 0u;
        std::string appName;
    };

    virtual bool Initialize(const DeviceDesc& desc) = 0;
    virtual void Shutdown() = 0;
    virtual void WaitIdle() = 0;
    // Terminal for this device. The owner must stop submitting and tear it down.
    [[nodiscard]] virtual bool IsDeviceLost() const noexcept { return false; }

    // --- Swapchain -----------------------------------------------------------
    struct SwapchainDesc
    {
        // Typed window handle. All backends inspect windowHandle.backend and
        // read .native (OS handle, e.g. HWND) or .toolkit (e.g. GLFWwindow*).
        platform::NativeWindowHandle windowHandle{};
        uint32_t               width              = 1280u;
        uint32_t               height             = 720u;
        uint32_t               bufferCount        = 2u;
        Format                 format             = Format::BGRA8_UNORM_SRGB;
        bool                   vsync              = true;
        platform::WindowMode   windowMode         = platform::WindowMode::Windowed;
        std::string            debugName;
    };

    virtual std::unique_ptr<ISwapchain> CreateSwapchain(const SwapchainDesc& desc) = 0;

    // --- Buffer-Erstellung ---------------------------------------------------
    virtual BufferHandle CreateBuffer(const BufferDesc& desc) = 0;
    virtual void         DestroyBuffer(BufferHandle handle) = 0;
    virtual void*        MapBuffer(BufferHandle handle) = 0;
    virtual void         UnmapBuffer(BufferHandle handle) = 0;

    // --- Texture-Erstellung --------------------------------------------------
    virtual TextureHandle CreateTexture(const TextureDesc& desc) = 0;
    virtual void          DestroyTexture(TextureHandle handle) = 0;

    // --- RenderTarget --------------------------------------------------------
    virtual RenderTargetHandle CreateRenderTarget(const RenderTargetDesc& desc) = 0;
    virtual void               DestroyRenderTarget(RenderTargetHandle handle) = 0;
    virtual TextureHandle      GetRenderTargetColorTexture(RenderTargetHandle rt) const = 0;
    virtual TextureHandle      GetRenderTargetDepthTexture(RenderTargetHandle rt) const = 0;
    // Format of a texture, also of a backbuffer. Unknown: invalid handle, or the
    // backend does not report it (DX11 pipelines do not depend on the format).
    [[nodiscard]] virtual Format GetTextureFormat(TextureHandle /*tex*/) const { return Format::Unknown; }
    // Gibt den nativen Backend-Handle einer Textur zurueck (z.B. ID3D11ShaderResourceView* fuer DX11).
    [[nodiscard]] virtual void* GetNativeTextureHandle(TextureHandle /*tex*/) const noexcept { return nullptr; }

    // --- Shader --------------------------------------------------------------
    virtual ShaderHandle CreateShaderFromSource(
        const std::string& source,
        ShaderStageMask stage,
        const std::string& entryPoint = "main",
        const std::string& debugName  = "") = 0;

    virtual ShaderHandle CreateShaderFromBytecode(
        const void* data,
        size_t byteSize,
        ShaderStageMask stage,
        const std::string& debugName = "") = 0;

    virtual void DestroyShader(ShaderHandle handle) = 0;

    // --- Pipeline ------------------------------------------------------------
    virtual PipelineHandle CreatePipeline(const PipelineDesc& desc) = 0;
    virtual void           DestroyPipeline(PipelineHandle handle) = 0;

    // --- Sampler -------------------------------------------------------------
    // Sampler sind in diesem Modell Device-Level (DX11-Stil) oder
    // Teil der generischen Descriptor-Bindungssignatur.
    // Gemeinsamer Nenner: Device alloziert, CommandList bindet.
    virtual uint32_t CreateSampler(const SamplerDesc& desc) = 0;

    // --- CommandList ---------------------------------------------------------
    virtual std::unique_ptr<ICommandList> CreateCommandList(QueueType queue = QueueType::Graphics) = 0;

    // --- Fence ---------------------------------------------------------------
    virtual std::unique_ptr<IFence> CreateFence(uint64_t initialValue = 0u) = 0;

    // --- Daten-Upload (vereinfachter Staging-Pfad) ---------------------------
    // False: the buffer does not hold the data (no buffer, out of memory, device lost).
    virtual bool UploadBufferData(BufferHandle handle, const void* data, size_t byteSize, size_t dstOffset = 0u) = 0;
    virtual void UploadTextureData(TextureHandle handle, const void* data, size_t byteSize,
                                   uint32_t mipLevel = 0u, uint32_t arraySlice = 0u) = 0;

    // --- Daten-Ruecklesen (Editor-Werkzeuge) ---------------------------------
    // Liest Mip 0 einer 2D-Farbtextur (RGBA8/BGRA8, auch _SRGB) als RGBA8,
    // Zeilen von oben nach unten (wie sie angezeigt wird). Synchron: wartet auf
    // die GPU, daher nur ausserhalb des Frame-Aufbaus und nicht pro Frame
    // verwenden. false bei anderem Format oder ohne Unterstuetzung.
    virtual bool ReadTexturePixels(TextureHandle texture, std::vector<uint8_t>& outRgba,
                                   uint32_t& outWidth, uint32_t& outHeight)
    {
        (void)texture; (void)outRgba; (void)outWidth; (void)outHeight;
        return false;
    }

    // --- Frame-Boundaries ----------------------------------------------------
    virtual void BeginFrame() = 0;
    virtual void EndFrame()   = 0;

    // --- Resource-State-Introspection ---------------------------------------
    // Backend-Ressourcen sind die autoritative Quelle des aktuellen physischen
    // Resource-States. RenderGraph darf diese States lesen und darauf planen,
    // schreibt sie aber nicht selbst als zweite Wahrheitsquelle fort.
    [[nodiscard]] virtual ResourceStateRecord QueryBufferState(BufferHandle handle) const
    {
        (void)handle;
        return {};
    }
    [[nodiscard]] virtual ResourceStateRecord QueryTextureState(TextureHandle handle) const
    {
        (void)handle;
        return {};
    }
    [[nodiscard]] virtual ResourceStateRecord QueryRenderTargetState(RenderTargetHandle handle) const
    {
        (void)handle;
        return {};
    }
    [[nodiscard]] virtual ResourceAllocationInfo QueryBufferAllocation(BufferHandle handle) const
    {
        (void)handle;
        return {};
    }
    [[nodiscard]] virtual ResourceAllocationInfo QueryTextureAllocation(TextureHandle handle) const
    {
        (void)handle;
        return {};
    }

    // --- Diagnostics ---------------------------------------------------------
    // Gibt die Clipspace-Korrekturmatrix zurück, die vor die Projektionsmatrix
    // multipliziert werden muss. Alle heutigen Backends geben Identity zurück;
    // ein Backend mit anderem Clipspace überschreibt dies.
    // Reversed Z for the scene depth (kSceneDepthReversed): z' = w - z maps
    // near to 1 and far to 0. Backends with another clip space multiply their
    // correction onto this.
    [[nodiscard]] virtual math::Mat4 GetClipSpaceAdjustment() const
    {
        math::Mat4 adjust = math::Mat4::Identity();
        if (kSceneDepthReversed)
        {
            adjust.m[2][2] = -1.0f;
            adjust.m[3][2] = 1.0f;
        }
        return adjust;
    }

    [[nodiscard]] virtual math::Mat4 GetShadowClipSpaceAdjustment() const
    {
        return math::Mat4::Identity();
    }

    // Gibt das Shader-Kompilierungsziel dieses Backends zurück.
    // Ersetzt das String-Sniffing in ShaderCompiler::ResolveTargetProfile().
    [[nodiscard]] virtual assets::ShaderTargetProfile GetShaderTargetProfile() const
    {
        return assets::ShaderTargetProfile::Null;
    }

    [[nodiscard]] virtual uint32_t GetDrawCallCount() const = 0;
    [[nodiscard]] virtual const char* GetBackendName() const = 0;
    // Liefert Adapter-Infos (VRAM, Discrete-Flag). Default = unbekannt → Fallback auf High-Preset.
    [[nodiscard]] virtual AdapterInfo GetAdapterInfo() const noexcept { return {}; }
    [[nodiscard]] virtual BackendFrameDiagnostics GetBackendFrameDiagnostics() const noexcept
    {
        return {};
    }
    // --- GPU timestamps (see GpuTimestampFrame) -------------------------------
    // Maximum timestamps per device frame; 0 = not supported by this backend.
    [[nodiscard]] virtual uint32_t GetGpuTimestampCapacity() const noexcept { return 0u; }
    // Off by default. While off, WriteGpuTimestamp does nothing and costs nothing.
    virtual void SetGpuTimestampsEnabled(bool enabled) { (void)enabled; }
    // Id of the device frame being recorded now (changes in BeginFrame).
    [[nodiscard]] virtual uint64_t GetGpuTimestampFrameId() const noexcept { return 0u; }
    // Moves the results of every completed frame not yet returned into out
    // (oldest first). Never blocks; frames whose results are not ready stay queued.
    virtual void TakeCompletedGpuTimestamps(std::vector<GpuTimestampFrame>& out) { (void)out; }
    // Frame timeline (GpuTimelineFrame): off by default. Results arrive when the
    // frame's slot is reused (framesInFlight frames late); Take moves them out.
    [[nodiscard]] virtual bool SupportsGpuTimeline() const noexcept { return false; }
    virtual void SetGpuTimelineEnabled(bool enabled) { (void)enabled; }
    virtual void TakeGpuTimeline(std::vector<GpuTimelineFrame>& out) { (void)out; }

    [[nodiscard]] virtual bool SupportsFeature(const char* feature) const { (void)feature; return false; }
    [[nodiscard]] virtual bool SupportsTextureFormat(Format format, ResourceUsage usage = ResourceUsage::ShaderResource) const
    {
        (void)format;
        (void)usage;
        return false;
    }
    [[nodiscard]] virtual QueueCapabilities GetQueueCapabilities(QueueType queue) const
    {
        return QueueCapabilities{queue, queue == QueueType::Graphics, false, queue == QueueType::Graphics};
    }
    [[nodiscard]] virtual QueueType GetPreferredUploadQueue() const
    {
        return GetUploadRuntime().recordingQueue;
    }

    [[nodiscard]] virtual UploadRuntimeDesc GetUploadRuntime() const
    {
        UploadRuntimeDesc desc = BuildDefaultUploadRuntimeDesc();
        const QueueCapabilities transfer = GetQueueCapabilities(QueueType::Transfer);
        desc.recordingQueue = transfer.supported ? QueueType::Transfer : QueueType::Graphics;
        desc.submissionModel = transfer.supported
            ? UploadSubmissionModel::MultiQueueDeferred
            : UploadSubmissionModel::SingleGraphicsQueueV1;
        return desc;
    }

    [[nodiscard]] virtual CommandListRuntimeDesc GetCommandListRuntime() const
    {
        CommandListRuntimeDesc desc = BuildDefaultCommandListRuntimeDesc();
        desc.queues[0].supported = GetQueueCapabilities(QueueType::Graphics).supported;
        desc.queues[0].dedicated = GetQueueCapabilities(QueueType::Graphics).dedicated;
        desc.queues[0].canPresent = GetQueueCapabilities(QueueType::Graphics).canPresent;
        desc.queues[1].supported = GetQueueCapabilities(QueueType::Compute).supported;
        desc.queues[1].dedicated = GetQueueCapabilities(QueueType::Compute).dedicated;
        desc.queues[2].supported = GetQueueCapabilities(QueueType::Transfer).supported;
        desc.queues[2].dedicated = GetQueueCapabilities(QueueType::Transfer).dedicated;
        desc.compute.runtime = GetComputeRuntime();
        const QueueCapabilities graphics = GetQueueCapabilities(QueueType::Graphics);
        const QueueCapabilities compute = GetQueueCapabilities(QueueType::Compute);
        const QueueCapabilities transfer = GetQueueCapabilities(QueueType::Transfer);
        desc.queueSync.graphicsFirstV1 = true;
        desc.queueSync.queueLocalFenceSignalSupported = graphics.supported;
        desc.queueSync.queueLocalFenceWaitSupported = graphics.supported;
        desc.queueSync.interQueueDependenciesPrepared = true;
        desc.queueSync.interQueueSemaphoreSignalSupported = false;
        desc.queueSync.interQueueSemaphoreWaitSupported = false;
        desc.queueSync.ownershipTransfersPrepared = compute.supported || transfer.supported;
        desc.queueSync.ownershipTransfersMaterialized = compute.supported || transfer.supported;
        desc.queueSync.graphToSubmissionMappingPrepared = true;
        desc.queueSync.graphToSubmissionMappingMaterialized = compute.supported || transfer.supported;
        desc.multiQueue.preparedForCopyToGraphics = transfer.supported || graphics.supported;
        desc.multiQueue.preparedForGraphicsToPresent = graphics.canPresent;
        desc.multiQueue.preparedForAsyncCompute = compute.supported;
        desc.multiQueue.queueOwnershipTransfersPrepared = compute.supported || transfer.supported;
        desc.multiQueue.queueOwnershipTransfersMaterialized = compute.supported || transfer.supported;
        desc.multiQueue.interQueueDependenciesMaterialized = compute.supported || transfer.supported;
        return desc;
    }

    [[nodiscard]] virtual DescriptorRuntimeLayoutDesc GetDescriptorRuntimeLayout() const
    {
        return BuildEngineDescriptorRuntimeLayout();
    }

    // ICommandList::DrawIndirect / DrawIndexedIndirect draw, with arguments
    // written by compute (see there for firstInstance).
    // Zero disables the optional task + mesh path. Limit for a 1D dispatch.
    [[nodiscard]] virtual uint32_t MaxMeshTaskGroups() const noexcept { return 0u; }
    [[nodiscard]] virtual bool SupportsDrawIndirect() const noexcept { return false; }
    // ICommandList::DispatchIndirect runs.
    [[nodiscard]] virtual bool SupportsDispatchIndirect() const noexcept { return false; }

    // Largest buffer a shader may read or write as a whole (structured, raw or storage
    // buffer view). Default: what every backend guarantees (Vulkan's minimum of
    // maxStorageBufferRange, D3D11's minimum resource size), 128 MiB.
    [[nodiscard]] virtual uint64_t GetMaxShaderBufferBytes() const noexcept { return 128ull << 20u; }

    [[nodiscard]] virtual ComputeRuntimeDesc GetComputeRuntime() const
    {
        ComputeRuntimeDesc desc{};
        const QueueCapabilities graphics = GetQueueCapabilities(QueueType::Graphics);
        const QueueCapabilities compute = GetQueueCapabilities(QueueType::Compute);
        desc.recordingQueue = compute.supported ? QueueType::Compute : QueueType::Graphics;
        desc.queueRouting = compute.supported
            ? ComputeQueueRoutingPolicy::PreferDedicatedCompute
            : ComputeQueueRoutingPolicy::GraphicsQueueOnly;
        desc.synchronization = compute.supported
            ? ComputeSynchronizationModel::CrossQueueFenceAndBarrier
            : ComputeSynchronizationModel::GraphicsQueueSerial;
        desc.uavBarrierPolicy = ComputeUavBarrierPolicy::ExplicitPerDispatch;
        desc.maturity = graphics.supported ? ComputePathMaturity::Enabled : ComputePathMaturity::Disabled;
        desc.computePipelinesSupported = graphics.supported;
        desc.computeDispatchSupported = graphics.supported;
        desc.dedicatedComputeQueueEnabled = compute.supported && compute.dedicated;
        desc.crossQueueSynchronizationEnabled = compute.supported;
        return desc;
    }

    [[nodiscard]] virtual SwapchainRuntimeDesc GetSwapchainRuntime() const
    {
        return {};
    }
};

// =============================================================================
// ICommandList
// =============================================================================
class ICommandList
{
public:
    virtual ~ICommandList() = default;

    virtual void Begin() = 0;
    virtual void End()   = 0;

    // Records a GPU timestamp after all previously recorded work. Returns its
    // index in the current device frame or kInvalidGpuTimestamp (disabled,
    // unsupported or capacity reached).
    virtual uint32_t WriteGpuTimestamp() { return kInvalidGpuTimestamp; }

    // --- Render Pass (vereinfacht, für DX11-Kompatibilität) ------------------
    struct RenderPassBeginInfo
    {
        RenderTargetHandle renderTarget;  // Invalid = Backbuffer
        ClearValue         colorClear;
        ClearValue         depthClear;
        bool               clearColor  = true;
        bool               clearDepth  = true;
        bool               clearStencil = false;
        // The depth target holds reversed scene depth (near = 1, far = 0):
        // the backend clears with 1 - depthClear.depth. False for shadow maps.
        bool               reversedZ   = true;

        // Multiple render targets: colour-only targets bound as attachments
        // 1..extraColorTargetCount beside renderTarget (same size and sample
        // count). clearExtraColors clears them with extraColorClears,
        // independent of clearColor. Backends
        // without SupportsFeature("mrt") ignore them. Pipelines drawing in
        // such a pass declare the formats in PipelineDesc::extraColorFormats.
        std::array<RenderTargetHandle, kMaxExtraColorTargets> extraColorTargets{};
        std::array<ClearValue, kMaxExtraColorTargets>         extraColorClears{};
        uint32_t                                              extraColorTargetCount = 0u;
        bool                                                  clearExtraColors = true;
        RenderTargetHandle depthTarget; // Optional separate depth attachment.
        bool depthOnly = false;
        bool readOnlyDepth = false;
    };

    virtual void BeginRenderPass(const RenderPassBeginInfo& info) = 0;
    virtual void EndRenderPass() = 0;

    // --- State Setting -------------------------------------------------------
    virtual void SetPipeline(PipelineHandle pipeline) = 0;
    virtual void SetVertexBuffer(uint32_t slot, BufferHandle buffer, uint32_t offset = 0u) = 0;
    virtual void SetIndexBuffer(BufferHandle buffer, bool is32bit = true, uint32_t offset = 0u) = 0;
    virtual void SetConstantBuffer(uint32_t slot, BufferHandle buffer, ShaderStageMask stages) = 0;

    // Range-Binding für Constant/Uniform-Buffer (Suballokation aus einem Arena-Buffer).
    // Default-Implementierung fällt auf SetConstantBuffer zurück (ignoriert Offset/Size).
    // Backends mit nativer Range-Unterstützung (DX11.1) überschreiben dies.
    virtual void SetConstantBufferRange(uint32_t slot, BufferBinding binding, ShaderStageMask stages)
    {
        if (binding.IsValid())
            SetConstantBuffer(slot, binding.buffer, stages);
    }
    virtual void SetPushConstants(uint32_t offset,
                                  const void* data,
                                  uint32_t size,
                                  ShaderStageMask stages)
    {
        (void)offset;
        (void)data;
        (void)size;
        (void)stages;
    }
    virtual void SetShaderResource(uint32_t slot, TextureHandle texture, ShaderStageMask stages) = 0;
    virtual void SetShaderResource(uint32_t slot, BufferHandle buffer, ShaderStageMask stages)
    {
        (void)slot;
        (void)buffer;
        (void)stages;
    }
    virtual void SetUnorderedAccess(uint32_t slot, TextureHandle texture, ShaderStageMask stages)
    {
        (void)slot;
        (void)texture;
        (void)stages;
    }
    virtual void SetUnorderedAccess(uint32_t slot, BufferHandle buffer, ShaderStageMask stages)
    {
        (void)slot;
        (void)buffer;
        (void)stages;
    }
    virtual void SetSampler(uint32_t slot, uint32_t samplerIndex, ShaderStageMask stages) = 0;
    virtual void SetViewport(float x, float y, float width, float height,
                             float minDepth = 0.f, float maxDepth = 1.f) = 0;
    virtual void SetScissor(int32_t x, int32_t y, uint32_t width, uint32_t height) = 0;

    // --- Draw Calls ----------------------------------------------------------
    virtual void Draw(uint32_t vertexCount, uint32_t instanceCount = 1u,
                      uint32_t firstVertex = 0u, uint32_t firstInstance = 0u) = 0;
    virtual void DrawIndexed(uint32_t indexCount, uint32_t instanceCount = 1u,
                             uint32_t firstIndex = 0u, int32_t vertexOffset = 0,
                             uint32_t firstInstance = 0u) = 0;
    // Draws whose arguments lie in a buffer made with ResourceUsage::IndirectArgs,
    // drawCount records from byteOffset, stride bytes apart (at least the record
    // size: DrawIndirectArgs, DrawIndexedIndirectArgs). The arguments are read on
    // the GPU when the draw runs; a draw with instanceCount 0 draws nothing. Only
    // when IDevice::SupportsDrawIndirect(); elsewhere nothing is drawn.
    // firstInstance: Vulkan adds it to the instance index; DX11 does not
    // (SV_InstanceID counts from 0), there per-instance data finds its base in
    // the per-draw constants the caller set. So the firstInstance a record holds
    // must equal that base, and records of one call with drawCount > 1 must all
    // hold the same firstInstance (or not use per-instance data); for different
    // bases issue one call per record with its constants.
    virtual void DrawIndirect(BufferHandle args, uint64_t byteOffset, uint32_t drawCount = 1u,
                              uint32_t stride = sizeof(DrawIndirectArgs))
    {
        (void)args; (void)byteOffset; (void)drawCount; (void)stride;
    }
    virtual void DrawMeshTasks(uint32_t /*groups*/) {}
    virtual void DrawIndexedIndirect(BufferHandle args, uint64_t byteOffset, uint32_t drawCount = 1u,
                                     uint32_t stride = sizeof(DrawIndexedIndirectArgs))
    {
        (void)args; (void)byteOffset; (void)drawCount; (void)stride;
    }

    // --- Compute -------------------------------------------------------------
    virtual void Dispatch(uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ) = 0;
    // The group counts (DispatchIndirectArgs) lie at byteOffset (a multiple of 4) of a
    // buffer made with ResourceUsage::IndirectArgs, in ResourceState::IndirectArg and
    // not bound as a UAV. Only when IDevice::SupportsDispatchIndirect(); elsewhere
    // nothing runs.
    virtual void DispatchIndirect(BufferHandle args, uint64_t byteOffset)
    {
        (void)args; (void)byteOffset;
    }

    // --- Resource Barriers (vereinfacht) -------------------------------------
    virtual void TransitionResource(BufferHandle  buffer,  ResourceState before, ResourceState after) = 0;
    virtual void TransitionResource(TextureHandle texture, ResourceState before, ResourceState after) = 0;
    virtual void TransitionRenderTarget(RenderTargetHandle rt, ResourceState before, ResourceState after) = 0;
    // A pooled transient target starts holding a new resource. Earlier work on
    // this queue (an earlier view or frame, or an earlier resource of the same
    // graph) may still read or write it, so the next layout transition of its
    // textures must wait for that work even when the layout stays the same.
    // The contents are kept. Backends that track hazards themselves ignore it.
    virtual void BeginTransientReuse(RenderTargetHandle rt) { (void)rt; }

    // --- Kopieren ------------------------------------------------------------
    virtual void CopyBuffer(BufferHandle  dst, uint64_t dstOffset, BufferHandle  src, uint64_t srcOffset, uint64_t size) = 0;
    virtual void CopyTexture(TextureHandle dst, uint32_t dstMip, TextureHandle src, uint32_t srcMip) = 0;

    // --- Queue Ownership -----------------------------------------------------
    virtual void ReleaseQueueOwnership(BufferHandle buffer, QueueType dstQueue, ResourceState state)
    {
        (void)buffer; (void)dstQueue; (void)state;
    }
    virtual void AcquireQueueOwnership(BufferHandle buffer, QueueType srcQueue, ResourceState state)
    {
        (void)buffer; (void)srcQueue; (void)state;
    }
    virtual void ReleaseQueueOwnership(TextureHandle texture, QueueType dstQueue, ResourceState state)
    {
        (void)texture; (void)dstQueue; (void)state;
    }
    virtual void AcquireQueueOwnership(TextureHandle texture, QueueType srcQueue, ResourceState state)
    {
        (void)texture; (void)srcQueue; (void)state;
    }
    virtual void ReleaseQueueOwnership(RenderTargetHandle rt, QueueType dstQueue, ResourceState state)
    {
        (void)rt; (void)dstQueue; (void)state;
    }
    virtual void AcquireQueueOwnership(RenderTargetHandle rt, QueueType srcQueue, ResourceState state)
    {
        (void)rt; (void)srcQueue; (void)state;
    }

    // --- Submit --------------------------------------------------------------
    virtual void Submit(const CommandSubmissionDesc& submission)
    {
        Submit(submission.queue);
    }
    virtual void Submit(QueueType queue = QueueType::Graphics) = 0;
    [[nodiscard]] virtual QueueType GetQueueType() const { return QueueType::Graphics; }
    [[nodiscard]] virtual uint64_t GetLastSubmittedFenceValue() const { return 0u; }

    // Liefert den nativen Command-Buffer-Handle (z.B. VkCommandBuffer).
    // Gibt nullptr zurueck wenn das Backend keine nativen Handles exponiert.
    [[nodiscard]] virtual void* GetNativeCommandBuffer() const noexcept { return nullptr; }
};

// =============================================================================
// ISwapchain
// =============================================================================
class ISwapchain
{
public:
    virtual ~ISwapchain() = default;

    virtual bool AcquireForFrame() = 0;
    virtual void Present(bool vsync) = 0;
    // Smooth VSync: frames stay a whole, equal number of refreshes on screen.
    // Backends without frame pacing ignore it (plain VSync).
    virtual void SetPresentPacing(bool enabled) { (void)enabled; }
    virtual void Resize(uint32_t width, uint32_t height) = 0;
    [[nodiscard]] virtual uint32_t       GetCurrentBackbufferIndex() const = 0;
    [[nodiscard]] virtual TextureHandle  GetBackbufferTexture(uint32_t index) const = 0;
    [[nodiscard]] virtual RenderTargetHandle GetBackbufferRenderTarget(uint32_t index) const = 0;
    [[nodiscard]] virtual uint32_t GetWidth()  const = 0;
    [[nodiscard]] virtual uint32_t GetHeight() const = 0;
    [[nodiscard]] virtual bool CanRenderFrame() const = 0;
    [[nodiscard]] virtual bool NeedsRecreate() const = 0;
    [[nodiscard]] virtual SwapchainFrameStatus QueryFrameStatus() const = 0;
    [[nodiscard]] virtual SwapchainRuntimeDesc GetRuntimeDesc() const = 0;
    [[nodiscard]] virtual Format GetBackbufferFormat() const = 0;
};

// =============================================================================
// IFence
// =============================================================================
class IFence
{
public:
    virtual ~IFence() = default;
    virtual void     Signal(uint64_t value) = 0;
    virtual void     Wait(uint64_t value, uint64_t timeoutNs = UINT64_MAX) = 0;
    [[nodiscard]] virtual uint64_t GetValue() const = 0;
};

// =============================================================================
// DeviceFactory - erstellt das gewählte Backend
// =============================================================================
class DeviceFactory
{
public:
    enum class BackendType { Null, DirectX11, DirectX12, Vulkan, WebGPU };
    using FactoryFn   = std::unique_ptr<IDevice>(*)();
    using EnumerateFn = std::vector<AdapterInfo>(*)();   // Kein Device nötig

    struct BackendEntry
    {
        FactoryFn   factory   = nullptr;
        EnumerateFn enumerate = nullptr;
        bool        isStub    = false;
    };

    class Registry
    {
    public:
        Registry();
        void Register(BackendType backend, FactoryFn fn, EnumerateFn enumFn = nullptr, bool isStub = false);
        void Unregister(BackendType backend);
        [[nodiscard]] bool IsRegistered(BackendType backend) const;
        [[nodiscard]] bool IsAvailable(BackendType backend) const;
        [[nodiscard]] std::unique_ptr<IDevice> Create(BackendType backend) const;
        [[nodiscard]] std::vector<AdapterInfo> EnumerateAdapters(BackendType backend) const;
        void CopyFrom(const Registry& other);

    private:
        std::unordered_map<BackendType, BackendEntry> m_entries;
    };

    class Registrar
    {
    public:
        // enumFn optional - Backends ohne Enumeration registrieren nullptr.
        Registrar(BackendType backend, FactoryFn fn, EnumerateFn enumFn = nullptr, bool isStub = false)
        {
            DeviceFactory::RegisterBackend(backend, fn, enumFn, isStub);
        }
    };

    // enumFn = nullptr erlaubt (Null-Backend hat keine Enumeration).
    static void RegisterBackend(BackendType backend, FactoryFn fn, EnumerateFn enumFn = nullptr, bool isStub = false);
    static void UnregisterBackend(BackendType backend);

    // Listet verfügbare Hardware-Adapter ohne Device-Erstellung.
    // Gibt leeren Vektor zurück wenn das Backend nicht registriert ist
    // oder keine Enumeration unterstützt.

    // Gibt den Index des Adapters mit dem höchsten featureLevel zurück.
    // Bei Gleichstand gewinnt isDiscrete. Gibt 0 zurück wenn adapters leer ist.
    [[nodiscard]] static uint32_t FindBestAdapter(const std::vector<AdapterInfo>& adapters);
};

} // namespace engine::renderer
