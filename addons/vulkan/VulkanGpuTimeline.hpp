#pragma once
// =============================================================================
// KROM Engine - addons/vulkan/VulkanGpuTimeline.hpp
// Diagnostics: per frame, when each command buffer ran on the GPU (begin and end
// timestamp) next to CPU marks (frame start, present wait, acquire, submits,
// present), all on the CPU clock (steady_clock, ms). GPU ticks are converted with
// VK_EXT_calibrated_timestamps; without it the GPU times stay invalid. Off by
// default: while off nothing is written and no query pool exists.
// =============================================================================
#include "renderer/IDevice.hpp"
#include <vulkan/vulkan.h>
#include <cstdint>
#include <deque>
#include <map>
#include <vector>

namespace engine::renderer::vulkan {

class VulkanGpuTimeline
{
public:
    static constexpr uint32_t kNoSpan = UINT32_MAX;
    static constexpr uint32_t kSpansPerSlot = 64u;
    static constexpr size_t kMaxCompletedFrames = 600u;

    // queueTimestampBits: timestampValidBits per QueueType (0 = no timestamps on it).
    void Initialize(VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device,
                    uint32_t framesInFlight, float timestampPeriod,
                    const uint32_t (&queueTimestampBits)[3], bool calibrationExtensionEnabled);
    void Shutdown();

    // The caller waits for the GPU before toggling (pool may be in use).
    void SetEnabled(bool enabled);
    [[nodiscard]] bool IsEnabled() const noexcept { return m_enabled; }
    [[nodiscard]] bool CanCalibrate() const noexcept { return m_vkGetCalibratedTimestamps != nullptr; }
    [[nodiscard]] bool IsCalibrated() const noexcept { return m_calibrated; }

    // Fresh GPU/CPU clock pair (also for the pass timestamps). The device calls it
    // once per frame while the timeline or pass timestamps are on.
    void Recalibrate();
    // CPU ms (steady_clock) of a GPU tick written on queue; < 0 without calibration.
    [[nodiscard]] double TickToCpuMs(uint64_t tick, QueueType queue = QueueType::Graphics) const noexcept;
    // a - b for timestamps with validBits valid bits (36..64): modulo 2^bits, sign-extended.
    [[nodiscard]] static int64_t TickDelta(uint64_t a, uint64_t b, uint32_t validBits) noexcept;
    // Fewest valid bits of the queues that write timestamps (graphics, compute).
    [[nodiscard]] uint32_t MinTimestampBits() const noexcept;

    // After the fences of slot were waited: reads back its spans (the frame recorded
    // there framesInFlight frames ago) and finishes that frame.
    void BeginFrame(uint64_t frameIndex, uint32_t slot, double frameStartMs);

    uint32_t BeginSpan(VkCommandBuffer cmd, QueueType queue);
    void EndSpan(VkCommandBuffer cmd, uint32_t span);
    void MarkSubmit(uint32_t span);

    // A CPU mark in the frame being recorded (ms < 0: now).
    void Event(const char* name, double cpuMs = -1.0);

    void Take(std::vector<GpuTimelineFrame>& out);

    [[nodiscard]] static double NowMs() noexcept;

private:
    struct PendingSpan
    {
        uint8_t queue = 0u;
        double cpuRecordMs = -1.0;
        double cpuSubmitMs = -1.0;
        bool ended = false;
    };
    struct Slot
    {
        uint64_t frameIndex = 0u;
        std::vector<PendingSpan> spans;
    };

    void ReadBack(Slot& slot, uint32_t slotIndex);

    VkInstance m_instance = VK_NULL_HANDLE;
    VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
    VkDevice m_device = VK_NULL_HANDLE;
    uint32_t m_framesInFlight = 0u;
    float m_period = 1.0f;
    uint32_t m_queueBits[3] = { 0u, 0u, 0u };
    PFN_vkGetCalibratedTimestampsEXT m_vkGetCalibratedTimestamps = nullptr;

    bool m_enabled = false;
    VkQueryPool m_pool = VK_NULL_HANDLE;
    std::vector<Slot> m_slots;
    uint32_t m_currentSlot = 0u;
    uint64_t m_frameIndex = 0u;
    std::map<uint64_t, std::vector<GpuTimelineEvent>> m_events;
    std::deque<GpuTimelineFrame> m_completed;

    bool m_calibrated = false;
    uint64_t m_calibrationTick = 0u;
    double m_calibrationCpuMs = 0.0;
    double m_qpcToMs = 0.0;
    double m_calibrationDeviationMs = 0.0;
};

} // namespace engine::renderer::vulkan
