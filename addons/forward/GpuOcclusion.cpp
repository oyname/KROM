#include "GpuOcclusion.hpp"
#include "MeshletCull.hpp"
#include "MeshletDraw.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "renderer/FrameRingBuffer.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>

namespace engine::renderer::addons::forward {

namespace {

constexpr uint32_t kGroup = 64u;
constexpr uint32_t kFlagPrevPyramid = 1u;
constexpr uint32_t kFlagFreeze = 2u;
// Frames a view may go unasked before its buffers are released.
constexpr uint64_t kStaleViewFrames = 120u;
constexpr uint32_t kFlagReset = 4u;
constexpr uint32_t kReadbackCopies = 4u;   // more than frames in flight
// A camera that moved this far or turned this much in one frame starts over
// (the visible set of the last frame says little about the new view).
constexpr float kCameraJumpDistance = 10.0f;
constexpr float kCameraJumpCos = 0.8660254f;   // 30 degrees

// Slots of the shader (shaders/gpu_cull.hlsl).
constexpr uint32_t kSrvPrevState = 9u;
constexpr uint32_t kSrvInstances = 10u;
constexpr uint32_t kSrvItems = 11u;
constexpr uint32_t kSrvPerObject = 12u;
constexpr uint32_t kSrvPrevInstances = 13u;
constexpr uint32_t kSrvPyramid = 14u;
constexpr uint32_t kSrvPrevPyramid = 15u;
constexpr uint32_t kUavArgs = 0u;
constexpr uint32_t kUavCompacted1 = 1u;
constexpr uint32_t kUavCompacted2 = 2u;
constexpr uint32_t kUavVisibility = 3u;
constexpr uint32_t kUavState = 4u;
constexpr uint32_t kUavCounters = 5u;
// Counters: 4 of the instance culling, 4 of the meshlet culling.
constexpr uint32_t kCounterCount = 8u;

// Slots of the meshlet shader (shaders/meshlet_cull.hlsl).
constexpr uint32_t kMeshletSrvMeshlets = 10u;
constexpr uint32_t kMeshletSrvBounds = 11u;
constexpr uint32_t kMeshletSrvVertices = 12u;
constexpr uint32_t kMeshletSrvTriangles = 13u;
constexpr uint32_t kMeshletSrvPyramid = 14u;
constexpr uint32_t kMeshletSrvJobs = 15u;
constexpr uint32_t kMeshletUavArgs = 0u;
constexpr uint32_t kMeshletUavIndices = 1u;
constexpr uint32_t kMeshletUavCounters = 2u;
constexpr uint32_t kMeshletCbView = CBSlots::PerPass;         // b3
// Per-job records per constant buffer: 64 KiB, what D3D11 binds at most.
// Index buffer copies: a copy is written again only this many frames later.
constexpr uint32_t kMeshletIndexCopies = IndirectArgsPool::kFramesInFlight;
enum MeshletKernel : uint32_t { kMeshletInit, kMeshletPhase1, kMeshletPhase2, kMeshletFinish1, kMeshletFinish2,
                                kMeshletKernelCount };

struct alignas(16) CullConstants
{
    float viewProj[16];
    float prevViewProj[16];
    uint32_t counts[4];   // instances, items, previous instances, flags
    float depthSize[4];   // this frame, previous frame
    hiz::HiZLayoutConstants layout;
    hiz::HiZLayoutConstants prevLayout;
};

ShaderHandle CompileCull(IDevice& device, const char* define, const char* debugName,
                         const char* file = "gpu_cull.hlsl",
                         assets::ShaderStage stage = assets::ShaderStage::Compute)
{
    assets::ShaderAsset shader{};
    shader.debugName = debugName;
    shader.stage = stage;
    const auto mask = stage == assets::ShaderStage::Task ? ShaderStageMask::Task :
                      stage == assets::ShaderStage::Mesh ? ShaderStageMask::Mesh : ShaderStageMask::Compute;
    shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    shader.entryPoint = "main";
    shader.sourceCode = std::string("#define ") + define + " 1\n#include \"" + file + "\"\n";
    assets::CompiledShaderArtifact compiled{};
    std::string error;
    if (!ShaderCompiler::CompileForTarget(shader, ShaderCompiler::ResolveTargetProfile(device), compiled, &error))
    {
        Debug::LogError("GpuOcclusion.cpp: failed to compile '%s': %s", debugName, error.c_str());
        return ShaderHandle::Invalid();
    }
    return compiled.bytecode.empty()
        ? device.CreateShaderFromSource(compiled.sourceText, mask,
                                        compiled.entryPoint.empty() ? "main" : compiled.entryPoint, debugName)
        : device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(),
                                          mask, debugName);
}

PipelineHandle MakePipeline(IDevice& device, ShaderHandle shader, const char* debugName)
{
    if (!shader.IsValid())
        return PipelineHandle::Invalid();
    PipelineDesc desc{};
    desc.pipelineClass = PipelineClass::Compute;
    desc.debugName = debugName;
    desc.shaderStages.push_back(ShaderStageDesc{ shader, ShaderStageMask::Compute, "main" });
    return device.CreatePipeline(desc);
}

uint32_t Groups(uint32_t n) noexcept
{
    return std::max((n + kGroup - 1u) / kGroup, 1u);
}

// A GPU buffer that grows (contents are lost when it does).
struct GrowBuffer
{
    BufferHandle handle;
    uint64_t byteSize = 0u;

    // True when the buffer was (re)made.
    bool Ensure(IDevice& device, uint64_t size, uint32_t stride, BufferType type, ResourceUsage usage,
                ResourceState state, const char* name, bool& failed, uint64_t maxBytes = ~0ull)
    {
        if (handle.IsValid() && byteSize >= size && byteSize <= maxBytes)
            return false;
        if (handle.IsValid())
            device.DestroyBuffer(handle);
        // Some headroom so a growing scene does not remake it every frame.
        const uint64_t want = std::min(maxBytes, std::max<uint64_t>(size + size / 4u, 256u));
        BufferDesc desc{};
        desc.byteSize = stride > 0u ? (want + stride - 1u) / stride * stride : want;
        desc.stride = stride;
        desc.type = type;
        desc.usage = usage;
        desc.access = MemoryAccess::GpuOnly;
        desc.initialState = state;
        desc.debugName = name;
        handle = device.CreateBuffer(desc);
        byteSize = handle.IsValid() ? desc.byteSize : 0u;
        failed = failed || !handle.IsValid();
        return true;
    }

    void Release(IDevice* device) noexcept
    {
        if (device && handle.IsValid())
            device->DestroyBuffer(handle);
        handle = BufferHandle::Invalid();
        byteSize = 0u;
    }
};

bool CameraJumped(const float* posA, const float* fwdA, const float* posB, const float* fwdB) noexcept
{
    const float dx = posA[0] - posB[0], dy = posA[1] - posB[1], dz = posA[2] - posB[2];
    if (dx * dx + dy * dy + dz * dz > kCameraJumpDistance * kCameraJumpDistance)
        return true;
    const float la = std::sqrt(fwdA[0] * fwdA[0] + fwdA[1] * fwdA[1] + fwdA[2] * fwdA[2]);
    const float lb = std::sqrt(fwdB[0] * fwdB[0] + fwdB[1] * fwdB[1] + fwdB[2] * fwdB[2]);
    if (la <= 1e-6f || lb <= 1e-6f)
        return false;
    const float d = (fwdA[0] * fwdB[0] + fwdA[1] * fwdB[1] + fwdA[2] * fwdB[2]) / (la * lb);
    return d < kCameraJumpCos;
}

} // namespace

// ─── Slots ───────────────────────────────────────────────────────────────────

uint64_t GpuCullKey(EntityID entity, uint32_t submesh) noexcept
{
    return (static_cast<uint64_t>(entity.value) << 32u) | submesh;
}

uint32_t GpuCullSlotMap::Acquire(uint64_t key, uint64_t frame, bool& isNew)
{
    const auto it = m_slots.find(key);
    if (it != m_slots.end())
    {
        const uint32_t slot = it->second;
        isNew = false;
        m_lastSeen[slot] = frame;
        return slot;
    }
    isNew = true;
    uint32_t slot = 0u;
    if (!m_free.empty())
    {
        slot = m_free.back();
        m_free.pop_back();
    }
    else
    {
        slot = static_cast<uint32_t>(m_lastSeen.size());
        m_lastSeen.push_back(0u);
        m_keys.push_back(0u);
    }
    m_lastSeen[slot] = frame;
    m_keys[slot] = key;
    m_slots.emplace(key, slot);
    return slot;
}

void GpuCullSlotMap::Evict(uint64_t frame)
{
    if (frame <= kStaleFrames)
        return;
    const uint64_t limit = frame - kStaleFrames;
    for (uint32_t slot = 0u; slot < m_lastSeen.size(); ++slot)
    {
        if (m_lastSeen[slot] == ~0ull || m_lastSeen[slot] >= limit)
            continue;
        m_slots.erase(m_keys[slot]);
        m_lastSeen[slot] = ~0ull;   // free
        m_free.push_back(slot);
    }
}

