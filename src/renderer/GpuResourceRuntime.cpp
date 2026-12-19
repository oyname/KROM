#include "renderer/GpuResourceRuntime.hpp"
#include "core/Debug.hpp"
#include <algorithm>
#include <thread>
#include <cstring>
#include <cmath>

namespace engine::renderer {

// =============================================================================
// Vertex-Layout-Hilfsfunktionen
// =============================================================================

// Byte-Größe eines Format-Werts (nur Vertex-relevante Formate).
static uint32_t FormatByteSize(Format fmt) noexcept
{
    switch (fmt)
    {
    case Format::R8_UNORM:
    case Format::R8_SNORM:
    case Format::R8_UINT:
    case Format::R8_SINT:
        return 1u;

    case Format::RG8_UNORM:
    case Format::R16_FLOAT:
    case Format::R16_UINT:
    case Format::R16_SNORM:
        return 2u;

    case Format::RGBA8_UNORM:
    case Format::RGBA8_SNORM:
    case Format::BGRA8_UNORM:
    case Format::R32_FLOAT:
    case Format::R32_UINT:
    case Format::R32_SINT:
    case Format::RG16_FLOAT:
    case Format::RG16_UINT:
    case Format::RG16_SNORM:
    case Format::R11G11B10_FLOAT:
    case Format::RGB10A2_UNORM:
        return 4u;

    case Format::RG32_FLOAT:
    case Format::RG32_UINT:
    case Format::RGBA16_FLOAT:
    case Format::RGBA16_UINT:
    case Format::RGBA16_SNORM:
        return 8u;

    case Format::RGB32_FLOAT:
    case Format::RGB32_UINT:
        return 12u;

    case Format::RGBA32_FLOAT:
    case Format::RGBA32_UINT:
        return 16u;

    default:
        return 0u;
    }
}

uint32_t GpuResourceRuntime::ComputeVertexLayoutHash(const VertexLayout& layout) noexcept
{
    // FNV-1a-artiger Mix über alle Attribute und Bindings.
    // Reihenfolge der Attribute ist semantisch bedeutsam (Offsets können variieren).
    uint32_t h = 2166136261u;
    for (const auto& a : layout.attributes)
    {
        h ^= static_cast<uint32_t>(a.semantic); h *= 16777619u;
        h ^= static_cast<uint32_t>(a.format);   h *= 16777619u;
        h ^= a.binding;                          h *= 16777619u;
        h ^= a.offset;                           h *= 16777619u;
    }
    for (const auto& b : layout.bindings)
    {
        h ^= b.binding;                          h *= 16777619u;
        h ^= b.stride;                           h *= 16777619u;
        h ^= static_cast<uint32_t>(b.inputRate); h *= 16777619u;
    }
    return h;
}

// =============================================================================
// Kern-Impl: VB nach VertexLayout bauen
// =============================================================================

// Schreibt ein float-Array an dst, clampiert auf maxBytes.
static void WriteFloats(uint8_t* dst, const float* src, uint32_t count, uint32_t maxBytes) noexcept
{
    const uint32_t bytes = std::min(count * 4u, maxBytes);
    std::memcpy(dst, src, bytes);
}

static void WriteUInts(uint8_t* dst, const uint32_t* src, uint32_t count, uint32_t maxBytes) noexcept
{
    const uint32_t bytes = std::min(count * 4u, maxBytes);
    std::memcpy(dst, src, bytes);
}

// Baut den interleaved Vertex-Buffer gemäß layout aus den Submesh-Quelldaten.
// Gibt den Byte-Stride zurück (0 bei Fehler).
// missingChannels wird gesetzt wenn ein Attribut im Mesh fehlt (für Logging).
static bool HasVertexChannel(const assets::SubMeshData& sub,
                             VertexSemantic           semantic,
                             uint32_t                 vertexCount) noexcept
{
    const size_t vc = static_cast<size_t>(vertexCount);
    switch (semantic)
    {
    case VertexSemantic::Position:   return sub.positions.size()   >= vc * 3u;
    case VertexSemantic::Normal:     return sub.normals.size()     >= vc * 3u;
    case VertexSemantic::Tangent:    return sub.tangents.size()    >= vc * 4u;
    case VertexSemantic::TexCoord0:  return sub.uvs.size()         >= vc * 2u;
    case VertexSemantic::Color0:     return sub.colors.size()      >= vc * 4u;
    case VertexSemantic::BoneWeight:
    case VertexSemantic::BoneIndex:
        return sub.boneWeights.size() >= vc * 4u
            && sub.boneIndices.size() >= vc * 4u;
    default:                         return false;
    }
}

static VertexLayout BuildCanonicalMeshLayout(const assets::SubMeshData& sub,
                                             uint32_t                   vertexCount) noexcept
{
    VertexLayout layout;
    uint32_t offset = 0u;

    auto add = [&](VertexSemantic semantic, Format format, uint32_t sizeBytes)
    {
        layout.attributes.push_back({ semantic, format, 0u, offset });
        offset += sizeBytes;
    };

    if (!HasVertexChannel(sub, VertexSemantic::Position, vertexCount))
        return {};

    add(VertexSemantic::Position, Format::RGB32_FLOAT, 12u);
    if (HasVertexChannel(sub, VertexSemantic::Normal, vertexCount))
        add(VertexSemantic::Normal, Format::RGB32_FLOAT, 12u);
    if (HasVertexChannel(sub, VertexSemantic::Tangent, vertexCount))
        add(VertexSemantic::Tangent, Format::RGBA32_FLOAT, 16u);
    if (HasVertexChannel(sub, VertexSemantic::TexCoord0, vertexCount))
        add(VertexSemantic::TexCoord0, Format::RG32_FLOAT, 8u);
    if (HasVertexChannel(sub, VertexSemantic::Color0, vertexCount))
        add(VertexSemantic::Color0, Format::RGBA32_FLOAT, 16u);
    if (HasVertexChannel(sub, VertexSemantic::BoneWeight, vertexCount))
    {
        add(VertexSemantic::BoneWeight, Format::RGBA32_FLOAT, 16u);
        add(VertexSemantic::BoneIndex, Format::RGBA32_UINT, 16u);
    }

    layout.bindings = { { 0u, offset, VertexInputRate::PerVertex } };
    return layout;
}

static uint32_t BuildVertexBuffer(
    const assets::SubMeshData& sub,
    const VertexLayout&        layout,
    uint32_t                   vertexCount,
    std::vector<uint8_t>&      outVbData,
    uint32_t&                  outMissingChannelMask)
{
    outMissingChannelMask = 0u;

    // Stride aus VertexBinding für Binding 0 bestimmen.
    uint32_t stride = 0u;
    for (const auto& b : layout.bindings)
    {
        if (b.binding == 0u)
        {
            stride = b.stride;
            break;
        }
    }

    // Fallback: Stride aus Attributen ableiten (max(offset + size))
    if (stride == 0u)
    {
        for (const auto& a : layout.attributes)
        {
            if (a.binding != 0u) continue;
            const uint32_t end = a.offset + FormatByteSize(a.format);
            stride = std::max(stride, end);
        }
    }

    if (stride == 0u)
        return 0u;

    // Buffer initialisieren (nullbytes → korrekte Default-Werte für fehlende Kanäle)
    outVbData.assign(static_cast<size_t>(stride) * vertexCount, 0u);

    for (const auto& attr : layout.attributes)
    {
        if (attr.binding != 0u)
            continue; // nur Binding 0 unterstützt (Erweiterung für Multi-Stream ist möglich)

        const uint32_t attrBytes = FormatByteSize(attr.format);
        if (attrBytes == 0u)
            continue;

        // Überprüfung, ob der Kanal im Mesh vorhanden ist (einmal pro Attribut, vor dem Loop)
        bool hasChannel = false;
        switch (attr.semantic)
        {
        case VertexSemantic::Position:
            hasChannel = sub.positions.size() >= static_cast<size_t>(vertexCount) * 3u;
            break;
        case VertexSemantic::Normal:
            hasChannel = sub.normals.size() >= static_cast<size_t>(vertexCount) * 3u;
            break;
        case VertexSemantic::Tangent:
            hasChannel = sub.tangents.size() >= static_cast<size_t>(vertexCount) * 4u;
            break;
        case VertexSemantic::Bitangent:
            hasChannel = sub.tangents.size() >= static_cast<size_t>(vertexCount) * 4u
                      && sub.normals.size() >= static_cast<size_t>(vertexCount) * 3u;
            break;
        case VertexSemantic::TexCoord0:
        case VertexSemantic::TexCoord1:
            hasChannel = sub.uvs.size() >= static_cast<size_t>(vertexCount) * 2u;
            break;
        case VertexSemantic::Color0:
            hasChannel = sub.colors.size() >= static_cast<size_t>(vertexCount) * 4u;
            break;
        case VertexSemantic::BoneWeight:
            hasChannel = sub.boneWeights.size() >= static_cast<size_t>(vertexCount) * 4u;
            break;
        case VertexSemantic::BoneIndex:
            hasChannel = sub.boneIndices.size() >= static_cast<size_t>(vertexCount) * 4u;
            break;
        default:
            hasChannel = false;
            break;
        }

        if (!hasChannel)
            outMissingChannelMask |= (1u << static_cast<uint32_t>(attr.semantic));

        for (uint32_t v = 0u; v < vertexCount; ++v)
        {
            uint8_t* dst = outVbData.data() + static_cast<size_t>(v) * stride + attr.offset;

            switch (attr.semantic)
            {
            case VertexSemantic::Position:
                if (hasChannel)
                {
                    const float p[3] = {
                        sub.positions[v * 3u + 0u],
                        sub.positions[v * 3u + 1u],
                        sub.positions[v * 3u + 2u]
                    };
                    WriteFloats(dst, p, 3u, attrBytes);
                }
                // Kein Fallback: fehlende Position = Nullvektor (bereits null-initialisiert)
                break;

            case VertexSemantic::Normal:
                if (hasChannel)
                {
                    const float n[3] = {
                        sub.normals[v * 3u + 0u],
                        sub.normals[v * 3u + 1u],
                        sub.normals[v * 3u + 2u]
                    };
                    WriteFloats(dst, n, 3u, attrBytes);
                }
                else
                {
                    // Default: Weltup (0,1,0) — sinnvoller als Nullnormal
                    const float def[3] = { 0.f, 1.f, 0.f };
                    WriteFloats(dst, def, 3u, attrBytes);
                }
                break;

            case VertexSemantic::Tangent:
                if (hasChannel)
                {
                    const float t[4] = {
                        sub.tangents[v * 4u + 0u],
                        sub.tangents[v * 4u + 1u],
                        sub.tangents[v * 4u + 2u],
                        sub.tangents[v * 4u + 3u]
                    };
                    WriteFloats(dst, t, 4u, attrBytes);
                }
                else
                {
                    const float def[4] = { 1.f, 0.f, 0.f, 1.f };
                    WriteFloats(dst, def, 4u, attrBytes);
                }
                break;

            case VertexSemantic::Bitangent:
                if (hasChannel)
                {
                    const float n[3] = {
                        sub.normals[v * 3u + 0u],
                        sub.normals[v * 3u + 1u],
                        sub.normals[v * 3u + 2u]
                    };
                    const float t[4] = {
                        sub.tangents[v * 4u + 0u],
                        sub.tangents[v * 4u + 1u],
                        sub.tangents[v * 4u + 2u],
                        sub.tangents[v * 4u + 3u]
                    };

                    float nx = n[0], ny = n[1], nz = n[2];
                    float tx = t[0], ty = t[1], tz = t[2];
                    const float sign = t[3];

                    const float tDotN = tx * nx + ty * ny + tz * nz;
                    tx -= nx * tDotN;
                    ty -= ny * tDotN;
                    tz -= nz * tDotN;

                    const float tLenSq = tx * tx + ty * ty + tz * tz;
                    if (tLenSq > 1e-20f)
                    {
                        const float invTLen = 1.0f / std::sqrt(tLenSq);
                        tx *= invTLen; ty *= invTLen; tz *= invTLen;
                    }
                    else
                    {
                        tx = 1.f; ty = 0.f; tz = 0.f;
                    }

                    float bx = (ny * tz - nz * ty) * sign;
                    float by = (nz * tx - nx * tz) * sign;
                    float bz = (nx * ty - ny * tx) * sign;
                    const float bLenSq = bx * bx + by * by + bz * bz;
                    if (bLenSq > 1e-20f)
                    {
                        const float invBLen = 1.0f / std::sqrt(bLenSq);
                        bx *= invBLen; by *= invBLen; bz *= invBLen;
                    }
                    const float b[3] = { bx, by, bz };
                    WriteFloats(dst, b, 3u, attrBytes);
                }
                else
                {
                    const float def[3] = { 0.f, 0.f, 1.f };
                    WriteFloats(dst, def, 3u, attrBytes);
                }
                break;

            case VertexSemantic::TexCoord0:
            case VertexSemantic::TexCoord1:
                if (hasChannel)
                {
                    const float uv[2] = {
                        sub.uvs[v * 2u + 0u],
                        sub.uvs[v * 2u + 1u]
                    };
                    WriteFloats(dst, uv, 2u, attrBytes);
                }
                // Fehlend: (0,0) — bereits null-initialisiert
                break;

            case VertexSemantic::Color0:
                if (hasChannel)
                {
                    const float c[4] = {
                        sub.colors[v * 4u + 0u],
                        sub.colors[v * 4u + 1u],
                        sub.colors[v * 4u + 2u],
                        sub.colors[v * 4u + 3u]
                    };
                    WriteFloats(dst, c, 4u, attrBytes);
                }
                else
                {
                    // Default: Weiß, volle Deckkraft — sichtbares Signal dass Kanal fehlt
                    const float def[4] = { 1.f, 1.f, 1.f, 1.f };
                    WriteFloats(dst, def, 4u, attrBytes);
                }
                break;

            case VertexSemantic::BoneWeight:
                if (hasChannel)
                {
                    const float w[4] = {
                        sub.boneWeights[v * 4u + 0u],
                        sub.boneWeights[v * 4u + 1u],
                        sub.boneWeights[v * 4u + 2u],
                        sub.boneWeights[v * 4u + 3u]
                    };
                    WriteFloats(dst, w, 4u, attrBytes);
                }
                else
                {
                    const float def[4] = { 1.f, 0.f, 0.f, 0.f };
                    WriteFloats(dst, def, 4u, attrBytes);
                }
                break;

            case VertexSemantic::BoneIndex:
                if (hasChannel)
                {
                    const uint32_t j[4] = {
                        sub.boneIndices[v * 4u + 0u],
                        sub.boneIndices[v * 4u + 1u],
                        sub.boneIndices[v * 4u + 2u],
                        sub.boneIndices[v * 4u + 3u]
                    };
                    WriteUInts(dst, j, 4u, attrBytes);
                }
                break;

            default:
                // Unbekannte Semantik: null-initialisiert — keine Aktion nötig
                break;
            }
        }
    }

    return stride;
}

// =============================================================================
// GpuResourceRuntime Methoden
// =============================================================================

bool GpuResourceRuntime::IsRenderThread() const noexcept
{
    return m_renderThreadId == std::this_thread::get_id();
}

bool GpuResourceRuntime::RequireRenderThread(const char* opName) const noexcept
{
    if (IsRenderThread())
        return true;
    Debug::LogError("GpuResourceRuntime.cpp: %s must run on render thread", opName ? opName : "operation");
    return false;
}

void GpuResourceRuntime::TrackAllocation(uint64_t byteSize, const ResourceAllocationInfo& allocationInfo) noexcept
{
    switch (allocationInfo.heapKind)
    {
    case MemoryHeapKind::Default:  m_stats.deviceLocalBytes += byteSize; break;
    case MemoryHeapKind::Upload:   m_stats.uploadHeapBytes  += byteSize; break;
    case MemoryHeapKind::Readback: m_stats.readbackHeapBytes += byteSize; break;
    default: break;
    }
}

void GpuResourceRuntime::TrackRelease(uint64_t byteSize, const ResourceAllocationInfo& allocationInfo) noexcept
{
    uint64_t* counter = nullptr;
    switch (allocationInfo.heapKind)
    {
    case MemoryHeapKind::Default:  counter = &m_stats.deviceLocalBytes;  break;
    case MemoryHeapKind::Upload:   counter = &m_stats.uploadHeapBytes;   break;
    case MemoryHeapKind::Readback: counter = &m_stats.readbackHeapBytes; break;
    default: break;
    }
    if (counter)
        *counter = (*counter > byteSize) ? (*counter - byteSize) : 0u;
}

bool GpuResourceRuntime::Initialize(IDevice& device, uint32_t framesInFlight)
{
    m_renderThreadId = std::this_thread::get_id();
    Shutdown();
    m_renderThreadId = std::this_thread::get_id();
    m_device = &device;
    m_framesInFlight = std::max(1u, framesInFlight);
    m_frameSlots.resize(m_framesInFlight);
    m_currentFrameSlot = 0u;
    m_completedFenceValue = 0u;
    m_submittedFenceValue = 0u;
    m_frameFence = nullptr;
    m_stats = {};
    return true;
}

void GpuResourceRuntime::Shutdown()
{
    if (!m_device)
    {
        m_renderThreadId = std::thread::id{};
        return;
    }
    if (!IsRenderThread())
    {
        Debug::LogWarning("GpuResourceRuntime.cpp: Shutdown not on render thread after WaitIdle - continuing cleanup");
    }

    WaitForCompletedValue(GetMaxOutstandingFenceValue());
    RetireCompleted(m_completedFenceValue);

    for (FrameSlot& slot : m_frameSlots)
    {
        for (const std::vector<FrameUploadBuffer>* list : { &slot.uploadBuffers, &slot.reusableBuffers })
        {
            for (const FrameUploadBuffer& upload : *list)
            {
                if (!upload.handle.IsValid())
                    continue;
                TrackRelease(upload.byteSize, m_device->QueryBufferAllocation(upload.handle));
                m_device->DestroyBuffer(upload.handle);
            }
        }
        slot.uploadBuffers.clear();
        slot.reusableBuffers.clear();
        slot.fenceValue = 0u;
    }

    for (PooledTransientRT& pooled : m_transientRTPool)
    {
        pooled.inUse = false;
        pooled.availableAfterFence = 0u;
        if (pooled.renderTarget.IsValid())
            m_device->DestroyRenderTarget(pooled.renderTarget);
    }

    m_frameSlots.clear();
    m_transientRTPool.clear();
    m_pendingDestroy.clear();

    for (auto& [key, entry] : m_meshCache)
    {
        if (entry.vertexBuffer.IsValid())
        {
            TrackRelease(0u, m_device->QueryBufferAllocation(entry.vertexBuffer));
            m_device->DestroyBuffer(entry.vertexBuffer);
        }
        if (entry.indexBuffer.IsValid())
        {
            TrackRelease(0u, m_device->QueryBufferAllocation(entry.indexBuffer));
            m_device->DestroyBuffer(entry.indexBuffer);
        }
    }
    for (auto& [key, level] : m_lodIndexCache)
    {
        TrackRelease(uint64_t(level.count) * sizeof(uint32_t), m_device->QueryBufferAllocation(level.buffer));
        m_device->DestroyBuffer(level.buffer);
    }
    m_lodIndexCache.clear();
    m_meshCache.clear();
    m_meshletCache.clear();
    m_retiringMeshletRanges.clear();
    DestroyMeshletPool(false);
    {
        std::lock_guard<std::mutex> lock(m_meshletRequestMutex);
        m_meshletUploadRequests.clear();
    }
    m_stats.liveMeshBuffers = 0u;

    m_device = nullptr;
    m_renderThreadId = std::thread::id{};
    m_framesInFlight = 0u;
    m_currentFrameSlot = 0u;
    m_completedFenceValue = 0u;
    m_submittedFenceValue = 0u;
    m_frameFence = nullptr;
    m_stats = {};
}

void GpuResourceRuntime::BeginFrame(uint64_t completedFenceValue, IFence* frameFence)
{
    if (!RequireRenderThread("BeginFrame"))
        return;
    if (!m_device || m_frameSlots.empty())
        return;

    m_frameFence = frameFence;
    m_completedFenceValue = completedFenceValue;
    RetireCompleted(completedFenceValue);
    RetireMeshletRanges(completedFenceValue);
    // Copies of the frame before still pending: it never ran them (it failed before
    // its execution, which clears them). Entries of the meshlet pool would point at
    // data that never arrived and the pool buffers' states would be off, from the
    // very next lookup on: drop the pool now.
    auto& pendingCopies = m_frameSlots[m_currentFrameSlot].pendingBufferUploads;
    // A cancelled frame may have cached an index buffer whose upload never
    // ran. Only discard those buffers, leaving other resident levels intact.
    if (!pendingCopies.empty() && !m_lodIndexCache.empty())
    {
        std::erase_if(m_lodIndexCache, [&](const auto& pair) {
            const auto& level = pair.second;
            if (!std::erase_if(pendingCopies, [&](const PendingBufferUpload& copy) {
                return copy.destinationBuffer == level.buffer;
            }))
                return false;
            TrackRelease(uint64_t(level.count) * sizeof(uint32_t), m_device->QueryBufferAllocation(level.buffer));
            ScheduleDestroy(level.buffer, GetRetirementFenceForCurrentFrame());
            --m_stats.liveMeshBuffers;
            return true;
        });
    }
    DiscardMeshletPoolIfCopiesPending(m_frameSlots[m_currentFrameSlot]);

    m_currentFrameSlot = static_cast<uint32_t>((m_currentFrameSlot + 1u) % m_frameSlots.size());
    FrameSlot& slot = m_frameSlots[m_currentFrameSlot];
    if (slot.fenceValue != 0u && completedFenceValue < slot.fenceValue)
    {
        if (m_frameFence)
        {
            m_frameFence->Wait(slot.fenceValue);
            RefreshCompletedFenceValue();
        }
        else
        {
            Debug::LogWarning("GpuResourceRuntime: frame slot %u reused before completion without fence (completed=%llu slot=%llu)",
                              m_currentFrameSlot,
                              static_cast<unsigned long long>(completedFenceValue),
                              static_cast<unsigned long long>(slot.fenceValue));
        }
    }

    const uint64_t retiredSlotFenceValue = slot.fenceValue;
    const auto releaseUpload = [&](const FrameUploadBuffer& upload)
    {
        if (!upload.handle.IsValid())
            return;
        TrackRelease(upload.byteSize, m_device->QueryBufferAllocation(upload.handle));
        if (retiredSlotFenceValue != 0u && m_completedFenceValue >= retiredSlotFenceValue)
            m_device->DestroyBuffer(upload.handle);
        else
            ScheduleDestroy(upload.handle, retiredSlotFenceValue != 0u ? retiredSlotFenceValue : m_completedFenceValue);
    };
    // Left over from the frame before: not requested again in a full cycle.
    for (const FrameUploadBuffer& upload : slot.reusableBuffers)
        releaseUpload(upload);
    slot.reusableBuffers.clear();
    // The GPU is done with this slot's last frame, so its buffers can be
    // written again. Without a completed fence they are released as before.
    const bool slotCompleted = retiredSlotFenceValue == 0u || m_completedFenceValue >= retiredSlotFenceValue;
    if (slotCompleted)
        slot.reusableBuffers.swap(slot.uploadBuffers);
    else
        for (const FrameUploadBuffer& upload : slot.uploadBuffers)
            releaseUpload(upload);
    slot.uploadBuffers.clear();
    slot.pendingBufferUploads.clear();
    slot.fenceValue = 0u;

    m_stats.uploadedBytesThisFrame = 0u;
    m_stats.liveFrameUploadBuffers = 0u;

    ++m_frameCounter;
    TrimTransientPool();
}

void GpuResourceRuntime::TrimTransientPool()
{
    // A few seconds: a view drawn now and then (a preview, a hidden tab) keeps its
    // targets; one that is gone gives them back.
    constexpr uint64_t kTransientIdleFrames = 240u;
    size_t freed = 0u;
    for (auto it = m_transientRTPool.begin(); it != m_transientRTPool.end();)
    {
        if (!it->inUse && it->availableAfterFence <= m_completedFenceValue &&
            m_frameCounter - it->lastUsedFrame > kTransientIdleFrames)
        {
            if (it->renderTarget.IsValid())
                m_device->DestroyRenderTarget(it->renderTarget);
            it = m_transientRTPool.erase(it);
            ++freed;
        }
        else
            ++it;
    }
    if (freed > 0u)
    {
        m_stats.pooledTransientTargets = static_cast<uint32_t>(m_transientRTPool.size());
        Debug::LogVerbose("GpuResourceRuntime: %zu unused transient targets freed, %zu left",
                          freed, m_transientRTPool.size());
    }
}

void GpuResourceRuntime::EndFrame(uint64_t submittedFenceValue)
{
    if (!RequireRenderThread("EndFrame"))
        return;
    if (!m_device || m_frameSlots.empty())
        return;
    m_submittedFenceValue = submittedFenceValue;
    m_frameSlots[m_currentFrameSlot].fenceValue = submittedFenceValue;
}

std::vector<GpuResourceRuntime::TransientPoolGroup> GpuResourceRuntime::DescribeTransientPool() const
{
    const auto depthBytes = [](Format f) -> uint32_t
    {
        switch (f)
        {
        case Format::D16_UNORM: return 2u;
        case Format::D32_FLOAT_S8X24_UINT: return 8u;
        default: return 4u;
        }
    };
    std::vector<TransientPoolGroup> groups;
    for (const PooledTransientRT& pooled : m_transientRTPool)
    {
        if (!pooled.renderTarget.IsValid())
            continue;
        const RenderTargetDesc& d = pooled.desc;
        const uint64_t texel = (d.hasColor ? FormatByteSize(d.colorFormat) : 0u) + (d.hasDepth ? depthBytes(d.depthFormat) : 0u);
        const uint64_t bytes = uint64_t(d.width) * d.height * std::max(1u, d.sampleCount) * texel;
        auto it = std::find_if(groups.begin(), groups.end(), [&](const TransientPoolGroup& g)
        {
            return g.width == d.width && g.height == d.height && g.samples == std::max(1u, d.sampleCount) &&
                   g.colorFormat == (d.hasColor ? d.colorFormat : Format::Unknown) &&
                   g.depthFormat == (d.hasDepth ? d.depthFormat : Format::Unknown);
        });
        if (it == groups.end())
        {
            TransientPoolGroup g;
            g.width = d.width;
            g.height = d.height;
            g.samples = std::max(1u, d.sampleCount);
            g.colorFormat = d.hasColor ? d.colorFormat : Format::Unknown;
            g.depthFormat = d.hasDepth ? d.depthFormat : Format::Unknown;
            g.name = d.debugName;
            groups.push_back(std::move(g));
            it = groups.end() - 1;
        }
        ++it->count;
        it->bytes += bytes;
    }
    return groups;
}

bool GpuResourceRuntime::Matches(const RenderTargetDesc& a, const RenderTargetDesc& b) const noexcept
{
    return a.width == b.width
        && a.height == b.height
        && a.colorFormat == b.colorFormat
        && a.depthFormat == b.depthFormat
        && a.sampleCount == b.sampleCount
        && a.hasDepth == b.hasDepth
        && a.hasColor == b.hasColor;
}

void GpuResourceRuntime::CancelTransientTargets(rendergraph::RenderGraph& rg)
{
    if (!RequireRenderThread("CancelTransientTargets"))
        return;
    // Nothing was recorded with them: free again without a fence.
    for (const auto& res : rg.GetResources())
    {
        if (res.lifetime != rendergraph::RGResourceLifetime::Transient || !res.renderTarget.IsValid())
            continue;
        for (PooledTransientRT& pooled : m_transientRTPool)
            if (pooled.renderTarget == res.renderTarget)
                pooled.inUse = false;
    }
    rg.ClearTransientResourceBindings();
}

bool GpuResourceRuntime::AllocateTransientTargets(rendergraph::RenderGraph& rg)
{
    if (!RequireRenderThread("AllocateTransientTargets"))
        return false;
    if (!m_device)
        return false;

    auto buildDesc = [](const rendergraph::RGResourceDesc& res)
    {
        RenderTargetDesc desc;
        desc.width = res.width;
        desc.height = res.height;
        desc.debugName = res.debugName;
        desc.sampleCount = res.sampleCount > 1u ? res.sampleCount : 1u;
        desc.hasColor = true;
        desc.hasDepth = false;
        desc.colorFormat = res.format;
        desc.depthFormat = Format::Unknown;

        if (res.kind == rendergraph::RGResourceKind::DepthStencil ||
            res.kind == rendergraph::RGResourceKind::ShadowMap)
        {
            desc.hasColor = false;
            desc.hasDepth = true;
            desc.depthFormat = res.format;
            desc.colorFormat = Format::Unknown;
        }
        else if (res.kind == rendergraph::RGResourceKind::RenderTarget)
        {
            desc.hasDepth = true;
            desc.depthFormat = kSceneDepthFormat;
        }

        return desc;
    };

    std::vector<std::pair<RenderTargetDesc, uint32_t>> requiredPerFrame;
    for (const auto& res : rg.GetResources())
    {
        if (res.lifetime != rendergraph::RGResourceLifetime::Transient ||
            res.depthAttachmentOf != rendergraph::RG_INVALID_RESOURCE)
            continue;
        const RenderTargetDesc desc = buildDesc(res);
        auto it = std::find_if(requiredPerFrame.begin(), requiredPerFrame.end(),
            [&](const auto& entry) { return Matches(entry.first, desc); });
        if (it != requiredPerFrame.end())
            ++it->second;
        else
            requiredPerFrame.push_back({ desc, 1u });
    }

    auto maxResidentForDesc = [&](const RenderTargetDesc& desc) noexcept
    {
        uint32_t requiredCount = 1u;
        for (const auto& entry : requiredPerFrame)
        {
            if (Matches(entry.first, desc))
            {
                requiredCount = std::max(requiredCount, entry.second);
                break;
            }
        }
        return std::max(1u, m_framesInFlight) * requiredCount;
    };

    // Resources in the order their passes run, so a target whose resource is done
    // can go to one that starts later. Without a compiled graph each resource keeps
    // its own target for the whole graph.
    const auto& resources = rg.GetResources();
    const bool haveSpans = rg.IsValid();
    std::vector<size_t> order;
    for (size_t i = 0; i < resources.size(); ++i)
    {
        const auto& res = resources[i];
        if (res.lifetime != rendergraph::RGResourceLifetime::Transient)
            continue;
        if (res.renderTarget.IsValid() || res.depthAttachmentOf != rendergraph::RG_INVALID_RESOURCE)
            continue;
        order.push_back(i);
    }
    const auto spanOf = [&](size_t i) -> std::pair<uint32_t, uint32_t>
    {
        const auto& res = resources[i];
        if (!haveSpans || res.firstUseOrder == UINT32_MAX || res.externalOutput)
            return { 0u, UINT32_MAX };
        return { res.firstUseOrder, res.lastUseOrder };
    };
    std::stable_sort(order.begin(), order.end(),
        [&](size_t a, size_t b) { return spanOf(a).first < spanOf(b).first; });

    // Per pool entry: the last pass position of the resource this graph gave it
    // to, or kFree while this graph has not used it.
    constexpr uint32_t kFree = UINT32_MAX - 1u;
    std::vector<uint32_t> busyUntil(m_transientRTPool.size(), kFree);

    for (const size_t i : order)
    {
        const auto& res = resources[i];
        const RenderTargetDesc desc = buildDesc(res);
        const auto [first, last] = spanOf(i);

        // The first fitting target in pool order: one no other graph holds (and,
        // where a fence still guards it, whose frame has finished), or one this
        // graph is done with. The same order every frame gives every resource the
        // same target, so the backend's descriptor cache keeps hitting.
        size_t pick = SIZE_MAX;
        size_t blocked = SIZE_MAX;
        uint64_t blockedFenceValue = UINT64_MAX;
        uint32_t matchingDescCount = 0u;
        for (size_t p = 0; p < m_transientRTPool.size(); ++p)
        {
            const PooledTransientRT& pooled = m_transientRTPool[p];
            if (!pooled.renderTarget.IsValid() || !Matches(pooled.desc, desc))
                continue;
            ++matchingDescCount;
            if (busyUntil[p] != kFree)
            {
                if (busyUntil[p] < first)
                {
                    pick = p;
                    break;
                }
                continue;
            }
            if (pooled.inUse)
                continue;
            if (pooled.availableAfterFence <= m_completedFenceValue)
            {
                pick = p;
                break;
            }
            if (pooled.availableAfterFence < blockedFenceValue)
            {
                blockedFenceValue = pooled.availableAfterFence;
                blocked = p;
            }
        }

        if (pick == SIZE_MAX && blocked != SIZE_MAX && matchingDescCount >= maxResidentForDesc(desc) && m_frameFence)
        {
            const char* debugName = desc.debugName.empty() ? "TransientRT" : desc.debugName.c_str();
            Debug::LogVerbose("GpuResourceRuntime: Wait - transient target '%s' fence=%llu",
                debugName, static_cast<unsigned long long>(blockedFenceValue));

            m_frameFence->Wait(blockedFenceValue);
            m_completedFenceValue = blockedFenceValue;
            RetireCompleted(m_completedFenceValue);
            pick = blocked;
        }

        if (pick == SIZE_MAX)
        {
            PooledTransientRT pooled;
            pooled.desc = desc;
            pooled.renderTarget = m_device->CreateRenderTarget(desc);
            if (!pooled.renderTarget.IsValid())
            {
                Debug::LogError("GpuResourceRuntime: transient target '%s' (%ux%u) could not be created",
                                desc.debugName.c_str(), desc.width, desc.height);
                CancelTransientTargets(rg);
                m_stats.pooledTransientTargets = static_cast<uint32_t>(m_transientRTPool.size());
                return false;
            }
            pooled.colorTexture = desc.hasColor
                ? m_device->GetRenderTargetColorTexture(pooled.renderTarget)
                : m_device->GetRenderTargetDepthTexture(pooled.renderTarget);
            pooled.availableAfterFence = 0u;
            pooled.inUse = false;
            m_transientRTPool.push_back(pooled);
            busyUntil.push_back(kFree);
            pick = m_transientRTPool.size() - 1u;
        }

        PooledTransientRT& chosen = m_transientRTPool[pick];
        chosen.inUse = true;
        chosen.lastUsedFrame = m_frameCounter;
        busyUntil[pick] = last == UINT32_MAX ? UINT32_MAX : last;
        rg.SetTransientRenderTarget(static_cast<rendergraph::RGResourceID>(i),
                                    chosen.renderTarget,
                                    chosen.colorTexture);
    }

    for (const auto& res : rg.GetResources())
    {
        if (res.depthAttachmentOf == rendergraph::RG_INVALID_RESOURCE)
            continue;
        const auto& parent = rg.GetResources()[res.depthAttachmentOf];
        rg.SetResourceBinding(res.id, RenderTargetHandle::Invalid(),
            m_device->GetRenderTargetDepthTexture(parent.renderTarget));
    }

    m_stats.pooledTransientTargets = static_cast<uint32_t>(m_transientRTPool.size());
    return true;
}

void GpuResourceRuntime::ReleaseTransientTargets(const rendergraph::CompiledFrame& frame,
                                                 uint64_t retirementFenceValue)
{
    if (!RequireRenderThread("ReleaseTransientTargets"))
        return;
    for (const auto& res : frame.resources)
    {
        if (!res.renderTarget.IsValid())
            continue;

        for (PooledTransientRT& pooled : m_transientRTPool)
        {
            if (pooled.renderTarget != res.renderTarget)
                continue;
            pooled.inUse = false;
            // On one queue the next user is recorded after this frame, and the
            // backend orders the two (DX11 itself, Vulkan through the barrier of
            // ICommandList::BeginTransientReuse), so the target is free at once.
            // Work spread over several queues still waits for the frame's fence.
            if (frame.queueModel != rendergraph::FrameQueueModel::SingleGraphicsQueueV1)
                pooled.availableAfterFence = std::max(pooled.availableAfterFence, retirementFenceValue);
            break;
        }
    }
}

BufferHandle GpuResourceRuntime::AllocateUploadBuffer(uint64_t byteSize,
                                                      BufferType type,
                                                      const char* debugName)
{
    if (!RequireRenderThread("AllocateUploadBuffer"))
        return BufferHandle::Invalid();
    if (!m_device || m_frameSlots.empty())
        return BufferHandle::Invalid();

    BufferDesc desc;
    desc.byteSize = std::max<uint64_t>(byteSize, 16u);
    desc.type = type;
    desc.access = MemoryAccess::CpuWrite;
    desc.usage = ResourceUsage::ConstantBuffer | ResourceUsage::CopySource;
    desc.initialState = ResourceState::CopySource;
    desc.lifetime = ResourceLifetimeClass::PerFrameTransient;
    desc.debugName = debugName ? debugName : "FrameUpload";
    return AllocateSlotBuffer(desc);
}

BufferHandle GpuResourceRuntime::AllocateFrameBuffer(uint64_t byteSize,
                                                     uint32_t stride,
                                                     BufferType type,
                                                     ResourceUsage usage,
                                                     ResourceState initialState,
                                                     const char* debugName)
{
    if (!RequireRenderThread("AllocateFrameBuffer"))
        return BufferHandle::Invalid();
    if (!m_device || m_frameSlots.empty())
        return BufferHandle::Invalid();

    BufferDesc desc;
    desc.byteSize = std::max<uint64_t>(byteSize, 16u);
    desc.stride = stride;
    desc.type = type;
    desc.access = MemoryAccess::CpuWrite;
    desc.usage = usage;
    desc.initialState = initialState;
    desc.lifetime = ResourceLifetimeClass::PerFrameTransient;
    desc.debugName = debugName ? debugName : "FrameBuffer";
    return AllocateSlotBuffer(desc);
}

BufferHandle GpuResourceRuntime::AllocateSlotBuffer(const BufferDesc& desc)
{
    FrameSlot& slot = m_frameSlots[m_currentFrameSlot];

    // Requests usually come in the same order every frame, so the matching
    // buffer is normally the first one left. Constant buffers are bound with
    // their full size, so they need the exact size; other buffers may be up
    // to twice as large as requested.
    for (size_t i = 0u; i < slot.reusableBuffers.size(); ++i)
    {
        const FrameUploadBuffer& candidate = slot.reusableBuffers[i];
        const bool sizeFits = desc.type == BufferType::Constant
            ? candidate.byteSize == desc.byteSize
            : (candidate.byteSize >= desc.byteSize && candidate.byteSize <= desc.byteSize * 2u);
        if (!sizeFits || candidate.type != desc.type || candidate.usage != desc.usage ||
            candidate.stride != desc.stride || candidate.initialState != desc.initialState)
            continue;
        slot.uploadBuffers.push_back(candidate);
        slot.reusableBuffers.erase(slot.reusableBuffers.begin() + static_cast<std::ptrdiff_t>(i));
        ++m_stats.liveFrameUploadBuffers;
        return slot.uploadBuffers.back().handle;
    }

    BufferHandle handle = m_device->CreateBuffer(desc);
    if (handle.IsValid())
    {
        slot.uploadBuffers.push_back({ handle, desc.byteSize, desc.stride, desc.type, desc.usage, desc.initialState });
        ++m_stats.liveFrameUploadBuffers;
        TrackAllocation(desc.byteSize, m_device->QueryBufferAllocation(handle));
    }
    return handle;
}

bool GpuResourceRuntime::UploadBuffer(BufferHandle dst, const void* data, size_t byteSize, size_t dstOffset)
{
    if (!RequireRenderThread("UploadBuffer"))
        return false;
    if (!m_device || !dst.IsValid() || !data || byteSize == 0u)
        return false;

    if (!m_device->UploadBufferData(dst, data, byteSize, dstOffset))
        return false;
    m_stats.uploadedBytesThisFrame += static_cast<uint64_t>(byteSize);
    m_stats.uploadedBytesTotal     += static_cast<uint64_t>(byteSize);
    return true;
}

bool GpuResourceRuntime::EnqueueBufferUpload(BufferHandle dst,
                                             const void* data,
                                             size_t byteSize,
                                             size_t dstOffset,
                                             ResourceState dstStateAfterCopy,
                                             const char* debugName,
                                             ResourceState dstStateBeforeCopy,
                                             bool graphicsQueue)
{
    if (!RequireRenderThread("EnqueueBufferUpload"))
        return false;
    if (!m_device || m_frameSlots.empty() || !dst.IsValid() || !data || byteSize == 0u)
        return false;

    // Upload-/Staging-Buffer werden nur als CPU-schreibbare Zwischenressourcen
    // verwendet und nie als echte Structured-Buffer gelesen.
    BufferHandle staging = AllocateUploadBuffer(byteSize, BufferType::Vertex,
                                                 debugName ? debugName : "BufferUpload");
    if (!staging.IsValid())
        return false;

    if (!UploadBuffer(staging, data, byteSize, 0u))
        return false;   // the copy would fill dst with whatever staging held
    m_frameSlots[m_currentFrameSlot].pendingBufferUploads.push_back(PendingBufferUpload{
        staging,
        dst,
        0u,
        static_cast<uint64_t>(dstOffset),
        static_cast<uint64_t>(byteSize),
        dstStateBeforeCopy,
        dstStateAfterCopy,
        debugName ? debugName : "BufferUpload",
        graphicsQueue
    });
    return true;
}

bool GpuResourceRuntime::HasPendingUploads() const noexcept
{
    return m_currentFrameSlot < m_frameSlots.size()
        && !m_frameSlots[m_currentFrameSlot].pendingBufferUploads.empty();
}

const std::vector<GpuResourceRuntime::PendingBufferUpload>& GpuResourceRuntime::GetPendingBufferUploads() const noexcept
{
    static const std::vector<PendingBufferUpload> kEmpty;
    if (m_currentFrameSlot >= m_frameSlots.size())
        return kEmpty;
    return m_frameSlots[m_currentFrameSlot].pendingBufferUploads;
}

void GpuResourceRuntime::ClearPendingUploads() noexcept
{
    if (m_currentFrameSlot < m_frameSlots.size())
        m_frameSlots[m_currentFrameSlot].pendingBufferUploads.clear();
}

GpuResourceRuntime::ConstantArenaResult GpuResourceRuntime::AllocateConstantArena(
    uint32_t elementSize, uint32_t elementCount, const char* debugName)
{
    if (elementSize == 0u || elementCount == 0u)
        return {};

    const uint32_t alignedStride = (elementSize + kConstantBufferAlignment - 1u)
                                    & ~(kConstantBufferAlignment - 1u);
    const uint64_t totalBytes = static_cast<uint64_t>(alignedStride) * elementCount;

    BufferHandle buf = AllocateUploadBuffer(totalBytes, BufferType::Constant, debugName);
    if (!buf.IsValid())
        return {};

    return { buf, alignedStride };
}

void GpuResourceRuntime::ScheduleDestroy(BufferHandle handle, uint64_t retirementFenceValue)
{
    if (!handle.IsValid()) return;
    PendingDestroy p;
    p.type = PendingDestroy::Type::Buffer;
    p.buffer = handle;
    p.retireAfterFence = retirementFenceValue;
    m_pendingDestroy.push_back(p);
}

void GpuResourceRuntime::ScheduleDestroy(TextureHandle handle, uint64_t retirementFenceValue)
{
    if (!handle.IsValid()) return;
    PendingDestroy p;
    p.type = PendingDestroy::Type::Texture;
    p.texture = handle;
    p.retireAfterFence = retirementFenceValue;
    m_pendingDestroy.push_back(p);
}

void GpuResourceRuntime::ScheduleDestroy(RenderTargetHandle handle, uint64_t retirementFenceValue)
{
    if (!handle.IsValid()) return;
    PendingDestroy p;
    p.type = PendingDestroy::Type::RenderTarget;
    p.renderTarget = handle;
    p.retireAfterFence = retirementFenceValue;
    m_pendingDestroy.push_back(p);
}



void GpuResourceRuntime::ScheduleDestroy(ShaderHandle handle, uint64_t retirementFenceValue)
{
    if (!handle.IsValid()) return;
    PendingDestroy p;
    p.type = PendingDestroy::Type::Shader;
    p.shader = handle;
    p.retireAfterFence = retirementFenceValue;
    m_pendingDestroy.push_back(p);
}

void GpuResourceRuntime::ScheduleDestroy(PipelineHandle handle, uint64_t retirementFenceValue)
{
    if (!handle.IsValid()) return;
    PendingDestroy p;
    p.type = PendingDestroy::Type::Pipeline;
    p.pipeline = handle;
    p.retireAfterFence = retirementFenceValue;
    m_pendingDestroy.push_back(p);
}

void GpuResourceRuntime::WaitForCompletedValue(uint64_t fenceValue)
{
    if (fenceValue == 0u) return;
    if (m_completedFenceValue >= fenceValue) return;
    if (!m_frameFence) return;

    m_frameFence->Wait(fenceValue);
    RefreshCompletedFenceValue();
}

void GpuResourceRuntime::RefreshCompletedFenceValue() noexcept
{
    if (!m_frameFence)
        return;
    m_completedFenceValue = std::max(m_completedFenceValue, m_frameFence->GetValue());
}

uint64_t GpuResourceRuntime::GetMaxOutstandingFenceValue() const noexcept
{
    uint64_t maxFenceValue = std::max(m_completedFenceValue, m_submittedFenceValue);

    for (const FrameSlot& slot : m_frameSlots)
        maxFenceValue = std::max(maxFenceValue, slot.fenceValue);

    for (const PooledTransientRT& pooled : m_transientRTPool)
        maxFenceValue = std::max(maxFenceValue, pooled.availableAfterFence);

    for (const PendingDestroy& pending : m_pendingDestroy)
        maxFenceValue = std::max(maxFenceValue, pending.retireAfterFence);

    return maxFenceValue;
}

void GpuResourceRuntime::RetireCompleted(uint64_t completedFenceValue)
{
    auto it = std::remove_if(m_pendingDestroy.begin(), m_pendingDestroy.end(),
        [&](const PendingDestroy& pending)
        {
            if (pending.retireAfterFence > completedFenceValue)
                return false;
            DestroyNow(pending);
            return true;
        });
    m_pendingDestroy.erase(it, m_pendingDestroy.end());
}

void GpuResourceRuntime::DestroyNow(const PendingDestroy& pending)
{
    if (!m_device) return;
    switch (pending.type)
    {
    case PendingDestroy::Type::Buffer:       m_device->DestroyBuffer(pending.buffer); break;
    case PendingDestroy::Type::Texture:      m_device->DestroyTexture(pending.texture); break;
    case PendingDestroy::Type::RenderTarget: m_device->DestroyRenderTarget(pending.renderTarget); break;
    case PendingDestroy::Type::Shader:       m_device->DestroyShader(pending.shader); break;
    case PendingDestroy::Type::Pipeline:     m_device->DestroyPipeline(pending.pipeline); break;
    }
}

// =============================================================================
// Mesh-Upload — layout-getrieben
// =============================================================================

const GpuResourceRuntime::GpuMeshEntry* GpuResourceRuntime::GetOrUploadMeshImpl(
    MeshHandle mesh, uint32_t submeshIndex,
    const VertexLayout& layout, uint32_t layoutHash,
    assets::AssetRegistry& registry)
{
    if (!RequireRenderThread("GetOrUploadMesh"))
        return nullptr;
    if (!m_device || !mesh.IsValid())
        return nullptr;

    const auto* meshAsset = registry.meshes.Get(mesh);
    if (!meshAsset || submeshIndex >= meshAsset->submeshes.size())
        return nullptr;

    const auto& sub = meshAsset->submeshes[submeshIndex];
    if (sub.positions.empty() || sub.indices.empty())
        return nullptr;

    const uint32_t vertexCount = static_cast<uint32_t>(sub.positions.size() / 3u);

    const VertexLayout canonicalLayout = BuildCanonicalMeshLayout(sub, vertexCount);
    const bool hasRequestedLayout = !layout.attributes.empty() && !layout.bindings.empty();
    const VertexLayout& uploadLayout = hasRequestedLayout ? layout : canonicalLayout;
    const uint32_t uploadLayoutHash = layoutHash != 0u
        ? layoutHash
        : ComputeVertexLayoutHash(uploadLayout);

    // Meshlet-Debugansicht: eigener Index-Buffer, eigener Cache-Eintrag.
    const bool meshletOrder = m_meshletDebugOrder && !sub.meshlets.Empty()
        && std::all_of(sub.meshlets.meshlets.begin(), sub.meshlets.meshlets.end(),
                       [](const assets::Meshlet& m) { return m.triangleCount <= assets::kMeshletMaxTriangles; });
    const MeshCacheKey key{ mesh.value, submeshIndex,
                            meshletOrder ? (uploadLayoutHash ^ 0x4D53484Cu) : uploadLayoutHash };
    auto it = m_meshCache.find(key);
    if (it != m_meshCache.end() && it->second.uploaded &&
        it->second.geometryRevision == meshAsset->geometryRevision)
        return &it->second;

    // VB im kanonischen Mesh-Layout bauen; Pipeline-Layouts lesen daraus nur ihre Semantics.
    std::vector<uint8_t> vbData;
    uint32_t missingMask = 0u;
    uint32_t stride;

    uint32_t uploadStride = 0u;
    if (!uploadLayout.bindings.empty())
        uploadStride = uploadLayout.bindings[0].stride;

    const size_t expectedRawBytes = static_cast<size_t>(vertexCount) * sub.rawVertexStride;
    const bool canUseRawBytes =
        !sub.rawInterleavedBytes.empty()
        && sub.rawVertexStride > 0u
        && sub.rawVertexStride == uploadStride
        && sub.rawInterleavedBytes.size() == expectedRawBytes;

    if (canUseRawBytes)
    {
        // Fast path: .kmesh bytes already interleaved — direct copy, no per-vertex work.
        stride = sub.rawVertexStride;
        vbData = sub.rawInterleavedBytes;
    }
    else
    {
        stride = BuildVertexBuffer(sub, uploadLayout, vertexCount, vbData, missingMask);
    }

    if (stride == 0u || vbData.empty())
    {
        Debug::LogError("GpuResourceRuntime: VertexLayout ergibt stride=0 für Mesh '%s' sub[%u]",
                        meshAsset->debugName.c_str(), submeshIndex);
        return nullptr;
    }

    // Fehlende Kanäle einmalig pro Upload melden
    if (missingMask != 0u)
    {
        const char* names[] = { "Position", "Normal", "Tangent", "Bitangent",
                                 "TexCoord0", "TexCoord1", "Color0", "BoneWeight", "BoneIndex" };
        for (uint32_t bit = 0u; bit < 9u; ++bit)
        {
            if (missingMask & (1u << bit))
            {
                Debug::LogWarning(
                    "GpuResourceRuntime: Mesh '%s' sub[%u] hat kein '%s'-Kanal für das angeforderte "
                    "VertexLayout — Default-Wert wird verwendet.",
                    meshAsset->debugName.c_str(), submeshIndex,
                    (bit < 9u) ? names[bit] : "Unknown");
            }
        }
    }

    // Vertex-Buffer anlegen und hochladen
    BufferDesc vbDesc{};
    vbDesc.byteSize     = static_cast<uint64_t>(vbData.size());
    vbDesc.stride       = stride;
    vbDesc.type         = BufferType::Vertex;
    vbDesc.usage        = ResourceUsage::VertexBuffer;
    if (m_device->MaxMeshTaskGroups() && !sub.meshlets.Empty() && vbDesc.byteSize <= m_device->GetMaxShaderBufferBytes())
        vbDesc.usage = vbDesc.usage | ResourceUsage::ShaderResource;
    vbDesc.access       = MemoryAccess::GpuOnly;
    vbDesc.initialState = ResourceState::CopyDest;
    vbDesc.debugName    = meshAsset->debugName + "_VB";

    BufferHandle vb = m_device->CreateBuffer(vbDesc);
    if (!vb.IsValid())
    {
        Debug::LogError("GpuResourceRuntime: CreateBuffer VB fehlgeschlagen für '%s'",
                        meshAsset->debugName.c_str());
        return nullptr;
    }
    // Meshlet-Debugansicht: Dreiecke je Meshlet hintereinander, mit degenerierten
    // Dreiecken auf kMeshletMaxTriangles aufgefüllt, damit der Pixelshader das Meshlet
    // aus SV_PrimitiveID ableiten kann.
    std::vector<uint32_t> meshletIndices;
    if (meshletOrder)
    {
        const auto& ml = sub.meshlets;
        meshletIndices.reserve(ml.meshlets.size() * assets::kMeshletMaxTriangles * 3u);
        for (const assets::Meshlet& m : ml.meshlets)
        {
            for (uint32_t t = 0; t < m.triangleCount; ++t)
                for (uint32_t k = 0; k < 3u; ++k)
                    meshletIndices.push_back(
                        ml.meshletVertices[m.vertexOffset + ml.meshletTriangles[m.triangleOffset + t * 3u + k]]);
            const uint32_t pad = ml.meshletVertices[m.vertexOffset];
            for (uint32_t t = m.triangleCount; t < assets::kMeshletMaxTriangles; ++t)
                meshletIndices.insert(meshletIndices.end(), { pad, pad, pad });
        }
    }
    const std::vector<uint32_t>& uploadIndices = meshletOrder ? meshletIndices : sub.indices;

    // Index-Buffer anlegen und hochladen
    BufferDesc ibDesc{};
    ibDesc.byteSize     = static_cast<uint64_t>(uploadIndices.size() * sizeof(uint32_t));
    ibDesc.stride       = sizeof(uint32_t);
    ibDesc.type         = BufferType::Index;
    ibDesc.usage        = ResourceUsage::IndexBuffer;
    ibDesc.access       = MemoryAccess::GpuOnly;
    ibDesc.initialState = ResourceState::CopyDest;
    ibDesc.debugName    = meshAsset->debugName + "_IB";

    BufferHandle ib = m_device->CreateBuffer(ibDesc);
    if (!ib.IsValid())
    {
        Debug::LogError("GpuResourceRuntime: CreateBuffer IB fehlgeschlagen für '%s'",
                        meshAsset->debugName.c_str());
        m_device->DestroyBuffer(vb);
        return nullptr;
    }
    const size_t pendingBefore = GetPendingBufferUploads().size();
    if (!EnqueueBufferUpload(vb, vbData.data(), vbData.size(), 0u,
                             ResourceState::VertexBuffer, vbDesc.debugName.c_str()) ||
        !EnqueueBufferUpload(ib, uploadIndices.data(),
                             static_cast<size_t>(ibDesc.byteSize), 0u,
                             ResourceState::IndexBuffer, ibDesc.debugName.c_str()))
    {
        // Not cached: the next frame tries again.
        Debug::LogError("GpuResourceRuntime: upload of mesh '%s' failed", meshAsset->debugName.c_str());
        if (m_currentFrameSlot < m_frameSlots.size())
        {
            auto& pending = m_frameSlots[m_currentFrameSlot].pendingBufferUploads;
            pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(pendingBefore), pending.end());
        }
        m_device->DestroyBuffer(vb);
        m_device->DestroyBuffer(ib);
        return nullptr;
    }
    TrackAllocation(vbDesc.byteSize, m_device->QueryBufferAllocation(vb));
    TrackAllocation(ibDesc.byteSize, m_device->QueryBufferAllocation(ib));

