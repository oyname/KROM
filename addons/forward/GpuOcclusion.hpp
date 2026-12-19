#pragma once
#include "addons/forward/GpuDrawSettings.hpp"
#include "addons/hiz/HiZ.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderWorldViews.hpp"
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace engine::renderer::addons::forward {

// GPU occlusion culling of the opaque instances of a view, two phases
// (shaders/gpu_cull.hlsl). The CPU frustum culling stays the pre-filter; the GPU
// decides per instance of the opaque list:
//   phase 1   instances visible last frame -> depth prepass
//   phase 2   the rest against the pyramid of that depth -> late depth prepass
//   opaque    both, through DrawIndexedIndirect
// The visibility for the next frame is the test of what a frame drew against
// its final Hi-Z pyramid (HiZResources, kHiZRequestCulling), done at the start
// of the next frame with that frame's matrices. Visibility only decides what
// goes into phase 1: an instance wrongly missing there is drawn in phase 2, so
// no visible instance is lost. Instances without bounds and skinned items are
// never occluded; items without per-object data (non-instanced shaders) keep
// the direct draw. Shadows, outline, probes and picking keep their own paths.
//
// Meshlet culling (GpuDrawSettings::meshletCulling, shaders/meshlet_cull.hlsl) is
// a second stage on the same records: an opaque item with one instance whose
// submesh has meshlets becomes a job. Its meshlets are culled in each phase only
// when the instance test drew it there, and the records get the job's index
// count and first index (the instance count stays the instance test's):
//   phase 1   frustum + cone           -> index buffer A, depth prepass
//   phase 2   frustum + cone + Hi-Z of the phase 1 depth -> index buffer B,
//             late prepass (instances new in phase 2) and opaque pass (both)
// Phase 1 has no Hi-Z test: a meshlet missing there would never be drawn, as
// phase 2 only adds instances. Phase 2 tests the meshlets of phase 1 instances
// as well; they are in the phase 1 depth themselves, so only meshlets hidden
// behind other surfaces of that depth go.
enum class GpuCullPass : uint8_t { Phase1, Phase2, All };

// Per-instance input of the shader (CullInstance), 48 bytes.
struct GpuCullInstance
{
    float    center[3];
    uint32_t slot;
    float    extents[3];
    uint32_t itemFlags;   // item index << 2 | 2 = slot new this frame | 1 = never occluded
    uint32_t srcIndex;
    uint32_t pad[3];
};
static_assert(sizeof(GpuCullInstance) == 48u);

struct GpuCullItem
{
    uint32_t firstInstance;
    uint32_t instanceCount;
    uint32_t indexCount;
    uint32_t pad;
};
static_assert(sizeof(GpuCullItem) == 16u);

// Stable slots of instances over frames (visibility of the last frame), keyed by
// entity and submesh; slots unseen for kStaleFrames frames are reused.
class GpuCullSlotMap
{
public:
    static constexpr uint64_t kStaleFrames = 120u;

    // Slot of the key in this frame; isNew when it was not mapped before.
    uint32_t Acquire(uint64_t key, uint64_t frame, bool& isNew);
    // Frees the slots not seen since frame - kStaleFrames.
    void Evict(uint64_t frame);
    void Clear();
    [[nodiscard]] uint32_t Capacity() const noexcept { return static_cast<uint32_t>(m_lastSeen.size()); }
    [[nodiscard]] size_t Size() const noexcept { return m_slots.size(); }

private:
    std::unordered_map<uint64_t, uint32_t> m_slots;
    std::vector<uint64_t> m_lastSeen;   // per slot
    std::vector<uint64_t> m_keys;       // per slot
    std::vector<uint32_t> m_free;
};

[[nodiscard]] uint64_t GpuCullKey(EntityID entity, uint32_t submesh) noexcept;

// Bytes of a buffer for size bytes of stride-byte elements: at least 256, a
// whole number of elements (DX11 refuses a structured buffer whose size is not
// a multiple of its stride).
[[nodiscard]] uint64_t GpuCullBufferBytes(uint64_t size, uint32_t stride) noexcept;

// Freeze handling of one frame. freeze: keep the last visibility (no update,
// phase 2 adds only new instances); runUpdate: the visibility of the previous
// frame is computed; frozenValid: the state for the next frame. A reset or a
// freeze without a kept visibility runs unfrozen, or every instance would vanish.
struct GpuCullFreeze
{
    bool freeze = false;
    bool runUpdate = false;
    bool frozenValid = false;
};
[[nodiscard]] GpuCullFreeze GpuCullDecideFreeze(bool freezeSetting, bool reset, bool frozenValid,
                                                bool hasPrevInstances) noexcept;

// CPU reference of the box test of gpu_cull.hlsl (BoxVisible), for tests:
// pyramid as built by hiz::BuildHiZCpu, viewProj column-vector convention as
// the shaders (mul(viewProj, p)), row-major float[16] as in FrameConstants.
[[nodiscard]] bool GpuCullBoxVisibleCpu(const float center[3], const float extents[3], const float viewProj[16],
                                        const hiz::HiZLayout& layout, const std::vector<hiz::HiZTexel>& pyramid,
                                        float depthWidth, float depthHeight);

class GpuOcclusion
{
public:
    GpuOcclusion(std::shared_ptr<GpuDrawSettings> settings, std::shared_ptr<hiz::HiZResources> hiz);
    ~GpuOcclusion();

    // On (setting) and possible on this device (compute, indirect draws, Hi-Z).
    [[nodiscard]] bool Active(IDevice& device);

    struct FrameInput
    {
        uint64_t viewKey = 0u;
        const DrawList* opaque = nullptr;
        const RenderQueue* queue = nullptr;
        // Per opaque item: 1 = its instances are culled and drawn indirectly
        // (structured per-object data); 0 = drawn directly as before.
        std::vector<uint8_t> cullable;
        BufferHandle perObjectStructured;
        const float* viewProj = nullptr;     // FrameConstants::viewProjMatrix
        const float* cameraPosition = nullptr;
        const float* cameraForward = nullptr;
        uint32_t depthWidth = 0u;
        uint32_t depthHeight = 0u;

        // Meshlet culling: empty (off) or one entry per opaque item; meshletCount
        // 0 = the item is no job. The data lies in meshletPool
        // (GpuResourceRuntime::MeshletPoolBuffers, GpuMeshletEntry).
        struct MeshletSource
        {
            uint32_t meshletFirst = 0u;
            uint32_t vertexFirst = 0u;
            uint32_t triangleByteOffset = 0u;
            uint32_t meshletCount = 0u;
            uint32_t triangleCount = 0u;
            float world[16]{};
            bool coneAllowed = false;
            uint32_t meshVariant = 0u;
            uint32_t uvOffset = 0u;
            // Optional second level for a task shader. Indexed fallback and
            // compute always use the selected entry above.
            struct TaskLevel
            {
                uint32_t meshletFirst = 0u;
                uint32_t vertexFirst = 0u;
                uint32_t triangleByteOffset = 0u;
                uint32_t count = 0u;
            };
            TaskLevel fine, coarse;
            float coarseError = 0.f;
        };
        std::vector<MeshletSource> meshlets;
        struct MeshletPool
        {
            BufferHandle meshlets;
            BufferHandle bounds;
            BufferHandle vertices;
            BufferHandle triangles;
        } meshletPool;
        uint64_t meshletIndexBudget = 0u;   // indices per index buffer
        bool meshletStats = false;
    };
    // Phase 1 pass: candidate list of the frame, visibility of the last frame,
    // argument records, phase 1. False: the view draws as without culling.
    bool RecordPhase1(IDevice& device, ICommandList& cmd, const FrameInput& input);
    // Phase 2 pass: pyramid of the phase 1 depth, phase 2, merge.
    void RecordPhase2(IDevice& device, ICommandList& cmd, uint64_t viewKey, TextureHandle depth, uint32_t samples);

    // What the draws of a pass use; valid only for the frame RecordPhase1
    // prepared (the view's opaque list, item by item).
    struct MeshDraw
    {
        MeshShaderPair shaders;
        uint32_t job = 0u;
        uint32_t groups = 0u;
    };
    struct DrawSource
    {
        bool active = false;
        BufferHandle args;            // DrawIndexedIndirectArgs per item
        uint64_t argsOffset = 0u;     // of item 0 in this pass
        BufferHandle perObject;       // replaces perObjectStructured
        const std::vector<uint8_t>* cullable = nullptr;   // per item: 1 = indirect
        bool onlyCullable = false;    // late prepass: skip the other items
        // Meshlet culling: per item 1 = draws from meshletIndices (its record
        // holds that buffer's index count and first index); empty = none.
        const std::vector<uint8_t>* meshletJobs = nullptr;
        BufferHandle meshletIndices;
        const std::vector<MeshDraw>* meshDraws = nullptr;
        FrameInput::MeshletPool pool{};
        BufferHandle jobs, viewConstants, pyramid;
        uint32_t region = 0u;
    };
    [[nodiscard]] DrawSource ForPass(uint64_t viewKey, GpuCullPass pass);
    // No culling for the view this frame (its passes draw directly); the next
    // frame starts over.
    void Skip(uint64_t viewKey);

    void Release(IDevice* device);
    // Buffers and history of every view (culling switched off); pipelines stay.
    void ReleaseViews(IDevice* device);
    // Index buffers of the meshlet culling of every view (meshlet culling off).
    void ReleaseMeshletBuffers(IDevice* device);
    // Once per frame and view, whatever passes the graph has: gives back what the
    // switches (GpuDrawSettings) no longer use, also when no culling pass runs (a
    // cached graph without them, a view that stops before its meshlet stage).
    // Leaves alone what a view prepared this frame.
    void ReleaseUnused(IDevice& device);

    // Whether meshlet culling can run on the device (shaders, indirect draws);
    // warns once when it was asked for and cannot.
    [[nodiscard]] bool MeshletsPossible(IDevice& device);

private:
    struct Gpu;
    struct View;
    View& ViewFor(uint64_t viewKey);
    bool EnsureGpu(IDevice& device);
    bool EnsureMeshletGpu(IDevice& device);
    void ReadCounters(IDevice& device, View& view, uint64_t frame);
    void RecordMeshletPhase1(IDevice& device, ICommandList& cmd, View& view, const FrameInput& input);
    void RecordMeshletPhase2(ICommandList& cmd, View& view);

    std::shared_ptr<GpuDrawSettings> m_settings;
    std::shared_ptr<hiz::HiZResources> m_hiz;
    std::unique_ptr<Gpu> m_gpu;
    std::mutex m_mutex;
    std::unordered_map<uint64_t, std::unique_ptr<View>> m_views;
    uint64_t m_frame = 0u;
};

} // namespace engine::renderer::addons::forward