void GpuCullSlotMap::Clear()
{
    m_slots.clear();
    m_lastSeen.clear();
    m_keys.clear();
    m_free.clear();
}

// ─── CPU reference of the box test ──────────────────────────────────────────

bool GpuCullBoxVisibleCpu(const float center[3], const float extents[3], const float viewProj[16],
                          const hiz::HiZLayout& layout, const std::vector<hiz::HiZTexel>& pyramid,
                          float depthWidth, float depthHeight)
{
    float lo[2] = { 1e30f, 1e30f };
    float hi[2] = { -1e30f, -1e30f };
    float nearest = 0.0f;
    for (uint32_t k = 0u; k < 8u; ++k)
    {
        const float p[4] = {
            center[0] + extents[0] * ((k & 1u) ? 1.0f : -1.0f),
            center[1] + extents[1] * ((k & 2u) ? 1.0f : -1.0f),
            center[2] + extents[2] * ((k & 4u) ? 1.0f : -1.0f),
            1.0f };
        float clip[4];
        for (uint32_t r = 0u; r < 4u; ++r)
            clip[r] = viewProj[0 * 4 + r] * p[0] + viewProj[1 * 4 + r] * p[1] +
                      viewProj[2 * 4 + r] * p[2] + viewProj[3 * 4 + r] * p[3];
        if (clip[3] <= 1e-5f)
            return true;
        const float nx = clip[0] / clip[3], ny = clip[1] / clip[3], nz = clip[2] / clip[3];
        const float u = nx * 0.5f + 0.5f, v = 0.5f - ny * 0.5f;
        lo[0] = std::min(lo[0], u); lo[1] = std::min(lo[1], v);
        hi[0] = std::max(hi[0], u); hi[1] = std::max(hi[1], v);
        nearest = std::max(nearest, nz);
    }
    if (nearest >= 1.0f)
        return true;
    if (hi[0] < 0.0f || hi[1] < 0.0f || lo[0] > 1.0f || lo[1] > 1.0f || nearest <= 0.0f)
        return false;
    if (layout.mipCount == 0u)
        return true;
    const auto pixel = [](float uv, float size) {
        return static_cast<uint32_t>(std::clamp(uv * size, 0.0f, size - 1.0f));
    };
    const uint32_t p0[2] = { pixel(lo[0], depthWidth), pixel(lo[1], depthHeight) };
    const uint32_t p1[2] = { pixel(hi[0], depthWidth), pixel(hi[1], depthHeight) };
    const float size = static_cast<float>(std::max(p1[0] - p0[0], p1[1] - p0[1])) * 0.5f;
    uint32_t mip = size <= 1.0f ? 0u : static_cast<uint32_t>(std::ceil(std::log2(size)));
    mip = std::min(mip, layout.mipCount - 1u);
    const auto texel = [](uint32_t p, uint32_t m) { return p >> (m + 1u); };
    if ((texel(p1[0], mip) - texel(p0[0], mip) > 1u || texel(p1[1], mip) - texel(p0[1], mip) > 1u) &&
        mip + 1u < layout.mipCount)
        ++mip;
    const uint32_t t0[2] = { texel(p0[0], mip), texel(p0[1], mip) };
    const uint32_t t1[2] = { texel(p1[0], mip), texel(p1[1], mip) };
    const hiz::HiZMip& m = layout.mips[mip];
    float farthest = 1.0f;
    for (uint32_t y = t0[1]; y <= std::min(t1[1], t0[1] + 1u); ++y)
        for (uint32_t x = t0[0]; x <= std::min(t1[0], t0[0] + 1u); ++x)
        {
            const uint32_t cx = std::min(x, m.width - 1u), cy = std::min(y, m.height - 1u);
            farthest = std::min(farthest, pyramid[m.firstElement + cy * m.width + cx].farDepth);
        }
    return nearest >= farthest;
}

// ─── GPU state ───────────────────────────────────────────────────────────────

struct GpuOcclusion::Gpu
{
    std::array<ShaderHandle, 5> shaders{};
    std::array<PipelineHandle, 5> pipelines{};   // init, update, phase1, phase2, merge
    bool attempted = false;
    bool ready = false;

    std::array<ShaderHandle, kMeshletKernelCount> meshletShaders{};
    std::array<PipelineHandle, kMeshletKernelCount> meshletPipelines{};
    // 0 = shared task shader, 1..3 = PBR, lit, unlit.
    std::array<ShaderHandle, 4> drawShaders{};
    std::array<bool, 4> drawAttempted{};
    ShaderHandle drawStatsShader;
    PipelineHandle drawStatsPipeline;
    bool drawStatsAttempted = false;
    bool meshletAttempted = false;
    bool meshletReady = false;
    bool meshletWarned = false;
};

namespace {

// Meshlet culling of one view (see GpuOcclusion.hpp).
struct MeshletViewState
{
    std::array<GrowBuffer, kMeshletIndexCopies> indicesA;   // phase 1 (depth prepass)
    std::array<GrowBuffer, kMeshletIndexCopies> indicesB;   // phase 2 (late prepass, opaque)
    FrameRingBuffer jobs;
    FrameRingBuffer viewConstants;
    GpuOcclusion::FrameInput::MeshletPool pool;   // this frame
    uint32_t threads = 0u;                        // meshlets of all jobs
    BufferHandle jobsBuffer;
    BufferHandle viewBuffer;
    BufferHandle a;
    BufferHandle b;
    std::vector<MeshletCullJob> cpuJobs;
    std::vector<GpuOcclusion::MeshDraw> meshDraws;
    uint32_t computeJobs = 0u;
    uint32_t loggedPaths = ~0u;
    std::vector<uint8_t> itemJobs;    // per item: 1 = draws from a / b
    bool active = false;              // jobs prepared this frame
    uint64_t activeFrame = ~0ull;     // frame of the last preparation
    bool stats = false;

    void Release(IDevice* device) noexcept
    {
        for (GrowBuffer& g : indicesA)
            g.Release(device);
        for (GrowBuffer& g : indicesB)
            g.Release(device);
        jobs.Release(device);
        viewConstants.Release(device);
        cpuJobs.clear();
        meshDraws.clear();
        itemJobs.clear();
        pool = {};
        threads = 0u;
        active = false;
    }
};

// One dispatch for the meshlets of all jobs; the pipeline and the view's
// bindings are set.
void RecordMeshletJobs(ICommandList& cmd, const MeshletViewState& ms)
{
    cmd.SetShaderResource(kMeshletSrvMeshlets, ms.pool.meshlets, ShaderStageMask::Compute);
    cmd.SetShaderResource(kMeshletSrvBounds, ms.pool.bounds, ShaderStageMask::Compute);
    cmd.SetShaderResource(kMeshletSrvVertices, ms.pool.vertices, ShaderStageMask::Compute);
    cmd.SetShaderResource(kMeshletSrvTriangles, ms.pool.triangles, ShaderStageMask::Compute);
    cmd.Dispatch(Groups(ms.threads), 1u, 1u);
}

// D3D11 drops a buffer bound as UAV from the input assembler (and the other way
// round): nothing of the meshlet culling stays bound after it.
void UnbindMeshlet(ICommandList& cmd)
{
    for (uint32_t t = kMeshletSrvMeshlets; t <= kMeshletSrvJobs; ++t)
        cmd.SetShaderResource(t, BufferHandle::Invalid(), ShaderStageMask::Compute);
    for (uint32_t u = kMeshletUavArgs; u <= kMeshletUavCounters; ++u)
        cmd.SetUnorderedAccess(u, BufferHandle::Invalid(), ShaderStageMask::Compute);
}

} // namespace

struct GpuOcclusion::View
{
    GpuCullSlotMap slots;
    FrameRingBuffer instances;
    FrameRingBuffer items;
    FrameRingBuffer constants;
    GrowBuffer args;
    GrowBuffer compacted1;
    GrowBuffer compacted2;
    GrowBuffer visibility;
    std::array<GrowBuffer, 2> state;
    GrowBuffer counters;
    std::array<BufferHandle, kReadbackCopies> readback{};
    std::array<bool, kReadbackCopies> readbackWritten{};
    std::array<bool, kReadbackCopies> readbackMeshlets{};    // the copy holds meshlet counters
    std::array<uint64_t, kReadbackCopies> readbackFallbacks{};
    std::array<uint64_t, kReadbackCopies> readbackFrame{};   // frame of the copy
    uint32_t readbackIndex = 0u;
    hiz::HiZPyramid pyramid;   // of the phase 1 depth
    MeshletViewState meshlet;

