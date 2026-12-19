#pragma once
#include "assets/AssetRegistry.hpp"
#include "rendergraph/CompiledFrame.hpp"
#include "rendergraph/RenderGraph.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RangeAllocator.hpp"
#include "renderer/RenderWorldViews.hpp"
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <string>
#include <vector>
#include <cstdint>
#include <thread>

namespace engine::renderer {

class GpuResourceRuntime
{
public:
    struct PendingBufferUpload
    {
        BufferHandle stagingBuffer = BufferHandle::Invalid();
        BufferHandle destinationBuffer = BufferHandle::Invalid();
        uint64_t sourceOffset = 0u;
        uint64_t destinationOffset = 0u;
        uint64_t byteSize = 0u;
        ResourceState destinationStateBeforeCopy = ResourceState::CopyDest;
        ResourceState destinationStateAfterCopy = ResourceState::Common;
        std::string debugName;
        // On the graphics queue: the buffer is (also) written there in other frames;
        // the upload path does no queue family ownership transfer.
        bool graphicsQueue = false;
    };

    struct LodIndexBuffer
    {
        BufferHandle buffer{};
        uint32_t count = 0u;
        uint64_t revision = 0u;
    };

    struct GpuMeshEntry
    {
        BufferHandle vertexBuffer;
        BufferHandle indexBuffer;
        uint32_t     indexCount    = 0u;
        uint32_t     vertexStride  = 0u;  // Byte-Stride des tatsächlich hochgeladenen VB
        uint32_t     layoutHash    = 0u;  // Hash des VertexLayout, mit dem dieses Entry gebaut wurde
        bool         uploaded      = false;
        uint64_t     geometryRevision = 0u;
        uint64_t     vertexBytes = 0u;
    };

    // Meshlet-Pool: die Meshlet-Daten aller Submeshes in vier gemeinsamen Buffern
    // (Zustand ShaderRead), damit das Culling alle Objekte mit einem Dispatch
    // testet. Layout siehe assets/MeshletTypes.hpp. Wächst der Pool, entstehen neue
    // Buffer (generation + 1) und alle Einträge werden neu hochgeladen.
    struct MeshletPoolBuffers
    {
        BufferHandle meshlets;    // Structured<Meshlet>,       16 B
        BufferHandle bounds;      // Structured<MeshletBounds>, 48 B
        BufferHandle vertices;    // Raw, uint32 pro Referenz
        BufferHandle triangles;   // Raw, 3 Bytes/Dreieck, 4-Byte-aligned pro Meshlet
        uint32_t generation = 0u;
    };

    // Meshlet-Daten eines Submesh im Pool (layout-unabhängig, ein Eintrag pro Submesh).
    // Die Offsets der Meshlets (Meshlet::vertexOffset, triangleOffset) gelten ab
    // vertexFirst bzw. triangleByteOffset.
    struct GpuMeshletEntry
    {
        uint32_t     meshletFirst       = 0u;   // Element in meshlets / bounds
        uint32_t     vertexFirst        = 0u;   // uint32 in vertices
        uint32_t     triangleByteOffset = 0u;   // Byte in triangles, 4-Byte-aligned
        uint32_t     meshletCount  = 0u;
        uint32_t     triangleCount = 0u;
        bool         fitsMeshShader = false;
        uint32_t     vertexRefCount = 0u;
        uint32_t     triangleWords  = 0u;       // uint32 in triangles
        uint32_t     poolGeneration = 0u;
        uint64_t     geometryRevision = 0u;  // MeshAsset::geometryRevision beim Upload
        bool         uploaded      = false;
    };

    struct MeshUploadRequest
    {
        MeshHandle mesh;
        uint32_t submeshIndex = 0u;

        bool operator==(const MeshUploadRequest& o) const noexcept
        {
            return mesh == o.mesh && submeshIndex == o.submeshIndex;
        }

        bool operator<(const MeshUploadRequest& o) const noexcept
        {
            if (mesh.value != o.mesh.value)
                return mesh.value < o.mesh.value;
            return submeshIndex < o.submeshIndex;
        }
    };

    // Targets of the transient pool with one description (size, formats, samples):
    // how many exist and their memory. name: the resource that made the first one.
    struct TransientPoolGroup
    {
        uint32_t    width = 0u, height = 0u, samples = 1u;
        Format      colorFormat = Format::Unknown;
        Format      depthFormat = Format::Unknown;
        uint32_t    count = 0u;
        uint64_t    bytes = 0u;
        std::string name;
    };
    [[nodiscard]] std::vector<TransientPoolGroup> DescribeTransientPool() const;

