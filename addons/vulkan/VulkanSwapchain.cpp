#include "VulkanDevice.hpp"
#include "core/Debug.hpp"
#include <algorithm>
#include <cstdlib>
#include <chrono>
#include <thread>

#if defined(KROM_VULKAN_HAS_GLFW) && KROM_VULKAN_HAS_GLFW
#   define GLFW_INCLUDE_NONE
#   include <GLFW/glfw3.h>
#endif

#ifdef _WIN32
#   define WIN32_LEAN_AND_MEAN
#   define NOMINMAX
#   include <windows.h>
#endif

namespace engine::renderer::vulkan {

namespace {

uint64_t ComputeSwapchainRetireFence(const VulkanDevice& device, const std::vector<uint64_t>& imageFenceValues)
{
    uint64_t retireFence = std::max(device.GetCompletedFenceValue(), device.GetSafeRetireFenceValue());
    for (uint64_t value : imageFenceValues)
        retireFence = std::max(retireFence, value);
    return retireFence;
}

void WaitForSwapchainRetirement(VulkanDevice& device, const std::vector<uint64_t>& imageFenceValues)
{
    uint64_t retireFence = ComputeSwapchainRetireFence(device, imageFenceValues);
    if (retireFence > device.GetCompletedFenceValue())
        device.WaitForFenceValue(retireFence);

    device.WaitIdle();
}

void StampSwapchainBackbufferState(VulkanDevice& device,
                                   TextureHandle handle,
                                   ResourceState state,
                                   uint64_t lastSubmissionFenceValue)
{
    if (!handle.IsValid())
        return;

    auto* tex = device.GetResources().textures.Get(handle);
    if (!tex)
        return;

    device.SetAuthoritativeTextureState(*tex,
                                      state,
                                      ResourceStateAuthority::ExternalSwapchain,
                                      lastSubmissionFenceValue);
}

}

VulkanSwapchain::VulkanSwapchain(VulkanDevice& device, const IDevice::SwapchainDesc& desc)
    : m_device(&device), m_desc(desc), m_width(desc.width), m_height(desc.height), m_bufferCount(desc.bufferCount)
{
}

VulkanSwapchain::~VulkanSwapchain()
{
    Destroy();
#ifdef _WIN32
    if (m_pacingTimer)
        CloseHandle(static_cast<HANDLE>(m_pacingTimer));
#endif
    m_pacingTimer = nullptr;
}

bool VulkanSwapchain::CreateSurface()
{
    if (m_desc.windowHandle.backend == platform::NativeWindowBackend::GLFW)
    {
#if defined(KROM_VULKAN_HAS_GLFW) && KROM_VULKAN_HAS_GLFW
        auto* window = static_cast<GLFWwindow*>(m_desc.windowHandle.toolkit);
        if (!window)
            return false;
        if (glfwCreateWindowSurface(m_device->GetInstance(), window, nullptr, &m_surface) != VK_SUCCESS)
        {
            Debug::LogError("VulkanSwapchain: glfwCreateWindowSurface failed");
            return false;
        }
        return true;
#else
        Debug::LogError("VulkanSwapchain: GLFW surface requested, but Vulkan was built without GLFW support");
        return false;
#endif
    }

#ifdef _WIN32
    if (m_desc.windowHandle.backend != platform::NativeWindowBackend::Win32 || !m_desc.windowHandle.native)
        return false;

    VkWin32SurfaceCreateInfoKHR sci{ VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR };
    sci.hinstance = GetModuleHandleW(nullptr);
    sci.hwnd = static_cast<HWND>(m_desc.windowHandle.native);
    if (vkCreateWin32SurfaceKHR(m_device->GetInstance(), &sci, nullptr, &m_surface) != VK_SUCCESS)
    {
        Debug::LogError("VulkanSwapchain: vkCreateWin32SurfaceKHR failed");
        return false;
    }
    return true;
#else
    Debug::LogError("VulkanSwapchain: unsupported native window backend");
    return false;
#endif
}

bool VulkanSwapchain::CreateSwapchainResources(VkSwapchainKHR oldSwapchain)
{
    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_device->GetPhysicalDevice(), m_surface, &caps);