    // Last prepared frame; lastSeen: last frame phase 1 was asked for the view.
    uint64_t frame = ~0ull;
    uint64_t lastSeen = ~0ull;
    // Two views asked with this key in one frame (offscreen views without their
    // own target share key 0): none of them is culled until this frame.
    uint64_t sharedUntil = 0u;
    bool prepared = false;
    bool hasPrev = false;
    // Freeze: the visibility of the last update is kept; false until an update
    // ran with freeze on (after a reset there is nothing to keep).
    bool frozenValid = false;
    bool frozenThisFrame = false;     // phase 1 of this frame kept the visibility
    // Camera the meshlet stage culls against: this frame's, while frozen the one of
    // the last unfrozen frame (so flying around shows what the meshlets dropped).
    float meshletViewProj[16]{};
    float meshletCamera[3]{};
    float meshletForward[3]{};
    uint32_t stateIndex = 0u;
    BufferHandle instancesBuffer;
    BufferHandle itemsBuffer;
    BufferHandle constantsBuffer;
    BufferHandle perObject;
    uint32_t instanceCount = 0u;
    uint32_t itemCount = 0u;
    std::vector<uint8_t> cullable;
    float viewProj[16]{};
    float cameraPosition[3]{};
    float cameraForward[3]{};
    uint32_t depthWidth = 0u;
    uint32_t depthHeight = 0u;
    uint64_t resetGeneration = 0u;

    // Previous frame (input of the update).
    BufferHandle prevInstances;
    uint32_t prevInstanceCount = 0u;

    std::vector<GpuCullInstance> cpuInstances;
    std::vector<GpuCullItem> cpuItems;
    std::vector<uint32_t> prevSlots;   // slots of the previous candidate list
    std::vector<uint8_t> inPrev;

    void Release(IDevice* device) noexcept
    {
        instances.Release(device);
        items.Release(device);
        constants.Release(device);
        for (GrowBuffer* b : { &args, &compacted1, &compacted2, &visibility, &state[0], &state[1], &counters })
            b->Release(device);
        for (BufferHandle& b : readback)
        {
            if (device && b.IsValid())
                device->DestroyBuffer(b);
            b = BufferHandle::Invalid();
        }
        readbackWritten = {};
        readbackMeshlets = {};
        meshlet.Release(device);
        if (device)
            hiz::DestroyHiZPyramid(*device, pyramid);
        pyramid = hiz::HiZPyramid{};
        prepared = false;
        hasPrev = false;
        frozenValid = false;
        prevInstances = BufferHandle::Invalid();
        prevInstanceCount = 0u;
        prevSlots.clear();
    }
};

uint64_t GpuCullBufferBytes(uint64_t size, uint32_t stride) noexcept
{
    const uint64_t want = std::max<uint64_t>(size, 256u);
    return stride > 0u ? (want + stride - 1u) / stride * stride : want;
}

GpuCullFreeze GpuCullDecideFreeze(bool freezeSetting, bool reset, bool frozenValid, bool hasPrevInstances) noexcept
{
    GpuCullFreeze f{};
    f.freeze = freezeSetting && !reset && frozenValid;
    f.runUpdate = !reset && !f.freeze && hasPrevInstances;
    f.frozenValid = freezeSetting && !reset && (frozenValid || f.runUpdate);
    return f;
}

GpuOcclusion::GpuOcclusion(std::shared_ptr<GpuDrawSettings> settings, std::shared_ptr<hiz::HiZResources> hiz)
    : m_settings(std::move(settings)), m_hiz(std::move(hiz)), m_gpu(std::make_unique<Gpu>())
{
}

GpuOcclusion::~GpuOcclusion() = default;

GpuOcclusion::View& GpuOcclusion::ViewFor(uint64_t viewKey)
{
    std::unique_ptr<View>& view = m_views[viewKey];
    if (!view)
        view = std::make_unique<View>();
    return *view;
}

bool GpuOcclusion::EnsureGpu(IDevice& device)
{
    if (m_gpu->attempted)
        return m_gpu->ready;
    m_gpu->attempted = true;
    const ComputeRuntimeDesc compute = device.GetComputeRuntime();
    if (!compute.computePipelinesSupported || !compute.computeDispatchSupported || !device.SupportsDrawIndirect())
        return false;
    static constexpr const char* kDefines[5] = { "KROM_CULL_INIT", "KROM_CULL_UPDATE", "KROM_CULL_PHASE1",
                                                 "KROM_CULL_PHASE2", "KROM_CULL_MERGE" };
    static constexpr const char* kNames[5] = { "GpuCullInit", "GpuCullUpdate", "GpuCullPhase1",
                                               "GpuCullPhase2", "GpuCullMerge" };
    bool ok = true;
    for (size_t i = 0u; i < 5u; ++i)
    {
        m_gpu->shaders[i] = CompileCull(device, kDefines[i], kNames[i]);
        m_gpu->pipelines[i] = MakePipeline(device, m_gpu->shaders[i], kNames[i]);
        ok = ok && m_gpu->pipelines[i].IsValid();
    }
    m_gpu->ready = ok;
    if (!ok)
        Debug::LogError("GpuOcclusion.cpp: culling shaders failed, occlusion culling stays off");
    return ok;
}

bool GpuOcclusion::Active(IDevice& device)
{
    if (!m_settings || !m_hiz || !m_settings->occlusionCulling.load(std::memory_order_relaxed))
        return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    return EnsureGpu(device) && hiz::EnsureHiZGpuResources(device, m_hiz->gpu);
}

bool GpuOcclusion::EnsureMeshletGpu(IDevice& device)
{
#ifdef KROM_NO_MESHLET_CULLING
    return false;
#else
    if (m_gpu->meshletAttempted)
        return m_gpu->meshletReady;
    m_gpu->meshletAttempted = true;
    static constexpr const char* kDefines[kMeshletKernelCount] = {
        "KROM_MESHLET_INIT", "KROM_MESHLET_PHASE1", "KROM_MESHLET_PHASE2", "KROM_MESHLET_FINISH1",
        "KROM_MESHLET_FINISH2" };
    static constexpr const char* kNames[kMeshletKernelCount] = {
        "MeshletCullInit", "MeshletCullPhase1", "MeshletCullPhase2", "MeshletCullFinish1", "MeshletCullFinish2" };
    bool ok = true;
    for (uint32_t i = 0u; i < kMeshletKernelCount && ok; ++i)
    {
        m_gpu->meshletShaders[i] = CompileCull(device, kDefines[i], kNames[i], "meshlet_cull.hlsl");
        m_gpu->meshletPipelines[i] = MakePipeline(device, m_gpu->meshletShaders[i], kNames[i]);
        ok = m_gpu->meshletPipelines[i].IsValid();
    }
    m_gpu->meshletReady = ok;
    if (!ok)
        Debug::LogError("GpuOcclusion.cpp: meshlet culling shaders failed, meshlet culling stays off");
    return ok;
#endif
}

bool GpuOcclusion::MeshletsPossible(IDevice& device)
{
#ifdef KROM_NO_MESHLET_CULLING
    return false;
#else
    std::lock_guard<std::mutex> lock(m_mutex);
    const ComputeRuntimeDesc compute = device.GetComputeRuntime();
    if (!device.SupportsDrawIndirect() || !compute.computePipelinesSupported || !compute.computeDispatchSupported)
    {
        if (!m_gpu->meshletWarned)
            Debug::LogWarning("GpuOcclusion.cpp: meshlet culling needs compute and indirect draws, it stays off on "
                              "this device");
        m_gpu->meshletWarned = true;
        return false;
    }
    return EnsureGpu(device) && (device.MaxMeshTaskGroups() || EnsureMeshletGpu(device));
#endif
}

void GpuOcclusion::ReadCounters(IDevice& device, View& view, uint64_t frame)
{
    const uint32_t slot = view.readbackIndex;
    if (!view.readback[slot].IsValid() || !view.readbackWritten[slot] || !m_settings)
        return;
    // Only a copy from kReadbackCopies - 1 or more frames ago: the backends keep
    // fewer frames in flight, so the GPU has finished it and Map does not wait.
    if (frame < view.readbackFrame[slot] + (kReadbackCopies - 1u))
        return;
    if (const void* mapped = device.MapBuffer(view.readback[slot]))
    {
        uint32_t c[kCounterCount]{};
        std::memcpy(c, mapped, sizeof(c));
        device.UnmapBuffer(view.readback[slot]);
        m_settings->occlusionCandidates.store(c[0], std::memory_order_relaxed);
        m_settings->occlusionPhase1.store(c[1], std::memory_order_relaxed);
        m_settings->occlusionPhase2.store(c[2], std::memory_order_relaxed);
        m_settings->occlusionOccluded.store(c[3], std::memory_order_relaxed);
        m_settings->occlusionStatsValid.store(true, std::memory_order_relaxed);
        // An indexed fallback in the actual opaque draw invalidates a
        // predicted task count. Never present it as a completed mesh draw.
        const bool validMeshlets = view.readbackMeshlets[slot] &&
            view.readbackFallbacks[slot] == m_settings->meshShaderFallbacks.load(std::memory_order_relaxed);
        if (validMeshlets)
        {
            m_settings->meshletTested.store(c[4], std::memory_order_relaxed);
            m_settings->meshletCulled.store(c[5], std::memory_order_relaxed);
            m_settings->meshletTrianglesTested.store(c[6], std::memory_order_relaxed);
            m_settings->meshletTrianglesDrawn.store(c[7], std::memory_order_relaxed);
        }
        m_settings->meshletStatsValid.store(validMeshlets, std::memory_order_relaxed);
    }
}