    struct Stats
    {
        uint32_t pooledTransientTargets = 0u;
        uint32_t liveFrameUploadBuffers = 0u;
        uint32_t liveMeshBuffers        = 0u;
        uint64_t uploadedBytesThisFrame = 0u;
        uint64_t uploadedBytesTotal     = 0u;
        uint64_t deviceLocalBytes       = 0u;
        uint64_t uploadHeapBytes        = 0u;
        uint64_t readbackHeapBytes      = 0u;
    };

    bool Initialize(IDevice& device, uint32_t framesInFlight = 3u);
    [[nodiscard]] IDevice* GetDevice() const noexcept { return m_device; }
    void Shutdown();

    void BeginFrame(uint64_t completedFenceValue, IFence* frameFence = nullptr);
    void EndFrame(uint64_t submittedFenceValue);

    // False: a target could not be created; the graph then holds none at all.
    bool AllocateTransientTargets(rendergraph::RenderGraph& rg);
    // Takes the targets back from a graph that will not run.
    void CancelTransientTargets(rendergraph::RenderGraph& rg);
    void ReleaseTransientTargets(const rendergraph::CompiledFrame& frame,
                                 uint64_t retirementFenceValue);

    BufferHandle AllocateUploadBuffer(uint64_t byteSize,
                                      BufferType type = BufferType::Constant,
                                      const char* debugName = "FrameUpload");
    BufferHandle AllocateFrameBuffer(uint64_t byteSize,
                                     uint32_t stride,
                                     BufferType type,
                                     ResourceUsage usage,
                                     ResourceState initialState,
                                     const char* debugName = "FrameBuffer");
    // false: dst does not hold the data and must not be used for it.
    bool UploadBuffer(BufferHandle dst, const void* data,
                      size_t byteSize, size_t dstOffset = 0u);
    // false: nothing queued (no staging memory, invalid arguments). dstStateBeforeCopy:
    // the state of dst when the copy runs (CopyDest for a new buffer).
    bool EnqueueBufferUpload(BufferHandle dst,
                             const void* data,
                             size_t byteSize,
                             size_t dstOffset,
                             ResourceState dstStateAfterCopy,
                             const char* debugName = "BufferUpload",
                             ResourceState dstStateBeforeCopy = ResourceState::CopyDest,
                             bool graphicsQueue = false);

    // Alloziert einen frame-lokalen Constant-Buffer-Arena für elementCount Elemente.
    // Stride wird auf kConstantBufferAlignment aufgerundet (DX12/Vulkan-kompatibel).
    struct ConstantArenaResult
    {
        BufferHandle buffer;
        uint32_t     alignedStride = 0u;
    };
    [[nodiscard]] ConstantArenaResult AllocateConstantArena(uint32_t elementSize,
                                                            uint32_t elementCount,
                                                            const char* debugName = "ConstantArena");

    [[nodiscard]] bool CollectUploadRequests(const RenderQueue& renderQueue,
                                             std::vector<MeshUploadRequest>& outRequests) const;

    // Vorwärmt eine Batch von Mesh-Uploads mit leerem (kanonischem) Layout.
    // Für layout-spezifische Uploads: GetOrUploadMesh(mesh, sub, layout, registry) verwenden.
    [[nodiscard]] bool CommitUploads(const std::vector<MeshUploadRequest>& requests,
                                     assets::AssetRegistry& registry);

    // Gibt GPU-Buffer-Handles für ein Submesh zurück.
    // layout beschreibt den gewünschten Vertex-Vertrag; der VB wird exakt dazu passend gebaut.
    // Verschiedene Layouts für dasselbe Mesh erzeugen separate Cache-Einträge.
    // Gibt nullptr zurück wenn MeshHandle ungültig oder Submesh nicht vorhanden.
    [[nodiscard]] const GpuMeshEntry* GetOrUploadMesh(
        MeshHandle mesh, uint32_t submeshIndex,
        const VertexLayout& layout,
        assets::AssetRegistry& registry);

    // Rückwärtskompatible Überladung: verwendet kanonisches Layout (Position + Normal + UV).
    [[nodiscard]] const GpuMeshEntry* GetOrUploadMesh(
        MeshHandle mesh, uint32_t submeshIndex,
        assets::AssetRegistry& registry);