    GpuMeshEntry entry;
    entry.vertexBuffer = vb;
    entry.indexBuffer  = ib;
    entry.indexCount   = static_cast<uint32_t>(uploadIndices.size());
    entry.vertexStride = stride;
    entry.layoutHash   = uploadLayoutHash;
    entry.uploaded     = true;
    entry.geometryRevision = meshAsset->geometryRevision;
    entry.vertexBytes  = vbDesc.byteSize;

    Debug::LogVerbose("GpuResourceRuntime: Mesh '%s' sub[%u] hochgeladen — "
               "%u Vertices, %u Indices, stride=%u, layoutHash=0x%08x",
               meshAsset->debugName.c_str(), submeshIndex,
               vertexCount, entry.indexCount, stride, uploadLayoutHash);

    auto& cached = m_meshCache[key];
    if (cached.uploaded)
    {
        TrackRelease(cached.vertexBytes, m_device->QueryBufferAllocation(cached.vertexBuffer));
        TrackRelease(uint64_t(cached.indexCount) * sizeof(uint32_t), m_device->QueryBufferAllocation(cached.indexBuffer));
        const uint64_t retirementFence = GetRetirementFenceForCurrentFrame();
        ScheduleDestroy(cached.vertexBuffer, retirementFence);
        ScheduleDestroy(cached.indexBuffer, retirementFence);
    }
    else
        m_stats.liveMeshBuffers += 2u;
    cached = std::move(entry);
    return &cached;
}