bool GpuOcclusion::RecordPhase1(IDevice& device, ICommandList& cmd, const FrameInput& in)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const uint64_t frame = device.GetGpuTimestampFrameId();
    // A view not asked for in a long while (the old target after a resize, a
    // closed preview) gives its buffers back; the GPU is long done with them.
    for (auto it = m_views.begin(); it != m_views.end();)
    {
        if (it->first != in.viewKey && it->second && it->second->lastSeen != ~0ull &&
            it->second->lastSeen + kStaleViewFrames < frame)
        {
            it->second->Release(&device);
            it = m_views.erase(it);
        }
        else
            ++it;
    }
    // Early exits (including an empty scene) must not leave the previous
    // view's meshlet totals on screen.
    if (m_settings)
    {
        m_settings->meshShaderItems.store(0u, std::memory_order_relaxed);
        m_settings->meshletItems.store(0u, std::memory_order_relaxed);
        m_settings->meshletOverBudget.store(0u, std::memory_order_relaxed);
    }
    View& view = ViewFor(in.viewKey);
    if (view.lastSeen == frame)
        view.sharedUntil = frame + kStaleViewFrames;
    view.lastSeen = frame;
    view.prepared = false;
    if (frame < view.sharedUntil)
    {
        // Their histories would overwrite each other: draw them all directly.
        view.hasPrev = false;
        return false;
    }
    if (!m_gpu->ready || !in.opaque || !in.queue || !in.viewProj || !in.cameraPosition || !in.cameraForward ||
        !in.perObjectStructured.IsValid() || in.cullable.size() != in.opaque->items.size() ||
        in.depthWidth == 0u || in.depthHeight == 0u)
        return false;

    const RenderQueue& queue = *in.queue;
    const std::vector<DrawItem>& drawItems = in.opaque->items;
    const uint32_t perObjectCount = static_cast<uint32_t>(queue.instanceObjectConstants.size());
    const bool boundsMatch = queue.instanceBounds.size() == perObjectCount &&
                             queue.instanceEntities.size() == perObjectCount;
    if (!boundsMatch || perObjectCount == 0u)
        return false;

    // Reset: first frame, a skipped frame of this view (or a second preparation in
    // the same frame), a camera jump, a new size, the owner's reset counter.
    const uint64_t generation = m_settings->occlusionResetGeneration.load(std::memory_order_relaxed);
    bool reset = !view.hasPrev || view.frame == frame || view.frame + 1u != frame ||
                 view.depthWidth != in.depthWidth || view.depthHeight != in.depthHeight ||
                 view.resetGeneration != generation ||
                 CameraJumped(view.cameraPosition, view.cameraForward, in.cameraPosition, in.cameraForward);

    // Candidates.
    view.cpuItems.assign(drawItems.size(), GpuCullItem{});
    view.cpuInstances.clear();
    for (size_t i = 0u; i < drawItems.size(); ++i)
    {
        const DrawItem& item = drawItems[i];
        view.cpuItems[i] = GpuCullItem{ item.firstInstance, item.instanceCount, item.gpuIndexCount, 0u };
        if (!in.cullable[i])
            continue;
        if (static_cast<uint64_t>(item.firstInstance) + item.instanceCount > perObjectCount)
        {
            view.cullable.clear();
            return false;   // per-object data does not match the list
        }
        const bool skinned = item.boneBuffer.IsValid();
        for (uint32_t k = item.firstInstance; k < item.firstInstance + item.instanceCount; ++k)
        {
            const RenderQueue::InstanceBounds& b = queue.instanceBounds[k];
            bool isNew = false;   // new slots are also missing from prevSlots below
            const uint32_t slot = view.slots.Acquire(GpuCullKey(queue.instanceEntities[k], b.submeshIndex), frame, isNew);
            GpuCullInstance inst{};
            inst.center[0] = b.center.x; inst.center[1] = b.center.y; inst.center[2] = b.center.z;
            inst.extents[0] = b.extents.x; inst.extents[1] = b.extents.y; inst.extents[2] = b.extents.z;
            inst.slot = slot;
            const bool always = skinned || !b.hasBounds;
            inst.itemFlags = (static_cast<uint32_t>(i) << 2u) | (always ? 1u : 0u);
            inst.srcIndex = k;
            view.cpuInstances.push_back(inst);
        }
    }
    if (view.cpuInstances.empty())
        return false;
    view.slots.Evict(frame);
    const uint32_t slotCapacity = std::max(view.slots.Capacity(), 1u);

    const uint32_t instanceCount = static_cast<uint32_t>(view.cpuInstances.size());
    const uint32_t itemCount = static_cast<uint32_t>(view.cpuItems.size());

    // GPU buffers.
    bool failed = false;
    const ResourceUsage rw = ResourceUsage::ShaderResource | ResourceUsage::UnorderedAccess;
    view.args.Ensure(device, static_cast<uint64_t>(itemCount) * 3u * sizeof(DrawIndexedIndirectArgs), 0u,
                               BufferType::Raw, ResourceUsage::UnorderedAccess | ResourceUsage::IndirectArgs,
                               ResourceState::IndirectArg, "GpuCull_Args", failed);
    view.compacted1.Ensure(device, static_cast<uint64_t>(perObjectCount) * sizeof(PerObjectConstants),
                                     sizeof(PerObjectConstants), BufferType::Structured, rw, ResourceState::ShaderRead,
                                     "GpuCull_Compacted1", failed);
    view.compacted2.Ensure(device, static_cast<uint64_t>(perObjectCount) * sizeof(PerObjectConstants),
                                     sizeof(PerObjectConstants), BufferType::Structured, rw, ResourceState::ShaderRead,
                                     "GpuCull_Compacted2", failed);
    const bool visibilityRemade =
        view.visibility.Ensure(device, static_cast<uint64_t>(slotCapacity) * sizeof(uint32_t), sizeof(uint32_t),
                               BufferType::Structured, rw, ResourceState::ShaderRead, "GpuCull_Visibility", failed);
    bool stateRemade = false;
    for (GrowBuffer& s : view.state)
        stateRemade |= s.Ensure(device, static_cast<uint64_t>(instanceCount) * sizeof(uint32_t), sizeof(uint32_t),
                                BufferType::Structured, rw, ResourceState::ShaderRead, "GpuCull_State", failed);
    view.counters.Ensure(device, kCounterCount * sizeof(uint32_t), sizeof(uint32_t), BufferType::Structured,
                         rw | ResourceUsage::CopySource, ResourceState::ShaderRead, "GpuCull_Counters", failed);
    if (failed)
    {
        view.Release(&device);
        return false;
    }
    // A new visibility or state buffer has no history.
    reset = reset || visibilityRemade || stateRemade;

    // The update writes visibility only for the slots of the previous candidate
    // list; any other slot holds an older value or none: such instances are
    // marked new and go to phase 2.
    if (!reset)
    {
        view.inPrev.assign(slotCapacity, 0u);
        for (uint32_t s : view.prevSlots)
            if (s < view.inPrev.size())
                view.inPrev[s] = 1u;
        for (GpuCullInstance& inst : view.cpuInstances)
            if (!view.inPrev[inst.slot])
                inst.itemFlags |= 2u;
    }
    view.prevSlots.clear();
    view.prevSlots.reserve(instanceCount);
    for (const GpuCullInstance& inst : view.cpuInstances)
        view.prevSlots.push_back(inst.slot);

    // Upload the frame's lists and constants.
    const auto upload = [&device](FrameRingBuffer& ring, const void* data, uint64_t size, uint32_t stride,
                                  BufferType type, ResourceUsage usage, ResourceState state, const char* name) {
        BufferDesc desc{};
        desc.byteSize = GpuCullBufferBytes(size, stride);
        desc.stride = stride;
        desc.type = type;
        desc.usage = usage | ResourceUsage::CopyDest;
        desc.access = MemoryAccess::CpuWrite;
        desc.initialState = state;
        desc.debugName = name;
        const BufferHandle h = ring.Next(device, desc);
        if (h.IsValid())
            device.UploadBufferData(h, data, size);
        return h;
    };
    const BufferHandle prevInstances = view.hasPrev ? view.instancesBuffer : BufferHandle::Invalid();
    const uint32_t prevInstanceCount = view.hasPrev ? view.instanceCount : 0u;
    view.instancesBuffer = upload(view.instances, view.cpuInstances.data(), instanceCount * sizeof(GpuCullInstance),
                                  sizeof(GpuCullInstance), BufferType::Structured, ResourceUsage::ShaderResource,
                                  ResourceState::ShaderRead, "GpuCull_Instances");
    view.itemsBuffer = upload(view.items, view.cpuItems.data(), itemCount * sizeof(GpuCullItem), sizeof(GpuCullItem),
                              BufferType::Structured, ResourceUsage::ShaderResource, ResourceState::ShaderRead,
                              "GpuCull_Items");

    const std::shared_ptr<hiz::HiZPyramid> prevPyramid = m_hiz ? m_hiz->FindPyramid(in.viewKey) : nullptr;
    const bool prevPyramidUsable = !reset && prevPyramid && prevPyramid->valid &&
                                   prevPyramid->layout.depthWidth == view.depthWidth &&
                                   prevPyramid->layout.depthHeight == view.depthHeight;
    // Freeze keeps the last visibility. A reset has none to keep: that frame (and
    // the update right after it) runs unfrozen, or every instance would vanish.
    const GpuCullFreeze frozen = GpuCullDecideFreeze(m_settings->occlusionFreeze.load(std::memory_order_relaxed), reset,
                                                     view.frozenValid, prevInstances.IsValid() && prevInstanceCount > 0u);
    const bool freeze = frozen.freeze;
    const bool runUpdate = frozen.runUpdate;
    view.frozenValid = frozen.frozenValid;
    view.frozenThisFrame = freeze;

    CullConstants c{};
    std::memcpy(c.viewProj, in.viewProj, sizeof(c.viewProj));
    std::memcpy(c.prevViewProj, view.viewProj, sizeof(c.prevViewProj));
    c.counts[0] = instanceCount;
    c.counts[1] = itemCount;
    c.counts[2] = prevInstanceCount;
    c.counts[3] = (prevPyramidUsable ? kFlagPrevPyramid : 0u) | (freeze ? kFlagFreeze : 0u) | (reset ? kFlagReset : 0u);
    c.depthSize[0] = static_cast<float>(in.depthWidth);
    c.depthSize[1] = static_cast<float>(in.depthHeight);
    c.depthSize[2] = static_cast<float>(view.depthWidth);
    c.depthSize[3] = static_cast<float>(view.depthHeight);
    c.layout = hiz::MakeHiZLayoutConstants(hiz::ComputeHiZLayout(in.depthWidth, in.depthHeight));
    if (prevPyramidUsable)
        c.prevLayout = hiz::MakeHiZLayoutConstants(prevPyramid->layout);
    BufferDesc cbDesc{};
    cbDesc.byteSize = (sizeof(CullConstants) + kConstantBufferAlignment - 1u) / kConstantBufferAlignment *
                      kConstantBufferAlignment;
    cbDesc.type = BufferType::Constant;
    cbDesc.usage = ResourceUsage::ConstantBuffer | ResourceUsage::CopyDest;
    cbDesc.access = MemoryAccess::CpuWrite;
    cbDesc.initialState = ResourceState::ConstantBuffer;
    cbDesc.debugName = "GpuCull_Constants";
    view.constantsBuffer = view.constants.Next(device, cbDesc);
    if (!view.instancesBuffer.IsValid() || !view.itemsBuffer.IsValid() || !view.constantsBuffer.IsValid())
        return false;
    device.UploadBufferData(view.constantsBuffer, &c, sizeof(c));

    if (!hiz::EnsureHiZPyramid(device, view.pyramid, in.depthWidth, in.depthHeight))
        return false;

    // Counters of an earlier frame (the copy kReadbackCopies frames back is done).
    ReadCounters(device, view, device.GetGpuTimestampFrameId());

    const uint32_t cur = view.hasPrev && !reset ? 1u - view.stateIndex : view.stateIndex;
    const BufferHandle prevState = view.state[1u - cur].handle;

    // Dispatches.
    cmd.TransitionResource(view.args.handle, ResourceState::IndirectArg, ResourceState::UnorderedAccess);
    for (GrowBuffer* b : { &view.compacted1, &view.compacted2, &view.visibility, &view.state[cur], &view.counters })
        cmd.TransitionResource(b->handle, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
    // The passes before read the compacted instances in the vertex shader
    // (BufSRVSlots::ObjectConstants); D3D11 would drop that binding itself, with a
    // hazard warning, as soon as they are bound as UAV here.
    cmd.SetShaderResource(BufSRVSlots::ObjectConstants, BufferHandle::Invalid(), ShaderStageMask::Vertex);
    const auto bindAll = [&](PipelineHandle pipeline) {
        cmd.SetPipeline(pipeline);
        cmd.SetConstantBuffer(CBSlots::PerPass, view.constantsBuffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvPrevState, prevState, ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvInstances, view.instancesBuffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvItems, view.itemsBuffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvPerObject, in.perObjectStructured, ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvPrevInstances, prevInstances.IsValid() ? prevInstances : view.instancesBuffer,
                              ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvPyramid, view.pyramid.buffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvPrevPyramid, prevPyramidUsable ? prevPyramid->buffer : view.pyramid.buffer,
                              ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kUavArgs, view.args.handle, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kUavCompacted1, view.compacted1.handle, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kUavCompacted2, view.compacted2.handle, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kUavVisibility, view.visibility.handle, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kUavState, view.state[cur].handle, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kUavCounters, view.counters.handle, ShaderStageMask::Compute);
    };
    if (runUpdate)
    {
        bindAll(m_gpu->pipelines[1]);
        cmd.Dispatch(Groups(prevInstanceCount), 1u, 1u);
    }
    bindAll(m_gpu->pipelines[0]);
    cmd.Dispatch(Groups(itemCount), 1u, 1u);
    bindAll(m_gpu->pipelines[2]);
    cmd.Dispatch(Groups(instanceCount), 1u, 1u);
    for (uint32_t s = kSrvPrevState; s <= kSrvPrevPyramid; ++s)
        cmd.SetShaderResource(s, BufferHandle::Invalid(), ShaderStageMask::Compute);
    for (uint32_t u = kUavArgs; u <= kUavCounters; ++u)
        cmd.SetUnorderedAccess(u, BufferHandle::Invalid(), ShaderStageMask::Compute);
    // Second stage: the meshlets of the items drawn in phase 1 (args still writable).
    view.itemCount = itemCount;
    RecordMeshletPhase1(device, cmd, view, in);
    if (m_settings)
    {
        uint64_t bytes = 0u;
        for (const auto& pair : m_views)
            if (pair.second)
            {
                for (const auto& buffer : pair.second->meshlet.indicesA) bytes += buffer.byteSize;
                for (const auto& buffer : pair.second->meshlet.indicesB) bytes += buffer.byteSize;
            }
        m_settings->meshletIndexBytes.store(bytes, std::memory_order_relaxed);
    }
    cmd.TransitionResource(view.args.handle, ResourceState::UnorderedAccess, ResourceState::IndirectArg);
    for (GrowBuffer* b : { &view.compacted1, &view.compacted2, &view.visibility, &view.state[cur], &view.counters })
        cmd.TransitionResource(b->handle, ResourceState::UnorderedAccess, ResourceState::ShaderRead);

    // This frame becomes the previous one.
    view.prevInstances = prevInstances;
    view.prevInstanceCount = prevInstanceCount;
    view.stateIndex = cur;
    view.instanceCount = instanceCount;
    view.itemCount = itemCount;
    view.cullable = in.cullable;
    view.perObject = in.perObjectStructured;
    std::memcpy(view.viewProj, in.viewProj, sizeof(view.viewProj));
    std::memcpy(view.cameraPosition, in.cameraPosition, sizeof(view.cameraPosition));
    std::memcpy(view.cameraForward, in.cameraForward, sizeof(view.cameraForward));
    view.depthWidth = in.depthWidth;
    view.depthHeight = in.depthHeight;
    view.resetGeneration = generation;
    view.frame = frame;
    view.hasPrev = true;
    view.prepared = true;
    return true;
}