    // Lädt die Meshlet-Daten eines Submesh hoch (lazy, einmal pro Submesh).
    // nullptr, wenn das Submesh keine Meshlets hat oder der Upload scheitert.
    [[nodiscard]] const GpuMeshletEntry* GetOrUploadMeshlets(
        MeshHandle mesh, uint32_t submeshIndex,
        assets::AssetRegistry& registry, uint32_t lod = 0u);

    // Meshlet-Debugansicht: Index-Buffer von Submeshes mit Meshlets in Meshlet-Reihenfolge,
    // jedes Meshlet auf kMeshletMaxTriangles aufgefüllt (Meshlet = SV_PrimitiveID / 124).
    // Eigene Cache-Einträge; ausgeschaltet gilt wieder der normale Index-Buffer.
    void SetMeshletDebugOrder(bool enabled) noexcept { m_meshletDebugOrder = enabled; }
    [[nodiscard]] bool GetMeshletDebugOrder() const noexcept { return m_meshletDebugOrder; }

    // Meshlet culling: the meshlet data of a submesh if it is uploaded and matches
    // the mesh's current geometryRevision, else nullptr. Only looks up: frame passes
    // must not upload (their copies would come after the frame's upload copies).
    [[nodiscard]] const GpuMeshletEntry* FindMeshlets(MeshHandle mesh, uint32_t submeshIndex,
                                                      const assets::AssetRegistry& registry, uint32_t lod = 0u) const;
    // Die Buffer des Meshlet-Pools (ungültig, solange nichts hochgeladen wurde).
    [[nodiscard]] const MeshletPoolBuffers& GetMeshletPool() const noexcept { return m_meshletPool; }
    // Asks the next CommitUploads, of whichever view comes first, to upload the
    // meshlets of this submesh; a view only asks for what it draws, and another
    // view cannot use the request up for its own meshes. Thread safe.
    struct MeshletUploadRequest
    {
        MeshHandle mesh;
        uint32_t submeshIndex = 0u;
        uint32_t lod = 0u;
        bool operator==(const MeshletUploadRequest& rhs) const noexcept = default;
        bool operator<(const MeshletUploadRequest& rhs) const noexcept
        {
            if (mesh.value != rhs.mesh.value) return mesh.value < rhs.mesh.value;
            return submeshIndex == rhs.submeshIndex ? lod < rhs.lod : submeshIndex < rhs.submeshIndex;
        }
    };
    // Each level shares the VB with LOD 0. Index data is independent of the vertex layout.
    [[nodiscard]] LodIndexBuffer GetOrUploadLodIndices(MeshHandle mesh, uint32_t submeshIndex,
                                                       uint32_t lod, const assets::AssetRegistry& registry);
    void RequestMeshletUpload(MeshHandle mesh, uint32_t submeshIndex, uint32_t lod = 0u);
    // The requests since the last call, each submesh once.
    [[nodiscard]] std::vector<MeshletUploadRequest> ConsumeMeshletUploadRequests();

    // Gibt true zurück wenn das Mesh bereits mit dem angegebenen Layout hochgeladen ist
    [[nodiscard]] bool IsMeshUploaded(MeshHandle mesh, uint32_t submeshIndex,
                                      uint32_t layoutHash = 0u) const noexcept;

    void ScheduleDestroy(BufferHandle handle, uint64_t retirementFenceValue);
    void ScheduleDestroy(TextureHandle handle, uint64_t retirementFenceValue);
    void ScheduleDestroy(RenderTargetHandle handle, uint64_t retirementFenceValue);
    void ScheduleDestroy(ShaderHandle handle, uint64_t retirementFenceValue);
    void ScheduleDestroy(PipelineHandle handle, uint64_t retirementFenceValue);

    [[nodiscard]] uint64_t GetCompletedFenceValue() const noexcept { return m_completedFenceValue; }
    [[nodiscard]] uint64_t GetSubmittedFenceValue() const noexcept { return m_submittedFenceValue; }
    [[nodiscard]] uint64_t GetRetirementFenceForCurrentFrame() const noexcept { return m_submittedFenceValue; }

    [[nodiscard]] uint32_t     GetFramesInFlight() const noexcept { return m_framesInFlight; }
    [[nodiscard]] const Stats& GetStats()          const noexcept { return m_stats; }
    [[nodiscard]] bool         IsRenderThread()    const noexcept;
    [[nodiscard]] bool         HasPendingUploads() const noexcept;
    [[nodiscard]] const std::vector<PendingBufferUpload>& GetPendingBufferUploads() const noexcept;
    void ClearPendingUploads() noexcept;