const GpuResourceRuntime::GpuMeshEntry* GpuResourceRuntime::GetOrUploadMesh(
    MeshHandle mesh, uint32_t submeshIndex,
    const VertexLayout& layout,
    assets::AssetRegistry& registry)
{
    const uint32_t layoutHash = (!layout.attributes.empty() && !layout.bindings.empty())
        ? ComputeVertexLayoutHash(layout)
        : 0u;
    return GetOrUploadMeshImpl(mesh, submeshIndex, layout, layoutHash, registry);
}

const GpuResourceRuntime::GpuMeshEntry* GpuResourceRuntime::GetOrUploadMesh(
    MeshHandle mesh, uint32_t submeshIndex,
    assets::AssetRegistry& registry)
{
    // Rückwärtskompatible Überladung: kanonisches Layout, hash=0
    static const VertexLayout kEmpty;
    return GetOrUploadMeshImpl(mesh, submeshIndex, kEmpty, 0u, registry);
}

bool GpuResourceRuntime::CollectUploadRequests(const RenderQueue& renderQueue,
                                               std::vector<MeshUploadRequest>& outRequests) const
{
    outRequests.clear();

    auto collectList = [&](const DrawList& list)
    {
        for (const DrawItem& item : list.items)
        {
            if (!item.mesh.IsValid())
                continue;
            outRequests.push_back({item.mesh, 0u});
        }
    };

    for (const DrawList& list : renderQueue.GetLists())
        collectList(list);

    std::sort(outRequests.begin(), outRequests.end());
    outRequests.erase(std::unique(outRequests.begin(), outRequests.end()), outRequests.end());
    return true;
}

