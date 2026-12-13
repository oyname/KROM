#include "VulkanGpuTimeline.hpp"
#include "core/Debug.hpp"
#include <algorithm>
#include <chrono>
#ifdef _WIN32
#   ifndef NOMINMAX
#       define NOMINMAX
#   endif
#   include <windows.h>
#endif

namespace engine::renderer::vulkan {

double VulkanGpuTimeline::NowMs() noexcept
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void VulkanGpuTimeline::Initialize(VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device,
                                   uint32_t framesInFlight, float timestampPeriod,
                                   const uint32_t (&queueTimestampBits)[3], bool calibrationExtensionEnabled)
{
    m_instance = instance;
    m_physicalDevice = physicalDevice;
    m_device = device;
    m_framesInFlight = std::max(1u, framesInFlight);
    m_period = timestampPeriod;
    for (int i = 0; i < 3; ++i)
        m_queueBits[i] = queueTimestampBits[i];
    m_vkGetCalibratedTimestamps = nullptr;
#ifdef _WIN32
    // steady_clock on MSVC is QueryPerformanceCounter, the domain asked for below.
    if (calibrationExtensionEnabled && device != VK_NULL_HANDLE)
    {
        const auto getDomains = reinterpret_cast<PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsEXT>(
            vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT"));
        uint32_t count = 0u;
        std::vector<VkTimeDomainEXT> domains;
        if (getDomains && getDomains(physicalDevice, &count, nullptr) == VK_SUCCESS && count > 0u)
        {
            domains.resize(count);
            getDomains(physicalDevice, &count, domains.data());
        }
        const auto has = [&](VkTimeDomainEXT d) { return std::find(domains.begin(), domains.end(), d) != domains.end(); };
        if (has(VK_TIME_DOMAIN_DEVICE_EXT) && has(VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT))
            m_vkGetCalibratedTimestamps = reinterpret_cast<PFN_vkGetCalibratedTimestampsEXT>(
                vkGetDeviceProcAddr(device, "vkGetCalibratedTimestampsEXT"));
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        m_qpcToMs = frequency.QuadPart > 0 ? 1000.0 / static_cast<double>(frequency.QuadPart) : 0.0;
    }
#else
    (void)calibrationExtensionEnabled;
#endif
    Debug::Log("VulkanGpuTimeline: GPU/CPU clock calibration %s", m_vkGetCalibratedTimestamps ? "available" : "not available");
}

void VulkanGpuTimeline::Shutdown()
{
    SetEnabled(false);
    m_device = VK_NULL_HANDLE;
    m_vkGetCalibratedTimestamps = nullptr;
    m_calibrated = false;
}

void VulkanGpuTimeline::SetEnabled(bool enabled)
{
    if (enabled == m_enabled)
        return;
    if (!enabled)
    {
        if (m_pool != VK_NULL_HANDLE && m_device != VK_NULL_HANDLE)
            vkDestroyQueryPool(m_device, m_pool, nullptr);
        m_pool = VK_NULL_HANDLE;
        m_slots.clear();
        m_events.clear();
        m_enabled = false;
        return;
    }
    if (m_device == VK_NULL_HANDLE)
        return;
    VkQueryPoolCreateInfo info{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = m_framesInFlight * kSpansPerSlot * 2u;
    if (vkCreateQueryPool(m_device, &info, nullptr, &m_pool) != VK_SUCCESS)
    {
        m_pool = VK_NULL_HANDLE;
        Debug::LogWarning("VulkanGpuTimeline: creating the query pool failed, timeline stays off");
        return;
    }
    m_slots.assign(m_framesInFlight, Slot{});
    for (uint32_t i = 0u; i < m_framesInFlight; ++i)
        m_slots[i].frameIndex = UINT64_MAX;   // nothing recorded yet
    m_slots[m_currentSlot % m_framesInFlight].frameIndex = m_frameIndex;
    m_enabled = true;
}

void VulkanGpuTimeline::Recalibrate()
{
    if (!m_vkGetCalibratedTimestamps || m_device == VK_NULL_HANDLE)
        return;
    VkCalibratedTimestampInfoEXT infos[2]{};
    infos[0].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT;
    infos[0].timeDomain = VK_TIME_DOMAIN_DEVICE_EXT;
    infos[1].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT;
    infos[1].timeDomain = VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT;
    uint64_t values[2] = { 0u, 0u };
    uint64_t deviation = 0u;
    if (m_vkGetCalibratedTimestamps(m_device, 2u, infos, values, &deviation) != VK_SUCCESS)
        return;
    m_calibrationTick = values[0];
    m_calibrationCpuMs = static_cast<double>(values[1]) * m_qpcToMs;
    m_calibrationDeviationMs = static_cast<double>(deviation) * 1e-6;   // maxDeviation is in ns
    m_calibrated = m_qpcToMs > 0.0;
}

int64_t VulkanGpuTimeline::TickDelta(uint64_t a, uint64_t b, uint32_t validBits) noexcept
{
    uint64_t diff = a - b;
    if (validBits > 0u && validBits < 64u)
    {
        const uint64_t mask = (uint64_t{ 1 } << validBits) - 1u;
        diff &= mask;
        if ((diff >> (validBits - 1u)) & 1u)
            diff |= ~mask;
    }
    return static_cast<int64_t>(diff);
}

uint32_t VulkanGpuTimeline::MinTimestampBits() const noexcept
{
    uint32_t bits = 64u;
    for (QueueType q : { QueueType::Graphics, QueueType::Compute })
        if (const uint32_t b = m_queueBits[static_cast<uint32_t>(q)]; b > 0u)
            bits = std::min(bits, b);
    return bits;
}

double VulkanGpuTimeline::TickToCpuMs(uint64_t tick, QueueType queue) const noexcept
{
    if (!m_calibrated)
        return -1.0;
    // The counter wraps below 64 valid bits; each queue family has its own width.
    const uint32_t q = static_cast<uint32_t>(queue);
    const int64_t delta = TickDelta(tick, m_calibrationTick, q < 3u ? m_queueBits[q] : 64u);
    return m_calibrationCpuMs + static_cast<double>(delta) * static_cast<double>(m_period) * 1e-6;
}

void VulkanGpuTimeline::BeginFrame(uint64_t frameIndex, uint32_t slot, double frameStartMs)
{
    m_frameIndex = frameIndex;
    m_currentSlot = slot;
    if (!m_enabled || m_slots.empty())
        return;
    Slot& s = m_slots[slot % m_framesInFlight];
    ReadBack(s, slot % m_framesInFlight);
    s.frameIndex = frameIndex;
    s.spans.clear();
    Event("beginFrame", frameStartMs);
}

void VulkanGpuTimeline::ReadBack(Slot& slot, uint32_t slotIndex)
{
    if (slot.frameIndex == UINT64_MAX)
        return;
    GpuTimelineFrame frame;
    frame.frameIndex = slot.frameIndex;
    frame.calibrationDeviationMs = m_calibrationDeviationMs;
    if (!slot.spans.empty())
    {
        const uint32_t count = static_cast<uint32_t>(slot.spans.size()) * 2u;
        std::vector<uint64_t> data(static_cast<size_t>(count) * 2u, 0u);
        const VkResult res = vkGetQueryPoolResults(m_device, m_pool, slotIndex * kSpansPerSlot * 2u, count,
                                                   data.size() * sizeof(uint64_t), data.data(), 2u * sizeof(uint64_t),
                                                   VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        for (size_t i = 0u; i < slot.spans.size(); ++i)
        {
            const PendingSpan& p = slot.spans[i];
            GpuTimelineSpan span;
            span.queue = p.queue;
            span.cpuRecordMs = p.cpuRecordMs;
            span.cpuSubmitMs = p.cpuSubmitMs;
            const uint64_t* begin = &data[i * 4u];
            const uint64_t* end = &data[i * 4u + 2u];
            if ((res == VK_SUCCESS || res == VK_NOT_READY) && p.ended && begin[1] != 0u && end[1] != 0u && m_calibrated)
            {
                span.gpuBeginMs = TickToCpuMs(begin[0], static_cast<QueueType>(p.queue));
                span.gpuEndMs = TickToCpuMs(end[0], static_cast<QueueType>(p.queue));
                span.gpuValid = true;
            }
            frame.spans.push_back(span);
        }
    }
    if (const auto it = m_events.find(slot.frameIndex); it != m_events.end())
    {
        frame.events = std::move(it->second);
        m_events.erase(it);
    }
    // Marks of frames that never got a slot (enabled mid-frame) are dropped.
    while (!m_events.empty() && m_events.begin()->first < slot.frameIndex)
        m_events.erase(m_events.begin());
    m_completed.push_back(std::move(frame));
    while (m_completed.size() > kMaxCompletedFrames)
        m_completed.pop_front();
}

uint32_t VulkanGpuTimeline::BeginSpan(VkCommandBuffer cmd, QueueType queue)
{
    const uint32_t q = static_cast<uint32_t>(queue);
    if (!m_enabled || m_slots.empty() || q >= 3u || m_queueBits[q] == 0u || queue == QueueType::Transfer)
        return kNoSpan;
    Slot& slot = m_slots[m_currentSlot % m_framesInFlight];
    if (slot.spans.size() >= kSpansPerSlot)
        return kNoSpan;
    const uint32_t local = static_cast<uint32_t>(slot.spans.size());
    const uint32_t query = (m_currentSlot % m_framesInFlight) * kSpansPerSlot * 2u + local * 2u;
    vkCmdResetQueryPool(cmd, m_pool, query, 2u);
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m_pool, query);
    PendingSpan span;
    span.queue = static_cast<uint8_t>(q);
    span.cpuRecordMs = NowMs();
    slot.spans.push_back(span);
    return (m_currentSlot % m_framesInFlight) * kSpansPerSlot + local;
}

void VulkanGpuTimeline::EndSpan(VkCommandBuffer cmd, uint32_t span)
{
    if (!m_enabled || span == kNoSpan || m_slots.empty())
        return;
    const uint32_t slotIndex = span / kSpansPerSlot;
    const uint32_t local = span % kSpansPerSlot;
    if (slotIndex != m_currentSlot % m_framesInFlight || local >= m_slots[slotIndex].spans.size())
        return;
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_pool, span * 2u + 1u);
    m_slots[slotIndex].spans[local].ended = true;
}

void VulkanGpuTimeline::MarkSubmit(uint32_t span)
{
    if (!m_enabled || span == kNoSpan || m_slots.empty())
        return;
    const uint32_t slotIndex = span / kSpansPerSlot;
    const uint32_t local = span % kSpansPerSlot;
    if (slotIndex != m_currentSlot % m_framesInFlight || local >= m_slots[slotIndex].spans.size())
        return;
    m_slots[slotIndex].spans[local].cpuSubmitMs = NowMs();
}

void VulkanGpuTimeline::Event(const char* name, double cpuMs)
{
    if (!m_enabled)
        return;
    m_events[m_frameIndex].push_back(GpuTimelineEvent{ name, cpuMs < 0.0 ? NowMs() : cpuMs });
}

void VulkanGpuTimeline::Take(std::vector<GpuTimelineFrame>& out)
{
    for (GpuTimelineFrame& frame : m_completed)
        out.push_back(std::move(frame));
    m_completed.clear();
}

} // namespace engine::renderer::vulkan
