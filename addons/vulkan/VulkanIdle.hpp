#pragma once

#include <cstdint>

namespace engine::renderer::vulkan {

// What a wait for the GPU (vkDeviceWaitIdle, vkQueueWaitIdle) says about its work.
// Plain numbers, so that the tests need no Vulkan; VulkanDevice.cpp checks them.
inline constexpr int32_t kVkSuccess = 0;
inline constexpr int32_t kVkErrorDeviceLost = -4;

// True: nothing runs any more, its objects may be destroyed. A lost device runs
// nothing either. Any other error (out of memory) says nothing about the GPU.
[[nodiscard]] constexpr bool IsGpuWorkFinished(int32_t waitResult) noexcept
{
    return waitResult == kVkSuccess || waitResult == kVkErrorDeviceLost;
}

// Waits until the GPU is known to be done, at most `attempts` times with a pause
// in between. Returns the last result. wait: () -> VkResult.
template <class Wait, class Pause>
[[nodiscard]] int32_t WaitForGpuWork(uint32_t attempts, Wait&& wait, Pause&& pause)
{
    int32_t result = static_cast<int32_t>(wait());
    for (uint32_t i = 1u; i < attempts && !IsGpuWorkFinished(result); ++i)
    {
        pause();
        result = static_cast<int32_t>(wait());
    }
    return result;
}

} // namespace engine::renderer::vulkan