void GpuOcclusion::RecordPhase2(IDevice& device, ICommandList& cmd, uint64_t viewKey, TextureHandle depth,
                                uint32_t samples)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_views.find(viewKey);
    if (it == m_views.end() || !it->second || !it->second->prepared || !m_hiz)
        return;
    View& view = *it->second;
    const uint32_t cur = view.stateIndex;
    const bool pyramidOk = depth.IsValid() &&
        hiz::RecordHiZBuild(device, cmd, m_hiz->gpu, view.pyramid, depth, view.depthWidth, view.depthHeight,
                            std::max(samples, 1u));
    if (!pyramidOk)
    {
        // Without phase 2 instances would be lost: the late prepass and the
        // opaque pass draw directly (the prepass of phase 1 lacks them, the opaque
        // pass still draws them with the depth test).
        view.prepared = false;
        return;
    }

    cmd.TransitionResource(view.args.handle, ResourceState::IndirectArg, ResourceState::UnorderedAccess);
    for (GrowBuffer* b : { &view.compacted1, &view.compacted2, &view.visibility, &view.state[cur], &view.counters })
        cmd.TransitionResource(b->handle, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
    const BufferHandle prevState = view.state[1u - cur].handle;
    // The passes before read the compacted instances in the vertex shader
    // (BufSRVSlots::ObjectConstants); D3D11 would drop that binding itself, with a
    // hazard warning, as soon as they are bound as UAV here.
    cmd.SetShaderResource(BufSRVSlots::ObjectConstants, BufferHandle::Invalid(), ShaderStageMask::Vertex);
    const auto bindAll = [&](PipelineHandle pipeline) {
        cmd.SetPipeline(pipeline);
        cmd.SetConstantBuffer(CBSlots::PerPass, view.constantsBuffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvPrevState, prevState, ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvInstances, view.instancesBuffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvItems, view.itemsBuffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvPerObject, view.perObject, ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvPrevInstances, view.instancesBuffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvPyramid, view.pyramid.buffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kSrvPrevPyramid, view.pyramid.buffer, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kUavArgs, view.args.handle, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kUavCompacted1, view.compacted1.handle, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kUavCompacted2, view.compacted2.handle, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kUavVisibility, view.visibility.handle, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kUavState, view.state[cur].handle, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kUavCounters, view.counters.handle, ShaderStageMask::Compute);
    };
    bindAll(m_gpu->pipelines[3]);
    cmd.Dispatch(Groups(view.instanceCount), 1u, 1u);
    bindAll(m_gpu->pipelines[4]);
    cmd.Dispatch(Groups(view.instanceCount), 1u, 1u);
    for (uint32_t s = kSrvPrevState; s <= kSrvPrevPyramid; ++s)
        cmd.SetShaderResource(s, BufferHandle::Invalid(), ShaderStageMask::Compute);
    for (uint32_t u = kUavArgs; u <= kUavCounters; ++u)
        cmd.SetUnorderedAccess(u, BufferHandle::Invalid(), ShaderStageMask::Compute);
    // Second stage: the meshlets of every item drawn, against the new pyramid.
    RecordMeshletPhase2(cmd, view);
    cmd.TransitionResource(view.args.handle, ResourceState::UnorderedAccess, ResourceState::IndirectArg);
    for (GrowBuffer* b : { &view.compacted1, &view.compacted2, &view.visibility, &view.state[cur] })
        cmd.TransitionResource(b->handle, ResourceState::UnorderedAccess, ResourceState::ShaderRead);

    // Counters for the overlay, read kReadbackCopies frames later.
    const uint32_t slot = view.readbackIndex;
    view.readbackIndex = (view.readbackIndex + 1u) % kReadbackCopies;
    if (!view.readback[slot].IsValid())
    {
        BufferDesc desc{};
        desc.byteSize = kCounterCount * sizeof(uint32_t);
        desc.stride = sizeof(uint32_t);
        desc.type = BufferType::Structured;
        desc.usage = ResourceUsage::CopyDest;
        desc.access = MemoryAccess::CpuRead;
        desc.initialState = ResourceState::CopyDest;
        desc.debugName = "GpuCull_Readback";
        view.readback[slot] = device.CreateBuffer(desc);
    }
    if (view.readback[slot].IsValid())
    {
        cmd.TransitionResource(view.counters.handle, ResourceState::UnorderedAccess, ResourceState::CopySource);
        cmd.CopyBuffer(view.readback[slot], 0u, view.counters.handle, 0u, kCounterCount * sizeof(uint32_t));
        cmd.TransitionResource(view.counters.handle, ResourceState::CopySource, ResourceState::ShaderRead);
        view.readbackWritten[slot] = true;
        view.readbackMeshlets[slot] = view.meshlet.active && view.meshlet.stats;
        if (m_settings)
            view.readbackFallbacks[slot] = m_settings->meshShaderFallbacks.load(std::memory_order_relaxed);
        view.readbackFrame[slot] = device.GetGpuTimestampFrameId();
    }
    else
    {
        cmd.TransitionResource(view.counters.handle, ResourceState::UnorderedAccess, ResourceState::ShaderRead);
    }
}