    // Berechnet einen stabilen Hash für ein VertexLayout.
    // Identische Layouts (gleiche Attribute + Bindings) ergeben denselben Hash.
    static uint32_t ComputeVertexLayoutHash(const VertexLayout& layout) noexcept;

private:
    // Mesh-Cache-Schlüssel: MeshHandle + Submesh-Index + VertexLayout-Hash
    // Verschiedene Layouts für dasselbe Mesh erzeugen separate Einträge.
    struct MeshCacheKey
    {
        uint32_t meshHandleValue = 0u;
        uint32_t submeshIndex    = 0u;
        uint32_t layoutHash      = 0u;
        bool operator==(const MeshCacheKey& o) const noexcept
        {
            return meshHandleValue == o.meshHandleValue
                && submeshIndex    == o.submeshIndex
                && layoutHash      == o.layoutHash;
        }
    };

    struct MeshCacheKeyHash {
        size_t operator()(const MeshCacheKey& k) const noexcept {
            // FNV-1a-artiger Mix für drei 32-Bit-Felder
            uint64_t h = 14695981039346656037ull;
            h ^= k.meshHandleValue; h *= 1099511628211ull;
            h ^= k.submeshIndex;    h *= 1099511628211ull;
            h ^= k.layoutHash;      h *= 1099511628211ull;
            return std::hash<uint64_t>{}(h);
        }
    };

    struct PooledTransientRT
    {
        RenderTargetDesc   desc;
        RenderTargetHandle renderTarget  = RenderTargetHandle::Invalid();
        TextureHandle      colorTexture  = TextureHandle::Invalid();
        uint64_t           availableAfterFence = 0u;
        uint64_t           lastUsedFrame = 0u;   // m_frameCounter of its last use
        bool               inUse         = false;
    };

    struct FrameUploadBuffer
    {
        BufferHandle   handle;
        uint64_t       byteSize = 0u;
        uint32_t       stride = 0u;
        BufferType     type = BufferType::Vertex;
        ResourceUsage  usage = ResourceUsage::None;
        ResourceState  initialState = ResourceState::Unknown;
    };

    struct FrameSlot
    {
        uint64_t                         fenceValue = 0u;
        std::vector<FrameUploadBuffer>   uploadBuffers;
        // Buffers of this slot's previous frame, handed out again in the order
        // they were requested. Reusing them keeps buffer handles stable from
        // frame to frame, so backends can keep descriptors that reference them
        // (Vulkan caches descriptor sets by handle). Unclaimed ones are
        // destroyed when the slot comes round again.
        std::vector<FrameUploadBuffer>   reusableBuffers;
        std::vector<PendingBufferUpload> pendingBufferUploads;
    };

    [[nodiscard]] BufferHandle AllocateSlotBuffer(const BufferDesc& desc);

    struct PendingDestroy
    {
        enum class Type : uint8_t { Buffer, Texture, RenderTarget, Shader, Pipeline } type = Type::Buffer;
        BufferHandle       buffer       = BufferHandle::Invalid();
        TextureHandle      texture      = TextureHandle::Invalid();
        RenderTargetHandle renderTarget = RenderTargetHandle::Invalid();
        ShaderHandle       shader       = ShaderHandle::Invalid();
        PipelineHandle     pipeline     = PipelineHandle::Invalid();
        uint64_t           retireAfterFence = 0u;
    };

    [[nodiscard]] bool Matches(const RenderTargetDesc& a,
                                const RenderTargetDesc& b) const noexcept;
    void RetireCompleted(uint64_t completedFenceValue);
    // Frees pooled transient targets unused for kTransientIdleFrames whose last
    // frame the GPU finished: targets of a size no view asks for any more (a
    // resized window, a closed view) stayed until shutdown.
    void TrimTransientPool();
    void DestroyNow(const PendingDestroy& pending);
    void WaitForCompletedValue(uint64_t fenceValue);
    [[nodiscard]] uint64_t GetMaxOutstandingFenceValue() const noexcept;
    [[nodiscard]] bool RequireRenderThread(const char* opName) const noexcept;
    void RefreshCompletedFenceValue() noexcept;

    void TrackAllocation(uint64_t byteSize, const ResourceAllocationInfo& allocationInfo) noexcept;
    void TrackRelease(uint64_t byteSize, const ResourceAllocationInfo& allocationInfo) noexcept;