bool GpuResourceRuntime::CommitUploads(const std::vector<MeshUploadRequest>& requests,
                                       assets::AssetRegistry& registry)
{
    if (!RequireRenderThread("CommitUploads"))
        return false;

    // Kanonisches Layout für Vorwärmung ohne explizites Layout-Wissen.
    // FramePreparationStage::bindGpuBuffers lädt layout-spezifisch nach.
    bool ok = true;
    for (const MeshUploadRequest& request : requests)
        ok = (GetOrUploadMesh(request.mesh, request.submeshIndex, registry) != nullptr) && ok;
    return ok;
}

BufferHandle GpuResourceRuntime::CreateStaticShaderBuffer(BufferType type, uint32_t stride,
                                                       uint64_t byteSize, const std::string& debugName)
{
    BufferDesc desc{};
    desc.byteSize     = byteSize;
    desc.stride       = stride;
    desc.type         = type;
    desc.usage        = ResourceUsage::ShaderResource | ResourceUsage::CopyDest;
    desc.access       = MemoryAccess::GpuOnly;
    desc.initialState = ResourceState::CopyDest;
    desc.debugName    = debugName;

    BufferHandle handle = m_device->CreateBuffer(desc);
    if (!handle.IsValid())
    {
        Debug::LogError("GpuResourceRuntime: CreateBuffer '%s' fehlgeschlagen", debugName.c_str());
        return BufferHandle::Invalid();
    }
    TrackAllocation(desc.byteSize, m_device->QueryBufferAllocation(handle));
    return handle;
}