void GpuOcclusion::RecordMeshletPhase1(IDevice& device, ICommandList& cmd, View& view, const FrameInput& in)
{
#ifdef KROM_NO_MESHLET_CULLING
    return;
#else
    MeshletViewState& ms = view.meshlet;
    ms.active = false;
    ms.itemJobs.clear();
    ms.meshDraws.clear();
    ms.computeJobs = 0u;
    const bool storeStats = m_settings != nullptr;
    const std::vector<DrawItem>& items = in.opaque->items;
    if (in.meshlets.empty())
    {
        // Meshlet culling off (or not possible here): its buffers go now, also when
        // the frame graph is not rebuilt for the switch (the device keeps them
        // until the frames in flight are done).
        ms.Release(&device);
        return;
    }
    if (in.meshlets.size() != items.size())
        return;

    // Jobs: cullable items with one instance and meshlet data that matches the
    // submesh (at most its triangles; the range holds them all).
    const FrameInput::MeshletPool& pool = in.meshletPool;
    if (!pool.meshlets.IsValid() || !pool.bounds.IsValid() || !pool.vertices.IsValid() || !pool.triangles.IsValid())
        return;
    // One dispatch: the plan also keeps its threads (the meshlets of all jobs)
    // within the group limit.
    const MeshletPath mode = m_settings ? m_settings->meshletPath.load(std::memory_order_relaxed) : MeshletPath::Auto;
    const uint32_t maxGroups = device.MaxMeshTaskGroups();
    const auto drawShader = [&](uint32_t slot) {
        static constexpr const char* names[] = { "KROM_DRAW_TASK", "KROM_DRAW_PBR", "KROM_DRAW_LIT", "KROM_DRAW_UNLIT" };
        if (!m_gpu->drawAttempted[slot])
        {
            m_gpu->drawAttempted[slot] = true;
            m_gpu->drawShaders[slot] = CompileCull(device, names[slot], names[slot], "meshlet_draw.hlsl",
                slot == 0u ? assets::ShaderStage::Task : assets::ShaderStage::Mesh);
        }
        return m_gpu->drawShaders[slot];
    };
    uint32_t meshCount = 0u;
    std::vector<uint32_t> capacities(items.size(), 0u);
    std::vector<uint32_t> threads(items.size(), 0u);
    for (size_t i = 0u; i < items.size(); ++i)
    {
        const FrameInput::MeshletSource& src = in.meshlets[i];
        const DrawItem& item = items[i];
        if (!in.cullable[i] || item.instanceCount != 1u || src.meshletCount == 0u || src.triangleCount == 0u ||
            src.triangleCount > item.gpuIndexCount / 3u)
            continue;
        const auto tasks = std::max({src.meshletCount, src.fine.count, src.coarse.count});
        const uint32_t groups = MeshDrawGroups(mode, tasks, maxGroups);
        if (groups && src.meshVariant > 0u && src.meshVariant < m_gpu->drawShaders.size())
        {
            const MeshShaderPair pair{ drawShader(0u), drawShader(src.meshVariant) };
            if (pair.task.IsValid() && pair.mesh.IsValid())
            {
                if (ms.meshDraws.empty())
                    ms.meshDraws.resize(items.size());
                ms.meshDraws[i] = { pair, 0u, groups };
                ++meshCount;
                continue;
            }
        }
        capacities[i] = src.triangleCount * 3u;
        threads[i] = src.meshletCount;
    }
    const uint64_t budget = std::min(in.meshletIndexBudget, device.GetMaxShaderBufferBytes() / sizeof(uint32_t));
    const MeshletRangePlan plan = PlanMeshletRanges(capacities, budget, &threads);
    if (storeStats)
        m_settings->meshletOverBudget.store(plan.overBudget, std::memory_order_relaxed);
    if (!plan.placed)
    {
        for (auto& index : ms.indicesA) index.Release(&device);
        for (auto& index : ms.indicesB) index.Release(&device);
        if (!meshCount)
            return;
    }

    const uint32_t copy = static_cast<uint32_t>(device.GetGpuTimestampFrameId() % kMeshletIndexCopies);
    bool failed = plan.placed && !EnsureMeshletGpu(device);
    if (plan.placed && !failed)
    {
        const auto usage = ResourceUsage::IndexBuffer | ResourceUsage::UnorderedAccess;
        const uint64_t bytes = plan.totalIndices * sizeof(uint32_t);
        const uint64_t cap = budget * sizeof(uint32_t);
        ms.indicesA[copy].Ensure(device, bytes, sizeof(uint32_t), BufferType::Raw, usage,
                                 ResourceState::IndexBuffer, "MeshletCull_IndicesA", failed, cap);
        if (!failed)
            ms.indicesB[copy].Ensure(device, bytes, sizeof(uint32_t), BufferType::Raw, usage,
                                     ResourceState::IndexBuffer, "MeshletCull_IndicesB", failed, cap);
    }
    if (failed)
    {
        // Keep mesh jobs. All other items retain their original indirect records.
        ms.indicesA[copy].Release(&device);
        ms.indicesB[copy].Release(&device);
        if (storeStats)
            m_settings->meshletOverBudget.store(plan.overBudget + plan.placed, std::memory_order_relaxed);
        if (!meshCount)
            return;
    }

    ms.cpuJobs.clear();
    ms.pool = pool;
    ms.threads = 0u;
    // Frozen: the camera of the last unfrozen frame (planes and cone, no Hi-Z).
    if (!view.frozenThisFrame)
    {
        std::memcpy(view.meshletViewProj, in.viewProj, sizeof(view.meshletViewProj));
        std::memcpy(view.meshletCamera, in.cameraPosition, sizeof(view.meshletCamera));
        std::memcpy(view.meshletForward, in.cameraForward, sizeof(view.meshletForward));
    }
    const float* cullViewProj = view.meshletViewProj;
    // The cone test runs in object space: the camera per object, for an orthographic
    // view the direction of the rays instead of a position.
    MeshletCullView coneView{};
    coneView.cameraPosition[0] = view.meshletCamera[0];
    coneView.cameraPosition[1] = view.meshletCamera[1];
    coneView.cameraPosition[2] = view.meshletCamera[2];
    coneView.projection = MeshletClassifyProjection(cullViewProj, view.meshletForward, coneView.viewDirection);
    for (size_t i = 0u; i < items.size(); ++i)
    {
        if (failed || plan.firstIndex[i] == kMeshletNoRange)
            continue;
        const FrameInput::MeshletSource& src = in.meshlets[i];
        MeshletCullJob job{};
        job.itemIndex = static_cast<uint32_t>(i);
        job.firstIndex = plan.firstIndex[i];
        job.capacity = capacities[i];
        job.meshletCount = src.meshletCount;
        job.firstThread = ms.threads;
        job.meshletFirst = src.meshletFirst;
        job.vertexFirst = src.vertexFirst;
        job.triangleByteOffset = src.triangleByteOffset;
        (void)MeshletJobSetObject(job, src.world, src.coneAllowed, coneView);
        ms.threads += src.meshletCount;
        ms.cpuJobs.push_back(job);
    }
    // Only the prefix is visible to compute. Mesh draws index the suffix
    // directly and retain the original indirect records for a pipeline failure.
    const uint32_t jobCount = static_cast<uint32_t>(ms.cpuJobs.size());
    ms.computeJobs = jobCount;
    for (size_t i = 0; i < ms.meshDraws.size(); ++i)
    {
        MeshDraw& draw = ms.meshDraws[i];
        if (!draw.groups)
            continue;
        const auto& src = in.meshlets[i];
        MeshletCullJob job{};
        job.itemIndex = static_cast<uint32_t>(i);
        job.meshletCount = src.meshletCount;
        job.meshletFirst = src.meshletFirst;
        job.vertexFirst = src.vertexFirst;
        job.triangleByteOffset = src.triangleByteOffset;
        job.firstIndex = src.uvOffset;
        job.capacity = items[i].gpuVertexStride;
        (void)MeshletJobSetObject(job, src.world, src.coneAllowed, coneView);
        if (src.coarse.count)
        {
            // Use the reserved lanes of the existing 128-byte job. Counts
            // are bounded to 24 bits by the meshlet pool, exact in a float.
            job.meshletFirst = src.fine.meshletFirst;
            job.vertexFirst = src.fine.vertexFirst;
            job.triangleByteOffset = src.fine.triangleByteOffset;
            job.meshletCount = src.fine.count;
            job.pad[0] = src.coarse.meshletFirst;
            job.pad[1] = src.coarse.vertexFirst;
            job.pad[2] = src.coarse.triangleByteOffset;
            job.scale[1] = static_cast<float>(src.coarse.count);
            job.scale[2] = src.coarseError;
            job.scale[3] = items[i].lodTolerance;
        }
        draw.job = static_cast<uint32_t>(ms.cpuJobs.size());
        ms.cpuJobs.push_back(job);
    }
    const uint32_t totalJobs = jobCount + meshCount;

    // Upload the jobs (with their object data) and the view.
    BufferDesc jobsDesc{};
    jobsDesc.byteSize = GpuCullBufferBytes(totalJobs * sizeof(MeshletCullJob), sizeof(MeshletCullJob));
    if (jobsDesc.byteSize > device.GetMaxShaderBufferBytes())
        return;
    jobsDesc.stride = sizeof(MeshletCullJob);
    jobsDesc.type = BufferType::Structured;
    jobsDesc.usage = ResourceUsage::ShaderResource | ResourceUsage::CopyDest;
    jobsDesc.access = MemoryAccess::CpuWrite;
    jobsDesc.initialState = ResourceState::ShaderRead;
    jobsDesc.debugName = "MeshletCull_Jobs";
    ms.jobsBuffer = ms.jobs.Next(device, jobsDesc);
    const bool uploaded = ms.jobsBuffer.IsValid();

    BufferDesc cbDesc{};
    cbDesc.type = BufferType::Constant;
    cbDesc.usage = ResourceUsage::ConstantBuffer | ResourceUsage::CopyDest;
    cbDesc.access = MemoryAccess::CpuWrite;
    cbDesc.initialState = ResourceState::ConstantBuffer;

    MeshletCullViewConstants vc{};
    std::memcpy(vc.viewProj, in.viewProj, sizeof(vc.viewProj));   // Hi-Z: this frame's depth
    MeshletFrustumPlanes(cullViewProj, vc.planes);
    vc.cameraPosition[0] = view.meshletCamera[0];
    vc.cameraPosition[1] = view.meshletCamera[1];
    vc.cameraPosition[2] = view.meshletCamera[2];
    // The task path keeps its draw shaders read-only. Count the same
    // survivors separately only for the overlay or a diagnostic request.
    if (in.meshletStats && meshCount && !m_gpu->drawStatsAttempted)
    {
        m_gpu->drawStatsAttempted = true;
        m_gpu->drawStatsShader = CompileCull(device, "KROM_MESHLET_DRAW_STATS", "MeshletDrawStats", "meshlet_cull.hlsl");
        m_gpu->drawStatsPipeline = MakePipeline(device, m_gpu->drawStatsShader, "MeshletDrawStats");
    }
    ms.stats = in.meshletStats && (!meshCount || m_gpu->drawStatsPipeline.IsValid());
    vc.counts[0] = jobCount;
    vc.counts[1] = view.itemCount;
    vc.counts[2] = (ms.stats ? kMeshletViewStats : 0u) | (view.frozenThisFrame ? kMeshletViewNoHiZ : 0u);
    vc.counts[3] = ms.threads;
    vc.depthSize[0] = static_cast<float>(in.depthWidth);
    vc.depthSize[1] = static_cast<float>(in.depthHeight);
    // One group per task job, including when a second dispatch row is needed.
    vc.depthSize[2] = static_cast<float>(meshCount);
    vc.layout = hiz::MakeHiZLayoutConstants(hiz::ComputeHiZLayout(in.depthWidth, in.depthHeight));
    cbDesc.byteSize = (sizeof(MeshletCullViewConstants) + kConstantBufferAlignment - 1u) / kConstantBufferAlignment *
                      kConstantBufferAlignment;
    cbDesc.debugName = "MeshletCull_View";
    ms.viewBuffer = uploaded ? ms.viewConstants.Next(device, cbDesc) : BufferHandle::Invalid();
    if (!ms.viewBuffer.IsValid())
        return;
    device.UploadBufferData(ms.jobsBuffer, ms.cpuJobs.data(), totalJobs * sizeof(MeshletCullJob));
    device.UploadBufferData(ms.viewBuffer, &vc, sizeof(vc));

    ms.a = jobCount ? ms.indicesA[copy].handle : BufferHandle::Invalid();
    ms.b = jobCount ? ms.indicesB[copy].handle : BufferHandle::Invalid();
    ms.itemJobs.assign(items.size(), 0u);
    for (uint32_t i = 0; i < jobCount; ++i)
        ms.itemJobs[ms.cpuJobs[i].itemIndex] = 1u;
    ms.active = true;
    ms.activeFrame = device.GetGpuTimestampFrameId();
    if (storeStats)
    {
        m_settings->meshletItems.store(totalJobs, std::memory_order_relaxed);
        m_settings->meshShaderItems.store(meshCount, std::memory_order_relaxed);
    }
    const uint32_t paths = (meshCount ? 1u : 0u) | (jobCount ? 2u : 0u) |
        (failed || plan.overBudget ? 4u : 0u) | (static_cast<uint32_t>(mode) << 3u);
    if (ms.loggedPaths != paths)
    {
        ms.loggedPaths = paths;
        Debug::Log("Meshlets: %u mesh, %u compute, %u over budget. Indexed reason: %s",
            meshCount, jobCount, plan.overBudget, failed ? "allocation" : !maxGroups ? "device" :
            mode == MeshletPath::Compute ? "forced compute" : jobCount ? "material/layout/limits or shader" : "none");
    }
    if (!jobCount)
        return;

    // Dispatches: init over the jobs, phase 1 per job, clamp.
    // An earlier pass may still have a cull index buffer bound for input (D3D11
    // keeps that across frames); it is written here.
    cmd.SetIndexBuffer(BufferHandle::Invalid());
    cmd.TransitionResource(ms.a, ResourceState::IndexBuffer, ResourceState::UnorderedAccess);
    const auto bindView = [&](PipelineHandle pipeline, BufferHandle indices) {
        cmd.SetPipeline(pipeline);
        cmd.SetConstantBuffer(kMeshletCbView, ms.viewBuffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kMeshletSrvJobs, ms.jobsBuffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kMeshletSrvPyramid, view.pyramid.buffer, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kMeshletUavArgs, view.args.handle, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kMeshletUavIndices, indices, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kMeshletUavCounters, view.counters.handle, ShaderStageMask::Compute);
    };
    bindView(m_gpu->meshletPipelines[kMeshletInit], ms.a);
    cmd.Dispatch(Groups(jobCount), 1u, 1u);
    bindView(m_gpu->meshletPipelines[kMeshletPhase1], ms.a);
    RecordMeshletJobs(cmd, ms);
    bindView(m_gpu->meshletPipelines[kMeshletFinish1], ms.a);
    cmd.Dispatch(Groups(jobCount), 1u, 1u);
    UnbindMeshlet(cmd);
    cmd.TransitionResource(ms.a, ResourceState::UnorderedAccess, ResourceState::IndexBuffer);

#endif
}

