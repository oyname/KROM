#pragma once

namespace engine::renderer::vulkan {

struct SwapchainSubmissionSync
{
    bool waitForImage;
    bool copyToImage;
    bool signalPresent;
};

// A frame may have separate first and last graphics submissions. Direct
// rendering waits on acquire at the first one. When rendering to a stand-in,
// only the final copy touches the image, so that submission owns both ends.
[[nodiscard]] constexpr SwapchainSubmissionSync SwapchainSyncForSubmission(
    bool waitForAcquire, bool signalReady, bool deferredAcquire) noexcept
{
    if (deferredAcquire)
        return {signalReady, signalReady, signalReady};
    return {waitForAcquire, false, signalReady};
}

} // namespace engine::renderer::vulkan