void GpuResourceRuntime::ReleaseMeshletEntry(GpuMeshletEntry& entry, bool deferred)
{
    // Ranges of an older pool went with its buffers.
    if (entry.uploaded && entry.poolGeneration == m_meshletPool.generation)
    {
        RetiringMeshletRanges ranges{ entry.meshletFirst, entry.meshletCount,
                                      entry.vertexFirst, entry.vertexRefCount,
                                      entry.triangleByteOffset / 4u, entry.triangleWords,
                                      entry.poolGeneration,
                                      deferred ? GetMaxOutstandingFenceValue() : 0u };
        // deferred: frühere Frames können die Bereiche noch lesen.
        if (deferred && ranges.retireAfterFence > m_completedFenceValue)
            m_retiringMeshletRanges.push_back(ranges);
        else
        {
            m_meshletPoolState.meshlets.Free(ranges.meshletFirst, ranges.meshletCount);
            m_meshletPoolState.vertices.Free(ranges.vertexFirst, ranges.vertexCount);
            m_meshletPoolState.triangles.Free(ranges.triangleFirst, ranges.triangleCount);
        }
    }
    entry.uploaded = false;
}

void GpuResourceRuntime::RetireMeshletRanges(uint64_t completedFenceValue)
{
    auto& list = m_retiringMeshletRanges;
    for (auto it = list.begin(); it != list.end();)
    {
        if (it->generation != m_meshletPool.generation)
        {
            it = list.erase(it);   // pool replaced: nothing to give back
            continue;
        }
        if (it->retireAfterFence > completedFenceValue)
        {
            ++it;
            continue;
        }
        m_meshletPoolState.meshlets.Free(it->meshletFirst, it->meshletCount);
        m_meshletPoolState.vertices.Free(it->vertexFirst, it->vertexCount);
        m_meshletPoolState.triangles.Free(it->triangleFirst, it->triangleCount);
        it = list.erase(it);
    }
}