void GpuOcclusion::RecordMeshletPhase2(ICommandList& cmd, View& view)
{
#ifdef KROM_NO_MESHLET_CULLING
    return;
#else
    MeshletViewState& ms = view.meshlet;
    if (!ms.active)
        return;
    const uint32_t jobCount = ms.computeJobs;
    const uint32_t meshCount = static_cast<uint32_t>(ms.cpuJobs.size()) - jobCount;
    if (ms.stats && meshCount)
    {
        cmd.SetPipeline(m_gpu->drawStatsPipeline);
        cmd.SetConstantBuffer(kMeshletCbView, ms.viewBuffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kMeshletSrvJobs, ms.jobsBuffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kMeshletSrvPyramid, view.pyramid.buffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kMeshletSrvMeshlets, ms.pool.meshlets, ShaderStageMask::Compute);
        cmd.SetShaderResource(kMeshletSrvBounds, ms.pool.bounds, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kMeshletUavArgs, view.args.handle, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kMeshletUavCounters, view.counters.handle, ShaderStageMask::Compute);
        cmd.Dispatch(std::min(meshCount, 65535u), (meshCount + 65534u) / 65535u, 1u);
        UnbindMeshlet(cmd);
    }
    if (!jobCount)
        return;
    // An earlier pass may still have a cull index buffer bound for input (D3D11
    // keeps that across frames); it is written here.
    cmd.SetIndexBuffer(BufferHandle::Invalid());
    cmd.TransitionResource(ms.b, ResourceState::IndexBuffer, ResourceState::UnorderedAccess);
    const auto bindView = [&](PipelineHandle pipeline) {
        cmd.SetPipeline(pipeline);
        cmd.SetConstantBuffer(kMeshletCbView, ms.viewBuffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kMeshletSrvJobs, ms.jobsBuffer, ShaderStageMask::Compute);
        cmd.SetShaderResource(kMeshletSrvPyramid, view.pyramid.buffer, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kMeshletUavArgs, view.args.handle, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kMeshletUavIndices, ms.b, ShaderStageMask::Compute);
        cmd.SetUnorderedAccess(kMeshletUavCounters, view.counters.handle, ShaderStageMask::Compute);
    };
    bindView(m_gpu->meshletPipelines[kMeshletPhase2]);
    RecordMeshletJobs(cmd, ms);
    bindView(m_gpu->meshletPipelines[kMeshletFinish2]);
    cmd.Dispatch(Groups(jobCount), 1u, 1u);
    UnbindMeshlet(cmd);
    cmd.TransitionResource(ms.b, ResourceState::UnorderedAccess, ResourceState::IndexBuffer);
#endif
}