    uint32_t formatCount = 0u;
    vkGetPhysicalDeviceSurfaceFormatsKHR(m_device->GetPhysicalDevice(), m_surface, &formatCount, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(m_device->GetPhysicalDevice(), m_surface, &formatCount, formats.data());

    VkSurfaceFormatKHR chosen = formats.empty() ? VkSurfaceFormatKHR{ VK_FORMAT_R8G8B8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR } : formats[0];
    for (const auto& fmt : formats)
    {
        if (fmt.format == VK_FORMAT_R8G8B8A8_SRGB)
        {
            chosen = fmt;
            break;
        }
        if (fmt.format == VK_FORMAT_B8G8R8A8_SRGB)
            chosen = fmt;
    }
    m_colorFormat       = chosen.format;
    m_engineColorFormat = (m_colorFormat == VK_FORMAT_R8G8B8A8_SRGB)
                              ? Format::RGBA8_UNORM_SRGB
                              : Format::BGRA8_UNORM_SRGB;

    uint32_t presentModeCount = 0u;
    vkGetPhysicalDeviceSurfacePresentModesKHR(m_device->GetPhysicalDevice(), m_surface, &presentModeCount, nullptr);
    std::vector<VkPresentModeKHR> presentModes(presentModeCount);
    vkGetPhysicalDeviceSurfacePresentModesKHR(m_device->GetPhysicalDevice(), m_surface, &presentModeCount, presentModes.data());
    m_presentMode = VK_PRESENT_MODE_FIFO_KHR;
    if (!m_desc.vsync)
    {
        for (const auto& mode : presentModes)
        {
            if (mode == VK_PRESENT_MODE_MAILBOX_KHR || mode == VK_PRESENT_MODE_IMMEDIATE_KHR)
            {
                m_presentMode = mode;
                break;
            }
        }
    }

    // Heavy load with vsync (see WaitForPresentPacing): mailbox instead of FIFO. A
    // frame that takes several refreshes is still shown whole and never replaced,
    // but presenting does not block: under FIFO in a window the driver held every
    // third present until that frame was finished on the GPU, and the GPU then sat
    // idle while the CPU recorded the next frame (stress scene: 105 ms present
    // stalls, 65 ms GPU gaps). Back to FIFO with pacing once the load is light.
    m_mailboxSupported = std::find(presentModes.begin(), presentModes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != presentModes.end();
    if (m_desc.vsync && m_heavyLoadMailbox && m_mailboxSupported)
        m_presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
    else
        m_heavyLoadMailbox = false;

    if (caps.currentExtent.width != UINT32_MAX)
    {
        m_width = caps.currentExtent.width;
        m_height = caps.currentExtent.height;
    }
    else
    {
        m_width = std::clamp(m_width, caps.minImageExtent.width, caps.maxImageExtent.width);
        m_height = std::clamp(m_height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }

    if (m_width == 0u || m_height == 0u)
    {
        m_recreatePending = true;
        return false;
    }

    if (caps.maxImageExtent.width == 0u || caps.maxImageExtent.height == 0u)
    {
        m_recreatePending = true;
        return false;
    }
    // One image more than the minimum (Vulkan's usual advice): with only two
    // images under FIFO a frame that takes longer than one refresh blocks the
    // CPU unevenly in vkAcquireNextImageKHR (0 / 6 / 17 ms in a 3-frame cycle at
    // 144 Hz). The CPU lead is limited by the frames in flight, not by this.
    // Mailbox under heavy load: one image on screen, one waiting, and one for each
    // frame the CPU may be ahead (frame slots). The driver still holds images back
    // now and then (in a window); the acquire then waits in Present, after the frame
    // was submitted (stand-in backbuffer), not before it is recorded.
    const uint32_t mailboxImages = m_presentMode == VK_PRESENT_MODE_MAILBOX_KHR && m_heavyLoadMailbox
                                       ? m_device->GetFramesInFlight() + 2u : 0u;
    const uint32_t wantedImages = std::max({ m_bufferCount, caps.minImageCount + 1u, 3u, mailboxImages });
    const uint32_t imageCount = caps.maxImageCount > 0u ? std::min(wantedImages, caps.maxImageCount) : wantedImages;

    VkImageUsageFlags requestedUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if ((caps.supportedUsageFlags & VK_IMAGE_USAGE_SAMPLED_BIT) != 0u)
        requestedUsage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    requestedUsage &= caps.supportedUsageFlags;
    if ((requestedUsage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == 0u)
    {
        Debug::LogError("VulkanSwapchain: surface does not support color-attachment swapchain images");
        return false;
    }

    VkSwapchainCreateInfoKHR ci{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    ci.surface = m_surface;
    ci.minImageCount = imageCount;
    ci.imageFormat = chosen.format;
    ci.imageColorSpace = chosen.colorSpace;
    ci.imageExtent = { m_width, m_height };
    ci.imageArrayLayers = 1u;
    ci.imageUsage = requestedUsage;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = m_presentMode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = oldSwapchain;

    VkSwapchainKHR newSwapchain = VK_NULL_HANDLE;
    if (vkCreateSwapchainKHR(m_device->GetVkDevice(), &ci, nullptr, &newSwapchain) != VK_SUCCESS)
    {
        Debug::LogError("VulkanSwapchain: vkCreateSwapchainKHR failed");
        return false;
    }

    const uint64_t oldRetireFence = ComputeSwapchainRetireFence(*m_device, m_imageFenceValues);
    if (oldSwapchain != VK_NULL_HANDLE || !m_swapchain || !m_imageFenceValues.empty())
        WaitForSwapchainRetirement(*m_device, m_imageFenceValues);
    DestroySyncObjects();
    DestroyBackbufferResources();

    m_swapchain = newSwapchain;
    m_lastPresentId = 0u;   // present ids count per swapchain
    m_hasPacingTimes = false;
    m_presentWaitBypassed = false;
    m_presentWaitSwitchFrames = 0u;
    m_refreshQueryCountdown = 0u;   // the window may be on another monitor now

    uint32_t actualCount = 0u;
    vkGetSwapchainImagesKHR(m_device->GetVkDevice(), m_swapchain, &actualCount, nullptr);
    m_images.resize(actualCount);
    vkGetSwapchainImagesKHR(m_device->GetVkDevice(), m_swapchain, &actualCount, m_images.data());
    m_bufferCount = actualCount;
    m_device->EnsureFrameContextsForSwapchainImages(actualCount);
    m_backbufferTextures.resize(actualCount);
    m_backbufferRTs.resize(actualCount);
    m_imageFenceValues.assign(actualCount, 0u);

    for (uint32_t i = 0u; i < actualCount; ++i)
    {
        VulkanTextureEntry tex{};
        tex.image = m_images[i];
        tex.ownsImage = false;
        tex.width = m_width;
        tex.height = m_height;
        tex.format = m_colorFormat;
        tex.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        tex.usage = ci.imageUsage;
        tex.mipLevels = 1u;
        tex.arraySize = 1u;
        tex.contentsUndefined = true;
        // Swapchain-Images befinden sich physisch in VK_IMAGE_LAYOUT_UNDEFINED,
        // nicht in GENERAL. ResourceState::Common würde ToVkImageLayout auf GENERAL
        // abbilden und dann einen falschen Layout im ersten Descriptor-Write liefern.
        m_device->SetAuthoritativeTextureState(tex,
                                               ResourceState::Unknown,
                                               ResourceStateAuthority::ExternalSwapchain,
                                               0u);

        VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vci.image = tex.image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = tex.format;
        vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        vci.subresourceRange.levelCount = 1u;
        vci.subresourceRange.layerCount = 1u;
        if (vkCreateImageView(m_device->GetVkDevice(), &vci, nullptr, &tex.view) != VK_SUCCESS)
        {
            DestroyBackbufferResources();
            if (m_swapchain)
            {
                vkDestroySwapchainKHR(m_device->GetVkDevice(), m_swapchain, nullptr);
                m_swapchain = oldSwapchain;
            }
            return false;
        }

        m_backbufferTextures[i] = m_device->GetResources().textures.Add(tex);

        VulkanRenderTargetEntry rt{};
        rt.colorHandle = m_backbufferTextures[i];
        rt.width = m_width;
        rt.height = m_height;
        rt.hasColor = true;
        rt.hasDepth = false;
        rt.isBackbuffer = true;
        m_backbufferRTs[i] = m_device->GetResources().renderTargets.Add(rt);
    }

    const uint32_t frameCount = std::max(2u, m_bufferCount + 1u);
    m_imageAvailableSemaphores.resize(frameCount, VK_NULL_HANDLE);
    m_renderFinishedSemaphores.resize(actualCount, VK_NULL_HANDLE);
    VkSemaphoreCreateInfo sem{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    for (uint32_t i = 0u; i < frameCount; ++i)
    {
        if (vkCreateSemaphore(m_device->GetVkDevice(), &sem, nullptr, &m_imageAvailableSemaphores[i]) != VK_SUCCESS)
        {
            DestroySyncObjects();
            DestroyBackbufferResources();
            if (m_swapchain)
            {
                vkDestroySwapchainKHR(m_device->GetVkDevice(), m_swapchain, nullptr);
                m_swapchain = oldSwapchain;
            }
            return false;
        }
    }
    for (uint32_t i = 0u; i < actualCount; ++i)
    {
        if (vkCreateSemaphore(m_device->GetVkDevice(), &sem, nullptr, &m_renderFinishedSemaphores[i]) != VK_SUCCESS)
        {
            DestroySyncObjects();
            DestroyBackbufferResources();
            if (m_swapchain)
            {
                vkDestroySwapchainKHR(m_device->GetVkDevice(), m_swapchain, nullptr);
                m_swapchain = oldSwapchain;
            }
            return false;
        }
    }

    if (oldSwapchain)
        m_device->DeferDestroySwapchain(oldSwapchain, oldRetireFence);

    m_acquireAtPresent = false;
    if (m_presentMode == VK_PRESENT_MODE_MAILBOX_KHR &&
        (ci.imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0u && CreatePresentProxy())
        m_acquireAtPresent = m_heavyLoadMailbox;

    m_currentImageIndex = kInvalidImageIndex;
    m_currentAcquireSemaphoreIndex = 0u;
    m_hasAcquiredImage = false;
    m_recreatePending = false;
    return true;
}

bool VulkanSwapchain::RecreateSwapchainResources()
{
    if (!m_device || !m_surface)
        return false;

    InvalidateCurrentImage();

    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_device->GetPhysicalDevice(), m_surface, &caps);
    if (caps.currentExtent.width == 0u || caps.currentExtent.height == 0u)
    {
        m_recreatePending = true;
        return false;
    }

    const VkSwapchainKHR oldSwapchain = m_swapchain;
    return CreateSwapchainResources(oldSwapchain);
}

void VulkanSwapchain::DestroyBackbufferResources()
{
    if (!m_device)
        return;

    DestroyPresentProxy();
    const uint64_t retireFence = ComputeSwapchainRetireFence(*m_device, m_imageFenceValues);

    for (auto h : m_backbufferRTs)
        m_device->GetResources().renderTargets.Remove(h);

    for (auto h : m_backbufferTextures)
    {
        auto* tex = m_device->GetResources().textures.Get(h);
        if (tex && tex->view)
            m_device->DeferDestroyImageView(tex->view, retireFence);
        m_device->GetResources().textures.Remove(h);
    }

    m_backbufferRTs.clear();
    m_backbufferTextures.clear();
    m_images.clear();
    m_imageFenceValues.clear();
}

void VulkanSwapchain::DestroySyncObjects()
{
    if (!m_device)
        return;

    const uint64_t retireFence = ComputeSwapchainRetireFence(*m_device, m_imageFenceValues);

    for (VkSemaphore semaphore : m_renderFinishedSemaphores)
        if (semaphore)
            m_device->DeferDestroySemaphore(semaphore, retireFence);
    for (VkSemaphore semaphore : m_imageAvailableSemaphores)
        if (semaphore)
            m_device->DeferDestroySemaphore(semaphore, retireFence);

    m_renderFinishedSemaphores.clear();
    m_imageAvailableSemaphores.clear();
}

void VulkanSwapchain::DestroySwapchainResources()
{
    if (!m_device) return;

    const uint64_t retireFence = ComputeSwapchainRetireFence(*m_device, m_imageFenceValues);
    if (m_swapchain != VK_NULL_HANDLE || !m_imageFenceValues.empty())
        WaitForSwapchainRetirement(*m_device, m_imageFenceValues);
    DestroySyncObjects();
    DestroyBackbufferResources();
    if (m_swapchain)
        m_device->DeferDestroySwapchain(m_swapchain, retireFence);

    m_swapchain = VK_NULL_HANDLE;
    m_currentImageIndex = kInvalidImageIndex;
    m_currentAcquireSemaphoreIndex = 0u;
    m_hasAcquiredImage = false;
}

void VulkanSwapchain::Destroy()
{
    if (!m_device)
        return;

    DestroySwapchainResources();
    if (m_surface)
        m_device->RetireSurface(m_surface);
    m_surface = VK_NULL_HANDLE;

    if (m_device->GetActiveSwapchain() == this)
        m_device->SetActiveSwapchain(nullptr);
}

bool VulkanSwapchain::Initialize()
{
    if (!CreateSurface())
        return false;
    return CreateSwapchainResources();
}

void VulkanSwapchain::AcquireNextImage()
{
    InvalidateCurrentImage();

    if (m_device->IsDeviceLost() || m_width == 0u || m_height == 0u)
        return;

    if (m_recreatePending)
    {
        if (!RecreateSwapchainResources())
            return;
    }

    if (!m_swapchain)
        return;

    if (m_imageAvailableSemaphores.empty())
    {
        m_recreatePending = true;
        return;
    }

    WaitForPresentPacing();
    if (m_acquireAtPresent)
        return;   // the image is acquired in Present, after the frame was submitted

    // Windowed mailbox can hold all images until the GPU finishes the previous
    // frame. Record against the stand-in during that wait, retry once at submit.
    AcquireBackbuffer(m_proxyRT.IsValid());
}

void VulkanSwapchain::AcquireBackbuffer(bool tryOnly)
{
    if (m_device->IsDeviceLost())
        return;
    m_currentAcquireSemaphoreIndex = m_device->GetCurrentFrameSlot() % static_cast<uint32_t>(m_imageAvailableSemaphores.size());
    const VkSemaphore imageAvailable = GetImageAvailableSemaphore();
    if (imageAvailable == VK_NULL_HANDLE)
        return;

    const VkResult result = m_device->TrackResult(vkAcquireNextImageKHR(m_device->GetVkDevice(),
                                                  m_swapchain,
                                                  tryOnly ? 0u : UINT64_MAX,
                                                  imageAvailable,
                                                  VK_NULL_HANDLE,
                                                  &m_currentImageIndex));
    if (tryOnly && (result == VK_NOT_READY || result == VK_TIMEOUT))
    {
        m_device->GetTimeline().Event("acquireDeferred");
        InvalidateCurrentImage();
        m_deferredAcquire = true;
        return;
    }
    m_device->GetTimeline().Event("acquired");
    if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
    {
        if (result == VK_SUBOPTIMAL_KHR)
            m_recreatePending = true;
        if (m_currentImageIndex < m_imageFenceValues.size())
        {
            const uint64_t fenceValue = m_imageFenceValues[m_currentImageIndex];
            if (fenceValue > 0u && fenceValue > m_device->GetCompletedFenceValue())
            {
                m_device->WaitForFenceValue(fenceValue);
                m_device->GetTimeline().Event("imageFenceWaited");
            }
        }
        m_hasAcquiredImage = true;
        if (m_currentImageIndex < m_backbufferTextures.size())
        {
            const ResourceState acquiredState = m_imageFenceValues[m_currentImageIndex] > 0u
                ? ResourceState::Present
                : ResourceState::Unknown;  // erster Acquire: Image physisch noch UNDEFINED
            StampSwapchainBackbufferState(*m_device,
                                          m_backbufferTextures[m_currentImageIndex],
                                          acquiredState,
                                          m_imageFenceValues[m_currentImageIndex]);
        }
        return;
    }

    if (result == VK_ERROR_OUT_OF_DATE_KHR)
    {
        m_recreatePending = true;
        InvalidateCurrentImage();
        return;
    }

    m_recreatePending = true;
    InvalidateCurrentImage();
    Debug::LogError("VulkanSwapchain: vkAcquireNextImageKHR failed (%d)", static_cast<int>(result));
}

bool VulkanSwapchain::IsPresentPacingActive() const noexcept
{
    // Only FIFO waits for the display; mailbox/immediate run unthrottled on purpose.
    return m_pacingEnabled && m_device && m_device->IsPresentWaitSupported() && m_swapchain != VK_NULL_HANDLE &&
           (m_presentMode == VK_PRESENT_MODE_FIFO_KHR || m_presentMode == VK_PRESENT_MODE_FIFO_RELAXED_KHR);
}

namespace {

// One refresh of the monitor the window is on, in ms; 0 when unknown.
double QueryRefreshMs([[maybe_unused]] const platform::NativeWindowHandle& window)
{
#ifdef _WIN32
    const HWND hwnd = static_cast<HWND>(window.native);
    HMONITOR monitor = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info))
        return 0.0;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) || mode.dmDisplayFrequency <= 1u)
        return 0.0;
    return 1000.0 / static_cast<double>(mode.dmDisplayFrequency);
#else
    return 0.0;
#endif
}

} // namespace

void VulkanSwapchain::WaitForPresentPacing()
{
    using Clock = std::chrono::steady_clock;
    if (m_heavyLoadMailbox && m_presentMode == VK_PRESENT_MODE_MAILBOX_KHR)
    {
        UpdateHeavyLoadMailbox();
        return;
    }
    if (!IsPresentPacingActive())
    {
        m_hasPacingTimes = false;
    m_presentWaitBypassed = false;
    m_presentWaitSwitchFrames = 0u;
        return;
    }
    const Clock::time_point workEnd = Clock::now();

    // 1) Like DXGI's frame latency: the present before the last one must be on
    //    screen before a new frame starts, so the CPU never runs ahead of the
    //    display. Bounded: a hidden or minimised window may never show one.
    // Not for frames longer than the pacer can hold (more than kMaxRefreshesPerFrame
    // refreshes of work): there no queue of presents builds up, the frame-slot fences
    // already keep the CPU at most two frames ahead, and in a window the driver reports
    // a present as shown only once the next frame is finished on the GPU. Waiting then
    // stopped frame N until the GPU had finished N-1: the GPU sat idle for up to a whole
    // frame (stress scene: 50 ms gaps at 70 ms GPU frames). Like the pacer, only after
    // kUpFrames frames in a row (a single load hitch does not switch it off); back on
    // after as many frames below 85 % of the limit. Measured per frame, not smoothed.
    if (m_hasPacingTimes && m_refreshMs > 0.0)
    {
        const double limitMs = FramePacer::kMaxRefreshesPerFrame * m_refreshMs;
        const double cpuMs = std::max(0.0, std::chrono::duration<double, std::milli>(workEnd - m_lastPacingEnd).count() -
                                               static_cast<double>(m_device->GetLastSlotWaitMs()));
        const double lastWorkMs = std::max(cpuMs, static_cast<double>(m_device->GetLastGpuFrameMs()));
        const bool towardsOther = m_presentWaitBypassed ? lastWorkMs < limitMs * 0.85 : lastWorkMs > limitMs * 1.1;
        m_presentWaitSwitchFrames = towardsOther ? m_presentWaitSwitchFrames + 1u : 0u;
        if (m_presentWaitSwitchFrames >= FramePacer::kUpFrames)
        {
            m_presentWaitBypassed = !m_presentWaitBypassed;
            m_presentWaitSwitchFrames = 0u;
            Debug::Log("VulkanSwapchain: present wait %s (work %.1f ms, limit %.1f ms)",
                       m_presentWaitBypassed ? "off" : "on", lastWorkMs, limitMs);
            // Where the surface has mailbox: switch to it with the next frame.
            if (m_presentWaitBypassed && m_desc.vsync && m_mailboxSupported)
            {
                m_heavyLoadMailbox = true;
                m_recreatePending = true;
                Debug::Log("VulkanSwapchain: heavy load, present mode mailbox");
            }
        }
    }
    else
    {
        m_presentWaitBypassed = false;
        m_presentWaitSwitchFrames = 0u;
    }
    if (m_presentWaitBypassed)
        m_device->GetTimeline().Event("presentWaitSkipped");
    else if (m_lastPresentId >= kPresentPacingLatency)
    {
        const uint64_t target = m_lastPresentId - (kPresentPacingLatency - 1u);
        m_device->GetTimeline().Event("presentWaitBegin");
        const VkResult result = m_device->TrackResult(m_device->WaitForPresent(m_swapchain, target, 50ull * 1000ull * 1000ull));
        m_device->GetTimeline().Event(result == VK_TIMEOUT ? "presentWaitTimeout" : "presentWaitEnd");
        if (result == VK_TIMEOUT)
        {
            // The present was not reported as shown within 50 ms: the frame waited the
            // whole timeout for nothing. Counted and logged (rarely) to see it in the field.
            ++m_presentWaitTimeouts;
            if (m_presentWaitTimeouts == 1u || (m_presentWaitTimeouts % 100u) == 0u)
                Debug::LogWarning("VulkanSwapchain: present wait timed out (%llu times so far, present id %llu)",
                                  static_cast<unsigned long long>(m_presentWaitTimeouts),
                                  static_cast<unsigned long long>(target));
        }
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR)
            m_recreatePending = true;
    }

    // 2) Equal time on screen: a frame that needs a bit more than one refresh
    //    would otherwise be shown alternately 1 and 3 refreshes (frames of 7
    //    and 21 ms in turn at 144 Hz). The pacer picks how many refreshes a
    //    frame needs; frames then start at least that far apart.
    if (m_refreshQueryCountdown == 0u)
    {
        m_refreshMs = QueryRefreshMs(m_desc.windowHandle);   // the window may move to another monitor
        m_refreshQueryCountdown = 120u;
    }
    --m_refreshQueryCountdown;
    if (m_refreshMs <= 0.0)
    {
        m_hasPacingTimes = false;
    m_presentWaitBypassed = false;
    m_presentWaitSwitchFrames = 0u;
        return;
    }
    if (m_hasPacingTimes)
    {
        const double cpuMs = std::max(0.0, std::chrono::duration<double, std::milli>(workEnd - m_lastPacingEnd).count() -
                                               static_cast<double>(m_device->GetLastSlotWaitMs()));
        const double workMs = std::max(cpuMs, static_cast<double>(m_device->GetLastGpuFrameMs()));
        const uint32_t previous = m_pacer.RefreshesPerFrame();
        const uint32_t refreshes = m_pacer.Update(workMs, m_refreshMs);
        if (refreshes != previous)
            Debug::Log("VulkanSwapchain: frame pacing %u -> %u refreshes (cpu %.2f ms, gpu %.2f ms, smoothed %.2f ms, refresh %.2f ms)",
                       previous, refreshes, cpuMs, static_cast<double>(m_device->GetLastGpuFrameMs()),
                       m_pacer.SmoothedWorkMs(), m_refreshMs);
        // A little short of the full interval: the present wait above keeps
        // the phase on the display, this only stops a frame from starting early.
        const auto interval = std::chrono::duration<double, std::milli>(refreshes * m_refreshMs * 0.97);
        const Clock::time_point due = m_lastFrameStart + std::chrono::duration_cast<Clock::duration>(interval);
        Clock::time_point now = Clock::now();
#ifdef _WIN32
        if (due - now > std::chrono::milliseconds(2))
        {
            if (!m_pacingTimer)
                m_pacingTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
            if (m_pacingTimer)
            {
                // Wake about 1 ms early, then spin to the exact time.
                const auto sleepFor = std::chrono::duration_cast<std::chrono::microseconds>(due - now - std::chrono::milliseconds(1));
                LARGE_INTEGER dueTime{};
                dueTime.QuadPart = -static_cast<LONGLONG>(sleepFor.count()) * 10;   // relative, 100 ns units
                if (SetWaitableTimer(static_cast<HANDLE>(m_pacingTimer), &dueTime, 0, nullptr, nullptr, FALSE))
                    WaitForSingleObject(static_cast<HANDLE>(m_pacingTimer), INFINITE);
            }
        }
#endif
        while ((now = Clock::now()) < due)
            std::this_thread::yield();
        m_device->GetTimeline().Event("pacingSleepEnd");
    }
    m_lastFrameStart = Clock::now();
    m_lastPacingEnd = m_lastFrameStart;
    m_hasPacingTimes = true;
}

void VulkanSwapchain::UpdateHeavyLoadMailbox()
{
    // Same measure as the FIFO side: max(CPU without the slot wait, GPU) of the last
    // frame; back to FIFO after kUpFrames frames in a row below 85 % of the limit.
    using Clock = std::chrono::steady_clock;
    const Clock::time_point workEnd = Clock::now();
    if (m_refreshQueryCountdown == 0u)
    {
        m_refreshMs = QueryRefreshMs(m_desc.windowHandle);
        m_refreshQueryCountdown = 120u;
    }
    --m_refreshQueryCountdown;
    m_device->GetTimeline().Event("presentWaitSkipped");
    if (m_hasPacingTimes && m_refreshMs > 0.0)
    {
        const double limitMs = FramePacer::kMaxRefreshesPerFrame * m_refreshMs;
        const double cpuMs = std::max(0.0, std::chrono::duration<double, std::milli>(workEnd - m_lastPacingEnd).count() -
                                               static_cast<double>(m_device->GetLastSlotWaitMs()));
        const double lastWorkMs = std::max(cpuMs, static_cast<double>(m_device->GetLastGpuFrameMs()));
        m_presentWaitSwitchFrames = lastWorkMs < limitMs * 0.85 ? m_presentWaitSwitchFrames + 1u : 0u;
        if (m_presentWaitSwitchFrames >= FramePacer::kUpFrames)
        {
            m_heavyLoadMailbox = false;
            m_presentWaitSwitchFrames = 0u;
            m_recreatePending = true;
            Debug::Log("VulkanSwapchain: load light again (work %.1f ms, limit %.1f ms), present mode fifo",
                       lastWorkMs, limitMs);
        }
    }
    else if (m_refreshMs <= 0.0)
    {
        m_heavyLoadMailbox = false;   // no refresh rate: no limit to compare with
        m_recreatePending = true;
    }
    m_lastPacingEnd = workEnd;
    m_lastFrameStart = workEnd;
    m_hasPacingTimes = true;
}

bool VulkanSwapchain::AcquireForFrame()
{
    const auto acquireStart = std::chrono::steady_clock::now();
    AcquireNextImage();
    if (m_device)
    {
        const auto acquireEnd = std::chrono::steady_clock::now();
        m_device->AddBackendAcquireTime(
            std::chrono::duration<float, std::milli>(acquireEnd - acquireStart).count());
    }
    return HasUsableBackbuffer();
}

SwapchainFrameStatus VulkanSwapchain::QueryFrameStatus() const
{
    SwapchainFrameStatus status{};
    status.bufferCount = static_cast<uint32_t>(m_backbufferTextures.size());
    status.currentBackbufferIndex = HasUsableBackbuffer() && !UsesProxy() ? m_currentImageIndex : 0u;
    status.hasRenderableBackbuffer = HasUsableBackbuffer();
    status.resizePending = m_recreatePending;
    status.lastSubmissionFenceValue = (m_currentImageIndex < m_imageFenceValues.size()) ? m_imageFenceValues[m_currentImageIndex] : 0u;
    if (m_recreatePending)
        status.phase = SwapchainFramePhase::ResizePending;
    else if (m_hasAcquiredImage)
        status.phase = status.lastSubmissionFenceValue > 0u ? SwapchainFramePhase::Submitted : SwapchainFramePhase::Acquired;
    else if (m_swapchain != VK_NULL_HANDLE)
        status.phase = SwapchainFramePhase::Idle;
    return status;
}

SwapchainRuntimeDesc VulkanSwapchain::GetRuntimeDesc() const
{
    SwapchainRuntimeDesc desc{};
    desc.presentQueue = QueueType::Graphics;
    desc.explicitAcquire = true;
    desc.explicitPresentTransition = true;
    desc.tracksPerBufferOwnership = true;
    desc.resizeRequiresRecreate = true;
    desc.destructionRequiresFenceRetirement = true;
    switch (m_presentMode)
    {
    case VK_PRESENT_MODE_FIFO_KHR:         desc.presentMode = IsPresentPacingActive() ? "fifo_present_wait" : "fifo"; break;
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR: desc.presentMode = "fifo_relaxed"; break;
    case VK_PRESENT_MODE_MAILBOX_KHR:      desc.presentMode = "mailbox"; break;
    case VK_PRESENT_MODE_IMMEDIATE_KHR:    desc.presentMode = "immediate"; break;
    default:                               desc.presentMode = "other"; break;
    }
    if (IsPresentPacingActive() && m_hasPacingTimes)
        desc.refreshesPerFrame = m_pacer.RefreshesPerFrame();
    return desc;
}

void VulkanSwapchain::SetPresentPacing(bool enabled)
{
    if (m_pacingEnabled == enabled)
        return;
    m_pacingEnabled = enabled;
    // Start the pacer from scratch: its history belongs to the other mode, and the
    // refresh rate is read again at once (the window may be on another monitor
    // since it was last read).
    m_pacer.Reset();
    m_refreshQueryCountdown = 0u;
    m_hasPacingTimes = false;
    m_presentWaitBypassed = false;
    m_presentWaitSwitchFrames = 0u;
    // The heavy-load mailbox belongs to the pacing; plain VSync stays FIFO.
    if (!enabled && m_heavyLoadMailbox)
    {
        m_heavyLoadMailbox = false;
        m_recreatePending = true;
    }
}

void VulkanSwapchain::Present(bool vsync)
{
    if (m_device->IsDeviceLost())
        return;
    const auto presentStart = std::chrono::steady_clock::now();
    if (m_desc.vsync != vsync)
    {
        m_desc.vsync = vsync;
        m_recreatePending = true;
    }

    if (m_swapchain && m_acquireAtPresent)
    {
        PresentFromProxy();
        return;
    }
    if (!m_swapchain || !m_hasAcquiredImage)
        return;

    if (m_currentImageIndex >= m_backbufferTextures.size() || m_currentImageIndex >= m_renderFinishedSemaphores.size())
    {
        m_recreatePending = true;
        InvalidateCurrentImage();
        return;
    }

    VkPresentInfoKHR present{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    const VkSemaphore renderFinished = GetRenderFinishedSemaphore();
    if (renderFinished == VK_NULL_HANDLE)
    {
        m_recreatePending = true;
        InvalidateCurrentImage();
        return;
    }
    present.waitSemaphoreCount = 1u;
    present.pWaitSemaphores = &renderFinished;
    present.swapchainCount = 1u;
    present.pSwapchains = &m_swapchain;
    present.pImageIndices = &m_currentImageIndex;
    // Frame pacing: every present gets an id; the next frame waits for an
    // earlier one to be shown (WaitForPresentPacing).
    VkPresentIdKHR presentIdInfo{ VK_STRUCTURE_TYPE_PRESENT_ID_KHR };
    const bool pacing = IsPresentPacingActive();
    uint64_t presentId = 0u;
    if (pacing)
    {
        presentId = m_lastPresentId + 1u;
        presentIdInfo.swapchainCount = 1u;
        presentIdInfo.pPresentIds = &presentId;
        present.pNext = &presentIdInfo;
    }
    const uint64_t submittedFenceValue = m_currentImageIndex < m_imageFenceValues.size()
        ? m_imageFenceValues[m_currentImageIndex]
        : 0u;
    const TextureHandle presentedHandle = m_currentImageIndex < m_backbufferTextures.size()
        ? m_backbufferTextures[m_currentImageIndex]
        : TextureHandle::Invalid();
    m_device->GetTimeline().Event("presentCall");
    const VkResult result = m_device->TrackResult(vkQueuePresentKHR(m_device->GetGraphicsQueue(), &present));
    m_device->GetTimeline().Event("presentReturn");
    if (pacing && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR))
        m_lastPresentId = presentId;
    StampSwapchainBackbufferState(*m_device, presentedHandle, ResourceState::Present, submittedFenceValue);
    InvalidateCurrentImage();

    if (result == VK_SUCCESS)
    {
        if (m_device)
        {
            const auto presentEnd = std::chrono::steady_clock::now();
            m_device->SetBackendPresentTime(
                std::chrono::duration<float, std::milli>(presentEnd - presentStart).count());
        }
        return;
    }

    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
    {
        if (m_device)
        {
            const auto presentEnd = std::chrono::steady_clock::now();
            m_device->SetBackendPresentTime(
                std::chrono::duration<float, std::milli>(presentEnd - presentStart).count());
        }
        m_recreatePending = true;
        return;
    }

    if (m_device)
    {
        const auto presentEnd = std::chrono::steady_clock::now();
        m_device->SetBackendPresentTime(
            std::chrono::duration<float, std::milli>(presentEnd - presentStart).count());
    }
    m_recreatePending = true;
    Debug::LogError("VulkanSwapchain: vkQueuePresentKHR failed (%d)", static_cast<int>(result));
}

void VulkanSwapchain::Resize(uint32_t width, uint32_t height)
{
    m_width = width;
    m_height = height;

    InvalidateCurrentImage();
    m_recreatePending = true;

    if (width == 0u || height == 0u)
        return;
}

TextureHandle VulkanSwapchain::GetBackbufferTexture(uint32_t index) const
{
    if (UsesProxy())
        return HasUsableBackbuffer() ? m_proxyTexture : TextureHandle::Invalid();
    if (!HasUsableBackbuffer() || index != m_currentImageIndex)
        return TextureHandle::Invalid();
    return index < m_backbufferTextures.size() ? m_backbufferTextures[index] : TextureHandle::Invalid();
}

RenderTargetHandle VulkanSwapchain::GetBackbufferRenderTarget(uint32_t index) const
{
    if (UsesProxy())
        return HasUsableBackbuffer() ? m_proxyRT : RenderTargetHandle::Invalid();
    if (!HasUsableBackbuffer() || index != m_currentImageIndex)
        return RenderTargetHandle::Invalid();
    return index < m_backbufferRTs.size() ? m_backbufferRTs[index] : RenderTargetHandle::Invalid();
}

VkSemaphore VulkanSwapchain::GetImageAvailableSemaphore() const noexcept
{
    if (m_imageAvailableSemaphores.empty())
        return VK_NULL_HANDLE;
    return m_imageAvailableSemaphores[m_currentAcquireSemaphoreIndex % static_cast<uint32_t>(m_imageAvailableSemaphores.size())];
}

VkSemaphore VulkanSwapchain::GetRenderFinishedSemaphore() const noexcept
{
    if (m_renderFinishedSemaphores.empty())
        return VK_NULL_HANDLE;
    return m_currentImageIndex < m_renderFinishedSemaphores.size() ? m_renderFinishedSemaphores[m_currentImageIndex] : VK_NULL_HANDLE;
}

bool VulkanSwapchain::CreatePresentProxy()
{
    RenderTargetDesc desc{};
    desc.width = m_width;
    desc.height = m_height;
    desc.hasColor = true;
    desc.hasDepth = false;
    desc.colorFormat = m_engineColorFormat;
    m_proxyRT = m_device->CreateRenderTarget(desc);
    const auto* rt = m_device->GetResources().renderTargets.Get(m_proxyRT);
    auto* tex = rt ? m_device->GetResources().textures.Get(rt->colorHandle) : nullptr;
    if (!tex || tex->format != m_colorFormat)
    {
        Debug::LogWarning("VulkanSwapchain: stand-in backbuffer not created, acquire stays at frame start");
        DestroyPresentProxy();
        return false;
    }
    tex->presentProxy = true;
    m_proxyTexture = rt->colorHandle;

    VkCommandPoolCreateInfo pci{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = m_device->GetGraphicsQueueFamily();
    if (vkCreateCommandPool(m_device->GetVkDevice(), &pci, nullptr, &m_blitPool) != VK_SUCCESS)
    {
        DestroyPresentProxy();
        return false;
    }
    const uint32_t count = static_cast<uint32_t>(m_images.size());
    m_blitCommands.assign(count, VK_NULL_HANDLE);
    // Only the heavy-load path submits the copy separately in Present.
    if (m_heavyLoadMailbox)
        m_blitFences.assign(count, VK_NULL_HANDLE);
    VkCommandBufferAllocateInfo ai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    ai.commandPool = m_blitPool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = count;
    VkFenceCreateInfo fci{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    bool ok = count > 0u && vkAllocateCommandBuffers(m_device->GetVkDevice(), &ai, m_blitCommands.data()) == VK_SUCCESS;
    for (uint32_t i = 0u; ok && i < m_blitFences.size(); ++i)
        ok = vkCreateFence(m_device->GetVkDevice(), &fci, nullptr, &m_blitFences[i]) == VK_SUCCESS;
    if (!ok)
    {
        DestroyPresentProxy();
        return false;
    }
    m_proxyAcquireCounter = 0u;
    Debug::Log("VulkanSwapchain: stand-in backbuffer %ux%u, acquire at %s", m_width, m_height, m_heavyLoadMailbox ? "present" : "submit if needed");
    return true;
}

void VulkanSwapchain::DestroyPresentProxy()
{
    if (!m_device)
        return;
    const bool any = m_blitPool != VK_NULL_HANDLE || m_proxyRT.IsValid();
    // Rare (mode switch, resize): frame and copies may still use it.
    if (any && !m_device->WaitDeviceIdle())
    {
        m_device->ParkUnfinishedSubmit(m_blitPool, std::move(m_blitFences));
    }
    else
    {
        for (VkFence fence : m_blitFences)
            if (fence)
                vkDestroyFence(m_device->GetVkDevice(), fence, nullptr);
        if (m_blitPool)
            vkDestroyCommandPool(m_device->GetVkDevice(), m_blitPool, nullptr);
    }
    m_blitFences.clear();
    m_blitCommands.clear();
    m_blitPool = VK_NULL_HANDLE;
    if (m_proxyRT.IsValid())
        m_device->DestroyRenderTarget(m_proxyRT);
    m_proxyRT = RenderTargetHandle::Invalid();
    m_proxyTexture = TextureHandle::Invalid();
    m_acquireAtPresent = false;
}

VkCommandBuffer VulkanSwapchain::PrepareDeferredCopy(uint32_t& timelineSpan)
{
    if (!m_deferredAcquire || m_hasAcquiredImage)
        return VK_NULL_HANDLE;

    m_device->GetTimeline().Event("lateAcquire");
    AcquireBackbuffer(false);
    if (!m_hasAcquiredImage)
        return VK_NULL_HANDLE;

    // AcquireBackbuffer waited for this image's previous submission, including
    // its copy. Its command buffer can now be reset without a separate fence.
    if (!RecordProxyCopy(m_currentImageIndex, timelineSpan))
    {
        Debug::LogError("VulkanSwapchain: deferred copy recording failed");
        InvalidateCurrentImage();
        m_recreatePending = true;
        return VK_NULL_HANDLE;
    }
    return m_blitCommands[m_currentImageIndex];
}

bool VulkanSwapchain::RecordProxyCopy(uint32_t imageIndex, uint32_t& timelineSpan)
{
    auto* proxy = m_device->GetResources().textures.Get(m_proxyTexture);
    if (!proxy || imageIndex >= m_blitCommands.size())
        return false;
    const VkCommandBuffer cmd = m_blitCommands[imageIndex];
    if (vkResetCommandBuffer(cmd, 0u) != VK_SUCCESS)
        return false;
    VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS)
        return false;
    timelineSpan = m_device->GetTimeline().BeginSpan(cmd, QueueType::Graphics);

    // Stand-in: everything submitted before on this queue (the frame) wrote it.
    VkImageMemoryBarrier toCopy[2]{};
    toCopy[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toCopy[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    toCopy[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    toCopy[0].oldLayout = proxy->contentsUndefined ? VK_IMAGE_LAYOUT_UNDEFINED : m_device->GetAuthoritativeTextureLayout(*proxy);
    toCopy[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    toCopy[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toCopy[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toCopy[0].image = proxy->image;
    toCopy[0].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u };
    toCopy[1] = toCopy[0];
    toCopy[1].srcAccessMask = 0u;
    toCopy[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toCopy[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toCopy[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toCopy[1].image = m_images[imageIndex];
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0u,
                         0u, nullptr, 0u, nullptr, 2u, toCopy);
    VkImageCopy region{};
    region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u };
    region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u };
    region.extent = { std::min(proxy->width, m_width), std::min(proxy->height, m_height), 1u };
    vkCmdCopyImage(cmd, proxy->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   m_images[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &region);
    VkImageMemoryBarrier toPresent = toCopy[1];
    toPresent.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toPresent.dstAccessMask = 0u;
    toPresent.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0u,
                         0u, nullptr, 0u, nullptr, 1u, &toPresent);
    m_device->GetTimeline().EndSpan(cmd, timelineSpan);
    if (vkEndCommandBuffer(cmd) != VK_SUCCESS)
        return false;
    // The stand-in stays in TRANSFER_SRC = its "Present" state; the next frame
    // transitions it from there (srcStage of Present covers this copy).
    proxy->contentsUndefined = false;
    m_device->SetAuthoritativeTextureState(*proxy, ResourceState::Present, ResourceStateAuthority::BackendResource,
                                           proxy->stateRecord.lastSubmissionFenceValue);
    return true;
}

void VulkanSwapchain::PresentFromProxy()
{
    const auto presentStart = std::chrono::steady_clock::now();
    auto* proxy = m_device->GetResources().textures.Get(m_proxyTexture);
    if (!proxy || m_imageAvailableSemaphores.empty())
    {
        m_recreatePending = true;
        return;
    }
    const VkDevice device = m_device->GetVkDevice();
    m_currentAcquireSemaphoreIndex = m_proxyAcquireCounter++ % static_cast<uint32_t>(m_imageAvailableSemaphores.size());
    const VkSemaphore imageAvailable = m_imageAvailableSemaphores[m_currentAcquireSemaphoreIndex];

    uint32_t imageIndex = 0u;
    const VkResult acquire = m_device->TrackResult(vkAcquireNextImageKHR(device, m_swapchain, UINT64_MAX, imageAvailable, VK_NULL_HANDLE, &imageIndex));
    m_device->GetTimeline().Event("acquired");
    if (acquire == VK_ERROR_OUT_OF_DATE_KHR || (acquire != VK_SUCCESS && acquire != VK_SUBOPTIMAL_KHR) ||
        imageIndex >= m_images.size() || imageIndex >= m_blitCommands.size())
    {
        m_recreatePending = true;
        return;
    }

    // The copy of this image's last frame is finished (normally long ago).
    if (m_device->TrackResult(vkWaitForFences(device, 1u, &m_blitFences[imageIndex], VK_TRUE, UINT64_MAX)) != VK_SUCCESS)
        return;
    vkResetFences(device, 1u, &m_blitFences[imageIndex]);
    uint32_t copySpan = VulkanGpuTimeline::kNoSpan;
    if (!RecordProxyCopy(imageIndex, copySpan))
    {
        m_recreatePending = true;
        return;
    }
    const VkCommandBuffer cmd = m_blitCommands[imageIndex];
    const VkSemaphore renderFinished = m_renderFinishedSemaphores[imageIndex];
    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.waitSemaphoreCount = 1u;
    submit.pWaitSemaphores = &imageAvailable;
    submit.pWaitDstStageMask = &waitStage;
    submit.commandBufferCount = 1u;
    submit.pCommandBuffers = &cmd;
    submit.signalSemaphoreCount = 1u;
    submit.pSignalSemaphores = &renderFinished;
    if (m_device->TrackResult(vkQueueSubmit(m_device->GetGraphicsQueue(), 1u, &submit, m_blitFences[imageIndex])) != VK_SUCCESS)
    {
        Debug::LogError("VulkanSwapchain: stand-in copy submit failed");
        m_recreatePending = true;
        return;
    }

    m_device->GetTimeline().MarkSubmit(copySpan);
    VkPresentInfoKHR present{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    present.waitSemaphoreCount = 1u;
    present.pWaitSemaphores = &renderFinished;
    present.swapchainCount = 1u;
    present.pSwapchains = &m_swapchain;
    present.pImageIndices = &imageIndex;
    m_device->GetTimeline().Event("presentCall");
    const VkResult result = m_device->TrackResult(vkQueuePresentKHR(m_device->GetGraphicsQueue(), &present));
    m_device->GetTimeline().Event("presentReturn");
    m_device->SetBackendPresentTime(
        std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - presentStart).count());
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
        m_recreatePending = true;
    else if (result != VK_SUCCESS)
    {
        m_recreatePending = true;
        Debug::LogError("VulkanSwapchain: vkQueuePresentKHR failed (%d)", static_cast<int>(result));
    }
}

void VulkanSwapchain::NotifyCurrentImageSubmitted(uint64_t fenceValue) noexcept
{
    if (!m_hasAcquiredImage)
        return;
    if (m_currentImageIndex >= m_imageFenceValues.size())
        return;

    m_imageFenceValues[m_currentImageIndex] = fenceValue;
    if (m_currentImageIndex < m_backbufferTextures.size())
        StampSwapchainBackbufferState(*m_device,
                                      m_backbufferTextures[m_currentImageIndex],
                                      ResourceState::Present,
                                      fenceValue);
}

} // namespace engine::renderer::vulkan