void GpuResourceRuntime::DestroyMeshletPool(bool deferred)
{
    struct Slot { BufferHandle* handle; uint64_t bytes; };
    const Slot slots[] = {
        { &m_meshletPool.meshlets,  uint64_t(m_meshletPoolState.meshlets.Capacity()) * sizeof(assets::Meshlet) },
        { &m_meshletPool.bounds,    uint64_t(m_meshletPoolState.meshlets.Capacity()) * sizeof(assets::MeshletBounds) },
        { &m_meshletPool.vertices,  uint64_t(m_meshletPoolState.vertices.Capacity()) * 4u },
        { &m_meshletPool.triangles, uint64_t(m_meshletPoolState.triangles.Capacity()) * 4u },
    };
    const uint64_t retirementFence = deferred ? GetMaxOutstandingFenceValue() : 0u;
    bool any = false;
    for (const Slot& slot : slots)
    {
        if (!slot.handle->IsValid())
            continue;
        any = true;
        TrackRelease(slot.bytes, m_device->QueryBufferAllocation(*slot.handle));
        if (deferred)
            ScheduleDestroy(*slot.handle, retirementFence);
        else
            m_device->DestroyBuffer(*slot.handle);
        *slot.handle = BufferHandle::Invalid();
    }
    if (any)
        m_stats.liveMeshBuffers -= std::min(m_stats.liveMeshBuffers, 4u);
    m_meshletPoolState = MeshletPoolState{};
}