GpuOcclusion::DrawSource GpuOcclusion::ForPass(uint64_t viewKey, GpuCullPass pass)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    DrawSource source{};
    const auto it = m_views.find(viewKey);
    if (it == m_views.end() || !it->second || !it->second->prepared)
        return source;
    View& view = *it->second;
    const uint32_t region = pass == GpuCullPass::Phase1 ? 0u : pass == GpuCullPass::Phase2 ? 1u : 2u;
    source.active = true;
    source.args = view.args.handle;
    source.argsOffset = static_cast<uint64_t>(region) * view.itemCount * sizeof(DrawIndexedIndirectArgs);
    source.perObject = pass == GpuCullPass::Phase2 ? view.compacted2.handle : view.compacted1.handle;
    source.cullable = &view.cullable;
    if (view.meshlet.active && view.meshlet.itemJobs.size() == view.cullable.size())
    {
        source.meshletJobs = &view.meshlet.itemJobs;
        if (!view.meshlet.meshDraws.empty())
        {
            source.meshDraws = &view.meshlet.meshDraws;
            source.pool = view.meshlet.pool;
            source.jobs = view.meshlet.jobsBuffer;
            source.viewConstants = view.meshlet.viewBuffer;
            source.pyramid = view.pyramid.buffer;
            source.region = region;
        }
        source.meshletIndices = pass == GpuCullPass::Phase1 ? view.meshlet.a : view.meshlet.b;
    }
    return source;
}

void GpuOcclusion::Skip(uint64_t viewKey)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_settings)
    {
        m_settings->meshShaderItems.store(0u, std::memory_order_relaxed);
        m_settings->meshletItems.store(0u, std::memory_order_relaxed);
        m_settings->meshletStatsValid.store(false, std::memory_order_relaxed);
    }
    const auto it = m_views.find(viewKey);
    if (it != m_views.end() && it->second)
    {
        it->second->prepared = false;
        it->second->hasPrev = false;
        it->second->meshlet.active = false;
    }
}

void GpuOcclusion::ReleaseViews(IDevice* device)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& [key, view] : m_views)
        if (view)
            view->Release(device);
    m_views.clear();
    if (m_settings)
        m_settings->meshletIndexBytes.store(0u, std::memory_order_relaxed);
}

void GpuOcclusion::ReleaseUnused(IDevice& device)
{
    if (!m_settings)
        return;
    const bool occlusion = m_settings->occlusionCulling.load(std::memory_order_relaxed) &&
                           m_settings->meshletPath.load(std::memory_order_relaxed) != MeshletPath::Direct;
    const bool meshlets = occlusion && m_settings->meshletCulling.load(std::memory_order_relaxed);
    if (meshlets)
        return;
    const uint64_t frame = device.GetGpuTimestampFrameId();
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto it = m_views.begin(); it != m_views.end();)
    {
        View* view = it->second.get();
        if (!view)
        {
            it = m_views.erase(it);
            continue;
        }
        // A switch read between two views of one frame: what a view prepared with
        // it on is still drawn this frame.
        if (!occlusion && view->lastSeen != frame)
        {
            view->Release(&device);
            it = m_views.erase(it);
            continue;
        }
        if (view->meshlet.activeFrame != frame)
            view->meshlet.Release(&device);
        ++it;
    }
}

void GpuOcclusion::ReleaseMeshletBuffers(IDevice* device)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& [key, view] : m_views)
        if (view)
            view->meshlet.Release(device);
    if (m_settings)
        m_settings->meshletIndexBytes.store(0u, std::memory_order_relaxed);
}

void GpuOcclusion::Release(IDevice* device)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& [key, view] : m_views)
        if (view)
            view->Release(device);
    m_views.clear();
    if (device)
    {
        for (PipelineHandle& p : m_gpu->pipelines)
            if (p.IsValid())
                device->DestroyPipeline(p);
        for (ShaderHandle& s : m_gpu->shaders)
            if (s.IsValid())
                device->DestroyShader(s);
        for (PipelineHandle& p : m_gpu->meshletPipelines)
            if (p.IsValid())
                device->DestroyPipeline(p);
        if (m_gpu->drawStatsPipeline.IsValid())
            device->DestroyPipeline(m_gpu->drawStatsPipeline);
        if (m_gpu->drawStatsShader.IsValid())
            device->DestroyShader(m_gpu->drawStatsShader);
        for (ShaderHandle& s : m_gpu->drawShaders)
            if (s.IsValid())
                device->DestroyShader(s);
        for (ShaderHandle& s : m_gpu->meshletShaders)
            if (s.IsValid())
                device->DestroyShader(s);
    }
    *m_gpu = Gpu{};
}

} // namespace engine::renderer::addons::forward