    // Legt einen GPU-only Shader-Buffer an (Zustand CopyDest); Upload macht der Aufrufer.
    [[nodiscard]] BufferHandle CreateStaticShaderBuffer(BufferType type, uint32_t stride,
                                                        uint64_t byteSize, const std::string& debugName);
    // Gibt die Pool-Bereiche eines Meshlet-Eintrags frei; deferred: erst nach der GPU.
    void ReleaseMeshletEntry(GpuMeshletEntry& entry, bool deferred);
    // Pool mit mindestens so viel freiem Platz (neue, größere Buffer: alle Einträge
    // verfallen). AtLimit: Gerätelimit, OutOfMemory: Buffer nicht anlegbar (der alte
    // Pool bleibt in beiden Fällen unverändert).
    enum class MeshletGrowResult : uint8_t { Grown, AtLimit, OutOfMemory };
    // failed: which of meshlets, vertices, triangles the request did not fit in.
    MeshletGrowResult GrowMeshletPool(uint32_t meshlets, uint32_t vertexRefs, uint32_t triangleWords,
                                      const bool failed[3]);
    [[nodiscard]] bool IsMeshletPoolBuffer(BufferHandle buffer) const noexcept;
    void DestroyMeshletPool(bool deferred);
    void RetireMeshletRanges(uint64_t completedFenceValue);
    // Drops the pool and every entry (after the GPU): a frame never ran copies into it.
    void DiscardMeshletPool(const char* reason);
    void DiscardMeshletPoolIfCopiesPending(FrameSlot& slot);

    // Interne Impl, die von beiden GetOrUploadMesh-Überladungen verwendet wird.
    [[nodiscard]] const GpuMeshEntry* GetOrUploadMeshImpl(
        MeshHandle mesh, uint32_t submeshIndex,
        const VertexLayout& layout, uint32_t layoutHash,
        assets::AssetRegistry& registry);

    IDevice*  m_device              = nullptr;
    uint32_t  m_framesInFlight      = 0u;
    uint32_t  m_currentFrameSlot    = 0u;
    uint64_t  m_completedFenceValue = 0u;
    uint64_t  m_submittedFenceValue = 0u;
    uint64_t  m_frameCounter        = 0u;   // BeginFrame calls
    IFence*   m_frameFence          = nullptr;
    std::thread::id m_renderThreadId{};

    std::vector<FrameSlot>           m_frameSlots;
    std::vector<PooledTransientRT>   m_transientRTPool;
    std::vector<PendingDestroy>      m_pendingDestroy;

    // Persistenter Mesh-GPU-Cache (bleibt bis Shutdown).
    // Key enthält layoutHash, sodass verschiedene Layouts separate VBs erhalten.
    std::unordered_map<MeshCacheKey, GpuMeshEntry, MeshCacheKeyHash> m_meshCache;

    struct MeshletKeyHash
    {
        size_t operator()(const MeshletUploadRequest& k) const noexcept
        {
            return MeshCacheKeyHash{}({k.mesh.value, k.submeshIndex, k.lod});
        }
    };
    std::unordered_map<MeshletUploadRequest, GpuMeshletEntry, MeshletKeyHash> m_meshletCache;

    std::unordered_map<MeshletUploadRequest, LodIndexBuffer, MeshletKeyHash> m_lodIndexCache;
    Stats m_stats{};
    bool  m_meshletDebugOrder = false;
    struct MeshletPoolState
    {
        RangeAllocator meshlets;
        RangeAllocator vertices;
        RangeAllocator triangles;
        bool meshletsWritten = false;    // false: Buffer noch im Zustand CopyDest
        bool boundsWritten = false;
        bool verticesWritten = false;
        bool trianglesWritten = false;
    };
    struct RetiringMeshletRanges
    {
        uint32_t meshletFirst, meshletCount;
        uint32_t vertexFirst, vertexCount;
        uint32_t triangleFirst, triangleCount;   // in uint32
        uint32_t generation;
        uint64_t retireAfterFence;
    };
    MeshletPoolBuffers m_meshletPool;
    bool               m_meshletPoolFullWarned = false;
    // After a failed growth (no device memory): no new try before this frame.
    static constexpr uint64_t kMeshletGrowRetryFrames = 600u;
    uint64_t           m_meshletGrowRetryFrame = 0u;
    MeshletPoolState   m_meshletPoolState;
    std::vector<RetiringMeshletRanges> m_retiringMeshletRanges;
    std::mutex m_meshletRequestMutex;
    std::vector<MeshletUploadRequest> m_meshletUploadRequests;   // keys as m_meshletCache
};

} // namespace engine::renderer