bool GpuResourceRuntime::IsMeshletPoolBuffer(BufferHandle buffer) const noexcept
{
    const MeshletPoolBuffers& pool = m_meshletPool;
    return buffer.IsValid() && (buffer == pool.meshlets || buffer == pool.bounds || buffer == pool.vertices ||
                                buffer == pool.triangles);
}

void GpuResourceRuntime::DiscardMeshletPoolIfCopiesPending(FrameSlot& slot)
{
    auto& pending = slot.pendingBufferUploads;
    if (std::none_of(pending.begin(), pending.end(),
                     [&](const PendingBufferUpload& upload) { return IsMeshletPoolBuffer(upload.destinationBuffer); }))
        return;
    // The copies into the pool go with it (the next frame must not run them into
    // buffers that are on their way out).
    pending.erase(std::remove_if(pending.begin(), pending.end(),
                                 [&](const PendingBufferUpload& upload) {
                                     return IsMeshletPoolBuffer(upload.destinationBuffer);
                                 }),
                  pending.end());
    DiscardMeshletPool("Kopien eines abgebrochenen Frames");
}

void GpuResourceRuntime::DiscardMeshletPool(const char* reason)
{
    if (!m_meshletPool.meshlets.IsValid())
        return;
    Debug::LogWarning("GpuResourceRuntime: Meshlet-Pool verworfen (%s), Meshlets werden neu geladen",
                      reason ? reason : "");
    m_meshletCache.clear();
    m_retiringMeshletRanges.clear();
    DestroyMeshletPool(true);
    ++m_meshletPool.generation;
}

GpuResourceRuntime::MeshletGrowResult GpuResourceRuntime::GrowMeshletPool(
    uint32_t meshlets, uint32_t vertexRefs, uint32_t triangleWords, const bool failed[3])
{
    // Every entry lives in the old buffers: they go (after the GPU), the entries are
    // uploaded again into the new ones when asked for.
    constexpr uint32_t kMinMeshlets = 4096u;
    const auto grown = [](uint32_t capacity, uint32_t need, uint32_t minimum) -> uint64_t {
        return std::max<uint64_t>({ uint64_t(capacity) * 2u, uint64_t(capacity) + need, minimum });
    };
    const MeshletPoolState& old = m_meshletPoolState;
    // Every pool buffer is bound whole (Vulkan: one storage buffer descriptor), so
    // each stays within the device's limit; byte offsets stay below 4 GiB (uint32
    // in the shader).
    const uint64_t maxBytes = std::min<uint64_t>(m_device->GetMaxShaderBufferBytes(), 0xFFFFFFFFull);
    const uint64_t maxMeshlets = maxBytes / sizeof(assets::MeshletBounds);
    const uint64_t maxWords = maxBytes / 4u;
    const uint64_t oldCap[3] = { old.meshlets.Capacity(), old.vertices.Capacity(), old.triangles.Capacity() };
    const uint64_t newCap[3] = {
        std::min(grown(old.meshlets.Capacity(), meshlets, kMinMeshlets), maxMeshlets),
        std::min(grown(old.vertices.Capacity(), vertexRefs, kMinMeshlets * 64u), maxWords),
        std::min(grown(old.triangles.Capacity(), triangleWords, kMinMeshlets * 96u), maxWords) };
    const uint64_t need[3] = { meshlets, vertexRefs, triangleWords };
    // Too big for any pool, or a buffer the request did not fit in can grow no
    // further: a new pool would not help, but would drop every entry. The item
    // draws as before.
    for (uint32_t i = 0u; i < 3u; ++i)
        if (need[i] > newCap[i] || (failed[i] && newCap[i] == oldCap[i]))
            return MeshletGrowResult::AtLimit;
    // Device memory ran out not long ago: no new try every frame (each would drop
    // the pool's entries).
    if (m_meshletGrowRetryFrame != 0u && m_frameCounter < m_meshletGrowRetryFrame)
        return MeshletGrowResult::OutOfMemory;

    // The new buffers first: the old pool stays as it is when one of them fails.
    MeshletPoolBuffers pool{};
    pool.meshlets = CreateStaticShaderBuffer(BufferType::Structured, sizeof(assets::Meshlet),
                                             newCap[0] * sizeof(assets::Meshlet), "MeshletPool_Meshlets");
    pool.bounds = CreateStaticShaderBuffer(BufferType::Structured, sizeof(assets::MeshletBounds),
                                           newCap[0] * sizeof(assets::MeshletBounds), "MeshletPool_Bounds");
    pool.vertices = CreateStaticShaderBuffer(BufferType::Raw, 0u, newCap[1] * 4u, "MeshletPool_Vertices");
    pool.triangles = CreateStaticShaderBuffer(BufferType::Raw, 0u, newCap[2] * 4u, "MeshletPool_Triangles");
    if (!pool.meshlets.IsValid() || !pool.bounds.IsValid() || !pool.vertices.IsValid() || !pool.triangles.IsValid())
    {
        // Never used: the ones that exist go at once.
        const std::pair<BufferHandle, uint64_t> made[] = {
            { pool.meshlets, newCap[0] * sizeof(assets::Meshlet) },
            { pool.bounds, newCap[0] * sizeof(assets::MeshletBounds) },
            { pool.vertices, newCap[1] * 4u },
            { pool.triangles, newCap[2] * 4u } };
        for (const auto& [handle, bytes] : made)
            if (handle.IsValid())
            {
                TrackRelease(bytes, m_device->QueryBufferAllocation(handle));
                m_device->DestroyBuffer(handle);
            }
        m_meshletGrowRetryFrame = m_frameCounter + kMeshletGrowRetryFrames;
        return MeshletGrowResult::OutOfMemory;
    }
    m_meshletGrowRetryFrame = 0u;

    m_meshletCache.clear();
    m_retiringMeshletRanges.clear();
    // Copies of this frame into the old buffers are of no use any more.
    if (m_currentFrameSlot < m_frameSlots.size())
    {
        auto& pending = m_frameSlots[m_currentFrameSlot].pendingBufferUploads;
        pending.erase(std::remove_if(pending.begin(), pending.end(),
                                     [&](const PendingBufferUpload& upload) {
                                         return IsMeshletPoolBuffer(upload.destinationBuffer);
                                     }),
                      pending.end());
    }
    DestroyMeshletPool(true);
    ++m_meshletPool.generation;
    pool.generation = m_meshletPool.generation;
    m_meshletPool = pool;
    m_meshletPoolState.meshlets.Reset(static_cast<uint32_t>(newCap[0]));
    m_meshletPoolState.vertices.Reset(static_cast<uint32_t>(newCap[1]));
    m_meshletPoolState.triangles.Reset(static_cast<uint32_t>(newCap[2]));
    m_stats.liveMeshBuffers += 4u;
    m_meshletPoolFullWarned = false;
    Debug::LogVerbose("GpuResourceRuntime: Meshlet-Pool %u: %llu Meshlets, %llu Vertex-Referenzen, %llu Dreiecks-Worte",
                      pool.generation, static_cast<unsigned long long>(newCap[0]),
                      static_cast<unsigned long long>(newCap[1]), static_cast<unsigned long long>(newCap[2]));
    return MeshletGrowResult::Grown;
}

