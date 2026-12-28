#include "VulkanDevice.hpp"
#include "VulkanIdle.hpp"
#include "VKShaderReflector.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/TextureFormatUtils.hpp"
#include "renderer/RenderWorldViews.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string_view>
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

#include "VulkanMeshShader.hpp"

namespace engine::renderer::vulkan {
    namespace {

        VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
            VkDebugUtilsMessageTypeFlagsEXT,
            const VkDebugUtilsMessengerCallbackDataEXT* data,
            void*)
        {
            if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
                Debug::LogError("Vulkan: %s", data && data->pMessage ? data->pMessage : "unknown validation error");
            else if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
                Debug::LogWarning("Vulkan: %s", data && data->pMessage ? data->pMessage : "unknown validation warning");
            else
                Debug::Log("Vulkan: %s", data && data->pMessage ? data->pMessage : "validation");
            return VK_FALSE;
        }


        VkShaderStageFlags ToVkStageFlags(ShaderStageMask mask)
        {
            VkShaderStageFlags flags = 0u;
            if (HasFlag(mask, ShaderStageMask::Vertex))   flags |= VK_SHADER_STAGE_VERTEX_BIT;
            if (HasFlag(mask, ShaderStageMask::Fragment)) flags |= VK_SHADER_STAGE_FRAGMENT_BIT;
            if (HasFlag(mask, ShaderStageMask::Compute))  flags |= VK_SHADER_STAGE_COMPUTE_BIT;
            if (HasFlag(mask, ShaderStageMask::Geometry)) flags |= VK_SHADER_STAGE_GEOMETRY_BIT;
            if (HasFlag(mask, ShaderStageMask::Hull))     flags |= VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
            if (HasFlag(mask, ShaderStageMask::Domain))   flags |= VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
            if (HasFlag(mask, ShaderStageMask::Task))   flags |= VK_SHADER_STAGE_TASK_BIT_EXT;
            if (HasFlag(mask, ShaderStageMask::Mesh))   flags |= VK_SHADER_STAGE_MESH_BIT_EXT;
            return flags;
        }

        VkDescriptorType ToVkDescriptorType(DescriptorType type, bool usesDynamicOffset = false)
        {
            switch (type)
            {
            case DescriptorType::ConstantBuffer:  return usesDynamicOffset ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                                                                           : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            case DescriptorType::ShaderResource:  return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            case DescriptorType::UnorderedAccess: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            case DescriptorType::Sampler:         return VK_DESCRIPTOR_TYPE_SAMPLER;
            case DescriptorType::StorageBuffer:   return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            default: return VK_DESCRIPTOR_TYPE_MAX_ENUM;
            }
        }

        constexpr size_t QueueIndex(QueueType queue) noexcept
        {
            switch (queue)
            {
            case QueueType::Graphics: return 0u;
            case QueueType::Compute: return 1u;
            case QueueType::Transfer: return 2u;
            default: return 0u;
            }
        }

        const char* QueueName(QueueType queue) noexcept
        {
            switch (queue)
            {
            case QueueType::Graphics: return "Graphics";
            case QueueType::Compute: return "Compute";
            case QueueType::Transfer: return "Transfer";
            default: return "Unknown";
            }
        }

        void DestroyDebugMessenger(VkInstance instance, VkDebugUtilsMessengerEXT messenger)
        {
            if (!instance || !messenger)
                return;
            auto fn = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
            if (fn)
                fn(instance, messenger, nullptr);
        }

        VkImageAspectFlags AspectMaskForVkFormat(VkFormat format)
        {
            switch (format)
            {
            case VK_FORMAT_D16_UNORM:
            case VK_FORMAT_X8_D24_UNORM_PACK32:
            case VK_FORMAT_D32_SFLOAT:
                return VK_IMAGE_ASPECT_DEPTH_BIT;
            case VK_FORMAT_S8_UINT:
                return VK_IMAGE_ASPECT_STENCIL_BIT;
            case VK_FORMAT_D16_UNORM_S8_UINT:
            case VK_FORMAT_D24_UNORM_S8_UINT:
            case VK_FORMAT_D32_SFLOAT_S8_UINT:
                return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
            default:
                return VK_IMAGE_ASPECT_COLOR_BIT;
            }
        }

        struct DepthFormatSupportInfo
        {
            VkFormatFeatureFlags optimalFeatures = 0u;
            bool depthAttachment = false;
            bool sampled = false;
            bool linearFilter = false;
            bool combinedUsage = false;
        };

        DepthFormatSupportInfo QueryDepthFormatSupport(VkPhysicalDevice physicalDevice, VkFormat format, bool requireLinearFiltering = false)
        {
            DepthFormatSupportInfo info{};

            VkFormatProperties props{};
            vkGetPhysicalDeviceFormatProperties(physicalDevice, format, &props);

            info.optimalFeatures = props.optimalTilingFeatures;
            info.depthAttachment = (info.optimalFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0u;
            info.sampled = (info.optimalFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0u;
            info.linearFilter = !requireLinearFiltering || ((info.optimalFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0u);

            VkImageFormatProperties imageProps{};
            const VkResult imageFormatResult = vkGetPhysicalDeviceImageFormatProperties(
                physicalDevice,
                format,
                VK_IMAGE_TYPE_2D,
                VK_IMAGE_TILING_OPTIMAL,
                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                0u,
                &imageProps);
            info.combinedUsage = (imageFormatResult == VK_SUCCESS);
            return info;
        }

        bool SupportsDepthAttachmentSampling(VkPhysicalDevice physicalDevice, VkFormat format, bool requireLinearFiltering = false)
        {
            const DepthFormatSupportInfo info = QueryDepthFormatSupport(physicalDevice, format, requireLinearFiltering);
            return info.depthAttachment && info.sampled && info.linearFilter && info.combinedUsage;
        }

        void LogDepthFormatSupport(VkPhysicalDevice physicalDevice, VkFormat format, const char* reason, bool requireLinearFiltering = false)
        {
            const DepthFormatSupportInfo info = QueryDepthFormatSupport(physicalDevice, format, requireLinearFiltering);

            if (!info.depthAttachment || !info.sampled || !info.linearFilter || !info.combinedUsage)
            {
                Debug::LogWarning(
                    "VulkanDepthFormat: format=%d is missing required shadow-map capabilities (attachment=%d sampled=%d linear=%d combinedUsage=%d)",
                    static_cast<int>(format),
                    info.depthAttachment ? 1 : 0,
                    info.sampled ? 1 : 0,
                    info.linearFilter ? 1 : 0,
                    info.combinedUsage ? 1 : 0);
            }
        }

        VkFormat FindSupportedDepthFormat(VkPhysicalDevice physicalDevice)
        {
            const std::array<VkFormat, 2> candidates{
                VK_FORMAT_D24_UNORM_S8_UINT,
                VK_FORMAT_D32_SFLOAT
            };
            for (VkFormat fmt : candidates)
            {
                if (SupportsDepthAttachmentSampling(physicalDevice, fmt))
                    return fmt;
            }
            return VK_FORMAT_D32_SFLOAT;
        }

    } // namespace

    namespace {

        VkAccessFlags AccessMaskForImageLayout(VkImageLayout layout) noexcept
        {
            switch (layout)
            {
            case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return VK_ACCESS_TRANSFER_WRITE_BIT;
            case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return VK_ACCESS_TRANSFER_READ_BIT;
            case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: return VK_ACCESS_SHADER_READ_BIT;
            case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL: return VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL: return VK_ACCESS_SHADER_READ_BIT;
            case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR: return 0u;
            case VK_IMAGE_LAYOUT_UNDEFINED:
            default: return 0u;
            }
        }

        VkPipelineStageFlags StageMaskForImageLayout(VkImageLayout layout) noexcept
        {
            switch (layout)
            {
            case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
            case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
                return VK_PIPELINE_STAGE_TRANSFER_BIT;
            case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
                return VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
                return VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
                return VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
                return VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
            case VK_IMAGE_LAYOUT_UNDEFINED:
            default:
                return VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
            }
        }

    } // namespace

    VulkanDevice::VulkanDevice() = default;
    VulkanDevice::~VulkanDevice() { Shutdown(); }

    void VulkanDevice::ResetBackendFrameDiagnostics() noexcept
    {
        std::lock_guard<std::mutex> lock(m_backendDiagnosticsMutex);
        m_backendDiagnostics = {};
        // Stalls since the last frame began (also those before BeginFrame,
        // e.g. uploads during the scene update).
        m_backendDiagnostics.cpuStallMs = m_pendingCpuStallMs;
        m_backendDiagnostics.cpuStalls = m_pendingCpuStalls;
        m_pendingCpuStallMs = 0.0f;
        m_pendingCpuStalls = 0u;
    }

    void VulkanDevice::AddBackendCpuStall(float ms) noexcept
    {
        std::lock_guard<std::mutex> lock(m_backendDiagnosticsMutex);
        m_pendingCpuStallMs += ms;
        ++m_pendingCpuStalls;
    }

    void VulkanDevice::AddBackendAcquireTime(float ms) noexcept
    {
        std::lock_guard<std::mutex> lock(m_backendDiagnosticsMutex);
        m_backendDiagnostics.acquireMs += ms;
    }

    void VulkanDevice::AddBackendQueueSubmitTime(float ms) noexcept
    {
        std::lock_guard<std::mutex> lock(m_backendDiagnosticsMutex);
        m_backendDiagnostics.queueSubmitMs += ms;
    }

    void VulkanDevice::SetBackendPresentTime(float ms) noexcept
    {
        std::lock_guard<std::mutex> lock(m_backendDiagnosticsMutex);
        m_backendDiagnostics.presentMs = ms;
    }

    void VulkanDevice::AddBackendDescriptorRematerialization() noexcept
    {
        std::lock_guard<std::mutex> lock(m_backendDiagnosticsMutex);
        ++m_backendDiagnostics.descriptorRematerializations;
    }

    void VulkanDevice::AddBackendDescriptorSetAllocation() noexcept
    {
        std::lock_guard<std::mutex> lock(m_backendDiagnosticsMutex);
        ++m_backendDiagnostics.descriptorSetAllocations;
    }

    void VulkanDevice::AddBackendDescriptorSetUpdate() noexcept
    {
        std::lock_guard<std::mutex> lock(m_backendDiagnosticsMutex);
        ++m_backendDiagnostics.descriptorSetUpdates;
    }

    void VulkanDevice::AddBackendDescriptorSetBind() noexcept
    {
        std::lock_guard<std::mutex> lock(m_backendDiagnosticsMutex);
        ++m_backendDiagnostics.descriptorSetBinds;
    }

    void VulkanDevice::SetBackendGpuFrameTime(float ms) noexcept
    {
        std::lock_guard<std::mutex> lock(m_backendDiagnosticsMutex);
        m_backendDiagnostics.gpuFrameMs = ms;
    }

    void VulkanDevice::WriteBeginTimestamp(VkCommandBuffer cmd, uint32_t frameSlot) noexcept
    {
        if (!m_timestampSupported || m_timestampQueryPool == VK_NULL_HANDLE)
            return;
        const uint32_t base = frameSlot * 2u;
        if (frameSlot < static_cast<uint32_t>(m_timestampWritten.size()))
            m_timestampWritten[frameSlot] = false;
        vkCmdResetQueryPool(cmd, m_timestampQueryPool, base, 2u);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m_timestampQueryPool, base);
    }

    bool VulkanDevice::CreatePassQueryPool() noexcept
    {
        DestroyPassQueryPool();
        if (!m_timestampSupported || m_device == VK_NULL_HANDLE || m_framesInFlight == 0u)
            return false;
        VkQueryPoolCreateInfo qpci{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        qpci.queryType  = VK_QUERY_TYPE_TIMESTAMP;
        qpci.queryCount = m_framesInFlight * kPassTimestampCapacity;
        if (vkCreateQueryPool(m_device, &qpci, nullptr, &m_passQueryPool) != VK_SUCCESS)
        {
            m_passQueryPool = VK_NULL_HANDLE;
            return false;
        }
        m_passSlots.assign(m_framesInFlight, PassTimestampSlot{});
        return true;
    }

    void VulkanDevice::DestroyPassQueryPool() noexcept
    {
        if (m_passQueryPool != VK_NULL_HANDLE && m_device != VK_NULL_HANDLE)
            vkDestroyQueryPool(m_device, m_passQueryPool, nullptr);
        m_passQueryPool = VK_NULL_HANDLE;
        m_passSlots.clear();
        m_completedPassFrames.clear();
    }

    void VulkanDevice::SetGpuTimelineEnabled(bool enabled)
    {
        if (enabled == m_timeline.IsEnabled())
            return;
        if (!WaitDeviceIdle())
            return;  // frames in flight may still use the pool
        m_timeline.SetEnabled(enabled);
    }

    void VulkanDevice::SetGpuTimestampsEnabled(bool enabled)
    {
        if (enabled == m_passTimestampsEnabled)
            return;
        if (!WaitDeviceIdle())
            return;  // frames in flight may still use the pool
        if (!enabled)
        {
            DestroyPassQueryPool();
            m_passTimestampsEnabled = false;
            return;
        }
        if (!CreatePassQueryPool())
        {
            Debug::LogWarning("VulkanDevice.cpp: creating the pass timestamp query pool failed, GPU timing stays off");
            return;
        }
        m_passTimestampsEnabled = true;
    }

    void VulkanDevice::ResetPassTimestampsIfNeeded(VkCommandBuffer cmd) noexcept
    {
        if (!m_passTimestampsEnabled || m_passQueryPool == VK_NULL_HANDLE
            || m_currentFrameSlot >= m_passSlots.size())
            return;
        PassTimestampSlot& slot = m_passSlots[m_currentFrameSlot];
        if (!slot.needsReset)
            return;
        vkCmdResetQueryPool(cmd, m_passQueryPool, m_currentFrameSlot * kPassTimestampCapacity, kPassTimestampCapacity);
        slot.needsReset = false;
    }

    uint32_t VulkanDevice::WritePassTimestamp(VkCommandBuffer cmd) noexcept
    {
        if (!m_passTimestampsEnabled || m_passQueryPool == VK_NULL_HANDLE
            || m_currentFrameSlot >= m_passSlots.size())
            return kInvalidGpuTimestamp;
        PassTimestampSlot& slot = m_passSlots[m_currentFrameSlot];
        if (slot.needsReset || slot.written >= kPassTimestampCapacity)
            return kInvalidGpuTimestamp;
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_passQueryPool,
                            m_currentFrameSlot * kPassTimestampCapacity + slot.written);
        slot.pending = true;
        return slot.written++;
    }

    void VulkanDevice::ReadBackPassTimestamps(uint32_t frameSlot)
    {
        if (!m_passTimestampsEnabled || m_passQueryPool == VK_NULL_HANDLE || frameSlot >= m_passSlots.size())
            return;
        PassTimestampSlot& slot = m_passSlots[frameSlot];
        if (slot.pending && slot.written > 0u)
        {
            // Each result is followed by its availability word.
            std::vector<uint64_t> data(static_cast<size_t>(slot.written) * 2u, 0u);
            const VkResult res = vkGetQueryPoolResults(
                m_device, m_passQueryPool, frameSlot * kPassTimestampCapacity, slot.written,
                data.size() * sizeof(uint64_t), data.data(), 2u * sizeof(uint64_t),
                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
            if (res == VK_SUCCESS || res == VK_NOT_READY)
            {
                GpuTimestampFrame frame;
                frame.frameId = slot.frameId;
                frame.timestampsMs.assign(slot.written, 0.0);
                frame.valid.assign(slot.written, false);
                const double toMs = static_cast<double>(m_timestampPeriod) * 1e-6;
                uint64_t origin = 0u;
                bool haveOrigin = false;
                for (uint32_t i = 0u; i < slot.written; ++i)
                {
                    if (data[i * 2u + 1u] == 0u)
                        continue;
                    if (!haveOrigin)
                    {
                        origin = data[i * 2u];
                        haveOrigin = true;
                    }
                    // Pass timestamps may come from graphics or compute: the difference
                    // modulo the narrower width is right for both (frames are far below a wrap).
                    frame.timestampsMs[i] = static_cast<double>(
                        VulkanGpuTimeline::TickDelta(data[i * 2u], origin, m_timeline.MinTimestampBits())) * toMs;
                    frame.valid[i] = true;
                }
                if (haveOrigin)
                    frame.originCpuMs = m_timeline.TickToCpuMs(origin);
                m_completedPassFrames.push_back(std::move(frame));
            }
        }
        slot.frameId = m_frameIndex;
        slot.written = 0u;
        slot.needsReset = true;
        slot.pending = false;
    }

    void VulkanDevice::TakeCompletedGpuTimestamps(std::vector<GpuTimestampFrame>& out)
    {
        for (GpuTimestampFrame& frame : m_completedPassFrames)
            out.push_back(std::move(frame));
        m_completedPassFrames.clear();
    }

    void VulkanDevice::WriteEndTimestamp(VkCommandBuffer cmd, uint32_t frameSlot) noexcept
    {
        if (!m_timestampSupported || m_timestampQueryPool == VK_NULL_HANDLE)
            return;
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                            m_timestampQueryPool, frameSlot * 2u + 1u);
        if (frameSlot < static_cast<uint32_t>(m_timestampWritten.size()))
            m_timestampWritten[frameSlot] = true;
    }


    bool VulkanDevice::CreateInstance(const DeviceDesc& desc)
    {
        std::vector<const char*> layers;
        std::vector<const char*> extensions;

#if defined(KROM_VULKAN_HAS_GLFW) && KROM_VULKAN_HAS_GLFW
        uint32_t glfwExtensionCount = 0u;
        const char** glfwExtensions = glfwGetRequiredInstanceExtensions(&glfwExtensionCount);
        if (glfwExtensions)
            extensions.assign(glfwExtensions, glfwExtensions + glfwExtensionCount);
#endif

        if (extensions.empty())
        {
            extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);

#ifdef _WIN32
            extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#endif
        }

#ifdef __APPLE__
        extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
#endif

        if (desc.enableDebugLayer)
        {
            layers.push_back("VK_LAYER_KHRONOS_validation");
            extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            m_debugEnabled = true;
        }

        VkApplicationInfo appInfo{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
        appInfo.pApplicationName = desc.appName.empty() ? "KROM Vulkan" : desc.appName.c_str();
        appInfo.applicationVersion = VK_MAKE_API_VERSION(0, 0, 1, 0);
        appInfo.pEngineName = "KROM";
        appInfo.engineVersion = VK_MAKE_API_VERSION(0, 0, 7, 0);
        appInfo.apiVersion = VK_API_VERSION_1_2;

        VkInstanceCreateInfo ci{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
#ifdef __APPLE__
        ci.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
#endif
        ci.pApplicationInfo = &appInfo;
        ci.enabledLayerCount = static_cast<uint32_t>(layers.size());
        ci.ppEnabledLayerNames = layers.empty() ? nullptr : layers.data();
        ci.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        ci.ppEnabledExtensionNames = extensions.data();

        if (vkCreateInstance(&ci, nullptr, &m_instance) != VK_SUCCESS)
        {
            Debug::LogError("VulkanDevice: vkCreateInstance failed");
            return false;
        }

        if (m_debugEnabled)
        {
            VkDebugUtilsMessengerCreateInfoEXT dbg{ VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
            dbg.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            dbg.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT |
                VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
            dbg.pfnUserCallback = &DebugCallback;

            auto fn = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(m_instance, "vkCreateDebugUtilsMessengerEXT"));
            if (fn)
                fn(m_instance, &dbg, nullptr, &m_debugMessenger);
        }

        return true;
    }

    bool VulkanDevice::PickPhysicalDevice(uint32_t adapterIndex)
    {
        uint32_t count = 0u;
        vkEnumeratePhysicalDevices(m_instance, &count, nullptr);
        if (count == 0u)
        {
            Debug::LogError("VulkanDevice: no Vulkan physical devices found");
            return false;
        }

        std::vector<VkPhysicalDevice> devices(count);
        vkEnumeratePhysicalDevices(m_instance, &count, devices.data());

        if (adapterIndex >= count)
            adapterIndex = 0u;

        m_physicalDevice = devices[adapterIndex];
        vkGetPhysicalDeviceMemoryProperties(m_physicalDevice, &m_memoryProperties);
        VkPhysicalDeviceFeatures deviceFeatures{};
        vkGetPhysicalDeviceFeatures(m_physicalDevice, &deviceFeatures);
        m_samplerAnisotropySupported = deviceFeatures.samplerAnisotropy == VK_TRUE;
        m_depthClampSupported = deviceFeatures.depthClamp == VK_TRUE;
        m_wireframeSupported = deviceFeatures.fillModeNonSolid == VK_TRUE;
        m_independentBlendSupported = deviceFeatures.independentBlend == VK_TRUE;
        m_imageCubeArraySupported = deviceFeatures.imageCubeArray == VK_TRUE;
        m_drawIndirectFirstInstance = deviceFeatures.drawIndirectFirstInstance == VK_TRUE;
        m_multiDrawIndirect = deviceFeatures.multiDrawIndirect == VK_TRUE;
        // SV_PrimitiveID in pixel shaders needs the Geometry capability in SPIR-V.
        m_geometryShaderSupported = deviceFeatures.geometryShader == VK_TRUE;

        uint32_t familyCount = 0u;
        vkGetPhysicalDeviceQueueFamilyProperties(m_physicalDevice, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(m_physicalDevice, &familyCount, families.data());

        bool foundGraphics = false;
        m_graphicsQueueFamily = 0u;
        m_computeQueueFamily = UINT32_MAX;
        m_transferQueueFamily = UINT32_MAX;

        for (uint32_t i = 0u; i < familyCount; ++i)
        {
            const VkQueueFlags flags = families[i].queueFlags;
            if (!foundGraphics && (flags & VK_QUEUE_GRAPHICS_BIT) != 0u)
            {
                m_graphicsQueueFamily = i;
                foundGraphics = true;
            }
            if ((flags & VK_QUEUE_COMPUTE_BIT) != 0u && (flags & VK_QUEUE_GRAPHICS_BIT) == 0u && m_computeQueueFamily == UINT32_MAX)
                m_computeQueueFamily = i;
            if ((flags & VK_QUEUE_TRANSFER_BIT) != 0u && (flags & VK_QUEUE_GRAPHICS_BIT) == 0u && (flags & VK_QUEUE_COMPUTE_BIT) == 0u && m_transferQueueFamily == UINT32_MAX)
                m_transferQueueFamily = i;
        }

        if (!foundGraphics)
        {
            Debug::LogError("VulkanDevice: no graphics queue family found");
            return false;
        }

        if (m_computeQueueFamily == UINT32_MAX)
            m_computeQueueFamily = m_graphicsQueueFamily;
        if (m_transferQueueFamily == UINT32_MAX)
        {
            for (uint32_t i = 0u; i < familyCount; ++i)
            {
                const VkQueueFlags flags = families[i].queueFlags;
                if ((flags & VK_QUEUE_TRANSFER_BIT) != 0u && i != m_graphicsQueueFamily)
                {
                    m_transferQueueFamily = i;
                    break;
                }
            }
        }
        if (m_transferQueueFamily == UINT32_MAX)
            m_transferQueueFamily = m_graphicsQueueFamily;

        VkPhysicalDeviceProperties deviceProps{};
        vkGetPhysicalDeviceProperties(m_physicalDevice, &deviceProps);
        m_timestampPeriod = deviceProps.limits.timestampPeriod;
        m_maxStorageBufferRange = deviceProps.limits.maxStorageBufferRange;
        m_maxPerStageStorageBuffers = deviceProps.limits.maxPerStageDescriptorStorageBuffers;
        m_maxSetStorageBuffers = deviceProps.limits.maxDescriptorSetStorageBuffers;
        VkPhysicalDeviceSubgroupProperties subgroup{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES };
        VkPhysicalDeviceProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
        properties.pNext = &subgroup;
        vkGetPhysicalDeviceProperties2(m_physicalDevice, &properties);
        m_waveArithmetic = (subgroup.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) &&
                           (subgroup.supportedOperations & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT);
        const char* early = std::getenv("KROM_RC_ASYNC_CLEAR");
        m_requestEarlyQueue = early && std::string_view(early) == "1" && m_graphicsQueueFamily < familyCount &&
            families[m_graphicsQueueFamily].queueCount >= 2 && (families[m_graphicsQueueFamily].queueFlags & VK_QUEUE_COMPUTE_BIT);
        m_timestampSupported = (m_graphicsQueueFamily < familyCount)
            && (families[m_graphicsQueueFamily].timestampValidBits > 0u);
        const auto familyBits = [&](uint32_t family) { return family < familyCount ? families[family].timestampValidBits : 0u; };
        m_queueTimestampBits[static_cast<uint32_t>(QueueType::Graphics)] = familyBits(m_graphicsQueueFamily);
        m_queueTimestampBits[static_cast<uint32_t>(QueueType::Compute)] = familyBits(m_computeQueueFamily);
        m_queueTimestampBits[static_cast<uint32_t>(QueueType::Transfer)] = familyBits(m_transferQueueFamily);

        return true;
    }

    bool VulkanDevice::CreateLogicalDevice(const DeviceDesc&)
    {
        const float priority[] = {1.0f, 1.0f};
        std::vector<uint32_t> uniqueFamilies;
        uniqueFamilies.push_back(m_graphicsQueueFamily);
        if (m_computeQueueFamily != m_graphicsQueueFamily)
            uniqueFamilies.push_back(m_computeQueueFamily);
        if (m_transferQueueFamily != m_graphicsQueueFamily && m_transferQueueFamily != m_computeQueueFamily)
            uniqueFamilies.push_back(m_transferQueueFamily);

        std::vector<VkDeviceQueueCreateInfo> queueInfos;
        queueInfos.reserve(uniqueFamilies.size());
        for (uint32_t familyIndex : uniqueFamilies)
        {
            VkDeviceQueueCreateInfo qci{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
            qci.queueFamilyIndex = familyIndex;
            qci.queueCount = familyIndex == m_graphicsQueueFamily && m_requestEarlyQueue ? 2u : 1u;
            qci.pQueuePriorities = priority;
            queueInfos.push_back(qci);
        }

        std::vector<const char*> extensions{
            VK_KHR_SWAPCHAIN_EXTENSION_NAME,
            VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME,
            // Ermöglicht VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT: UAV-Slots im
            // globalen Descriptor-Set-Layout müssen dann nicht beschrieben sein,
            // solange kein aktiver Shader auf sie zugreift.
            VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME
        };

#ifdef __APPLE__
        uint32_t deviceExtensionCount = 0u;
        vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &deviceExtensionCount, nullptr);
        std::vector<VkExtensionProperties> availableDeviceExtensions(deviceExtensionCount);
        vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &deviceExtensionCount,
                                             availableDeviceExtensions.data());
        const bool hasPortabilitySubset = std::any_of(
            availableDeviceExtensions.begin(), availableDeviceExtensions.end(),
            [](const VkExtensionProperties& extension)
            {
                return std::string_view(extension.extensionName) == VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME;
            });
        if (hasPortabilitySubset)
            extensions.push_back(VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME);
#endif

        VkPhysicalDeviceDescriptorIndexingFeaturesEXT descriptorIndexing{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES_EXT
        };
        descriptorIndexing.descriptorBindingPartiallyBound = VK_TRUE;

        // Frame pacing (optional): present ids + waiting until a present was
        // shown, so the CPU follows the display under FIFO (see
        // VulkanSwapchain::WaitForPresentPacing). Without them nothing changes.
        VkPhysicalDevicePresentIdFeaturesKHR presentId{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR };
        VkPhysicalDevicePresentWaitFeaturesKHR presentWait{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR };
        m_presentWaitSupported = false;
        {
            uint32_t count = 0u;
            vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &count, nullptr);
            std::vector<VkExtensionProperties> available(count);
            vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &count, available.data());
            const auto has = [&](const char* name) {
                return std::any_of(available.begin(), available.end(),
                                   [&](const VkExtensionProperties& e) { return std::string_view(e.extensionName) == name; });
            };
            if (has(VK_KHR_PRESENT_ID_EXTENSION_NAME) && has(VK_KHR_PRESENT_WAIT_EXTENSION_NAME))
            {
                VkPhysicalDevicePresentIdFeaturesKHR queryId{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR };
                VkPhysicalDevicePresentWaitFeaturesKHR queryWait{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR };
                queryId.pNext = &queryWait;
                VkPhysicalDeviceFeatures2 features2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
                features2.pNext = &queryId;
                vkGetPhysicalDeviceFeatures2(m_physicalDevice, &features2);
                if (queryId.presentId == VK_TRUE && queryWait.presentWait == VK_TRUE)
                {
                    extensions.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
                    extensions.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
                    presentId.presentId = VK_TRUE;
                    presentWait.presentWait = VK_TRUE;
                    presentId.pNext = &presentWait;
                    descriptorIndexing.pNext = &presentId;
                    m_presentWaitSupported = true;
                }
            }
        }

        // Diagnostics (frame timeline): GPU ticks on the CPU clock. Extension only, no feature.
        m_calibratedTimestampsEnabled = false;
        {
            uint32_t count = 0u;
            vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &count, nullptr);
            std::vector<VkExtensionProperties> available(count);
            vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &count, available.data());
            if (std::any_of(available.begin(), available.end(), [](const VkExtensionProperties& e) {
                    return std::string_view(e.extensionName) == VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME; }))
            {
                extensions.push_back(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
                m_calibratedTimestampsEnabled = true;
            }
        }

