#pragma once
#include "renderer/IDevice.hpp"
#include "renderer/RendererTypes.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <string_view>
#include <cstdint>
#include <mutex>
#include <vector>

namespace engine::renderer::addons::forward {

// Switches of the GPU-driven draw path, shared with the owner (editor, app) like
// the tonemap settings and read every frame.
enum class MeshletPath : uint8_t { Auto, Mesh, Compute, Direct };

inline MeshletPath InitialMeshletPath() noexcept
{
#ifdef _MSC_VER
    char value[16]{};
    size_t size = 0;
    if (getenv_s(&size, value, sizeof(value), "KROM_MESHLET_PATH") != 0)
        return MeshletPath::Auto;
    const std::string_view mode(value);
#else
    const char* value = std::getenv("KROM_MESHLET_PATH");
    const std::string_view mode(value ? value : "");
#endif
    if (mode == "mesh") return MeshletPath::Mesh;
    if (mode == "compute") return MeshletPath::Compute;
    if (mode == "direct" || mode == "direkt") return MeshletPath::Direct;
    return MeshletPath::Auto;
}

struct GpuDrawSettings
{
    std::atomic<MeshletPath> meshletPath{ InitialMeshletPath() };
    // Debug: the opaque items of every view are drawn with DrawIndexedIndirect,
    // with arguments the CPU writes (the same values as the direct draw). Only
    // on devices that report SupportsDrawIndirect(); off by default.
    std::atomic<bool> indirectOpaque{ false };
    // Indirect draws issued so far (all views), for diagnosis.
    std::atomic<uint64_t> indirectDraws{ 0u };

    // GPU occlusion culling of the opaque objects of the main views
    // (GpuOcclusion.hpp); off here, the owner sets it from the project settings
    // (ProjectRenderSettings::occlusionCulling, on by default). Freeze keeps the visible set of the
    // moment (debug: fly around and see what was culled).
    std::atomic<bool> occlusionCulling{ false };
    std::atomic<bool> occlusionFreeze{ false };
    // Raised by the owner when the history must be dropped (scene load).
    std::atomic<uint64_t> occlusionResetGeneration{ 0u };
    // Counters of the last view culled, a few frames old.
    std::atomic<uint32_t> occlusionCandidates{ 0u };
    std::atomic<uint32_t> occlusionPhase1{ 0u };
    std::atomic<uint32_t> occlusionPhase2{ 0u };
    std::atomic<uint32_t> occlusionOccluded{ 0u };
    std::atomic<bool> occlusionStatsValid{ false };

    // Meshlet culling, the second stage of the occlusion culling (only with it):
    // opaque items with one instance whose submesh has meshlets are culled per
    // meshlet (frustum, back-facing cone, Hi-Z) and draw the surviving triangles
    // from a GPU-written index buffer. Off by default; off as well while the
    // meshlet debug view is shown and on devices without indirect draws.
    std::atomic<bool> meshletCulling{ false };
    // Indices per index buffer (there are two per frame in flight, 4 bytes each);
    // items past it draw as before.
    std::atomic<uint64_t> meshletIndexBudget{ 8ull * 1024ull * 1024ull };
    // Set by the owner while the numbers are shown: the shader counts only then.
    std::atomic<bool> meshletStatsWanted{ false };
    // Last view culled: items culled per meshlet and those over the budget (this
    // frame), meshlets and triangles of the opaque pass (a few frames old).
    std::atomic<uint32_t> meshletItems{ 0u };
    std::atomic<uint32_t> meshShaderItems{ 0u };
    std::atomic<uint64_t> meshletIndexBytes{ 0u };
    std::atomic<uint64_t> meshShaderDraws{ 0u };
    std::atomic<uint64_t> meshShaderFallbacks{ 0u };
    std::atomic<uint32_t> meshletOverBudget{ 0u };
    std::atomic<uint32_t> meshletTested{ 0u };
    std::atomic<uint32_t> meshletCulled{ 0u };
    std::atomic<uint32_t> meshletTrianglesTested{ 0u };
    std::atomic<uint32_t> meshletTrianglesDrawn{ 0u };
    std::atomic<bool> meshletStatsValid{ false };
};

// CPU-written argument buffers for indirect draws (GPU-only buffers updated by
// copy: D3D11 refuses dynamic indirect-argument buffers). Every Upload in a frame gets
// a buffer of its own (a host-visible buffer written twice in one frame would
// change what earlier recorded draws read), and each one is used again only
// kFramesInFlight frames later. Thread safe.
class IndirectArgsPool
{
public:
    static constexpr uint32_t kFramesInFlight = 3u;

    IndirectArgsPool() = default;
    IndirectArgsPool(const IndirectArgsPool&) = delete;
    IndirectArgsPool& operator=(const IndirectArgsPool&) = delete;
    ~IndirectArgsPool() = default;   // Release() with the device before it goes

    // A buffer of at least byteSize bytes holding the given arguments, or an
    // invalid handle (no data, or the buffer could not be created).
    BufferHandle Upload(IDevice& device, const void* data, size_t byteSize)
    {
        if (!data || byteSize == 0u)
            return BufferHandle::Invalid();
        std::lock_guard<std::mutex> lock(m_mutex);
        const uint64_t frame = device.GetGpuTimestampFrameId();
        if (frame != m_frame)
        {
            m_frame = frame;
            m_cursor = 0u;
        }
        if (m_cursor >= m_slots.size())
            m_slots.emplace_back();
        Slot& slot = m_slots[m_cursor++][frame % kFramesInFlight];
        if (!slot.handle.IsValid() || slot.byteSize < byteSize)
        {
            if (slot.handle.IsValid())
                device.DestroyBuffer(slot.handle);
            BufferDesc desc{};
            desc.byteSize = std::max<uint64_t>(byteSize, 256u);
            desc.type = BufferType::Raw;
            desc.usage = ResourceUsage::IndirectArgs | ResourceUsage::CopyDest;
            desc.access = MemoryAccess::GpuOnly;
            desc.initialState = ResourceState::IndirectArg;
            desc.debugName = "IndirectArgs_Cpu";
            slot.handle = device.CreateBuffer(desc);
            slot.byteSize = slot.handle.IsValid() ? desc.byteSize : 0u;
        }
        if (slot.handle.IsValid())
            device.UploadBufferData(slot.handle, data, byteSize);
        return slot.handle;
    }

    void Release(IDevice* device) noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& copies : m_slots)
            for (Slot& slot : copies)
            {
                if (device && slot.handle.IsValid())
                    device->DestroyBuffer(slot.handle);
                slot = {};
            }
        m_slots.clear();
        m_cursor = 0u;
    }

private:
    struct Slot
    {
        BufferHandle handle = BufferHandle::Invalid();
        uint64_t byteSize = 0u;
    };

    std::mutex m_mutex;
    std::vector<std::array<Slot, kFramesInFlight>> m_slots;
    uint64_t m_frame = ~0ull;
    size_t m_cursor = 0u;
};

} // namespace engine::renderer::addons::forward