const GpuResourceRuntime::GpuMeshletEntry* GpuResourceRuntime::GetOrUploadMeshlets(
    MeshHandle mesh, uint32_t submeshIndex, assets::AssetRegistry& registry, uint32_t lod)
{
    if (!RequireRenderThread("GetOrUploadMeshlets"))
        return nullptr;
    if (!m_device || !mesh.IsValid())
        return nullptr;

    const auto* meshAsset = registry.meshes.Get(mesh);
    if (!meshAsset || submeshIndex >= meshAsset->submeshes.size())
        return nullptr;

    const MeshletUploadRequest key{mesh, submeshIndex, lod};
    auto it = m_meshletCache.find(key);
    if (it != m_meshletCache.end() && it->second.uploaded
        && it->second.geometryRevision == meshAsset->geometryRevision
        && it->second.poolGeneration == m_meshletPool.generation)
        return &it->second;

    // Veralteter Eintrag (Mesh neu geladen): Bereiche erst nach der GPU freigeben.
    if (it != m_meshletCache.end())
    {
        ReleaseMeshletEntry(it->second, true);
        m_meshletCache.erase(it);
    }

    const auto& sub = meshAsset->submeshes[submeshIndex];
    if (lod > sub.lods.size())
        return nullptr;
    const auto& src = lod ? sub.lods[lod - 1u].meshlets : sub.meshlets;
    if (src.Empty() || src.meshletVertices.empty() || src.meshletTriangles.empty()
        || src.bounds.size() != src.meshlets.size()
        || (src.meshletTriangles.size() & 3u) != 0u
        || src.meshlets.size() > 0xFFFFFFu || src.meshletVertices.size() > 0xFFFFFFFu
        || src.meshletTriangles.size() > 0xFFFFFFFFu)
        return nullptr;

    const uint32_t meshletCount = static_cast<uint32_t>(src.meshlets.size());
    const uint32_t vertexCount = static_cast<uint32_t>(src.meshletVertices.size());
    const uint32_t triangleWords = static_cast<uint32_t>(src.meshletTriangles.size() / 4u);
    MeshletPoolState& state = m_meshletPoolState;
    bool failed[3] = { false, false, false };   // meshlets, vertices, triangles
    const auto allocate = [&](uint32_t& m, uint32_t& v, uint32_t& t) {
        m = state.meshlets.Allocate(meshletCount);
        v = state.vertices.Allocate(vertexCount);
        t = state.triangles.Allocate(triangleWords);
        failed[0] = m == RangeAllocator::kNone;
        failed[1] = v == RangeAllocator::kNone;
        failed[2] = t == RangeAllocator::kNone;
        if (!failed[0] && !failed[1] && !failed[2])
            return true;
        if (m != RangeAllocator::kNone) state.meshlets.Free(m, meshletCount);
        if (v != RangeAllocator::kNone) state.vertices.Free(v, vertexCount);
        if (t != RangeAllocator::kNone) state.triangles.Free(t, triangleWords);
        return false;
    };
    uint32_t meshletFirst = 0u, vertexFirst = 0u, triangleFirst = 0u;
    if (!allocate(meshletFirst, vertexFirst, triangleFirst))
    {
        // Ranges still retiring could make room, but only after the GPU; a larger
        // pool now uploads everything again (rare: the pool doubles).
        const MeshletGrowResult grow = GrowMeshletPool(meshletCount, vertexCount, triangleWords, failed);
        if (grow != MeshletGrowResult::Grown || !allocate(meshletFirst, vertexFirst, triangleFirst))
        {
            // Once per pool size: the submesh is asked for again every frame.
            if (!m_meshletPoolFullWarned)
                Debug::LogWarning(grow == MeshletGrowResult::OutOfMemory
                                      ? "GpuResourceRuntime: Meshlet-Pool kann nicht wachsen (kein Grafikspeicher), "
                                        "betroffene Objekte zeichnen ohne Meshlet-Culling"
                                      : "GpuResourceRuntime: Meshlet-Pool kann nicht wachsen (Geraetelimit), "
                                        "betroffene Objekte zeichnen ohne Meshlet-Culling");
            m_meshletPoolFullWarned = true;
            return nullptr;
        }
    }

    const std::string base = meshAsset->debugName + "_sub" + std::to_string(submeshIndex);
    const MeshletPoolBuffers& pool = m_meshletPool;
    const auto before = [](bool written) { return written ? ResourceState::ShaderRead : ResourceState::CopyDest; };
    // Only a complete upload becomes a cache entry: the culling reads the pool
    // without further checks, and an entry would keep a retry from happening.
    auto& pending = m_frameSlots[m_currentFrameSlot].pendingBufferUploads;
    const size_t pendingBefore = pending.size();
    const MeshletPoolState written = state;
    bool queued = EnqueueBufferUpload(pool.meshlets, src.meshlets.data(), src.meshlets.size() * sizeof(assets::Meshlet),
                                      size_t(meshletFirst) * sizeof(assets::Meshlet), ResourceState::ShaderRead,
                                      (base + "_Meshlets").c_str(), before(state.meshletsWritten), true);
    state.meshletsWritten = state.meshletsWritten || queued;
    queued = queued &&
        EnqueueBufferUpload(pool.bounds, src.bounds.data(), src.bounds.size() * sizeof(assets::MeshletBounds),
                            size_t(meshletFirst) * sizeof(assets::MeshletBounds), ResourceState::ShaderRead,
                            (base + "_MeshletBounds").c_str(), before(state.boundsWritten), true);
    state.boundsWritten = state.boundsWritten || queued;
    queued = queued &&
        EnqueueBufferUpload(pool.vertices, src.meshletVertices.data(), src.meshletVertices.size() * 4u,
                            size_t(vertexFirst) * 4u, ResourceState::ShaderRead,
                            (base + "_MeshletVertices").c_str(), before(state.verticesWritten), true);
    state.verticesWritten = state.verticesWritten || queued;
    queued = queued &&
        EnqueueBufferUpload(pool.triangles, src.meshletTriangles.data(), src.meshletTriangles.size(),
                            size_t(triangleFirst) * 4u, ResourceState::ShaderRead,
                            (base + "_MeshletTriangles").c_str(), before(state.trianglesWritten), true);
    if (!queued)
    {
        // Take this call's copies back out (the GPU has seen none of them; staging
        // memory is frame local), the buffers stay in the state they were.
        pending.resize(pendingBefore);
        state.meshletsWritten = written.meshletsWritten;
        state.boundsWritten = written.boundsWritten;
        state.verticesWritten = written.verticesWritten;
        state.trianglesWritten = written.trianglesWritten;
        state.meshlets.Free(meshletFirst, meshletCount);
        state.vertices.Free(vertexFirst, vertexCount);
        state.triangles.Free(triangleFirst, triangleWords);
        Debug::LogWarning("GpuResourceRuntime: Meshlet-Upload '%s' gescheitert (Staging), neuer Versuch spaeter",
                          base.c_str());
        return nullptr;
    }
    state.trianglesWritten = true;

    GpuMeshletEntry entry;
    entry.meshletFirst = meshletFirst;
    entry.vertexFirst = vertexFirst;
    entry.triangleByteOffset = triangleFirst * 4u;
    entry.meshletCount = meshletCount;
    entry.vertexRefCount = vertexCount;
    entry.triangleWords = triangleWords;
    entry.fitsMeshShader = true;
    for (const assets::Meshlet& m : src.meshlets)
    {
        entry.triangleCount += m.triangleCount;
        if (!m.vertexCount || m.vertexCount > assets::kMeshletMaxVertices ||
            !m.triangleCount || m.triangleCount > assets::kMeshletMaxTriangles)
            entry.fitsMeshShader = false;
    }
    entry.poolGeneration = pool.generation;
    entry.geometryRevision = meshAsset->geometryRevision;
    entry.uploaded = true;

    Debug::LogVerbose("GpuResourceRuntime: Meshlets '%s' hochgeladen — %u Meshlets, %u Dreiecke",
                      base.c_str(), entry.meshletCount, entry.triangleCount);

    auto& cached = m_meshletCache[key];
    cached = entry;
    return &cached;
}

GpuResourceRuntime::LodIndexBuffer GpuResourceRuntime::GetOrUploadLodIndices(
    MeshHandle mesh, uint32_t submeshIndex, uint32_t lod, const assets::AssetRegistry& registry)
{
    if (!lod || !mesh.IsValid() || !m_device || !RequireRenderThread("GetOrUploadLodIndices"))
        return {};
    const auto* asset = registry.meshes.Get(mesh);
    if (!asset || submeshIndex >= asset->submeshes.size())
        return {};
    const auto& levels = asset->submeshes[submeshIndex].lods;
    if (lod > levels.size())
        return {};
    const MeshletUploadRequest key{mesh, submeshIndex, lod};
    auto it = m_lodIndexCache.find(key);
    if (it != m_lodIndexCache.end() && it->second.revision == asset->geometryRevision)
        return it->second;
    const auto& indices = levels[lod - 1u].indices;
    if (indices.empty() || indices.size() > UINT32_MAX / sizeof(uint32_t))
        return {};
    BufferDesc desc{};
    desc.byteSize = indices.size() * sizeof(uint32_t);
    desc.stride = sizeof(uint32_t);
    desc.type = BufferType::Index;
    desc.usage = ResourceUsage::IndexBuffer;
    desc.access = MemoryAccess::GpuOnly;
    desc.initialState = ResourceState::CopyDest;
    desc.debugName = asset->debugName + "_LOD" + std::to_string(lod);
    const auto buffer = m_device->CreateBuffer(desc);
    if (!buffer.IsValid())
        return {};
    if (!EnqueueBufferUpload(buffer, indices.data(), static_cast<size_t>(desc.byteSize), 0u,
                             ResourceState::IndexBuffer, desc.debugName.c_str()))
    {
        m_device->DestroyBuffer(buffer);
        return {};
    }
    if (it != m_lodIndexCache.end())
    {
        const auto& old = it->second;
        TrackRelease(uint64_t(old.count) * sizeof(uint32_t), m_device->QueryBufferAllocation(old.buffer));
        ScheduleDestroy(old.buffer, GetRetirementFenceForCurrentFrame());
    }
    else
        ++m_stats.liveMeshBuffers;
    TrackAllocation(desc.byteSize, m_device->QueryBufferAllocation(buffer));
    return m_lodIndexCache[key] = {buffer, static_cast<uint32_t>(indices.size()), asset->geometryRevision};
}

void GpuResourceRuntime::RequestMeshletUpload(MeshHandle mesh, uint32_t submeshIndex, uint32_t lod)
{
    if (!mesh.IsValid())
        return;
    std::lock_guard<std::mutex> lock(m_meshletRequestMutex);
    m_meshletUploadRequests.push_back({mesh, submeshIndex, lod});
}

std::vector<GpuResourceRuntime::MeshletUploadRequest> GpuResourceRuntime::ConsumeMeshletUploadRequests()
{
    std::vector<MeshletUploadRequest> requests;
    {
        std::lock_guard<std::mutex> lock(m_meshletRequestMutex);
        requests.swap(m_meshletUploadRequests);
    }
    std::sort(requests.begin(), requests.end());
    requests.erase(std::unique(requests.begin(), requests.end()), requests.end());
    return requests;
}

const GpuResourceRuntime::GpuMeshletEntry* GpuResourceRuntime::FindMeshlets(
    MeshHandle mesh, uint32_t submeshIndex, const assets::AssetRegistry& registry, uint32_t lod) const
{
    if (!mesh.IsValid())
        return nullptr;
    const auto* meshAsset = registry.meshes.Get(mesh);
    if (!meshAsset || submeshIndex >= meshAsset->submeshes.size())
        return nullptr;
    const MeshletUploadRequest key{mesh, submeshIndex, lod};
    const auto it = m_meshletCache.find(key);
    if (it == m_meshletCache.end() || !it->second.uploaded ||
        it->second.geometryRevision != meshAsset->geometryRevision ||
        it->second.poolGeneration != m_meshletPool.generation)
        return nullptr;
    return &it->second;
}

bool GpuResourceRuntime::IsMeshUploaded(MeshHandle mesh, uint32_t submeshIndex,
                                         uint32_t layoutHash) const noexcept
{
    if (layoutHash == 0u)
    {
        for (const auto& [key, entry] : m_meshCache)
        {
            if (key.meshHandleValue == mesh.value && key.submeshIndex == submeshIndex && entry.uploaded)
                return true;
        }
        return false;
    }

    const MeshCacheKey key{ mesh.value, submeshIndex, layoutHash };
    auto it = m_meshCache.find(key);
    return it != m_meshCache.end() && it->second.uploaded;
}

} // namespace engine::renderer