        // Diagnostics only (KROM_VK_PIPELINE_STATS=1): register and instruction
        // counts the driver reports per shader, logged at pipeline creation.
        VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pipelineExecutable{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR };
        m_pipelineStatsEnabled = false;
        if (const char* statsEnv = std::getenv("KROM_VK_PIPELINE_STATS"); statsEnv && statsEnv[0] == '1')
        {
            uint32_t count = 0u;
            vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &count, nullptr);
            std::vector<VkExtensionProperties> available(count);
            vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &count, available.data());
            const bool hasExtension = std::any_of(available.begin(), available.end(), [](const VkExtensionProperties& e) {
                return std::string_view(e.extensionName) == VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME;
            });
            if (hasExtension)
            {
                extensions.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
                pipelineExecutable.pipelineExecutableInfo = VK_TRUE;
                pipelineExecutable.pNext = descriptorIndexing.pNext;
                descriptorIndexing.pNext = &pipelineExecutable;
                m_pipelineStatsEnabled = true;
            }
            else
                Debug::LogWarning("VulkanDevice: KROM_VK_PIPELINE_STATS set, but the driver lacks %s",
                                  VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
        }

        m_maxMeshTaskGroups = 0u;
        m_drawMeshTasks = nullptr;
        VkPhysicalDeviceMeshShaderFeaturesEXT meshFeatures{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT };
        const char* disableMesh = std::getenv("KROM_DISABLE_MESH_SHADER");
        VkPhysicalDeviceProperties adapter{};
        vkGetPhysicalDeviceProperties(m_physicalDevice, &adapter);
        if (adapter.apiVersion >= VK_API_VERSION_1_2 && m_drawIndirectFirstInstance &&
            !(disableMesh && disableMesh[0] == '1'))
        {
            uint32_t count = 0u;
            vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &count, nullptr);
            std::vector<VkExtensionProperties> available(count);
            vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &count, available.data());
            if (std::any_of(available.begin(), available.end(), [](const auto& e) {
                return std::string_view(e.extensionName) == VK_EXT_MESH_SHADER_EXTENSION_NAME;
            }))
            {
                VkPhysicalDeviceFeatures2 features{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
                features.pNext = &meshFeatures;
                vkGetPhysicalDeviceFeatures2(m_physicalDevice, &features);
                VkPhysicalDeviceMeshShaderPropertiesEXT limits{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT };
                VkPhysicalDeviceProperties2 props{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
                props.pNext = &limits;
                vkGetPhysicalDeviceProperties2(m_physicalDevice, &props);
                m_maxMeshTaskGroups = MeshTaskGroupLimit(meshFeatures.taskShader != 0, meshFeatures.meshShader != 0, limits);
                if (m_maxMeshTaskGroups)
                {
                    extensions.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);
                    meshFeatures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT };
                    meshFeatures.meshShader = meshFeatures.taskShader = VK_TRUE;
                    meshFeatures.pNext = descriptorIndexing.pNext;
                    descriptorIndexing.pNext = &meshFeatures;
                    Debug::Log("Vulkan mesh shader: preferred group %u, using 32, task group limit %u",
                               limits.maxPreferredMeshWorkGroupInvocations, m_maxMeshTaskGroups);
                }
            }
        }

        VkPhysicalDeviceDynamicRenderingFeatures dynamicRendering{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES };
        dynamicRendering.dynamicRendering = VK_TRUE;
        dynamicRendering.pNext = &descriptorIndexing;

        VkPhysicalDeviceFeatures enabledFeatures{};
        VkPhysicalDeviceFeatures supportedBC{};
        vkGetPhysicalDeviceFeatures(m_physicalDevice, &supportedBC);
        enabledFeatures.textureCompressionBC = supportedBC.textureCompressionBC;
        enabledFeatures.samplerAnisotropy = m_samplerAnisotropySupported ? VK_TRUE : VK_FALSE;
        enabledFeatures.depthClamp = m_depthClampSupported ? VK_TRUE : VK_FALSE;
        enabledFeatures.fillModeNonSolid = m_wireframeSupported ? VK_TRUE : VK_FALSE;
        enabledFeatures.independentBlend = m_independentBlendSupported ? VK_TRUE : VK_FALSE;
        enabledFeatures.imageCubeArray = m_imageCubeArraySupported ? VK_TRUE : VK_FALSE;
        enabledFeatures.drawIndirectFirstInstance = m_drawIndirectFirstInstance ? VK_TRUE : VK_FALSE;
        enabledFeatures.multiDrawIndirect = m_multiDrawIndirect ? VK_TRUE : VK_FALSE;
        enabledFeatures.geometryShader = m_geometryShaderSupported ? VK_TRUE : VK_FALSE;

        VkDeviceCreateInfo ci{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
        ci.pNext = &dynamicRendering;
        ci.queueCreateInfoCount = static_cast<uint32_t>(queueInfos.size());
        ci.pQueueCreateInfos = queueInfos.data();
        ci.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        ci.ppEnabledExtensionNames = extensions.data();
        ci.pEnabledFeatures = &enabledFeatures;

        VkResult created = vkCreateDevice(m_physicalDevice, &ci, nullptr, &m_device);
        if (created != VK_SUCCESS && m_maxMeshTaskGroups)
        {
            descriptorIndexing.pNext = meshFeatures.pNext;
            --ci.enabledExtensionCount; // mesh was appended last
            m_maxMeshTaskGroups = 0u;
            created = vkCreateDevice(m_physicalDevice, &ci, nullptr, &m_device);
        }
        if (created != VK_SUCCESS)
        {
            Debug::LogError("VulkanDevice: vkCreateDevice failed");
            return false;
        }

        if (m_maxMeshTaskGroups)
        {
            m_drawMeshTasks = reinterpret_cast<PFN_vkCmdDrawMeshTasksEXT>(vkGetDeviceProcAddr(m_device, "vkCmdDrawMeshTasksEXT"));
            if (!m_drawMeshTasks)
                m_maxMeshTaskGroups = 0u;
        }
        if (!m_maxMeshTaskGroups)
            Debug::Log("Vulkan mesh shaders disabled or unsupported. Using indexed draws.");
        vkGetDeviceQueue(m_device, m_graphicsQueueFamily, 0u, &m_graphicsQueue);
        m_earlyQueue = VK_NULL_HANDLE;
        if (m_requestEarlyQueue)
            vkGetDeviceQueue(m_device, m_graphicsQueueFamily, 1u, &m_earlyQueue);
        vkGetDeviceQueue(m_device, m_computeQueueFamily, 0u, &m_computeQueue);
        vkGetDeviceQueue(m_device, m_transferQueueFamily, 0u, &m_transferQueue);
        if (m_presentWaitSupported)
        {
            m_vkWaitForPresent = reinterpret_cast<PFN_vkWaitForPresentKHR>(vkGetDeviceProcAddr(m_device, "vkWaitForPresentKHR"));
            m_presentWaitSupported = m_vkWaitForPresent != nullptr;
        }
        Debug::Log("VulkanDevice: frame pacing via VK_KHR_present_wait %s",
                   m_presentWaitSupported ? "available" : "not available");
        if (m_pipelineStatsEnabled)
        {
            m_vkGetPipelineExecutableProperties = reinterpret_cast<PFN_vkGetPipelineExecutablePropertiesKHR>(
                vkGetDeviceProcAddr(m_device, "vkGetPipelineExecutablePropertiesKHR"));
            m_vkGetPipelineExecutableStatistics = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(
                vkGetDeviceProcAddr(m_device, "vkGetPipelineExecutableStatisticsKHR"));
            m_pipelineStatsEnabled = m_vkGetPipelineExecutableProperties && m_vkGetPipelineExecutableStatistics;
            Debug::Log("VulkanDevice: pipeline statistics %s", m_pipelineStatsEnabled ? "on" : "unavailable");
        }
        return true;
    }

    void VulkanDevice::LogPipelineStatistics(VkPipeline pipeline, const char* name) const
    {
        if (!m_pipelineStatsEnabled || pipeline == VK_NULL_HANDLE)
            return;
        VkPipelineInfoKHR pipelineInfo{ VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR };
        pipelineInfo.pipeline = pipeline;
        uint32_t executableCount = 0u;
        if (m_vkGetPipelineExecutableProperties(m_device, &pipelineInfo, &executableCount, nullptr) != VK_SUCCESS)
            return;
        std::vector<VkPipelineExecutablePropertiesKHR> executables(
            executableCount, VkPipelineExecutablePropertiesKHR{ VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR });
        m_vkGetPipelineExecutableProperties(m_device, &pipelineInfo, &executableCount, executables.data());
        for (uint32_t i = 0u; i < executableCount; ++i)
        {
            VkPipelineExecutableInfoKHR executableInfo{ VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR };
            executableInfo.pipeline = pipeline;
            executableInfo.executableIndex = i;
            uint32_t statCount = 0u;
            m_vkGetPipelineExecutableStatistics(m_device, &executableInfo, &statCount, nullptr);
            std::vector<VkPipelineExecutableStatisticKHR> stats(
                statCount, VkPipelineExecutableStatisticKHR{ VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR });
            m_vkGetPipelineExecutableStatistics(m_device, &executableInfo, &statCount, stats.data());
            std::string line;
            for (const auto& s : stats)
            {
                char value[64] = {};
                switch (s.format)
                {
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:  std::snprintf(value, sizeof(value), "%u", s.value.b32); break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:   std::snprintf(value, sizeof(value), "%lld", static_cast<long long>(s.value.i64)); break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:  std::snprintf(value, sizeof(value), "%llu", static_cast<unsigned long long>(s.value.u64)); break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR: std::snprintf(value, sizeof(value), "%.2f", s.value.f64); break;
                default: break;
                }
                line += " | ";
                line += s.name;
                line += '=';
                line += value;
            }
            Debug::Log("PipelineStats '%s' %s:%s", name ? name : "", executables[i].name, line.c_str());
        }
    }

    bool VulkanDevice::CreateGlobalDescriptors()
    {
        std::string descriptorLayoutError;
        if (!ValidateDescriptorRuntimeLayout(m_descriptorRuntimeLayout, &descriptorLayoutError))
        {
            Debug::LogError("VulkanDevice: invalid engine descriptor runtime layout: %s", descriptorLayoutError.c_str());
            return false;
        }

        std::vector<VkDescriptorSetLayoutBinding> bindings;
        bindings.reserve(m_bindingLayout.CountDescriptors(BindingHeapKind::Resource, DescriptorType::ConstantBuffer) +
            m_bindingLayout.CountDescriptors(BindingHeapKind::Resource, DescriptorType::ShaderResource) +
            m_bindingLayout.CountDescriptors(BindingHeapKind::Sampler, DescriptorType::Sampler) +
            m_bindingLayout.CountDescriptors(BindingHeapKind::Resource, DescriptorType::UnorderedAccess) +
            m_bindingLayout.CountDescriptors(BindingHeapKind::Resource, DescriptorType::StorageBuffer));

        for (uint32_t rangeIndex = 0u; rangeIndex < m_bindingLayout.rangeCount; ++rangeIndex)
        {
            const BindingRangeDesc& range = m_bindingLayout.ranges[rangeIndex];
            // Hinweis: UnorderedAccess (STORAGE_IMAGE) wird bewusst eingeschlossen –
            // FlushDescriptors beschreibt alle UAV-Slots mit einem Fallback-Image,
            // damit der VVL keine uninitialisierten Bindungen im Pool sieht.

            const VkDescriptorType descriptorType = ToVkDescriptorType(range.type, range.usesDynamicOffset);
            if (descriptorType == VK_DESCRIPTOR_TYPE_MAX_ENUM)
                continue;

            const VkShaderStageFlags stageFlags = ToVkStageFlags(range.visibility);
            for (uint32_t i = 0u; i < range.descriptorCount; ++i)
            {
                VkDescriptorSetLayoutBinding binding{};
                binding.binding = range.registerBase + i;
                binding.descriptorType = descriptorType;
                binding.descriptorCount = 1u;
                binding.stageFlags = stageFlags;
                if (m_maxMeshTaskGroups && (descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
                    descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
                    (descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER &&
                     binding.binding >= BindingRegisterRanges::BufSRV(0u) &&
                     binding.binding <= BindingRegisterRanges::BufSRV(BufSRVSlots::ObjectConstants))))
                    binding.stageFlags |= VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT;
                bindings.push_back(binding);
            }
        }

        // The one set holds all storage buffers (UAVs and buffer SRVs): name
        // the limit instead of a bare vkCreateDescriptorSetLayout failure.
        {
            uint32_t perStage[3] = {};   // vertex, fragment, compute
            uint32_t total = 0u;
            for (const VkDescriptorSetLayoutBinding& b : bindings)
            {
                if (b.descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                    continue;
                ++total;
                perStage[0] += (b.stageFlags & VK_SHADER_STAGE_VERTEX_BIT) ? 1u : 0u;
                perStage[1] += (b.stageFlags & VK_SHADER_STAGE_FRAGMENT_BIT) ? 1u : 0u;
                perStage[2] += (b.stageFlags & VK_SHADER_STAGE_COMPUTE_BIT) ? 1u : 0u;
            }
            const uint32_t maxStage = std::max({ perStage[0], perStage[1], perStage[2] });
            if (maxStage > m_maxPerStageStorageBuffers || total > m_maxSetStorageBuffers)
                Debug::LogError("VulkanDevice: the engine set layout needs %u storage buffers per stage "
                                "(vertex %u, fragment %u, compute %u) and %u per set; the device allows %u and %u",
                                maxStage, perStage[0], perStage[1], perStage[2], total,
                                m_maxPerStageStorageBuffers, m_maxSetStorageBuffers);
        }

        // VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT für alle STORAGE_IMAGE-Slots
        // (UAV-Bindungen): UAV-Slots müssen nur dann gültig sein, wenn ein Shader
        // sie tatsächlich zugreift. Da aktuell kein Graphics-Shader UAVs nutzt,
        // entfällt jede Pflicht, die Slots vor jedem Draw zu beschreiben.
        std::vector<VkDescriptorBindingFlags> bindingFlags(bindings.size(), 0u);
        for (uint32_t j = 0u; j < static_cast<uint32_t>(bindings.size()); ++j)
        {
            // UAV- und Buffer-SRV-Slots: nur binden wenn tatsächlich gesetzt.
            if (bindings[j].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
                bindings[j].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                bindingFlags[j] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT_EXT;
        }
        VkDescriptorSetLayoutBindingFlagsCreateInfoEXT flagsInfo{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO_EXT
        };
        flagsInfo.bindingCount = static_cast<uint32_t>(bindingFlags.size());
        flagsInfo.pBindingFlags = bindingFlags.data();

        VkDescriptorSetLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        layoutInfo.pNext = &flagsInfo;
        layoutInfo.bindingCount = static_cast<uint32_t>(bindings.size());
        layoutInfo.pBindings = bindings.data();
        if (vkCreateDescriptorSetLayout(m_device, &layoutInfo, nullptr, &m_globalSetLayout) != VK_SUCCESS)
        {
            Debug::LogError("VulkanDevice: vkCreateDescriptorSetLayout failed");
            return false;
        }

        VkPipelineLayoutCreateInfo pipelineInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        pipelineInfo.setLayoutCount = 1u;
        pipelineInfo.pSetLayouts = &m_globalSetLayout;
        VkPushConstantRange pushRange{};
        pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        pushRange.offset = 0u;
        pushRange.size = static_cast<uint32_t>(sizeof(VulkanPerObjectPushConstants));
        const VkPushConstantRange ranges[] = { pushRange, { VK_SHADER_STAGE_TASK_BIT_EXT, pushRange.size, 8u } };
        pipelineInfo.pushConstantRangeCount = m_maxMeshTaskGroups ? 2u : 1u;
        pipelineInfo.pPushConstantRanges = ranges;
        if (vkCreatePipelineLayout(m_device, &pipelineInfo, nullptr, &m_pipelineLayout) != VK_SUCCESS)
        {
            Debug::LogError("VulkanDevice: vkCreatePipelineLayout failed");
            return false;
        }

        return true;
    }

    void VulkanDevice::DestroyGlobalDescriptors()
    {
        if (m_device && m_pipelineLayout)
            vkDestroyPipelineLayout(m_device, m_pipelineLayout, nullptr);
        if (m_device && m_globalSetLayout)
            vkDestroyDescriptorSetLayout(m_device, m_globalSetLayout, nullptr);
        m_pipelineLayout = VK_NULL_HANDLE;
        m_globalSetLayout = VK_NULL_HANDLE;
    }

    VkResult VulkanDevice::TrackResult(VkResult result) noexcept
    {
        if (result == VK_ERROR_DEVICE_LOST && !m_deviceLost.exchange(true))
            Debug::LogError("VulkanDevice: VK_ERROR_DEVICE_LOST, stopping rendering. Restart the application.");
        return result;
    }

    bool VulkanDevice::Initialize(const DeviceDesc& desc)
    {
        if (m_initialized)
            return !IsDeviceLost();
        if (m_abandoned)
        {
            Debug::LogError("VulkanDevice: cannot start again, GPU work of the last device never ended");
            return false;
        }

        m_deviceLost = false;
        if (!CreateInstance(desc))
            return false;
        if (!PickPhysicalDevice(desc.adapterIndex))
            return false;
        if (!CreateLogicalDevice(desc))
            return false;
        if (!CreateGlobalDescriptors())
            return false;
        // Without a file yet: the shader cache directory is often set only after the
        // device (editor: when a project opens). The first CreatePipeline loads it.
        CreatePipelineCache({});

        if (!InitializeFrameContexts(m_framesInFlight))
        {
            DestroyPipelineCache();
            DestroyGlobalDescriptors();
            vkDestroyDevice(m_device, nullptr);
            DestroyDebugMessenger(m_instance, m_debugMessenger);
            vkDestroyInstance(m_instance, nullptr);
            m_device = VK_NULL_HANDLE;
            m_instance = VK_NULL_HANDLE;
            m_physicalDevice = VK_NULL_HANDLE;
            m_earlyQueue = VK_NULL_HANDLE;
            m_graphicsQueue = VK_NULL_HANDLE;
            m_computeQueue = VK_NULL_HANDLE;
            m_transferQueue = VK_NULL_HANDLE;
            m_debugMessenger = VK_NULL_HANDLE;
            return false;
        }

        m_timeline.Initialize(m_instance, m_physicalDevice, m_device, m_framesInFlight, m_timestampPeriod,
                              m_queueTimestampBits, m_calibratedTimestampsEnabled);
        m_initialized = true;
        Debug::Log("VulkanDevice: initialized");
        return true;
    }


    bool VulkanDevice::InitializeFrameContexts(uint32_t framesInFlight)
    {
        DestroyFrameContexts();

        m_framesInFlight = std::max(1u, framesInFlight);
        m_frameContexts.assign(m_framesInFlight, {});

        VkFenceCreateInfo fenceInfo{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

        for (FrameContext& frame : m_frameContexts)
        {
            for (QueueType queue : { QueueType::Graphics, QueueType::Compute, QueueType::Transfer })
            {
                QueueFrameContext& queueFrame = frame.queues[QueueIndex(queue)];
                if (vkCreateFence(m_device, &fenceInfo, nullptr, &queueFrame.submitFence) == VK_SUCCESS)
                    continue;

                Debug::LogError("VulkanDevice: vkCreateFence failed for %s queue", QueueName(queue));
                DestroyFrameContexts();
                return false;
            }
        }

        m_currentFrameSlot = 0u;
        m_completedFenceValue = 0u;
        m_lastSubmittedFenceValue = 0u;
        m_nextExternalFenceValue = 0u;
        m_lastSubmittedQueueFenceValues = {};
        m_completedQueueFenceValues = {};
        m_externalFenceTimeline.clear();

        if (m_timestampQueryPool != VK_NULL_HANDLE)
        {
            vkDestroyQueryPool(m_device, m_timestampQueryPool, nullptr);
            m_timestampQueryPool = VK_NULL_HANDLE;
        }
        m_timestampWritten.assign(m_framesInFlight, false);
        if (m_timestampSupported)
        {
            VkQueryPoolCreateInfo qpci{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
            qpci.queryType  = VK_QUERY_TYPE_TIMESTAMP;
            qpci.queryCount = m_framesInFlight * 2u;
            if (vkCreateQueryPool(m_device, &qpci, nullptr, &m_timestampQueryPool) != VK_SUCCESS)
            {
                Debug::LogWarning("VulkanDevice: failed to create timestamp query pool, GPU timing disabled");
                m_timestampSupported = false;
            }
        }
        // The frame count may have changed: rebuild the pass pool if timing is on.
        if (m_passTimestampsEnabled && !CreatePassQueryPool())
            m_passTimestampsEnabled = false;

        return true;
    }

    void VulkanDevice::DestroyFrameContexts() noexcept
    {
        if (!m_device)
        {
            m_frameContexts.clear();
            m_timestampWritten.clear();
            return;
        }

        for (FrameContext& frame : m_frameContexts)
        {
            for (QueueFrameContext& queueFrame : frame.queues)
            {
                if (queueFrame.submitFence != VK_NULL_HANDLE)
                    vkDestroyFence(m_device, queueFrame.submitFence, nullptr);
                queueFrame = {};
            }
        }
        m_frameContexts.clear();

        if (m_timestampQueryPool != VK_NULL_HANDLE)
        {
            vkDestroyQueryPool(m_device, m_timestampQueryPool, nullptr);
            m_timestampQueryPool = VK_NULL_HANDLE;
        }
        m_timestampWritten.clear();
        DestroyPassQueryPool();
    }

    void VulkanDevice::EnsureFrameContextsForSwapchainImages(uint32_t swapchainImageCount)
    {
        // The CPU may run at most kFramesInFlight frames ahead of the GPU,
        // independent of the swapchain's image count (more images only keep
        // the GPU from waiting for the display).
        (void)swapchainImageCount;
        const uint32_t desiredFrames = kFramesInFlight;
        if (desiredFrames == m_framesInFlight && !m_frameContexts.empty())
            return;

        if (!TryWaitIdle() || IsDeviceLost())
            return;  // the GPU may still use the old ones: they stay
        if (!InitializeFrameContexts(desiredFrames))
            Debug::LogError("VulkanDevice: failed to rebuild frame contexts for %u swapchain images", swapchainImageCount);
    }


    void VulkanDevice::ProcessPendingBufferDestroys() noexcept
    {
        if (!m_device || m_pendingBufferDestroys.empty())
            return;

        const uint64_t completedFenceValue = m_completedFenceValue;
        auto it = std::remove_if(m_pendingBufferDestroys.begin(), m_pendingBufferDestroys.end(),
            [&](PendingBufferDestroy& pending)
            {
                if (pending.retireAfterFence > completedFenceValue)
                    return false;

                if (pending.entry.mapped)
                    vkUnmapMemory(m_device, pending.entry.memory);
                if (pending.entry.buffer)
                    vkDestroyBuffer(m_device, pending.entry.buffer, nullptr);
                if (pending.entry.memory)
                    vkFreeMemory(m_device, pending.entry.memory, nullptr);
                return true;
            });
        m_pendingBufferDestroys.erase(it, m_pendingBufferDestroys.end());
    }

    void VulkanDevice::ProcessPendingTextureDestroys() noexcept
    {
        if (!m_device || m_pendingTextureDestroys.empty())
            return;

        const uint64_t completedFenceValue = m_completedFenceValue;
        auto it = std::remove_if(m_pendingTextureDestroys.begin(), m_pendingTextureDestroys.end(),
            [&](PendingTextureDestroy& pending)
            {
                if (pending.retireAfterFence > completedFenceValue)
                    return false;

                if (pending.entry.sampleView && pending.entry.sampleView != pending.entry.view)
                    vkDestroyImageView(m_device, pending.entry.sampleView, nullptr);
                if (pending.entry.view)
                    vkDestroyImageView(m_device, pending.entry.view, nullptr);
                if (pending.entry.ownsImage && pending.entry.image)
                    vkDestroyImage(m_device, pending.entry.image, nullptr);
                if (pending.entry.memory)
                    vkFreeMemory(m_device, pending.entry.memory, nullptr);
                return true;
            });
        m_pendingTextureDestroys.erase(it, m_pendingTextureDestroys.end());
    }

    void VulkanDevice::ProcessPendingObjectDestroys() noexcept
    {
        if (!m_device || m_pendingObjectDestroys.empty())
            return;

        const uint64_t completedFenceValue = m_completedFenceValue;
        auto it = std::remove_if(m_pendingObjectDestroys.begin(), m_pendingObjectDestroys.end(),
            [&](PendingObjectDestroy& pending)
            {
                if (pending.retireAfterFence > completedFenceValue)
                    return false;

                switch (pending.kind)
                {
                case PendingObjectKind::ShaderModule:
                    vkDestroyShaderModule(m_device, reinterpret_cast<VkShaderModule>(pending.handle), nullptr);
                    break;
                case PendingObjectKind::Pipeline:
                    vkDestroyPipeline(m_device, reinterpret_cast<VkPipeline>(pending.handle), nullptr);
                    break;
                case PendingObjectKind::Sampler:
                    vkDestroySampler(m_device, reinterpret_cast<VkSampler>(pending.handle), nullptr);
                    break;
                case PendingObjectKind::ImageView:
                    vkDestroyImageView(m_device, reinterpret_cast<VkImageView>(pending.handle), nullptr);
                    break;
                case PendingObjectKind::Semaphore:
                    vkDestroySemaphore(m_device, reinterpret_cast<VkSemaphore>(pending.handle), nullptr);
                    break;
                case PendingObjectKind::Swapchain:
                    vkDestroySwapchainKHR(m_device, reinterpret_cast<VkSwapchainKHR>(pending.handle), nullptr);
                    break;
                case PendingObjectKind::DescriptorPool:
                    vkDestroyDescriptorPool(m_device, reinterpret_cast<VkDescriptorPool>(pending.handle), nullptr);
                    break;
                case PendingObjectKind::CommandPool:
                    vkDestroyCommandPool(m_device, reinterpret_cast<VkCommandPool>(pending.handle), nullptr);
                    break;
                }
                return true;
            });
        m_pendingObjectDestroys.erase(it, m_pendingObjectDestroys.end());
    }

    uint64_t VulkanDevice::GetSafeRetireFenceValue() const noexcept
    {
        return std::max(m_completedFenceValue, m_lastSubmittedFenceValue);
    }

    void VulkanDevice::DeferDestroyShaderModule(VkShaderModule module, uint64_t retireAfterFence)
    {
        if (!module)
            return;
        if (retireAfterFence == 0u || retireAfterFence <= m_completedFenceValue)
        {
            vkDestroyShaderModule(m_device, module, nullptr);
            return;
        }
        m_pendingObjectDestroys.push_back(PendingObjectDestroy{ PendingObjectKind::ShaderModule, retireAfterFence, reinterpret_cast<uint64_t>(module) });
    }

    void VulkanDevice::DeferDestroyPipeline(VkPipeline pipeline, uint64_t retireAfterFence)
    {
        if (!pipeline)
            return;
        if (retireAfterFence == 0u || retireAfterFence <= m_completedFenceValue)
        {
            vkDestroyPipeline(m_device, pipeline, nullptr);
            return;
        }
        m_pendingObjectDestroys.push_back(PendingObjectDestroy{ PendingObjectKind::Pipeline, retireAfterFence, reinterpret_cast<uint64_t>(pipeline) });
    }

    void VulkanDevice::DeferDestroySampler(VkSampler sampler, uint64_t retireAfterFence)
    {
        if (!sampler)
            return;
        if (retireAfterFence == 0u || retireAfterFence <= m_completedFenceValue)
        {
            vkDestroySampler(m_device, sampler, nullptr);
            return;
        }
        m_pendingObjectDestroys.push_back(PendingObjectDestroy{ PendingObjectKind::Sampler, retireAfterFence, reinterpret_cast<uint64_t>(sampler) });
    }

    void VulkanDevice::DeferDestroyImageView(VkImageView view, uint64_t retireAfterFence)
    {
        if (!view)
            return;
        if (retireAfterFence == 0u || retireAfterFence <= m_completedFenceValue)
        {
            vkDestroyImageView(m_device, view, nullptr);
            return;
        }
        m_pendingObjectDestroys.push_back(PendingObjectDestroy{ PendingObjectKind::ImageView, retireAfterFence, reinterpret_cast<uint64_t>(view) });
    }

    void VulkanDevice::DeferDestroySemaphore(VkSemaphore semaphore, uint64_t retireAfterFence)
    {
        if (!semaphore)
            return;
        if (retireAfterFence == 0u || retireAfterFence <= m_completedFenceValue)
        {
            vkDestroySemaphore(m_device, semaphore, nullptr);
            return;
        }
        m_pendingObjectDestroys.push_back(PendingObjectDestroy{ PendingObjectKind::Semaphore, retireAfterFence, reinterpret_cast<uint64_t>(semaphore) });
    }

    void VulkanDevice::DeferDestroySwapchain(VkSwapchainKHR swapchain, uint64_t retireAfterFence)
    {
        if (!swapchain)
            return;
        if (retireAfterFence == 0u || retireAfterFence <= m_completedFenceValue)
        {
            vkDestroySwapchainKHR(m_device, swapchain, nullptr);
            return;
        }
        m_pendingObjectDestroys.push_back(PendingObjectDestroy{ PendingObjectKind::Swapchain, retireAfterFence, reinterpret_cast<uint64_t>(swapchain) });
    }

    void VulkanDevice::DeferDestroyDescriptorPool(VkDescriptorPool pool, uint64_t retireAfterFence)
    {
        if (!pool)
            return;
        if (retireAfterFence == 0u || retireAfterFence <= m_completedFenceValue)
        {
            vkDestroyDescriptorPool(m_device, pool, nullptr);
            return;
        }
        m_pendingObjectDestroys.push_back(PendingObjectDestroy{ PendingObjectKind::DescriptorPool, retireAfterFence, reinterpret_cast<uint64_t>(pool) });
    }

    void VulkanDevice::DeferDestroyCommandPool(VkCommandPool pool, uint64_t retireAfterFence)
    {
        if (!pool)
            return;
        if (retireAfterFence == 0u || retireAfterFence <= m_completedFenceValue)
        {
            vkDestroyCommandPool(m_device, pool, nullptr);
            return;
        }
        m_pendingObjectDestroys.push_back(PendingObjectDestroy{ PendingObjectKind::CommandPool, retireAfterFence, reinterpret_cast<uint64_t>(pool) });
    }

    VkSemaphore VulkanDevice::FindSubmissionSignalSemaphore(uint32_t submissionId) const noexcept
    {
        auto it = m_submissionSignalSemaphores.find(submissionId);
        return it != m_submissionSignalSemaphores.end() ? it->second : VK_NULL_HANDLE;
    }

    VkSemaphore VulkanDevice::CreateSubmissionSignalSemaphore(uint32_t submissionId, QueueType /*queue*/) noexcept
    {
        auto it = m_submissionSignalSemaphores.find(submissionId);
        if (it != m_submissionSignalSemaphores.end())
            return it->second;

        VkSemaphoreCreateInfo sci{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        VkSemaphore semaphore = VK_NULL_HANDLE;
        if (vkCreateSemaphore(m_device, &sci, nullptr, &semaphore) != VK_SUCCESS)
        {
            Debug::LogError("VulkanDevice: vkCreateSemaphore failed for submissionId=%u", submissionId);
            return VK_NULL_HANDLE;
        }
        m_submissionSignalSemaphores.emplace(submissionId, semaphore);
        return semaphore;
    }

    // The end of the GPU work could not be confirmed: destroying anything it may use
    // is not allowed, so all of it is left to the end of the process.
    void VulkanDevice::AbandonDevice() noexcept
    {
        Debug::LogError("VulkanDevice: GPU work did not end for certain, its resources are not released");
        m_resources.pipelines.Clear();
        m_resources.shaders.Clear();
        m_resources.renderTargets.Clear();
        m_resources.textures.Clear();
        m_resources.buffers.Clear();
        m_resources.samplers.clear();
        m_pendingBufferDestroys.clear();
        m_pendingTextureDestroys.clear();
        m_pendingObjectDestroys.clear();
        m_unfinishedSubmits.clear();
        m_retiredSurfaces.clear();
        m_submissionSignalSemaphores.clear();
        m_queuedUploads = {};
        m_immediateUploadBuffer = {};
        m_immediateUploadCapacity = 0u;
        m_frameContexts.clear();
        DestroyDebugMessenger(m_instance, m_debugMessenger);   // not used by the GPU
        m_device = VK_NULL_HANDLE;
        m_instance = VK_NULL_HANDLE;
        m_physicalDevice = VK_NULL_HANDLE;
        m_earlyQueue = VK_NULL_HANDLE;
        m_graphicsQueue = VK_NULL_HANDLE;
        m_debugMessenger = VK_NULL_HANDLE;
        m_activeSwapchain = nullptr;
        m_initialized = false;
        m_abandoned = true;
    }

    void VulkanDevice::RetireSurface(VkSurfaceKHR surface)
    {
        // A surface outlives its swapchains, and one of them may still wait for its fence.
        const bool swapchainPending = std::any_of(m_pendingObjectDestroys.begin(), m_pendingObjectDestroys.end(),
            [](const PendingObjectDestroy& pending) { return pending.kind == PendingObjectKind::Swapchain; });
        if (swapchainPending)
            m_retiredSurfaces.push_back(surface);
        else
            vkDestroySurfaceKHR(m_instance, surface, nullptr);
    }

    void VulkanDevice::Shutdown()
    {
        if (m_activeSwapchain)
        {
            m_activeSwapchain->Destroy();
            m_activeSwapchain = nullptr;
        }

        // Two seconds at most, and only if the wait itself fails.
        if (!TryWaitIdle(200u))
        {
            AbandonDevice();
            return;
        }
        DestroyImmediateUploadBuffer();
        DestroyQueuedUploads();

        if (!m_initialized)
            return;

        for (VkSurfaceKHR surface : m_retiredSurfaces)
            vkDestroySurfaceKHR(m_instance, surface, nullptr);
        m_retiredSurfaces.clear();

        m_resources.pipelines.ForEach([&](VulkanPipelineEntry& p) {
            if (p.pipeline) vkDestroyPipeline(m_device, p.pipeline, nullptr);
            });
        m_resources.shaders.ForEach([&](VulkanShaderEntry& s) {
            if (s.module) vkDestroyShaderModule(m_device, s.module, nullptr);
            });
        m_resources.renderTargets.Clear();
        m_resources.textures.ForEach([&](VulkanTextureEntry& t) {
            if (t.sampleView && t.sampleView != t.view) vkDestroyImageView(m_device, t.sampleView, nullptr);
            if (t.view) vkDestroyImageView(m_device, t.view, nullptr);
            if (t.ownsImage && t.image) vkDestroyImage(m_device, t.image, nullptr);
            if (t.memory) vkFreeMemory(m_device, t.memory, nullptr);
            });
        m_resources.buffers.ForEach([&](VulkanBufferEntry& b) {
            if (b.mapped) vkUnmapMemory(m_device, b.memory);
            if (b.buffer) vkDestroyBuffer(m_device, b.buffer, nullptr);
            if (b.memory) vkFreeMemory(m_device, b.memory, nullptr);
            });
        for (auto& s : m_resources.samplers)
            if (s.sampler) vkDestroySampler(m_device, s.sampler, nullptr);
        m_resources.samplers.clear();

        for (auto& [id, semaphore] : m_submissionSignalSemaphores)
            if (semaphore != VK_NULL_HANDLE)
                vkDestroySemaphore(m_device, semaphore, nullptr);
        m_submissionSignalSemaphores.clear();

        DestroyGlobalDescriptors();

        m_timeline.Shutdown();
        DestroyFrameContexts();

        if (m_pipelinesCreated > 0u)
            Debug::Log("VulkanDevice: %u pipelines created in %.1f ms (pipeline cache %s)",
                m_pipelinesCreated, m_pipelineCreateMs,
                m_pipelineCacheFile.empty() ? "<none>" : PathToUtf8(m_pipelineCacheFile).c_str());
        SavePipelineCache();
        DestroyPipelineCache();

        if (m_device)
            vkDestroyDevice(m_device, nullptr);
        DestroyDebugMessenger(m_instance, m_debugMessenger);
        if (m_instance)
            vkDestroyInstance(m_instance, nullptr);

        m_device = VK_NULL_HANDLE;
        m_instance = VK_NULL_HANDLE;
        m_physicalDevice = VK_NULL_HANDLE;
        m_earlyQueue = VK_NULL_HANDLE;
        m_graphicsQueue = VK_NULL_HANDLE;
        m_debugMessenger = VK_NULL_HANDLE;
        m_activeSwapchain = nullptr;
        m_initialized = false;
    }

    // -------------------------------------------------------------------------
    // Pipeline cache
    // -------------------------------------------------------------------------

    namespace {
        constexpr const char* kPipelineCacheFileName = "vulkan-pipelines.cache";

        // The driver keeps every pipeline it ever saw in its cache data and hands
        // all of it back on save. Pipelines of shader variants that no longer exist
        // (edited shaders, deleted materials) would therefore stay in the file for
        // good. The file starts with this header so the size can be bounded: it
        // records how many pipelines one session needed at most and how big one
        // pipeline is on average. Data larger than kGrowthFactor times that working
        // set is dropped once and rebuilt from what the next session creates.
        constexpr char kPipelineCacheMagic[8] = { 'K', 'R', 'O', 'M', 'V', 'K', 'P', 'C' };
        constexpr uint32_t kPipelineCacheFileVersion = 1u;
        constexpr uint64_t kPipelineCacheGrowthFactor = 2u;
        constexpr uint64_t kPipelineCacheMinLimitBytes = 2ull * 1024ull * 1024ull;

        struct PipelineCacheFileHeader
        {
            char magic[8];
            uint32_t version;
            uint32_t maxSessionPipelines;  // most pipelines one session created with this file
            uint64_t bytesPerPipeline;     // average, measured when the data was built from empty
            uint64_t blobSize;             // driver data that follows the header
        };

        uint64_t HashPipelineCacheData(const std::vector<uint8_t>& data) noexcept
        {
            uint64_t hash = 14695981039346656037ull; // FNV-1a
            for (uint8_t byte : data)
                hash = (hash ^ byte) * 1099511628211ull;
            return hash;
        }

        uint64_t PipelineCacheSizeLimit(uint32_t maxSessionPipelines, uint64_t bytesPerPipeline) noexcept
        {
            const uint64_t workingSet = static_cast<uint64_t>(maxSessionPipelines) * bytesPerPipeline;
            return std::max(kPipelineCacheMinLimitBytes, kPipelineCacheGrowthFactor * workingSet);
        }

        struct LoadedPipelineCache
        {
            std::vector<uint8_t> data;  // driver data; empty = start from an empty cache
            uint32_t maxSessionPipelines = 0u;
            uint64_t bytesPerPipeline = 0u;
        };

        // Reads the file and keeps the driver data only if it matches this driver and
        // GPU and has not outgrown its limit. Otherwise the driver starts empty.
        LoadedPipelineCache ReadPipelineCacheFile(const std::filesystem::path& file,
                                                  const VkPhysicalDeviceProperties& props)
        {
            LoadedPipelineCache loaded;
            std::error_code ec;
            if (!std::filesystem::is_regular_file(file, ec))
                return loaded;
            std::ifstream in(file, std::ios::binary);
            if (!in)
                return loaded;
            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

            PipelineCacheFileHeader fileHeader{};
            VkPipelineCacheHeaderVersionOne header{};
            const char* reason = nullptr;
            if (bytes.size() < sizeof(fileHeader))
                reason = "file too small";
            else
            {
                std::memcpy(&fileHeader, bytes.data(), sizeof(fileHeader));
                if (std::memcmp(fileHeader.magic, kPipelineCacheMagic, sizeof(kPipelineCacheMagic)) != 0 ||
                    fileHeader.version != kPipelineCacheFileVersion)
                    reason = "old or unknown file format";
                else if (fileHeader.blobSize != bytes.size() - sizeof(fileHeader))
                    reason = "file cut off";
                else if (fileHeader.blobSize < sizeof(header))
                    reason = "no driver data";
                else
                {
                    std::memcpy(&header, bytes.data() + sizeof(fileHeader), sizeof(header));
                    if (header.headerSize < sizeof(header) || header.headerSize > fileHeader.blobSize)
                        reason = "bad header size";
                    else if (header.headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE)
                        reason = "unknown header version";
                    else if (header.vendorID != props.vendorID || header.deviceID != props.deviceID)
                        reason = "different GPU";
                    else if (std::memcmp(header.pipelineCacheUUID, props.pipelineCacheUUID, VK_UUID_SIZE) != 0)
                        reason = "different driver";
                }
            }
            if (reason)
            {
                Debug::Log("VulkanDevice: pipeline cache %s discarded (%s)", PathToUtf8(file).c_str(), reason);
                return loaded;
            }

            const uint64_t limit = PipelineCacheSizeLimit(fileHeader.maxSessionPipelines, fileHeader.bytesPerPipeline);
            if (fileHeader.blobSize > limit)
            {
                Debug::Log("VulkanDevice: pipeline cache %s discarded (%llu bytes, limit %llu bytes for %u pipelines): "
                           "rebuilt from this session",
                    PathToUtf8(file).c_str(),
                    static_cast<unsigned long long>(fileHeader.blobSize),
                    static_cast<unsigned long long>(limit),
                    fileHeader.maxSessionPipelines);
                return loaded;
            }

            loaded.data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(sizeof(fileHeader)), bytes.end());
            loaded.maxSessionPipelines = fileHeader.maxSessionPipelines;
            loaded.bytesPerPipeline = fileHeader.bytesPerPipeline;
            return loaded;
        }
    }

    bool VulkanDevice::CreatePipelineCache(const std::filesystem::path& file)
    {
        LoadedPipelineCache loaded;
        if (!file.empty())
        {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(m_physicalDevice, &props);
            loaded = ReadPipelineCacheFile(file, props);
        }
        std::vector<uint8_t>& initialData = loaded.data;

        VkPipelineCacheCreateInfo info{ VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
        info.initialDataSize = initialData.size();
        info.pInitialData = initialData.empty() ? nullptr : initialData.data();
        VkPipelineCache cache = VK_NULL_HANDLE;
        VkResult result = vkCreatePipelineCache(m_device, &info, nullptr, &cache);
        if (result != VK_SUCCESS && !initialData.empty())
        {
            // The header matched but the driver refused the payload: start empty.
            Debug::LogWarning("VulkanDevice: pipeline cache %s rejected by the driver (VkResult %d)",
                PathToUtf8(file).c_str(), static_cast<int>(result));
            info.initialDataSize = 0u;
            info.pInitialData = nullptr;
            initialData.clear();
            result = vkCreatePipelineCache(m_device, &info, nullptr, &cache);
        }
        if (result != VK_SUCCESS)
        {
            // Not fatal: pipelines are then created without a cache.
            Debug::LogWarning("VulkanDevice: vkCreatePipelineCache failed (VkResult %d)", static_cast<int>(result));
            return false;
        }

        DestroyPipelineCache();
        m_pipelineCache = cache;
        m_pipelineCacheFile = file;
        m_pipelineCacheDirty = false;
        m_pipelineCacheFileHash = HashPipelineCacheData(initialData);
        m_pipelineCacheFileSize = initialData.size();
        // Empty data: this session builds the file from scratch, so its size per
        // pipeline is measured again on save.
        m_pipelineCacheMaxSessionPipelines = initialData.empty() ? 0u : loaded.maxSessionPipelines;
        m_pipelineCacheBytesPerPipeline = initialData.empty() ? 0u : loaded.bytesPerPipeline;
        m_pipelineCacheSessionPipelines = 0u;
        if (!initialData.empty())
            Debug::Log("VulkanDevice: pipeline cache loaded (%zu bytes) from %s",
                initialData.size(), PathToUtf8(file).c_str());
        return true;
    }

    void VulkanDevice::SyncPipelineCacheFile()
    {
        const std::filesystem::path file = ShaderCompiler::GetCacheDirectory() / kPipelineCacheFileName;
        if (file == m_pipelineCacheFile && m_pipelineCache != VK_NULL_HANDLE)
            return;

        // New location (first pipeline, or the editor opened another project):
        // keep what the old location gathered, then start from the new file.
        // Pipelines created from the old cache stay valid without it.
        SavePipelineCache();
        CreatePipelineCache(file);
    }

    void VulkanDevice::SavePipelineCache()
    {
        if (IsDeviceLost() || m_pipelineCache == VK_NULL_HANDLE || m_pipelineCacheFile.empty() || !m_pipelineCacheDirty)
            return;

        size_t size = 0u;
        if (vkGetPipelineCacheData(m_device, m_pipelineCache, &size, nullptr) != VK_SUCCESS || size == 0u)
            return;
        std::vector<uint8_t> data(size);
        if (vkGetPipelineCacheData(m_device, m_pipelineCache, &size, data.data()) != VK_SUCCESS)
            return;
        data.resize(size);

        const uint32_t maxSessionPipelines = std::max(m_pipelineCacheMaxSessionPipelines, m_pipelineCacheSessionPipelines);
        // Built from empty: the data holds exactly this session's pipelines.
        const uint64_t bytesPerPipeline = m_pipelineCacheBytesPerPipeline != 0u
            ? m_pipelineCacheBytesPerPipeline
            : data.size() / std::max(1u, m_pipelineCacheSessionPipelines);

        // All pipelines came from the loaded data and the session needed no more
        // than before: the file is already up to date.
        const uint64_t hash = HashPipelineCacheData(data);
        if (data.size() == m_pipelineCacheFileSize && hash == m_pipelineCacheFileHash &&
            maxSessionPipelines == m_pipelineCacheMaxSessionPipelines)
        {
            m_pipelineCacheDirty = false;
            return;
        }

        PipelineCacheFileHeader fileHeader{};
        std::memcpy(fileHeader.magic, kPipelineCacheMagic, sizeof(kPipelineCacheMagic));
        fileHeader.version = kPipelineCacheFileVersion;
        fileHeader.maxSessionPipelines = maxSessionPipelines;
        fileHeader.bytesPerPipeline = bytesPerPipeline;
        fileHeader.blobSize = data.size();

        // Write a temp file and rename it over the old one, so a crash or a full
        // disk never leaves a cut-off cache behind.
        std::error_code ec;
        std::filesystem::create_directories(m_pipelineCacheFile.parent_path(), ec);
        std::filesystem::path tmp = m_pipelineCacheFile;
        tmp += ".tmp";
        bool written = false;
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (out)
            {
                out.write(reinterpret_cast<const char*>(&fileHeader), static_cast<std::streamsize>(sizeof(fileHeader)));
                out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
                out.close();
                written = !out.fail();
            }
        }
        ec.clear();
        if (written)
            std::filesystem::rename(tmp, m_pipelineCacheFile, ec);
        if (!written || ec)
        {
            // E.g. a game installed in a read-only folder: only the next start is slower.
            Debug::LogWarning("VulkanDevice: could not save pipeline cache to %s",
                PathToUtf8(m_pipelineCacheFile).c_str());
            std::error_code removeEc;
            std::filesystem::remove(tmp, removeEc);
            return;
        }
        m_pipelineCacheDirty = false;
        m_pipelineCacheFileHash = hash;
        m_pipelineCacheFileSize = data.size();
        m_pipelineCacheMaxSessionPipelines = maxSessionPipelines;
        m_pipelineCacheBytesPerPipeline = bytesPerPipeline;
        Debug::Log("VulkanDevice: pipeline cache saved (%zu bytes, limit %llu bytes) to %s",
            data.size(),
            static_cast<unsigned long long>(PipelineCacheSizeLimit(maxSessionPipelines, bytesPerPipeline)),
            PathToUtf8(m_pipelineCacheFile).c_str());
    }

    void VulkanDevice::DestroyPipelineCache() noexcept
    {
        if (m_pipelineCache != VK_NULL_HANDLE && m_device != VK_NULL_HANDLE)
            vkDestroyPipelineCache(m_device, m_pipelineCache, nullptr);
        m_pipelineCache = VK_NULL_HANDLE;
    }

    static_assert(kVkSuccess == VK_SUCCESS && kVkErrorDeviceLost == VK_ERROR_DEVICE_LOST);

    bool VulkanDevice::WaitDeviceIdle(uint32_t attempts) noexcept
    {
        if (!m_device)
            return true;
        const int32_t result = WaitForGpuWork(attempts, [this] { return TrackResult(vkDeviceWaitIdle(m_device)); },
                                              [] { std::this_thread::sleep_for(std::chrono::milliseconds(10)); });
        if (!IsGpuWorkFinished(result))
            Debug::LogError("VulkanDevice: vkDeviceWaitIdle failed (%d)", result);
        return IsGpuWorkFinished(result);
    }

    void VulkanDevice::WaitIdle()
    {
        (void)TryWaitIdle();
    }

    bool VulkanDevice::TryWaitIdle(uint32_t attempts)
    {
        if (!m_device)
            return true;
        if (!WaitDeviceIdle(attempts))
        {
            RefreshCompletedFrameFences();   // only what the fences themselves confirm
            return false;
        }

        (void)ReleaseUnfinishedSubmits(true);
        if (IsDeviceLost())
        {
            // After the idle wait these objects can be destroyed, but the
            // submitted work did not necessarily execute. Keep fence values intact.
            for (auto& pending : m_pendingBufferDestroys) pending.retireAfterFence = 0u;
            for (auto& pending : m_pendingTextureDestroys) pending.retireAfterFence = 0u;
            for (auto& pending : m_pendingObjectDestroys) pending.retireAfterFence = 0u;
            ProcessPendingBufferDestroys();
            ProcessPendingTextureDestroys();
            ProcessPendingObjectDestroys();
            return true;
        }
        m_completedFenceValue = std::max(m_completedFenceValue, m_lastSubmittedFenceValue);
        for (FrameContext& frame : m_frameContexts)
        {
            for (size_t queueIndex = 0u; queueIndex < frame.queues.size(); ++queueIndex)
            {
                QueueFrameContext& queueFrame = frame.queues[queueIndex];
                if (!queueFrame.inFlight)
                    continue;
                queueFrame.inFlight = false;
                queueFrame.completedQueueFenceValue = queueFrame.submittedQueueFenceValue;
                queueFrame.lifecycleState = QueueFrameLifecycleState::Idle;
                queueFrame.owner = nullptr;
                m_completedQueueFenceValues[queueIndex] = std::max(m_completedQueueFenceValues[queueIndex], queueFrame.completedQueueFenceValue);
            }
        }
        ProcessPendingBufferDestroys();
        ProcessPendingTextureDestroys();
        ProcessPendingObjectDestroys();
        return true;
    }

    std::unique_ptr<ISwapchain> VulkanDevice::CreateSwapchain(const SwapchainDesc& desc)
    {
        auto sc = std::make_unique<VulkanSwapchain>(*this, desc);
        if (!sc->Initialize())
            return nullptr;
        m_activeSwapchain = sc.get();
        if (m_activeSwapchain)
            EnsureFrameContextsForSwapchainImages(m_activeSwapchain->GetBufferCount());
        return sc;
    }

    bool VulkanDevice::FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags properties, uint32_t& outMemoryTypeIndex) const
    {
        for (uint32_t i = 0u; i < m_memoryProperties.memoryTypeCount; ++i)
        {
            const bool supported = (typeBits & (1u << i)) != 0u;
            const bool match = (m_memoryProperties.memoryTypes[i].propertyFlags & properties) == properties;
            if (supported && match)
            {
                outMemoryTypeIndex = i;
                return true;
            }
        }
        outMemoryTypeIndex = UINT32_MAX;
        return false;
    }


    bool VulkanDevice::EnsureImmediateUploadBuffer(VkDeviceSize requiredSize)
    {
        if (!m_device)
            return false;

        if (m_immediateUploadBuffer.buffer != VK_NULL_HANDLE &&
            m_immediateUploadBuffer.memory != VK_NULL_HANDLE &&
            m_immediateUploadBuffer.mapped != nullptr &&
            m_immediateUploadCapacity >= requiredSize)
        {
            return true;
        }

        DestroyImmediateUploadBuffer();

        VkDeviceSize newCapacity = std::max<VkDeviceSize>(requiredSize, 65536u);
        if (newCapacity < requiredSize)
            newCapacity = requiredSize;

        VulkanBufferEntry entry{};
        if (!CreateUploadStagingBuffer(newCapacity, entry))
            return false;
        m_immediateUploadBuffer = entry;
        m_immediateUploadCapacity = newCapacity;
        return true;
    }

    bool VulkanDevice::CreateUploadStagingBuffer(VkDeviceSize capacity, VulkanBufferEntry& outEntry)
    {
        VulkanBufferEntry entry{};
        entry.byteSize = capacity;
        entry.stride = 0u;
        entry.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        entry.access = MemoryAccess::CpuWrite;
        entry.memoryFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        entry.stateRecord.currentState = ResourceState::Common;
        entry.stateRecord.authoritativeOwner = ResourceStateAuthority::BackendResource;
        entry.stateRecord.lastSubmissionFenceValue = 0u;

        VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bci.size = capacity;
        bci.usage = entry.usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        if (vkCreateBuffer(m_device, &bci, nullptr, &entry.buffer) != VK_SUCCESS)
        {
            Debug::LogError("VulkanDevice: vkCreateBuffer failed for immediate upload buffer");
            return false;
        }

        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(m_device, entry.buffer, &req);

        uint32_t memoryTypeIndex = UINT32_MAX;
        if (!FindMemoryType(req.memoryTypeBits, entry.memoryFlags, memoryTypeIndex))
        {
            Debug::LogError("VulkanDevice: no compatible memory type for immediate upload buffer (typeBits=0x%X size=%llu)",
                req.memoryTypeBits,
                static_cast<unsigned long long>(req.size));
            vkDestroyBuffer(m_device, entry.buffer, nullptr);
            entry.buffer = VK_NULL_HANDLE;
            return false;
        }

        VkMemoryAllocateInfo alloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = memoryTypeIndex;

        if (vkAllocateMemory(m_device, &alloc, nullptr, &entry.memory) != VK_SUCCESS)
        {
            Debug::LogError("VulkanDevice: vkAllocateMemory failed for immediate upload buffer");
            vkDestroyBuffer(m_device, entry.buffer, nullptr);
            entry.buffer = VK_NULL_HANDLE;
            return false;
        }

        const VkResult bindResult = vkBindBufferMemory(m_device, entry.buffer, entry.memory, 0u);
        if (bindResult != VK_SUCCESS)
        {
            Debug::LogError("VulkanDevice: vkBindBufferMemory failed for immediate upload buffer (%d)", static_cast<int>(bindResult));
            vkFreeMemory(m_device, entry.memory, nullptr);
            entry.memory = VK_NULL_HANDLE;
            vkDestroyBuffer(m_device, entry.buffer, nullptr);
            entry.buffer = VK_NULL_HANDLE;
            return false;
        }

        void* mapped = nullptr;
        const VkResult mapResult = vkMapMemory(m_device, entry.memory, 0u, capacity, 0u, &mapped);
        if (mapResult != VK_SUCCESS || mapped == nullptr)
        {
            Debug::LogError("VulkanDevice: vkMapMemory failed for immediate upload buffer (result=%d size=%llu)",
                static_cast<int>(mapResult),
                static_cast<unsigned long long>(capacity));
            vkFreeMemory(m_device, entry.memory, nullptr);
            entry.memory = VK_NULL_HANDLE;
            vkDestroyBuffer(m_device, entry.buffer, nullptr);
            entry.buffer = VK_NULL_HANDLE;
            return false;
        }

        entry.mapped = mapped;
        outEntry = entry;
        return true;
    }

    void VulkanDevice::DestroyUploadStagingBuffer(VulkanBufferEntry& entry) noexcept
    {
        if (m_device)
        {
            if (entry.mapped && entry.memory)
                vkUnmapMemory(m_device, entry.memory);
            if (entry.buffer)
                vkDestroyBuffer(m_device, entry.buffer, nullptr);
            if (entry.memory)
                vkFreeMemory(m_device, entry.memory, nullptr);
        }
        entry = {};
    }

    void VulkanDevice::DestroyImmediateUploadBuffer() noexcept
    {
        DestroyUploadStagingBuffer(m_immediateUploadBuffer);
        m_immediateUploadCapacity = 0u;
    }

    bool VulkanDevice::QueueBufferUpload(const VulkanBufferEntry& dst, const void* data,
                                         VkDeviceSize byteSize, VkDeviceSize dstOffset)
    {
        // Only on the graphics queue: its submissions run in order, so the
        // barriers below are enough. Another queue would need a semaphore.
        if (!m_device || IsDeviceLost() || byteSize > kMaxQueuedUploadBytes ||
            (dst.owningQueueFamily != VK_QUEUE_FAMILY_IGNORED && dst.owningQueueFamily != m_graphicsQueueFamily))
            return false;

        QueuedUpload& slot = m_queuedUploads[m_nextQueuedUpload];
        if (slot.pool == VK_NULL_HANDLE)
        {
            VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
            poolInfo.queueFamilyIndex = m_graphicsQueueFamily;
            poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
            if (vkCreateCommandPool(m_device, &poolInfo, nullptr, &slot.pool) != VK_SUCCESS)
            {
                slot.pool = VK_NULL_HANDLE;
                return false;
            }
        }
        if (slot.cmd == VK_NULL_HANDLE)
        {
            VkCommandBufferAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            allocInfo.commandPool = slot.pool;
            allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocInfo.commandBufferCount = 1u;
            if (vkAllocateCommandBuffers(m_device, &allocInfo, &slot.cmd) != VK_SUCCESS)
            {
                slot.cmd = VK_NULL_HANDLE;
                return false;
            }
        }
        if (slot.fence == VK_NULL_HANDLE)
        {
            VkFenceCreateInfo fenceInfo{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
            if (vkCreateFence(m_device, &fenceInfo, nullptr, &slot.fence) != VK_SUCCESS)
            {
                slot.fence = VK_NULL_HANDLE;
                return false;
            }
        }
        if (slot.inFlight)
        {
            if (TrackResult(vkGetFenceStatus(m_device, slot.fence)) != VK_SUCCESS)
            {
                const auto waitStart = std::chrono::steady_clock::now();
                if (IsDeviceLost() || TrackResult(vkWaitForFences(m_device, 1u, &slot.fence, VK_TRUE, UINT64_MAX)) != VK_SUCCESS)
                    return false;
                AddBackendCpuStall(std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - waitStart).count());
            }
            slot.inFlight = false;
            slot.dst = VK_NULL_HANDLE;
        }
        const bool stagingOversized = slot.staging.byteSize > kQueuedUploadKeepBytes &&
                                      slot.staging.byteSize > byteSize * 4u;
        if (slot.staging.byteSize < byteSize || stagingOversized)
        {
            DestroyUploadStagingBuffer(slot.staging);
            if (!CreateUploadStagingBuffer(std::max<VkDeviceSize>(byteSize + byteSize / 2u, 4096u), slot.staging))
                return false;
        }
        std::memcpy(slot.staging.mapped, data, static_cast<size_t>(byteSize));

        vkResetFences(m_device, 1u, &slot.fence);
        vkResetCommandPool(m_device, slot.pool, 0u);
        VkCommandBufferBeginInfo beginInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vkBeginCommandBuffer(slot.cmd, &beginInfo) != VK_SUCCESS)
            return false;

        // Frames submitted before finish with the old content first, whatever
        // stage reads it; everything submitted later sees the new content.
        VkBufferMemoryBarrier barrier{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
        barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = dst.buffer;
        barrier.offset = 0u;
        barrier.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0u, 0u, nullptr, 1u, &barrier, 0u, nullptr);
        VkBufferCopy region{};
        region.dstOffset = dstOffset;
        region.size = byteSize;
        vkCmdCopyBuffer(slot.cmd, slot.staging.buffer, dst.buffer, 1u, &region);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0u, 0u, nullptr, 1u, &barrier, 0u, nullptr);
        if (vkEndCommandBuffer(slot.cmd) != VK_SUCCESS)
            return false;

        VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        submit.commandBufferCount = 1u;
        submit.pCommandBuffers = &slot.cmd;
        const VkResult result = TrackResult(vkQueueSubmit(m_graphicsQueue, 1u, &submit, slot.fence));
        m_timeline.Event("uploadSlotSubmit");
        if (result != VK_SUCCESS)
        {
            Debug::LogError("VulkanDevice: QueueBufferUpload vkQueueSubmit failed (%d)", static_cast<int>(result));
            return false;
        }
        slot.inFlight = true;
        slot.dst = dst.buffer;
        m_nextQueuedUpload = (m_nextQueuedUpload + 1u) % static_cast<uint32_t>(m_queuedUploads.size());
        return true;
    }

    void VulkanDevice::WaitForQueuedUploads(VkBuffer dst) noexcept
    {
        for (QueuedUpload& slot : m_queuedUploads)
        {
            if (!slot.inFlight || slot.dst != dst)
                continue;
            if (TrackResult(vkWaitForFences(m_device, 1u, &slot.fence, VK_TRUE, UINT64_MAX)) != VK_SUCCESS)
                return;
            slot.inFlight = false;
            slot.dst = VK_NULL_HANDLE;
        }
    }

    // The device must be idle.
    void VulkanDevice::DestroyQueuedUploads() noexcept
    {
        for (QueuedUpload& slot : m_queuedUploads)
        {
            DestroyUploadStagingBuffer(slot.staging);
            if (m_device && slot.fence != VK_NULL_HANDLE)
                vkDestroyFence(m_device, slot.fence, nullptr);
            if (m_device && slot.pool != VK_NULL_HANDLE)
                vkDestroyCommandPool(m_device, slot.pool, nullptr);   // frees the command buffer
            slot = QueuedUpload{};
        }
        m_nextQueuedUpload = 0u;
    }

    BufferHandle VulkanDevice::CreateBuffer(const BufferDesc& desc)
    {
        VulkanBufferEntry entry{};
        entry.byteSize = desc.byteSize;
        entry.stride = desc.stride;
        entry.usage = ToVkBufferUsage(desc) | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        entry.access = desc.access;
        switch (desc.access)
        {
        case MemoryAccess::GpuOnly:
            entry.memoryFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            break;
        case MemoryAccess::CpuRead:
            entry.memoryFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
            break;
        case MemoryAccess::CpuWrite:
        default:
            entry.memoryFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            break;
        }

        VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bci.size = desc.byteSize;
        bci.usage = entry.usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        if (vkCreateBuffer(m_device, &bci, nullptr, &entry.buffer) != VK_SUCCESS)
        {
            Debug::LogError("VulkanDevice: vkCreateBuffer failed");
            return BufferHandle::Invalid();
        }

        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(m_device, entry.buffer, &req);

        uint32_t memoryTypeIndex = UINT32_MAX;
        if (!FindMemoryType(req.memoryTypeBits, entry.memoryFlags, memoryTypeIndex))
        {
            vkDestroyBuffer(m_device, entry.buffer, nullptr);
            Debug::LogError("VulkanDevice: no compatible buffer memory type found (typeBits=0x%X requiredFlags=0x%X size=%llu)",
                req.memoryTypeBits,
                static_cast<unsigned>(entry.memoryFlags),
                static_cast<unsigned long long>(req.size));
            return BufferHandle::Invalid();
        }

        VkMemoryAllocateInfo alloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = memoryTypeIndex;

        if (vkAllocateMemory(m_device, &alloc, nullptr, &entry.memory) != VK_SUCCESS)
        {
            vkDestroyBuffer(m_device, entry.buffer, nullptr);
            Debug::LogError("VulkanDevice: vkAllocateMemory(buffer) failed");
            return BufferHandle::Invalid();
        }

        const VkResult bindResult = vkBindBufferMemory(m_device, entry.buffer, entry.memory, 0u);
        if (bindResult != VK_SUCCESS)
        {
            vkFreeMemory(m_device, entry.memory, nullptr);
            vkDestroyBuffer(m_device, entry.buffer, nullptr);
            Debug::LogError("VulkanDevice: vkBindBufferMemory failed (%d)", static_cast<int>(bindResult));
            return BufferHandle::Invalid();
        }

        entry.stateRecord.currentState = (desc.type == BufferType::Vertex) ? ResourceState::VertexBuffer
            : (desc.type == BufferType::Index) ? ResourceState::IndexBuffer
            : (desc.type == BufferType::Constant) ? ResourceState::ConstantBuffer
            : ResourceState::Common;
        entry.stateRecord.authoritativeOwner = ResourceStateAuthority::BackendResource;
        entry.stateRecord.lastSubmissionFenceValue = 0u;

        return m_resources.buffers.Add(entry);
    }

    void VulkanDevice::DestroyBuffer(BufferHandle handle)
    {
        auto* buffer = m_resources.buffers.Get(handle);
        if (!buffer)
            return;

        VulkanBufferEntry entry = *buffer;
        m_resources.buffers.Remove(handle);
        // The frame fences below do not cover an upload queued after the last frame.
        WaitForQueuedUploads(entry.buffer);

        RefreshCompletedFrameFences();

        const uint64_t retireAfterFence = std::max({ m_completedFenceValue, m_lastSubmittedFenceValue, entry.stateRecord.lastSubmissionFenceValue });
        if (!ReleaseUnfinishedSubmits())
        {
            m_unfinishedSubmits.back().buffers.push_back({ entry, retireAfterFence });
            return;
        }
        if (retireAfterFence == 0u || retireAfterFence <= m_completedFenceValue)
        {
            if (entry.mapped)
                vkUnmapMemory(m_device, entry.memory);
            if (entry.buffer)
                vkDestroyBuffer(m_device, entry.buffer, nullptr);
            if (entry.memory)
                vkFreeMemory(m_device, entry.memory, nullptr);
            return;
        }

        PendingBufferDestroy pending{};
        pending.entry = entry;
        pending.retireAfterFence = retireAfterFence;
        m_pendingBufferDestroys.push_back(std::move(pending));
    }

    void* VulkanDevice::MapBuffer(BufferHandle handle)
    {
        auto* buffer = m_resources.buffers.Get(handle);
        if (!buffer)
            return nullptr;
        if (!buffer->mapped)
        {
            void* mapped = nullptr;
            const VkResult mapResult = vkMapMemory(m_device, buffer->memory, 0u, buffer->byteSize, 0u, &mapped);
            if (mapResult != VK_SUCCESS)
            {
                Debug::LogError("VulkanDevice: vkMapMemory failed (result=%d size=%llu access=%u memoryFlags=0x%X)",
                    static_cast<int>(mapResult),
                    static_cast<unsigned long long>(buffer->byteSize),
                    static_cast<unsigned>(buffer->access),
                    static_cast<unsigned>(buffer->memoryFlags));
                return nullptr;
            }
            buffer->mapped = mapped;
        }
        return buffer->mapped;
    }

    void VulkanDevice::UnmapBuffer(BufferHandle handle)
    {
        auto* buffer = m_resources.buffers.Get(handle);
        if (!buffer || !buffer->mapped) return;
        vkUnmapMemory(m_device, buffer->memory);
        buffer->mapped = nullptr;
    }

    VkSampleCountFlagBits ToVkSampleCount(uint32_t sampleCount) noexcept
    {
        switch (sampleCount)
        {
        case 2u:  return VK_SAMPLE_COUNT_2_BIT;
        case 4u:  return VK_SAMPLE_COUNT_4_BIT;
        case 8u:  return VK_SAMPLE_COUNT_8_BIT;
        default:  return VK_SAMPLE_COUNT_1_BIT;
        }
    }

    bool VulkanDevice::CreateImage(const TextureDesc& desc, VkFormat format,
        VkImageUsageFlags usage, VkImageAspectFlags aspect,
        VulkanTextureEntry& outEntry)
    {
        const bool isCubeArray = desc.dimension == TextureDimension::CubemapArray;
        const uint32_t arrayLayers = std::max(1u, desc.dimension == TextureDimension::Cubemap ? 6u
                                                  : isCubeArray ? 6u * std::max(1u, desc.arraySize)
                                                  : desc.arraySize);
        const bool isCube = desc.dimension == TextureDimension::Cubemap;
        if (isCubeArray && !m_imageCubeArraySupported)
        {
            Debug::LogError("VulkanDevice: cube map arrays not supported by this device");
            return false;
        }

        outEntry.width = desc.width;
        outEntry.height = desc.height;
        outEntry.depth = std::max(1u, desc.depth);
        outEntry.arraySize = arrayLayers;
        outEntry.mipLevels = std::max(1u, desc.mipLevels);
        outEntry.format = format;
        outEntry.aspect = aspect;
        outEntry.usage = usage;

        VkImageCreateInfo ici{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        ici.flags = (isCube || isCubeArray) ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0u;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.extent.width = desc.width;
        ici.extent.height = desc.height;
        ici.extent.depth = 1u;
        ici.mipLevels = outEntry.mipLevels;
        ici.arrayLayers = arrayLayers;
        ici.format = format;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ici.usage = usage;
        ici.samples = ToVkSampleCount(desc.sampleCount);
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        if (vkCreateImage(m_device, &ici, nullptr, &outEntry.image) != VK_SUCCESS)
            return false;

        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(m_device, outEntry.image, &req);

        uint32_t memoryTypeIndex = UINT32_MAX;
        if (!FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, memoryTypeIndex))
        {
            Debug::LogError("VulkanDevice: no compatible image memory type found (typeBits=0x%X requiredFlags=0x%X size=%llu)",
                req.memoryTypeBits,
                static_cast<unsigned>(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
                static_cast<unsigned long long>(req.size));
            vkDestroyImage(m_device, outEntry.image, nullptr);
            outEntry.image = VK_NULL_HANDLE;
            return false;
        }

        VkMemoryAllocateInfo alloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = memoryTypeIndex;

        if (vkAllocateMemory(m_device, &alloc, nullptr, &outEntry.memory) != VK_SUCCESS)
        {
            vkDestroyImage(m_device, outEntry.image, nullptr);
            outEntry.image = VK_NULL_HANDLE;
            return false;
        }

        const VkResult bindResult = vkBindImageMemory(m_device, outEntry.image, outEntry.memory, 0u);
        if (bindResult != VK_SUCCESS)
        {
            vkFreeMemory(m_device, outEntry.memory, nullptr);
            outEntry.memory = VK_NULL_HANDLE;
            vkDestroyImage(m_device, outEntry.image, nullptr);
            outEntry.image = VK_NULL_HANDLE;
            Debug::LogError("VulkanDevice: vkBindImageMemory failed (%d)", static_cast<int>(bindResult));
            return false;
        }

        VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vci.image = outEntry.image;
        if (isCube)
            vci.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
        else if (isCubeArray)
            vci.viewType = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        else if (arrayLayers > 1u || desc.dimension == TextureDimension::Tex2DArray)
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        else
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = format;
        vci.subresourceRange.aspectMask = aspect;
        vci.subresourceRange.baseMipLevel = 0u;
        vci.subresourceRange.levelCount = outEntry.mipLevels;
        vci.subresourceRange.baseArrayLayer = 0u;
        vci.subresourceRange.layerCount = arrayLayers;

        if (vkCreateImageView(m_device, &vci, nullptr, &outEntry.view) != VK_SUCCESS)
        {
            vkFreeMemory(m_device, outEntry.memory, nullptr);
            outEntry.memory = VK_NULL_HANDLE;
            vkDestroyImage(m_device, outEntry.image, nullptr);
            outEntry.image = VK_NULL_HANDLE;
            return false;
        }

        outEntry.sampleView = outEntry.view;
        if ((aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0u)
        {
            vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            if (vkCreateImageView(m_device, &vci, nullptr, &outEntry.sampleView) != VK_SUCCESS)
            {
                vkDestroyImageView(m_device, outEntry.view, nullptr);
                outEntry.view = VK_NULL_HANDLE;
                vkFreeMemory(m_device, outEntry.memory, nullptr);
                outEntry.memory = VK_NULL_HANDLE;
                vkDestroyImage(m_device, outEntry.image, nullptr);
                outEntry.image = VK_NULL_HANDLE;
                return false;
            }
        }

        outEntry.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        outEntry.aspect = aspect;
        outEntry.contentsUndefined = true;
        outEntry.stateRecord.currentState = ResourceState::Unknown;
        outEntry.stateRecord.authoritativeOwner = ResourceStateAuthority::BackendResource;
        outEntry.stateRecord.lastSubmissionFenceValue = 0u;
        return true;
    }

    TextureHandle VulkanDevice::CreateTexture(const TextureDesc& desc)
    {
        VulkanTextureEntry entry{};
        entry.descFormat = desc.format;
        const VkFormat format = (desc.format == Format::D24_UNORM_S8_UINT && m_physicalDevice)
            ? FindSupportedDepthFormat(m_physicalDevice)
            : ToVkFormat(desc.format);
        const VkImageAspectFlags aspect = AspectMaskForVkFormat(format);

        if (m_physicalDevice != VK_NULL_HANDLE && (aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0u)
            LogDepthFormatSupport(m_physicalDevice, format, desc.debugName.c_str());

        if (format == VK_FORMAT_UNDEFINED)
        {
            Debug::LogError("VulkanDevice: unsupported texture format");
            return TextureHandle::Invalid();
        }
        if (m_physicalDevice != VK_NULL_HANDLE)
        {
            VkFormatProperties props{};
            vkGetPhysicalDeviceFormatProperties(m_physicalDevice, format, &props);
            const VkFormatFeatureFlags optimal = props.optimalTilingFeatures;
            const bool sampledOk = !HasFlag(desc.usage, ResourceUsage::ShaderResource) || ((optimal & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0u);
            const bool colorOk = !HasFlag(desc.usage, ResourceUsage::RenderTarget) || ((optimal & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0u);
            const bool depthOk = !HasFlag(desc.usage, ResourceUsage::DepthStencil) || ((optimal & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0u);
            const bool storageOk = !HasFlag(desc.usage, ResourceUsage::UnorderedAccess) || ((optimal & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0u);
            if (!sampledOk || !colorOk || !depthOk || !storageOk)
            {
                Debug::LogError("VulkanDevice: texture format %u is not supported for requested usage on this device",
                    static_cast<unsigned>(desc.format));
                return TextureHandle::Invalid();
            }
        }

        if (!CreateImage(desc, format, ToVkImageUsage(desc), aspect, entry))
        {
            Debug::LogError("VulkanDevice: CreateImage failed");
            return TextureHandle::Invalid();
        }


        // Frisch erzeugte Images befinden sich physisch weiterhin in VK_IMAGE_LAYOUT_UNDEFINED.
        // Der erste echte Nutzungsübergang muss diesen Zustand herstellen, statt ein gewünschtes
        // Initial-Layout nur logisch zu spiegeln.
        entry.stateRecord.currentState = ResourceState::Unknown;
        entry.stateRecord.authoritativeOwner = ResourceStateAuthority::BackendResource;
        entry.stateRecord.lastSubmissionFenceValue = 0u;
        entry.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        return m_resources.textures.Add(entry);
    }

    void VulkanDevice::DestroyTexture(TextureHandle handle)
    {
        auto* tex = m_resources.textures.Get(handle);
        if (!tex) return;

        VulkanTextureEntry entry = *tex;
        m_resources.textures.Remove(handle);

        RefreshCompletedFrameFences();
        const uint64_t retireAfterFence = std::max({ m_completedFenceValue, m_lastSubmittedFenceValue, entry.stateRecord.lastSubmissionFenceValue });
        if (!ReleaseUnfinishedSubmits())
        {
            m_unfinishedSubmits.back().textures.push_back({ entry, retireAfterFence });
            return;
        }
        if (retireAfterFence == 0u || retireAfterFence <= m_completedFenceValue)
        {
            if (entry.sampleView && entry.sampleView != entry.view) vkDestroyImageView(m_device, entry.sampleView, nullptr);
            if (entry.view) vkDestroyImageView(m_device, entry.view, nullptr);
            if (entry.ownsImage && entry.image) vkDestroyImage(m_device, entry.image, nullptr);
            if (entry.memory) vkFreeMemory(m_device, entry.memory, nullptr);
            return;
        }

        PendingTextureDestroy pending{};
        pending.entry = entry;
        pending.retireAfterFence = retireAfterFence;
        m_pendingTextureDestroys.push_back(std::move(pending));
    }

    RenderTargetHandle VulkanDevice::CreateRenderTarget(const RenderTargetDesc& desc)
    {
        VulkanRenderTargetEntry rt{};
        rt.width = desc.width;
        rt.height = desc.height;
        rt.hasColor = desc.hasColor;
        rt.hasDepth = desc.hasDepth;

        if (desc.hasColor)
        {
            TextureDesc td{};
            td.width = desc.width;
            td.height = desc.height;
            td.mipLevels = 1u;
            td.format = desc.colorFormat;
            td.sampleCount = std::max(1u, desc.sampleCount);
            td.usage = ResourceUsage::RenderTarget | ResourceUsage::ShaderResource | ResourceUsage::CopySource | ResourceUsage::CopyDest;
            rt.colorHandle = CreateTexture(td);
            if (!rt.colorHandle.IsValid())
            {
                // As in the DX11 device: no target without its texture.
                Debug::LogError("VulkanDevice: CreateRenderTarget '%s' - colour texture failed", desc.debugName.c_str());
                return RenderTargetHandle::Invalid();
            }
        }

        if (desc.hasDepth)
        {
            TextureDesc td{};
            td.width = desc.width;
            td.height = desc.height;
            td.mipLevels = 1u;
            td.format = desc.depthFormat;
            td.sampleCount = std::max(1u, desc.sampleCount);
            td.usage = ResourceUsage::DepthStencil | ResourceUsage::ShaderResource;
            rt.depthHandle = CreateTexture(td);
            if (!rt.depthHandle.IsValid())
            {
                Debug::LogError("VulkanDevice: CreateRenderTarget '%s' - depth texture failed", desc.debugName.c_str());
                if (rt.colorHandle.IsValid())
                    DestroyTexture(rt.colorHandle);
                return RenderTargetHandle::Invalid();
            }
        }

        return m_resources.renderTargets.Add(rt);
    }

    void VulkanDevice::DestroyRenderTarget(RenderTargetHandle handle)
    {
        auto* rt = m_resources.renderTargets.Get(handle);
        if (!rt) return;
        if (rt->colorHandle.IsValid()) DestroyTexture(rt->colorHandle);
        if (rt->depthHandle.IsValid()) DestroyTexture(rt->depthHandle);
        m_resources.renderTargets.Remove(handle);
    }

    TextureHandle VulkanDevice::GetRenderTargetColorTexture(RenderTargetHandle handle) const
    {
        auto* rt = m_resources.renderTargets.Get(handle);
        return rt ? rt->colorHandle : TextureHandle::Invalid();
    }

    TextureHandle VulkanDevice::GetRenderTargetDepthTexture(RenderTargetHandle handle) const
    {
        auto* rt = m_resources.renderTargets.Get(handle);
        return rt ? rt->depthHandle : TextureHandle::Invalid();
    }

    ShaderHandle VulkanDevice::CreateShaderFromSource(const std::string&, ShaderStageMask, const std::string&, const std::string&)
    {
        Debug::LogError("VulkanDevice: CreateShaderFromSource requires precompiled SPIR-V");
        return ShaderHandle::Invalid();
    }

    ShaderHandle VulkanDevice::CreateShaderFromBytecode(const void* data, size_t byteSize, ShaderStageMask stage, const std::string& debugName)
    {
        if (!data || byteSize == 0u || (byteSize % sizeof(uint32_t)) != 0u)
            return ShaderHandle::Invalid();

        VulkanShaderEntry entry{};
        entry.stage = stage;
        entry.debugName = debugName;
        if (stage == ShaderStageMask::Vertex)
            entry.vertexInputLocations = ReflectVertexInputLocations(
                {static_cast<const uint32_t*>(data), byteSize / sizeof(uint32_t)});

        VkShaderModuleCreateInfo ci{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        ci.codeSize = byteSize;
        ci.pCode = static_cast<const uint32_t*>(data);

        if (vkCreateShaderModule(m_device, &ci, nullptr, &entry.module) != VK_SUCCESS)
        {
            Debug::LogError("VulkanDevice: vkCreateShaderModule failed");
            return ShaderHandle::Invalid();
        }

        return m_resources.shaders.Add(entry);
    }

    void VulkanDevice::DestroyShader(ShaderHandle handle)
    {
        auto* shader = m_resources.shaders.Get(handle);
        if (!shader) return;
        const VkShaderModule module = shader->module;
        m_resources.shaders.Remove(handle);
        RefreshCompletedFrameFences();
        DeferDestroyShaderModule(module, GetSafeRetireFenceValue());
    }

    PipelineHandle VulkanDevice::CreatePipeline(const PipelineDesc& desc)
    {
        bool meshPipeline = false;
        bool taskStage = false;
        bool vertexStage = false;
        std::vector<VkPipelineShaderStageCreateInfo> stages;
        const std::vector<uint32_t>* vertexInputLocations = nullptr;
        for (const auto& stageDesc : desc.shaderStages)
        {
            const auto* shader = m_resources.shaders.Get(stageDesc.handle);
            if (!shader || !shader->module)
                continue;
            VkPipelineShaderStageCreateInfo sci{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
            sci.stage = ToVkShaderStage(stageDesc.stage);
            meshPipeline |= sci.stage == VK_SHADER_STAGE_MESH_BIT_EXT;
            taskStage |= sci.stage == VK_SHADER_STAGE_TASK_BIT_EXT;
            vertexStage |= sci.stage == VK_SHADER_STAGE_VERTEX_BIT;
            sci.module = shader->module;
            if (sci.stage == VK_SHADER_STAGE_VERTEX_BIT && shader->vertexInputLocations)
                vertexInputLocations = &*shader->vertexInputLocations;
            sci.pName = stageDesc.entry.empty() ? "main" : stageDesc.entry.c_str();
            stages.push_back(sci);
        }

        if ((meshPipeline || taskStage) && (!m_maxMeshTaskGroups || !meshPipeline || !taskStage || vertexStage))
            return PipelineHandle::Invalid();
        if (stages.empty())
        {
            Debug::LogError("VulkanDevice: pipeline creation failed - no shader stages");
            return PipelineHandle::Invalid();
        }

        VulkanPipelineEntry entry{};
        entry.pipelineClass = desc.pipelineClass;

        if (desc.pipelineClass == PipelineClass::Compute)
        {
            VkPipelineShaderStageCreateInfo computeStage{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
            bool foundComputeStage = false;
            for (const VkPipelineShaderStageCreateInfo& stage : stages)
            {
                if (stage.stage != VK_SHADER_STAGE_COMPUTE_BIT)
                    continue;
                computeStage = stage;
                foundComputeStage = true;
                break;
            }

            if (!foundComputeStage)
            {
                Debug::LogError("VulkanDevice: compute pipeline creation failed - no compute shader stage");
                return PipelineHandle::Invalid();
            }

            VkComputePipelineCreateInfo ci{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
            ci.stage = computeStage;
            ci.layout = m_pipelineLayout;
            if (m_pipelineStatsEnabled)
                ci.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;

            SyncPipelineCacheFile();
            const auto createStart = std::chrono::steady_clock::now();
            const VkResult createResult = vkCreateComputePipelines(m_device, m_pipelineCache, 1u, &ci, nullptr, &entry.pipeline);
            m_pipelineCreateMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - createStart).count();
            if (createResult != VK_SUCCESS)
            {
                Debug::LogError("VulkanDevice: vkCreateComputePipelines failed");
                return PipelineHandle::Invalid();
            }
            ++m_pipelinesCreated;
            ++m_pipelineCacheSessionPipelines;
            m_pipelineCacheDirty = true;
            LogPipelineStatistics(entry.pipeline, desc.debugName.c_str());

            return m_resources.pipelines.Add(entry);
        }

        if (desc.pipelineClass != PipelineClass::Graphics)
        {
            Debug::LogError("VulkanDevice: unsupported pipeline class=%u",
                static_cast<uint32_t>(desc.pipelineClass));
            return PipelineHandle::Invalid();
        }

        std::vector<VkVertexInputBindingDescription> bindings;
        bindings.reserve(desc.vertexLayout.bindings.size());
        for (const auto& b : desc.vertexLayout.bindings)
        {
            VkVertexInputBindingDescription vkb{};
            vkb.binding = b.binding;
            vkb.stride = b.stride;
            vkb.inputRate = (b.inputRate == VertexInputRate::PerInstance) ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
            bindings.push_back(vkb);
        }

        std::vector<VkVertexInputAttributeDescription> attrs;
        attrs.reserve(desc.vertexLayout.attributes.size());
        for (uint32_t i = 0u; i < desc.vertexLayout.attributes.size(); ++i)
        {
            const auto& a = desc.vertexLayout.attributes[i];
            const uint32_t location = static_cast<uint32_t>(a.semantic);
            if (vertexInputLocations &&
                std::find(vertexInputLocations->begin(), vertexInputLocations->end(), location) == vertexInputLocations->end())
                continue;
            VkVertexInputAttributeDescription vka{};
            vka.location = location;
            vka.binding = a.binding;
            vka.format = ToVkFormat(a.format);
            vka.offset = a.offset;
            attrs.push_back(vka);
        }

        VkPipelineVertexInputStateCreateInfo vertexInput{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        vertexInput.vertexBindingDescriptionCount = static_cast<uint32_t>(bindings.size());
        vertexInput.pVertexBindingDescriptions = bindings.empty() ? nullptr : bindings.data();
        vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(attrs.size());
        vertexInput.pVertexAttributeDescriptions = attrs.empty() ? nullptr : attrs.data();

        VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        ia.topology = ToVkTopology(desc.topology);

        VkPipelineViewportStateCreateInfo viewportState{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
        viewportState.viewportCount = 1u;
        viewportState.scissorCount = 1u;

        VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
        rs.polygonMode = (m_wireframeSupported && desc.rasterizer.fillMode == FillMode::Wireframe) ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
        rs.cullMode = ToVkCullMode(desc.rasterizer.cullMode);
        rs.frontFace = ToVkFrontFace(desc.rasterizer.frontFace);
        rs.lineWidth = 1.0f;
        // Without the depthClamp device feature the pipeline falls back to clipping.
        rs.depthClampEnable = (!desc.rasterizer.depthClip && m_depthClampSupported) ? VK_TRUE : VK_FALSE;
        rs.depthBiasEnable = (desc.rasterizer.depthBias != 0.f || desc.rasterizer.slopeScaledBias != 0.f) ? VK_TRUE : VK_FALSE;
        rs.depthBiasConstantFactor = desc.rasterizer.depthBias;
        rs.depthBiasClamp = desc.rasterizer.depthBiasClamp;
        rs.depthBiasSlopeFactor = desc.rasterizer.slopeScaledBias;

        VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
        ms.rasterizationSamples = ToVkSampleCount(desc.sampleCount);

        VkPipelineDepthStencilStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
        ds.depthTestEnable = desc.depthStencil.depthEnable ? VK_TRUE : VK_FALSE;
        ds.depthWriteEnable = desc.depthStencil.depthWrite ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = ToVkCompareOp(EffectiveDepthFunc(desc.depthStencil));
        ds.stencilTestEnable = desc.depthStencil.stencilEnable ? VK_TRUE : VK_FALSE;

        VkPipelineColorBlendAttachmentState attachment{};
        const auto& blend = desc.blendStates[0];
        attachment.blendEnable = blend.blendEnable ? VK_TRUE : VK_FALSE;
        attachment.srcColorBlendFactor = ToVkBlendFactor(blend.srcBlend);
        attachment.dstColorBlendFactor = ToVkBlendFactor(blend.dstBlend);
        attachment.colorBlendOp = ToVkBlendOp(blend.blendOp);
        attachment.srcAlphaBlendFactor = ToVkBlendFactor(blend.srcBlendAlpha);
        attachment.dstAlphaBlendFactor = ToVkBlendFactor(blend.dstBlendAlpha);
        attachment.alphaBlendOp = ToVkBlendOp(blend.blendOpAlpha);
        attachment.colorWriteMask = 0u;
        if ((blend.writeMask & 0x1u) != 0u) attachment.colorWriteMask |= VK_COLOR_COMPONENT_R_BIT;
        if ((blend.writeMask & 0x2u) != 0u) attachment.colorWriteMask |= VK_COLOR_COMPONENT_G_BIT;
        if ((blend.writeMask & 0x4u) != 0u) attachment.colorWriteMask |= VK_COLOR_COMPONENT_B_BIT;
        if ((blend.writeMask & 0x8u) != 0u) attachment.colorWriteMask |= VK_COLOR_COMPONENT_A_BIT;

        // Extra colour attachments (MRT): never blended, extraColorWriteMask.
        const uint32_t extraColorCount = desc.colorFormat != Format::Unknown
            ? std::min(desc.extraColorCount, kMaxExtraColorTargets) : 0u;
        std::array<VkPipelineColorBlendAttachmentState, 1u + kMaxExtraColorTargets> attachments{};
        attachments[0] = attachment;
        for (uint32_t i = 0u; i < extraColorCount; ++i)
        {
            attachments[1u + i] = VkPipelineColorBlendAttachmentState{};
            VkColorComponentFlags mask = 0u;
            if ((desc.extraColorWriteMask & 0x1u) != 0u) mask |= VK_COLOR_COMPONENT_R_BIT;
            if ((desc.extraColorWriteMask & 0x2u) != 0u) mask |= VK_COLOR_COMPONENT_G_BIT;
            if ((desc.extraColorWriteMask & 0x4u) != 0u) mask |= VK_COLOR_COMPONENT_B_BIT;
            if ((desc.extraColorWriteMask & 0x8u) != 0u) mask |= VK_COLOR_COMPONENT_A_BIT;
            attachments[1u + i].colorWriteMask = mask;
        }

        VkPipelineColorBlendStateCreateInfo blendState{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
        if (desc.colorFormat != Format::Unknown)
        {
            blendState.attachmentCount = 1u + extraColorCount;
            blendState.pAttachments = attachments.data();
        }

        const std::array<VkDynamicState, 2> dynamicStates{ VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dynamicState{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
        dynamicState.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size());
        dynamicState.pDynamicStates = dynamicStates.data();

        std::array<VkFormat, 1u + kMaxExtraColorTargets> colorFormats{};
        colorFormats[0] = ToVkFormat(desc.colorFormat);
        for (uint32_t i = 0u; i < extraColorCount; ++i)
            colorFormats[1u + i] = ToVkFormat(desc.extraColorFormats[i]);
        VkFormat depthFormat = ToVkFormat(desc.depthFormat);
        if (desc.depthFormat == Format::D24_UNORM_S8_UINT && m_physicalDevice)
            depthFormat = FindSupportedDepthFormat(m_physicalDevice);
        if (m_physicalDevice != VK_NULL_HANDLE && depthFormat != VK_FORMAT_UNDEFINED)
            LogDepthFormatSupport(m_physicalDevice, depthFormat, "CreateGraphicsPipeline depthFormat");

        VkPipelineRenderingCreateInfo rendering{ VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
        if (desc.colorFormat != Format::Unknown)
        {
            rendering.colorAttachmentCount = 1u + extraColorCount;
            rendering.pColorAttachmentFormats = colorFormats.data();
        }
        rendering.depthAttachmentFormat = desc.depthFormat != Format::Unknown ? depthFormat : VK_FORMAT_UNDEFINED;
        rendering.stencilAttachmentFormat = (desc.depthFormat == Format::D24_UNORM_S8_UINT) ? depthFormat : VK_FORMAT_UNDEFINED;

        VkGraphicsPipelineCreateInfo pci{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        pci.pNext = &rendering;
        pci.stageCount = static_cast<uint32_t>(stages.size());
        pci.pStages = stages.data();
        pci.pVertexInputState = meshPipeline ? nullptr : &vertexInput;
        pci.pInputAssemblyState = meshPipeline ? nullptr : &ia;
        pci.pViewportState = &viewportState;
        pci.pRasterizationState = &rs;
        pci.pMultisampleState = &ms;
        pci.pDepthStencilState = &ds;
        pci.pColorBlendState = &blendState;
        pci.pDynamicState = &dynamicState;
        pci.layout = m_pipelineLayout;
        if (m_pipelineStatsEnabled)
            pci.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;

        entry.topology = desc.topology;
        entry.hasColor = desc.colorFormat != Format::Unknown;
        entry.hasDepth = desc.depthFormat != Format::Unknown;

        Debug::LogVerbose("VulkanDevice: CreatePipeline layoutKey=%llu psoKey=%llu name=%s",
            static_cast<unsigned long long>(desc.pipelineLayoutHash),
            static_cast<unsigned long long>(desc.shaderContractHash),
            desc.debugName.c_str());

        SyncPipelineCacheFile();
        const auto createStart = std::chrono::steady_clock::now();
        const VkResult createResult = vkCreateGraphicsPipelines(m_device, m_pipelineCache, 1u, &pci, nullptr, &entry.pipeline);
        m_pipelineCreateMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - createStart).count();
        if (createResult != VK_SUCCESS)
        {
            Debug::LogError("VulkanDevice: vkCreateGraphicsPipelines failed");
            return PipelineHandle::Invalid();
        }
        ++m_pipelinesCreated;
        ++m_pipelineCacheSessionPipelines;
        m_pipelineCacheDirty = true;
        LogPipelineStatistics(entry.pipeline, desc.debugName.c_str());

        return m_resources.pipelines.Add(entry);
    }

    void VulkanDevice::DestroyPipeline(PipelineHandle handle)
    {
        auto* pipeline = m_resources.pipelines.Get(handle);
        if (!pipeline) return;
        const VkPipeline vkPipeline = pipeline->pipeline;
        m_resources.pipelines.Remove(handle);
        RefreshCompletedFrameFences();
        DeferDestroyPipeline(vkPipeline, GetSafeRetireFenceValue());
    }

    uint32_t VulkanDevice::CreateSampler(const SamplerDesc& desc)
    {
        VulkanSamplerEntry entry{};
        VkSamplerCreateInfo ci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        ci.magFilter = ToVkFilter(desc.magFilter);
        ci.minFilter = ToVkFilter(desc.minFilter);
        ci.mipmapMode = ToVkMipmapMode(desc.mipFilter);
        ci.addressModeU = ToVkAddressMode(desc.addressU);
        ci.addressModeV = ToVkAddressMode(desc.addressV);
        ci.addressModeW = ToVkAddressMode(desc.addressW);
        ci.mipLodBias = desc.mipLodBias;
        ci.minLod = desc.minLod;
        ci.maxLod = desc.maxLod;
        const bool useAnisotropy = m_samplerAnisotropySupported && desc.maxAniso > 1u;
        ci.maxAnisotropy = useAnisotropy ? static_cast<float>(desc.maxAniso) : 1.0f;
        ci.anisotropyEnable = useAnisotropy ? VK_TRUE : VK_FALSE;
        ci.compareEnable = desc.compareFunc != CompareFunc::Never ? VK_TRUE : VK_FALSE;
        ci.compareOp = ToVkCompareOp(desc.compareFunc);
        const bool borderWhite = desc.borderColor[0] >= 0.5f && desc.borderColor[1] >= 0.5f
                             && desc.borderColor[2] >= 0.5f && desc.borderColor[3] >= 0.5f;
        ci.borderColor = borderWhite ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                                     : VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;

        if (vkCreateSampler(m_device, &ci, nullptr, &entry.sampler) != VK_SUCCESS)
            return 0u;

        m_resources.samplers.push_back(entry);
        const uint32_t handle = static_cast<uint32_t>(m_resources.samplers.size() - 1u);
        if (ci.compareEnable == VK_TRUE)
        {
            Debug::Log("ShadowSamplerDesc(vulkan): handle=%u min=%d mag=%d mip=%d addr=(%d,%d,%d) compareEnable=%d compareOp=%d border=%d",
                handle,
                static_cast<int>(ci.minFilter),
                static_cast<int>(ci.magFilter),
                static_cast<int>(ci.mipmapMode),
                static_cast<int>(ci.addressModeU),
                static_cast<int>(ci.addressModeV),
                static_cast<int>(ci.addressModeW),
                static_cast<int>(ci.compareEnable),
                static_cast<int>(ci.compareOp),
                static_cast<int>(ci.borderColor));
        }
        return handle;
    }

    std::unique_ptr<ICommandList> VulkanDevice::CreateCommandList(QueueType queue)
    {
        return std::make_unique<VulkanCommandList>(*this, m_resources, queue);
    }

    std::unique_ptr<IFence> VulkanDevice::CreateFence(uint64_t initialValue)
    {
        return std::make_unique<VulkanFence>(*this, initialValue);
    }

    CommandListRuntimeDesc VulkanDevice::GetCommandListRuntime() const
    {
        CommandListRuntimeDesc desc = BuildDefaultCommandListRuntimeDesc();
        desc.queues[0] = CommandQueueRuntimeDesc{ QueueType::Graphics, NativeCommandListClass::Graphics, m_graphicsQueue != VK_NULL_HANDLE, false, true, true, false, true };
        desc.queues[1] = CommandQueueRuntimeDesc{ QueueType::Compute, NativeCommandListClass::Compute, m_computeQueue != VK_NULL_HANDLE, m_computeQueueFamily != m_graphicsQueueFamily, false, false, true, true };
        desc.queues[2] = CommandQueueRuntimeDesc{ QueueType::Transfer, NativeCommandListClass::Copy, m_transferQueue != VK_NULL_HANDLE, m_transferQueueFamily != m_graphicsQueueFamily, false, false, false, true };
        desc.allocator.separateUploadCopyRecording = m_transferQueue != VK_NULL_HANDLE && m_transferQueueFamily != m_graphicsQueueFamily;
        desc.lifecycle = CommandListLifecycleRuntimeDesc{};
        desc.compute.runtime = GetComputeRuntime();
        desc.compute.computeCommandListsMaterialized = m_computeQueue != VK_NULL_HANDLE;
        desc.compute.computePsoMaterialized = true;
        desc.compute.uavBarriersMaterialized = true;
        desc.compute.queueRoutingMaterialized = m_computeQueue != VK_NULL_HANDLE;
        desc.compute.crossQueueSyncMaterialized = m_computeQueue != VK_NULL_HANDLE;
        desc.queueSync.queueLocalFenceSignalSupported = true;
        desc.queueSync.queueLocalFenceWaitSupported = true;
        desc.queueSync.interQueueDependenciesPrepared = true;
        desc.queueSync.ownershipTransfersPrepared = m_computeQueue != VK_NULL_HANDLE || m_transferQueue != VK_NULL_HANDLE;
        desc.queueSync.ownershipTransfersMaterialized = m_computeQueue != VK_NULL_HANDLE || m_transferQueue != VK_NULL_HANDLE;
        desc.queueSync.graphToSubmissionMappingPrepared = true;
        desc.queueSync.graphToSubmissionMappingMaterialized = m_computeQueue != VK_NULL_HANDLE || m_transferQueue != VK_NULL_HANDLE;
        desc.multiQueue.preparedForCopyToGraphics = m_transferQueue != VK_NULL_HANDLE || m_graphicsQueue != VK_NULL_HANDLE;
        desc.multiQueue.preparedForGraphicsToPresent = m_graphicsQueue != VK_NULL_HANDLE;
        desc.multiQueue.preparedForAsyncCompute = m_computeQueue != VK_NULL_HANDLE;
        desc.multiQueue.queueOwnershipTransfersPrepared = m_computeQueue != VK_NULL_HANDLE || m_transferQueue != VK_NULL_HANDLE;
        desc.multiQueue.queueOwnershipTransfersMaterialized = m_computeQueue != VK_NULL_HANDLE || m_transferQueue != VK_NULL_HANDLE;
        desc.multiQueue.interQueueDependenciesMaterialized = m_computeQueue != VK_NULL_HANDLE || m_transferQueue != VK_NULL_HANDLE;
        desc.bindings.usesDescriptorTableModel = true;
        desc.bindings.resourceTableBindPerCommandList = true;
        desc.bindings.samplerTableBindPerCommandList = true;
        desc.bindings.constantBufferRangesUseDynamicOffsets = true;
        return desc;
    }

    bool VulkanDevice::BeginQueueFrameRecording(QueueType queue, const void* owner, uint64_t* blockingFenceValue)
    {
        if (blockingFenceValue)
            *blockingFenceValue = 0u;
        if (m_frameContexts.empty() || owner == nullptr)
            return false;

        RefreshCompletedFrameFences();
        FrameContext& frame = m_frameContexts[m_currentFrameSlot % static_cast<uint32_t>(m_frameContexts.size())];
        QueueFrameContext& queueFrame = frame.queues[QueueIndex(queue)];

        if (queueFrame.inFlight && queueFrame.submittedExternalFenceValue > m_completedFenceValue)
        {
            if (blockingFenceValue)
                *blockingFenceValue = queueFrame.submittedExternalFenceValue;
            return false;
        }

        if (queueFrame.inFlight && queueFrame.submittedExternalFenceValue <= m_completedFenceValue)
        {
            queueFrame.inFlight = false;
            queueFrame.completedQueueFenceValue = std::max(queueFrame.completedQueueFenceValue, queueFrame.submittedQueueFenceValue);
            queueFrame.lifecycleState = QueueFrameLifecycleState::Idle;
            queueFrame.owner = nullptr;
        }

        if (queueFrame.frameIndexStamp == m_frameIndex &&
            queueFrame.lifecycleState != QueueFrameLifecycleState::Idle &&
            queueFrame.owner != owner)
        {
            return false;
        }

        if (queueFrame.frameIndexStamp != m_frameIndex)
        {
            queueFrame.owner = nullptr;
            queueFrame.lifecycleState = QueueFrameLifecycleState::Idle;
            queueFrame.frameIndexStamp = m_frameIndex;
            queueFrame.submittedExternalFenceValue = 0u;
            queueFrame.submittedQueueFenceValue = 0u;
        }

        if (queueFrame.lifecycleState == QueueFrameLifecycleState::Submitted)
            return false;

        queueFrame.owner = owner;
        queueFrame.lifecycleState = QueueFrameLifecycleState::Recording;
        queueFrame.frameIndexStamp = m_frameIndex;
        return true;
    }

    bool VulkanDevice::EndQueueFrameRecording(QueueType queue, const void* owner)
    {
        if (m_frameContexts.empty() || owner == nullptr)
            return false;

        FrameContext& frame = m_frameContexts[m_currentFrameSlot % static_cast<uint32_t>(m_frameContexts.size())];
        QueueFrameContext& queueFrame = frame.queues[QueueIndex(queue)];
        if (queueFrame.owner != owner || queueFrame.lifecycleState != QueueFrameLifecycleState::Recording)
            return false;

        queueFrame.lifecycleState = QueueFrameLifecycleState::Executable;
        return true;
    }

    bool VulkanDevice::CanSubmitQueueFrame(QueueType queue, const void* owner) const
    {
        if (m_frameContexts.empty() || owner == nullptr)
            return false;

        const FrameContext& frame = m_frameContexts[m_currentFrameSlot % static_cast<uint32_t>(m_frameContexts.size())];
        const QueueFrameContext& queueFrame = frame.queues[QueueIndex(queue)];
        return queueFrame.owner == owner && queueFrame.lifecycleState == QueueFrameLifecycleState::Executable;
    }

    void VulkanDevice::ParkUnfinishedSubmit(VkCommandPool pool, std::vector<VkFence> fences)
    {
        UnfinishedSubmit& submit = m_unfinishedSubmits.emplace_back();
        submit.queue = m_graphicsQueue;
        submit.pool = pool;
        submit.fences = std::move(fences);
    }

    bool VulkanDevice::ReleaseUnfinishedSubmits(bool deviceIdle) noexcept
    {
        while (!m_unfinishedSubmits.empty())
        {
            UnfinishedSubmit& submit = m_unfinishedSubmits.front();
            if (!deviceIdle && !IsGpuWorkFinished(TrackResult(vkQueueWaitIdle(submit.queue))))
                return false;
            vkDestroyCommandPool(m_device, submit.pool, nullptr);
            for (VkFence fence : submit.fences)
                vkDestroyFence(m_device, fence, nullptr);
            // Frames may use them as well: from here on as any other destroyed resource.
            m_pendingBufferDestroys.insert(m_pendingBufferDestroys.end(), submit.buffers.begin(), submit.buffers.end());
            m_pendingTextureDestroys.insert(m_pendingTextureDestroys.end(), submit.textures.begin(), submit.textures.end());
            m_unfinishedSubmits.erase(m_unfinishedSubmits.begin());
        }
        return true;
    }

    bool VulkanDevice::ImmediateSubmit(const std::function<void(VkCommandBuffer)>& fn)
    {
        return ImmediateSubmit(QueueType::Graphics, fn);
    }

    bool VulkanDevice::ImmediateSubmit(QueueType queueType, const std::function<void(VkCommandBuffer)>& fn)
    {
        const VkQueue queueHandle = GetQueueHandle(queueType);
        (void)ReleaseUnfinishedSubmits();
        if (IsDeviceLost())
            return false;

        VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        poolInfo.queueFamilyIndex = GetQueueFamilyIndex(queueType);
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;

        VkCommandPool pool = VK_NULL_HANDLE;
        const auto succeeded = [this](VkResult result, const char* what)
        {
            if (TrackResult(result) != VK_SUCCESS)
                Debug::LogError("VulkanDevice: ImmediateSubmit %s failed (%d)", what, static_cast<int>(result));
            return result == VK_SUCCESS;
        };
        if (!succeeded(vkCreateCommandPool(m_device, &poolInfo, nullptr, &pool), "vkCreateCommandPool"))
            return false;

        VkCommandBufferAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        allocInfo.commandPool = pool;
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1u;

        VkCommandBufferBeginInfo beginInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

        VkCommandBuffer cmd = VK_NULL_HANDLE;
        bool ok = succeeded(vkAllocateCommandBuffers(m_device, &allocInfo, &cmd), "vkAllocateCommandBuffers") &&
                  succeeded(vkBeginCommandBuffer(cmd, &beginInfo), "vkBeginCommandBuffer");
        if (ok)
        {
            fn(cmd);
            ok = succeeded(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        }
        if (ok)
        {
            VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
            submit.commandBufferCount = 1u;
            submit.pCommandBuffers = &cmd;
            ok = succeeded(vkQueueSubmit(queueHandle, 1u, &submit, VK_NULL_HANDLE), "vkQueueSubmit");
        }
        if (ok)
        {
            m_timeline.Event("immediateSubmit");
            const auto waitStart = std::chrono::steady_clock::now();
            const VkResult waitResult = vkQueueWaitIdle(queueHandle);
            ok = succeeded(waitResult, "vkQueueWaitIdle");
            m_timeline.Event("immediateWaitIdleDone");
            AddBackendCpuStall(std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - waitStart).count());
            // Out of memory says nothing about the GPU: the commands may still run.
            // The staging buffer goes along, the next upload must not write into it.
            // A lost device (and an idle queue) runs nothing any more: freed below.
            if (!IsGpuWorkFinished(waitResult))
            {
                UnfinishedSubmit& submit = m_unfinishedSubmits.emplace_back();
                submit.queue = queueHandle;
                submit.pool = pool;
                submit.buffers.push_back({ m_immediateUploadBuffer, 0u });
                m_immediateUploadBuffer = {};
                m_immediateUploadCapacity = 0u;
                return false;
            }
        }

        vkDestroyCommandPool(m_device, pool, nullptr);   // frees cmd
        return ok;
    }

    bool VulkanDevice::UploadBufferData(BufferHandle handle, const void* data, size_t byteSize, size_t dstOffset)
    {
        auto* dstBuffer = m_resources.buffers.Get(handle);
        if (!dstBuffer || !data || byteSize == 0u)
            return false;
        if ((dstOffset + byteSize) > dstBuffer->byteSize)
        {
            Debug::LogError("VulkanDevice: UploadBufferData out of bounds (size=%zu offset=%zu capacity=%llu)",
                byteSize,
                dstOffset,
                static_cast<unsigned long long>(dstBuffer->byteSize));
            return false;
        }

        const bool hostVisible = (dstBuffer->memoryFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0u;
        if (hostVisible)
        {
            RefreshCompletedFrameFences();
            const uint64_t inFlightFence = dstBuffer->stateRecord.lastSubmissionFenceValue;
            if (inFlightFence > m_completedFenceValue)
            {
                const auto waitStart = std::chrono::steady_clock::now();
                WaitForFenceValue(inFlightFence, UINT64_MAX);
                AddBackendCpuStall(std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - waitStart).count());
            }

            if (IsDeviceLost())
                return false;
            void* mapped = MapBuffer(handle);
            if (!mapped)
                return false;
            std::memcpy(static_cast<uint8_t*>(mapped) + dstOffset, data, byteSize);
            return true;
        }

        // Waiting for the queue to run empty cost a third of the frame rate as
        // soon as anything moved (the surface cache uploads its TLAS then).
        if (QueueBufferUpload(*dstBuffer, data, static_cast<VkDeviceSize>(byteSize), static_cast<VkDeviceSize>(dstOffset)))
            return true;
        if (IsDeviceLost())
            return false;

        if (!EnsureImmediateUploadBuffer(static_cast<VkDeviceSize>(byteSize)))
        {
            Debug::LogError("VulkanDevice: failed to allocate persistent immediate upload buffer");
            return false;
        }

        std::memcpy(m_immediateUploadBuffer.mapped, data, byteSize);

        const auto* dstBufferFresh = m_resources.buffers.Get(handle);
        if (!dstBufferFresh || m_immediateUploadBuffer.buffer == VK_NULL_HANDLE)
        {
            Debug::LogError("VulkanDevice: buffer upload lost resource entry before submit");
            return false;
        }

        const VkBuffer dstVkBuffer = dstBufferFresh->buffer;
        const VkDeviceSize dstVkSize = dstBufferFresh->byteSize;
        const ResourceState dstState = dstBufferFresh->stateRecord.currentState;
        const VkBuffer stagingVkBuffer = m_immediateUploadBuffer.buffer;
        const auto stages = BufferStages(dstState, m_maxMeshTaskGroups != 0);
        const auto access = BufferAccess(dstState, m_maxMeshTaskGroups != 0);

        return ImmediateSubmit(QueueType::Graphics, [=](VkCommandBuffer cmd)
            {
                VkBufferMemoryBarrier acquireDst{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
                acquireDst.srcAccessMask = access;
                acquireDst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                acquireDst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                acquireDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                acquireDst.buffer = dstVkBuffer;
                acquireDst.offset = 0u;
                acquireDst.size = dstVkSize;
                vkCmdPipelineBarrier(cmd,
                    stages,
                    VK_PIPELINE_STAGE_TRANSFER_BIT,
                    0u,
                    0u, nullptr,
                    1u, &acquireDst,
                    0u, nullptr);

                VkBufferCopy region{};
                region.srcOffset = 0u;
                region.dstOffset = dstOffset;
                region.size = byteSize;
                vkCmdCopyBuffer(cmd, stagingVkBuffer, dstVkBuffer, 1u, &region);

                VkBufferMemoryBarrier releaseDst{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
                releaseDst.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                releaseDst.dstAccessMask = access;
                releaseDst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                releaseDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                releaseDst.buffer = dstVkBuffer;
                releaseDst.offset = 0u;
                releaseDst.size = dstVkSize;
                vkCmdPipelineBarrier(cmd,
                    VK_PIPELINE_STAGE_TRANSFER_BIT,
                    stages,
                    0u,
                    0u, nullptr,
                    1u, &releaseDst,
                    0u, nullptr);
            });
    }

    bool VulkanDevice::ReadTexturePixels(TextureHandle handle, std::vector<uint8_t>& outRgba,
                                         uint32_t& outWidth, uint32_t& outHeight)
    {
        const auto* tex = m_resources.textures.Get(handle);
        if (!tex || tex->image == VK_NULL_HANDLE || tex->contentsUndefined)
            return false;
        if ((tex->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == 0u)
            return false;
        const Format fmt = tex->descFormat;
        const bool bgra = fmt == Format::BGRA8_UNORM || fmt == Format::BGRA8_UNORM_SRGB;
        const bool rgba = fmt == Format::RGBA8_UNORM || fmt == Format::RGBA8_UNORM_SRGB;
        if (!bgra && !rgba)
            return false;

        const uint32_t width = tex->width;
        const uint32_t height = tex->height;
        const VkDeviceSize byteSize = static_cast<VkDeviceSize>(width) * height * 4u;

        // CPU-lesbarer Puffer nur fuer diesen Aufruf.
        VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bci.size = byteSize;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer buffer = VK_NULL_HANDLE;
        if (vkCreateBuffer(m_device, &bci, nullptr, &buffer) != VK_SUCCESS)
            return false;
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(m_device, buffer, &req);
        uint32_t memoryTypeIndex = UINT32_MAX;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkMemoryAllocateInfo alloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        alloc.allocationSize = req.size;
        if (!FindMemoryType(req.memoryTypeBits,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                            memoryTypeIndex) ||
            (alloc.memoryTypeIndex = memoryTypeIndex, vkAllocateMemory(m_device, &alloc, nullptr, &memory)) != VK_SUCCESS ||
            vkBindBufferMemory(m_device, buffer, memory, 0u) != VK_SUCCESS)
        {
            if (memory != VK_NULL_HANDLE)
                vkFreeMemory(m_device, memory, nullptr);
            vkDestroyBuffer(m_device, buffer, nullptr);
            return false;
        }

        const VkImage image = tex->image;
        const VkImageAspectFlags aspect = AspectMaskForVkFormat(tex->format);
        const VkImageLayout layout = GetAuthoritativeTextureLayout(*tex);
        const bool copied = ImmediateSubmit(QueueType::Graphics, [=](VkCommandBuffer cmd) {
            // Alle vorherigen Schreibzugriffe abwarten, kopieren, Layout wiederherstellen.
            VkImageMemoryBarrier toCopy{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
            toCopy.oldLayout = layout;
            toCopy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            toCopy.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            toCopy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            toCopy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toCopy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toCopy.image = image;
            toCopy.subresourceRange.aspectMask = aspect;
            toCopy.subresourceRange.levelCount = 1u;
            toCopy.subresourceRange.layerCount = 1u;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0u, 0u, nullptr, 0u, nullptr, 1u, &toCopy);

            VkBufferImageCopy copy{};
            copy.imageSubresource.aspectMask = aspect;
            copy.imageSubresource.layerCount = 1u;
            copy.imageExtent = { width, height, 1u };
            vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1u, &copy);

            VkImageMemoryBarrier back = toCopy;
            back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            back.newLayout = layout;
            back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            back.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 0u, 0u, nullptr, 0u, nullptr, 1u, &back);
        });

        if (!copied && !m_unfinishedSubmits.empty())
        {
            // The copy may still write into the buffer.
            VulkanBufferEntry entry{};
            entry.buffer = buffer;
            entry.memory = memory;
            m_unfinishedSubmits.back().buffers.push_back({ entry, 0u });
            return false;
        }

        void* mapped = nullptr;
        const bool ok = copied && vkMapMemory(m_device, memory, 0u, byteSize, 0u, &mapped) == VK_SUCCESS && mapped;
        if (ok)
        {
            outWidth = width;
            outHeight = height;
            outRgba.resize(static_cast<size_t>(byteSize));
            std::memcpy(outRgba.data(), mapped, static_cast<size_t>(byteSize));
            vkUnmapMemory(m_device, memory);
            if (bgra)
            {
                for (size_t i = 0u; i + 3u < outRgba.size(); i += 4u)
                    std::swap(outRgba[i], outRgba[i + 2u]);
            }
        }
        vkFreeMemory(m_device, memory, nullptr);
        vkDestroyBuffer(m_device, buffer, nullptr);
        return ok;
    }

    void VulkanDevice::UploadTextureData(TextureHandle handle,
        const void* data,
        size_t byteSize,
        uint32_t mipLevel,
        uint32_t arrayLayer)
    {
        auto* tex = m_resources.textures.Get(handle);
        if (!tex || !data || byteSize == 0u)
            return;
        if (mipLevel >= tex->mipLevels || arrayLayer >= tex->arraySize)
            return;

        if ((tex->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0u)
        {
            Debug::LogError("VulkanDevice: UploadTextureData requires VK_IMAGE_USAGE_TRANSFER_DST_BIT");
            return;
        }

        if (!EnsureImmediateUploadBuffer(static_cast<VkDeviceSize>(byteSize)))
        {
            Debug::LogError("VulkanDevice: failed to allocate persistent immediate upload buffer for texture upload");
            return;
        }

        const uint32_t mipW = std::max(1u, tex->width >> mipLevel);
        const uint32_t mipH = std::max(1u, tex->height >> mipLevel);
        const TextureUploadLayout layout = ComputeTextureUploadLayout(tex->descFormat, mipW, mipH, 1u);
        if (layout.byteSize == 0u || byteSize < layout.byteSize)
        {
            Debug::LogError("VulkanDevice: UploadTextureData received invalid upload layout for mip=%u layer=%u", mipLevel, arrayLayer);
            return;
        }

        std::memcpy(m_immediateUploadBuffer.mapped, data, byteSize);

        const auto* texFresh = m_resources.textures.Get(handle);
        if (!texFresh || m_immediateUploadBuffer.buffer == VK_NULL_HANDLE)
        {
            Debug::LogError("VulkanDevice: texture upload lost resource entry before submit");
            return;
        }

        const VkImage image = texFresh->image;
        const VkFormat format = texFresh->format;
        const uint32_t width = texFresh->width;
        const uint32_t height = texFresh->height;
        const VkImageUsageFlags usage = texFresh->usage;
        const VkBuffer stagingVkBuffer = m_immediateUploadBuffer.buffer;
        const bool textureFullyInitialized = !texFresh->contentsUndefined;
        const VkImageLayout sourceLayout = textureFullyInitialized
            ? GetAuthoritativeTextureLayout(*texFresh)
            : VK_IMAGE_LAYOUT_UNDEFINED;

        const bool uploaded = ImmediateSubmit(QueueType::Graphics, [=](VkCommandBuffer cmd) {
            const uint32_t mipW = std::max(1u, width >> mipLevel);
            const uint32_t mipH = std::max(1u, height >> mipLevel);

            VkImageMemoryBarrier toCopy{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
            toCopy.oldLayout = sourceLayout;
            toCopy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toCopy.srcAccessMask = 0u;
            toCopy.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toCopy.image = image;
            toCopy.subresourceRange.aspectMask = AspectMaskForVkFormat(format);
            toCopy.subresourceRange.baseMipLevel = mipLevel;
            toCopy.subresourceRange.levelCount = 1u;
            toCopy.subresourceRange.baseArrayLayer = arrayLayer;
            toCopy.subresourceRange.layerCount = 1u;
            vkCmdPipelineBarrier(cmd,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                0u,
                0u, nullptr,
                0u, nullptr,
                1u, &toCopy);

            VkBufferImageCopy copy{};
            copy.bufferOffset = 0u;
            copy.bufferRowLength = 0u;
            copy.bufferImageHeight = 0u;
            copy.imageSubresource.aspectMask = AspectMaskForVkFormat(format);
            copy.imageSubresource.mipLevel = mipLevel;
            copy.imageSubresource.baseArrayLayer = arrayLayer;
            copy.imageSubresource.layerCount = 1u;
            copy.imageExtent.width = mipW;
            copy.imageExtent.height = mipH;
            copy.imageExtent.depth = 1u;
            vkCmdCopyBufferToImage(cmd, stagingVkBuffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &copy);

            VkImageLayout finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            VkAccessFlags finalAccess = VK_ACCESS_SHADER_READ_BIT;
            VkPipelineStageFlags finalStage = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            if ((usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0u)
            {
                finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                finalAccess = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                finalStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            }
            else if ((usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0u)
            {
                finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                finalAccess = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                finalStage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            }

            VkImageMemoryBarrier toFinal{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
            toFinal.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toFinal.newLayout = finalLayout;
            toFinal.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toFinal.dstAccessMask = finalAccess;
            toFinal.image = image;
            toFinal.subresourceRange.aspectMask = AspectMaskForVkFormat(format);
            toFinal.subresourceRange.baseMipLevel = mipLevel;
            toFinal.subresourceRange.levelCount = 1u;
            toFinal.subresourceRange.baseArrayLayer = arrayLayer;
            toFinal.subresourceRange.layerCount = 1u;
            vkCmdPipelineBarrier(cmd,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                finalStage,
                0u,
                0u, nullptr,
                0u, nullptr,
                1u, &toFinal);
            });
        if (!uploaded)
            return;   // the texture keeps its state and does not count as filled

        auto* texAfterUpload = m_resources.textures.Get(handle);
        if (texAfterUpload)
        {
            const ResourceState finalState = ((usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0u)
                ? ResourceState::RenderTarget
                : ((usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0u)
                ? ResourceState::DepthWrite
                : ResourceState::ShaderRead;
            texAfterUpload->uploadedMipMask |= (1u << mipLevel);
            // Each subresource counts once: the first upload of a layer again
            // must not make the texture look complete.
            const uint32_t totalSubresources = texAfterUpload->mipLevels * std::max(1u, texAfterUpload->arraySize);
            texAfterUpload->uploadedSubresources.resize(totalSubresources, false);
            const uint32_t subresource = arrayLayer * texAfterUpload->mipLevels + mipLevel;
            if (!texAfterUpload->uploadedSubresources[subresource])
            {
                texAfterUpload->uploadedSubresources[subresource] = true;
                ++texAfterUpload->uploadedSubresourceCount;
            }
            if (texAfterUpload->uploadedSubresourceCount >= totalSubresources)
            {
                texAfterUpload->contentsUndefined = false;
                SetAuthoritativeTextureState(*texAfterUpload,
                    finalState,
                    ResourceStateAuthority::BackendResource,
                    0u);
            }
        }
    }

    VkImageLayout VulkanDevice::GetAuthoritativeImageLayout(ResourceState state) const noexcept
    {
        return ToVkImageLayout(state);
    }

    VkImageLayout VulkanDevice::GetAuthoritativeTextureLayout(const VulkanTextureEntry& texture) const noexcept
    {
        VkImageLayout authoritativeLayout = GetAuthoritativeImageLayout(texture.stateRecord.currentState);
        if (texture.presentProxy && authoritativeLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR)
            authoritativeLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        if (authoritativeLayout != VK_IMAGE_LAYOUT_UNDEFINED)
            return authoritativeLayout;
        return texture.layout;
    }

    void VulkanDevice::SetAuthoritativeTextureState(VulkanTextureEntry& texture,
        ResourceState state,
        ResourceStateAuthority owner,
        uint64_t lastSubmissionFenceValue) noexcept
    {
        texture.stateRecord.currentState = state;
        texture.stateRecord.authoritativeOwner = owner;
        texture.stateRecord.lastSubmissionFenceValue = std::max(texture.stateRecord.lastSubmissionFenceValue,
            lastSubmissionFenceValue);

        texture.layout = GetAuthoritativeTextureLayout(texture);
    }

    ResourceStateRecord VulkanDevice::QueryBufferState(BufferHandle handle) const
    {
        if (const auto* entry = m_resources.buffers.Get(handle))
            return entry->stateRecord;
        return {};
    }

    ResourceStateRecord VulkanDevice::QueryTextureState(TextureHandle handle) const
    {
        if (const auto* entry = m_resources.textures.Get(handle))
            return entry->stateRecord;
        return {};
    }

    ResourceStateRecord VulkanDevice::QueryRenderTargetState(RenderTargetHandle handle) const
    {
        const auto* entry = m_resources.renderTargets.Get(handle);
        if (!entry)
            return {};
        if (entry->colorHandle.IsValid())
            return QueryTextureState(entry->colorHandle);
        if (entry->depthHandle.IsValid())
            return QueryTextureState(entry->depthHandle);
        return {};
    }

    VkFence VulkanDevice::GetCurrentFrameFence(QueueType queue) const noexcept
    {
        if (m_frameContexts.empty())
            return VK_NULL_HANDLE;
        const FrameContext& frame = m_frameContexts[m_currentFrameSlot % static_cast<uint32_t>(m_frameContexts.size())];
        return frame.queues[QueueIndex(queue)].submitFence;
    }

    uint64_t VulkanDevice::AllocateSubmittedFenceValue(QueueType queue) noexcept
    {
        const size_t queueIndex = QueueIndex(queue);
        const uint64_t queueFenceValue = ++m_lastSubmittedQueueFenceValues[queueIndex];
        const uint64_t externalFenceValue = ++m_nextExternalFenceValue;

        if (m_externalFenceTimeline.size() <= externalFenceValue)
            m_externalFenceTimeline.resize(static_cast<size_t>(externalFenceValue + 1u));
        m_externalFenceTimeline[static_cast<size_t>(externalFenceValue)] = ExternalFencePoint{ queue, queueFenceValue };
        m_lastSubmittedFenceValue = externalFenceValue;
        return externalFenceValue;
    }

    void VulkanDevice::MarkCurrentFrameSubmitted(QueueType queue, uint64_t fenceValue) noexcept
    {
        if (m_frameContexts.empty() || fenceValue == 0u || fenceValue >= m_externalFenceTimeline.size())
            return;

        FrameContext& frame = m_frameContexts[m_currentFrameSlot % static_cast<uint32_t>(m_frameContexts.size())];
        QueueFrameContext& queueFrame = frame.queues[QueueIndex(queue)];
        const ExternalFencePoint& point = m_externalFenceTimeline[static_cast<size_t>(fenceValue)];
        queueFrame.submittedExternalFenceValue = fenceValue;
        queueFrame.submittedQueueFenceValue = point.queueFenceValue;
        queueFrame.inFlight = point.queueFenceValue != 0u;
        queueFrame.lifecycleState = QueueFrameLifecycleState::Submitted;
    }

    void VulkanDevice::RefreshCompletedFrameFences() noexcept
    {
        if (!m_device || IsDeviceLost())
            return;

        for (FrameContext& frame : m_frameContexts)
        {
            for (size_t queueIndex = 0u; queueIndex < frame.queues.size(); ++queueIndex)
            {
                QueueFrameContext& queueFrame = frame.queues[queueIndex];
                if (!queueFrame.inFlight || queueFrame.submitFence == VK_NULL_HANDLE)
                    continue;
                if (TrackResult(vkGetFenceStatus(m_device, queueFrame.submitFence)) != VK_SUCCESS)
                    continue;

                queueFrame.inFlight = false;
                queueFrame.completedQueueFenceValue = queueFrame.submittedQueueFenceValue;
                queueFrame.lifecycleState = QueueFrameLifecycleState::Idle;
                queueFrame.owner = nullptr;
                m_completedQueueFenceValues[queueIndex] = std::max(m_completedQueueFenceValues[queueIndex], queueFrame.completedQueueFenceValue);
            }
        }

        while ((m_completedFenceValue + 1u) < m_externalFenceTimeline.size())
        {
            const ExternalFencePoint& point = m_externalFenceTimeline[static_cast<size_t>(m_completedFenceValue + 1u)];
            if (m_completedQueueFenceValues[QueueIndex(point.queue)] < point.queueFenceValue)
                break;
            ++m_completedFenceValue;
        }

        ProcessPendingBufferDestroys();
        ProcessPendingTextureDestroys();
        ProcessPendingObjectDestroys();
    }

    void VulkanDevice::WaitForFenceValue(uint64_t value, uint64_t timeoutNs)
    {
        if (!m_device || value == 0u)
            return;

        RefreshCompletedFrameFences();
        if (IsDeviceLost() || m_completedFenceValue >= value)
            return;
        if (value >= m_externalFenceTimeline.size())
            return;

        const ExternalFencePoint point = m_externalFenceTimeline[static_cast<size_t>(value)];
        const size_t targetQueueIndex = QueueIndex(point.queue);

        for (FrameContext& frame : m_frameContexts)
        {
            QueueFrameContext& queueFrame = frame.queues[targetQueueIndex];
            if (!queueFrame.inFlight || queueFrame.submitFence == VK_NULL_HANDLE)
                continue;
            if (queueFrame.submittedQueueFenceValue < point.queueFenceValue)
                continue;

            TrackResult(vkWaitForFences(m_device, 1u, &queueFrame.submitFence, VK_TRUE, timeoutNs));
            RefreshCompletedFrameFences();
            return;
        }

        RefreshCompletedFrameFences();
    }

    void VulkanDevice::BeginFrame()
    {
        const auto beginFrameStart = std::chrono::steady_clock::now();
        ResetBackendFrameDiagnostics();
        RefreshCompletedFrameFences();
        ++m_frameIndex;
        m_totalDrawCalls = 0u;
        m_currentFrameSlot = (m_currentFrameSlot + 1u) % std::max(1u, m_framesInFlight);

        const auto slotWaitStart = std::chrono::steady_clock::now();
        if (!m_frameContexts.empty())
        {
            FrameContext& frame = m_frameContexts[m_currentFrameSlot % static_cast<uint32_t>(m_frameContexts.size())];
            for (size_t queueIndex = 0u; queueIndex < frame.queues.size(); ++queueIndex)
            {
                QueueFrameContext& queueFrame = frame.queues[queueIndex];
                if (!queueFrame.inFlight || queueFrame.submitFence == VK_NULL_HANDLE)
                    continue;

                if (TrackResult(vkWaitForFences(m_device, 1u, &queueFrame.submitFence, VK_TRUE, UINT64_MAX)) != VK_SUCCESS)
                    return;
                queueFrame.inFlight = false;
                queueFrame.completedQueueFenceValue = queueFrame.submittedQueueFenceValue;
                queueFrame.lifecycleState = QueueFrameLifecycleState::Idle;
                queueFrame.owner = nullptr;
                m_completedQueueFenceValues[queueIndex] = std::max(m_completedQueueFenceValues[queueIndex], queueFrame.completedQueueFenceValue);
            }

            while ((m_completedFenceValue + 1u) < m_externalFenceTimeline.size())
            {
                const ExternalFencePoint& point = m_externalFenceTimeline[static_cast<size_t>(m_completedFenceValue + 1u)];
                if (m_completedQueueFenceValues[QueueIndex(point.queue)] < point.queueFenceValue)
                    break;
                ++m_completedFenceValue;
            }

            ProcessPendingBufferDestroys();
            ProcessPendingTextureDestroys();
            ProcessPendingObjectDestroys();
        }

        // The fences of this slot were waited above, so its pass timestamps are final.
        const double slotWaitedMs = VulkanGpuTimeline::NowMs();
        if (m_passTimestampsEnabled || m_timeline.IsEnabled())
            m_timeline.Recalibrate();   // once per frame, for pass timestamps and timeline
        ReadBackPassTimestamps(m_currentFrameSlot);
        m_timeline.BeginFrame(m_frameIndex, m_currentFrameSlot,
                              std::chrono::duration<double, std::milli>(beginFrameStart.time_since_epoch()).count());
        m_timeline.Event("slotWaited", slotWaitedMs);

        float gpuMs = 0.0f;
        if (m_timestampSupported && m_timestampQueryPool != VK_NULL_HANDLE
            && m_currentFrameSlot < static_cast<uint32_t>(m_timestampWritten.size())
            && m_timestampWritten[m_currentFrameSlot])
        {
            uint64_t timestamps[2] = { 0u, 0u };
            const VkResult res = vkGetQueryPoolResults(
                m_device, m_timestampQueryPool,
                m_currentFrameSlot * 2u, 2u,
                sizeof(timestamps), timestamps, sizeof(uint64_t),
                VK_QUERY_RESULT_64_BIT);
            // The begin timestamp can be written while the previous frame still
            // runs on the GPU (submissions overlap). Counted from there, a frame
            // that follows right behind the last one would carry part of its
            // work, so GPU-bound frames measured long exactly when the pacer
            // tried a shorter interval. Only the time after the previous end counts.
            if (res == VK_SUCCESS && timestamps[1] >= timestamps[0])
            {
                const uint64_t start = std::max(timestamps[0], std::min(m_lastGpuFrameEndTick, timestamps[1]));
                gpuMs = static_cast<float>(timestamps[1] - start) * m_timestampPeriod * 1e-6f;
                m_lastGpuFrameEndTick = timestamps[1];
            }
            m_timestampWritten[m_currentFrameSlot] = false;
        }

        // Frame pacing reads both before acquiring: the GPU time, and how long
        // this frame waited for its slot (waiting, not CPU work).
        if (gpuMs > 0.0f)
            m_lastGpuFrameMs = gpuMs;
        m_lastSlotWaitMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - slotWaitStart).count();
        if (m_activeSwapchain)
            m_activeSwapchain->AcquireForFrame();

        const auto beginFrameEnd = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(m_backendDiagnosticsMutex);
        m_backendDiagnostics.beginFrameMs =
            std::chrono::duration<float, std::milli>(beginFrameEnd - beginFrameStart).count();
        m_backendDiagnostics.gpuFrameMs = gpuMs;
    }

    void VulkanDevice::EndFrame()
    {
        RefreshCompletedFrameFences();
    }

    SwapchainRuntimeDesc VulkanDevice::GetSwapchainRuntime() const
    {
        SwapchainRuntimeDesc desc{};
        desc.presentQueue = QueueType::Graphics;
        desc.explicitAcquire = true;
        desc.explicitPresentTransition = true;
        desc.tracksPerBufferOwnership = true;
        desc.resizeRequiresRecreate = true;
        desc.destructionRequiresFenceRetirement = true;
        return desc;
    }

    QueueCapabilities VulkanDevice::GetQueueCapabilities(QueueType queue) const
    {
        switch (queue)
        {
        case QueueType::Graphics:
            return QueueCapabilities{ QueueType::Graphics, m_graphicsQueue != VK_NULL_HANDLE, false, true };
        case QueueType::Compute:
            return QueueCapabilities{ QueueType::Compute, m_computeQueue != VK_NULL_HANDLE, m_computeQueueFamily != m_graphicsQueueFamily, false };
        case QueueType::Transfer:
            return QueueCapabilities{ QueueType::Transfer, m_transferQueue != VK_NULL_HANDLE, m_transferQueueFamily != m_graphicsQueueFamily, false };
        default:
            return {};
        }
    }

    QueueType VulkanDevice::GetPreferredUploadQueue() const
    {
        const QueueCapabilities transfer = GetQueueCapabilities(QueueType::Transfer);
        if (transfer.supported)
            return QueueType::Transfer;
        return QueueType::Graphics;
    }

    VkQueue VulkanDevice::GetQueueHandle(QueueType queue) const noexcept
    {
        switch (queue)
        {
        case QueueType::Compute: return m_computeQueue != VK_NULL_HANDLE ? m_computeQueue : m_graphicsQueue;
        case QueueType::Transfer: return m_transferQueue != VK_NULL_HANDLE ? m_transferQueue : m_graphicsQueue;
        case QueueType::Graphics:
        default: return m_graphicsQueue;
        }
    }

    uint32_t VulkanDevice::GetQueueFamilyIndex(QueueType queue) const noexcept
    {
        switch (queue)
        {
        case QueueType::Compute: return m_computeQueue != VK_NULL_HANDLE ? m_computeQueueFamily : m_graphicsQueueFamily;
        case QueueType::Transfer: return m_transferQueue != VK_NULL_HANDLE ? m_transferQueueFamily : m_graphicsQueueFamily;
        case QueueType::Graphics:
        default: return m_graphicsQueueFamily;
        }
    }

    bool VulkanDevice::SupportsFeature(const char* feature) const
    {
        if (!feature) return false;
        const std::string f(feature);
        if (f == "wireframe") return m_wireframeSupported;
        if (f == "mrt")
            return m_independentBlendSupported;   // extra targets have their own blend state
        return f == "dynamic_rendering" || f == "spirv";
    }

    bool VulkanDevice::SupportsTextureFormat(Format format, ResourceUsage usage) const
    {
        if (m_physicalDevice == VK_NULL_HANDLE)
            return false;

        const VkFormat vkFormat = ToVkFormat(format);
        if (vkFormat == VK_FORMAT_UNDEFINED)
            return false;

        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(m_physicalDevice, vkFormat, &props);
        const VkFormatFeatureFlags optimal = props.optimalTilingFeatures;
        if (format == Format::BC5_UNORM || format == Format::BC7_UNORM || format == Format::BC7_UNORM_SRGB)
        {
            VkPhysicalDeviceFeatures features{};
            vkGetPhysicalDeviceFeatures(m_physicalDevice, &features);
            constexpr VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            if (!features.textureCompressionBC || (optimal & required) != required) return false;
        }

        if (HasFlag(usage, ResourceUsage::ShaderResource) && (optimal & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0u)
            return false;
        if (HasFlag(usage, ResourceUsage::RenderTarget) && (optimal & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) == 0u)
            return false;
        if (HasFlag(usage, ResourceUsage::DepthStencil) && (optimal & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) == 0u)
            return false;
        if (HasFlag(usage, ResourceUsage::UnorderedAccess) && (optimal & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) == 0u)
            return false;
        return true;
    }

    math::Mat4 VulkanDevice::GetShadowClipSpaceAdjustment() const
    {
        // Kein Y-Flip. Vulkan nutzt negativen Viewport (height < 0) fuer alle Passes
        // inkl. Shadow — V = (1-clip_y)/2, identisch zu DX11. HLSL-Formel
        // uv.y = 0.5 - posNDC.y*0.5 passt ohne zusaetzliche Matrix-Korrektur.
        return math::Mat4::Identity();
    }

} // namespace engine::renderer::vulkan
