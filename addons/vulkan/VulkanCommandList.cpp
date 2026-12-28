#include "VulkanDevice.hpp"
#include "VulkanSwapchainSync.hpp"
#include "core/Debug.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>

namespace engine::renderer::vulkan {

namespace {

VkImageAspectFlags AspectMaskForFormat(VkFormat format)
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

VkAccessFlags AccessMaskForLayout(VkImageLayout layout)
{
    switch (layout)
    {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        return VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        return VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
        return VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        return VK_ACCESS_SHADER_READ_BIT;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        return VK_ACCESS_TRANSFER_READ_BIT;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        return VK_ACCESS_TRANSFER_WRITE_BIT;
    case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
        return 0u;
    case VK_IMAGE_LAYOUT_UNDEFINED:
    default:
        return 0u;
    }
}

VkPipelineStageFlags StageMaskForLayout(VkImageLayout layout)
{
    switch (layout)
    {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        return VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        return VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
        // Leaving read-only depth waits for every reader of it (ToVkPipelineStage
        // DepthRead): depth tests, shaders and compute.
        return VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
               VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        return VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        return VK_PIPELINE_STAGE_TRANSFER_BIT;
    case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
        return VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    case VK_IMAGE_LAYOUT_UNDEFINED:
    default:
        return VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    }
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

VkShaderStageFlags ToVkStageFlags(ShaderStageMask mask) noexcept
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

TextureHandle ResolveTextureFallbackForSlot(uint32_t slot,
                                            TextureHandle default2D,
                                            TextureHandle defaultCube,
                                            TextureHandle defaultCubeArray,
                                            TextureHandle default2DArray) noexcept
{
    switch (slot)
    {
    case TexSlots::IBLIrradiance:
    case TexSlots::IBLPrefiltered:
        return defaultCube.IsValid() ? defaultCube : default2D;
    case TexSlots::FeatureCubeArray:
        return defaultCubeArray.IsValid() ? defaultCubeArray : default2D;
    case TexSlots::FeatureArray:
        return default2DArray;
    default:
        return default2D;
    }
}

bool UsesDynamicOffsetForConstantBufferSlot(const PipelineBindingLayoutDesc& layout, uint32_t slot) noexcept
{
    for (uint32_t i = 0u; i < layout.rangeCount; ++i)
    {
        const BindingRangeDesc& range = layout.ranges[i];
        if (range.type != DescriptorType::ConstantBuffer)
            continue;
        if (slot >= range.registerBase && slot < (range.registerBase + range.descriptorCount))
            return range.usesDynamicOffset;
    }
    return false;
}

uint32_t BuildPackedDynamicOffsets(const PipelineBindingLayoutDesc& layout,
                                   const std::array<uint32_t, CBSlots::COUNT>& pendingOffsets,
                                   std::array<uint32_t, CBSlots::COUNT>& packedOffsets) noexcept
{
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < layout.rangeCount; ++i)
    {
        const BindingRangeDesc& range = layout.ranges[i];
        if (range.type != DescriptorType::ConstantBuffer || !range.usesDynamicOffset)
            continue;
        for (uint32_t j = 0u; j < range.descriptorCount; ++j)
        {
            const uint32_t slot = range.registerBase + j;
            if (slot < CBSlots::COUNT)
                packedOffsets[count++] = pendingOffsets[slot];
        }
    }
    return count;
}

// Hash over every field DescriptorMaterializationStatesEqual compares.
uint64_t HashDescriptorMaterializationState(const DescriptorMaterializationState& state) noexcept
{
    uint64_t hash = 1469598103934665603ull;
    for (const BufferBinding& cb : state.constantBuffers)
    {
        hash = HashBindingModelValue(hash, cb.buffer.value);
        hash = HashBindingModelValue(hash, (static_cast<uint64_t>(cb.offset) << 32u) | cb.size);
    }
    // Independent chains avoid serializing every slot on one accumulator.
    // The full descriptor state is still compared on a hash hit.
    uint64_t textures = 0u;
    uint64_t revisions = 0u;
    uint64_t buffers = 0u;
    for (uint32_t i = 0u; i < TexSlots::COUNT; ++i)
    {
        textures = HashBindingModelValue(textures, (static_cast<uint64_t>(state.textureStates[i]) << 32u)
                                                  | state.textures[i].value);
        revisions = HashBindingModelValue(revisions, state.textureRevisionKeys[i]);
    }
    for (const uint32_t sampler : state.samplers)
        hash = HashBindingModelValue(hash, sampler);
    for (const BufferHandle uav : state.unorderedAccessBuffers)
        hash = HashBindingModelValue(hash, uav.value);
    for (const BufferHandle srv : state.bufferSRVs)
        buffers = HashBindingModelValue(buffers, srv.value);
    hash = HashBindingModelValue(HashBindingModelValue(hash, buffers), HashBindingModelValue(textures, revisions));
    return hash;
}

} // namespace

VulkanFence::VulkanFence(VulkanDevice& device, uint64_t initialValue)
    : m_device(&device), m_completedValue(initialValue), m_lastSubmittedValue(initialValue)
{
}

void VulkanFence::Signal(uint64_t value)
{
    m_lastSubmittedValue = std::max(m_lastSubmittedValue, value);
}

void VulkanFence::Wait(uint64_t value, uint64_t timeoutNs)
{
    if (!m_device)
        return;

    m_device->WaitForFenceValue(value, timeoutNs);
    m_completedValue = std::max(m_completedValue, m_device->GetCompletedFenceValue());
    m_lastSubmittedValue = std::max(m_lastSubmittedValue, value);
}

uint64_t VulkanFence::GetValue() const
{
    if (!m_device)
        return m_completedValue;

    m_device->RefreshCompletedFrameFences();
    return std::max(m_completedValue, m_device->GetCompletedFenceValue());
}

VulkanCommandList::VulkanCommandList(VulkanDevice& device, VulkanDeviceResources& resources, QueueType queueType)
    : m_device(&device), m_resources(&resources), m_queueType(queueType)
{
    m_frameCount = std::max(1u, device.GetFramesInFlight());
    m_frames.resize(m_frameCount);

    for (FrameContext& frame : m_frames)
    {
        VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        poolInfo.queueFamilyIndex = device.GetQueueFamilyIndex(queueType);
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        vkCreateCommandPool(device.GetVkDevice(), &poolInfo, nullptr, &frame.commandPool);

        VkCommandBufferAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        allocInfo.commandPool = frame.commandPool;
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1u;
        vkAllocateCommandBuffers(device.GetVkDevice(), &allocInfo, &frame.commandBuffer);
    }
    CreateDescriptorPool();

    BufferDesc cbDesc{};
    cbDesc.byteSize = kConstantBufferAlignment;
    cbDesc.type = BufferType::Constant;
    cbDesc.usage = ResourceUsage::ConstantBuffer | ResourceUsage::CopyDest;
    cbDesc.access = MemoryAccess::CpuWrite;
    cbDesc.debugName = "VulkanFallbackCB";
    m_fallbackCB = m_device->CreateBuffer(cbDesc);

    {
        constexpr uint32_t kFallbackMatrices = 256u;   // covers 8-bit joint indices
        std::vector<math::Mat4> identities(kFallbackMatrices, math::Mat4::Identity());
        BufferDesc sd{};
        sd.byteSize     = identities.size() * sizeof(math::Mat4);
        sd.stride       = sizeof(math::Mat4);
        sd.type         = BufferType::Structured;
        sd.usage        = ResourceUsage::ShaderResource;
        sd.access       = MemoryAccess::CpuWrite;
        sd.initialState = ResourceState::ShaderRead;
        sd.debugName    = "VulkanFallbackBufferSRV";
        m_fallbackBufferSRV = m_device->CreateBuffer(sd);
        if (m_fallbackBufferSRV.IsValid())
            m_device->UploadBufferData(m_fallbackBufferSRV, identities.data(), sd.byteSize);
    }

    TextureDesc td{};
    td.width = 1u;
    td.height = 1u;
    td.format = Format::RGBA8_UNORM;
    td.usage = ResourceUsage::ShaderResource | ResourceUsage::CopyDest;
    td.initialState = ResourceState::ShaderRead;
    td.debugName = "VulkanFallbackBlackTexture";
    m_fallbackTexture = m_device->CreateTexture(td);
    const uint32_t black = 0xff000000u;
    m_device->UploadTextureData(m_fallbackTexture, &black, sizeof(black));

    td.arraySize = 6u;
    td.dimension = TextureDimension::Cubemap;
    td.debugName = "VulkanFallbackCubeTexture";
    m_fallbackCubeTexture = m_device->CreateTexture(td);
    for (uint32_t face = 0u; face < 6u; ++face)
        m_device->UploadTextureData(m_fallbackCubeTexture, &black, sizeof(black), 0u, face);

    td.arraySize = 1u;
    td.dimension = TextureDimension::CubemapArray;
    td.debugName = "VulkanFallbackCubeArrayTexture";
    m_fallbackCubeArrayTexture = m_device->CreateTexture(td);
    for (uint32_t face = 0u; face < 6u && m_fallbackCubeArrayTexture.IsValid(); ++face)
        m_device->UploadTextureData(m_fallbackCubeArrayTexture, &black, sizeof(black), 0u, face);

    td.dimension = TextureDimension::Tex2DArray;
    td.format = Format::R8_UNORM;
    td.debugName = "VulkanFallback2DArrayTexture";
    m_fallback2DArrayTexture = m_device->CreateTexture(td);
    const uint8_t opaque = 0xffu;
    m_device->UploadTextureData(m_fallback2DArrayTexture, &opaque, sizeof(opaque));

    SamplerDesc sd{};
    sd.addressU = sd.addressV = sd.addressW = WrapMode::Clamp;
    sd.minFilter = sd.magFilter = sd.mipFilter = FilterMode::Linear;
    m_fallbackSampler = m_device->CreateSampler(sd);
}

VulkanCommandList::~VulkanCommandList()
{
    if (m_device)
    {
        if (m_fallbackTexture.IsValid())
            m_device->DestroyTexture(m_fallbackTexture);
        if (m_fallbackCubeTexture.IsValid())
            m_device->DestroyTexture(m_fallbackCubeTexture);
        if (m_fallbackCubeArrayTexture.IsValid())
            m_device->DestroyTexture(m_fallbackCubeArrayTexture);
        if (m_fallback2DArrayTexture.IsValid())
            m_device->DestroyTexture(m_fallback2DArrayTexture);
        if (m_fallbackCB.IsValid())
            m_device->DestroyBuffer(m_fallbackCB);
        if (m_fallbackBufferSRV.IsValid())
            m_device->DestroyBuffer(m_fallbackBufferSRV);
    }
    if (m_device && m_device->GetVkDevice())
    {
        m_device->RefreshCompletedFrameFences();
        const uint64_t retireFence = std::max(m_lastSubmittedFenceValue, m_device->GetSafeRetireFenceValue());
        // Destroying a pool frees every set allocated from it, cached or retired.
        for (const DescriptorPoolEntry& poolEntry : m_descriptorPools)
            if (poolEntry.pool)
                m_device->DeferDestroyDescriptorPool(poolEntry.pool, retireFence);
        m_descriptorPools.clear();
        m_persistentSets.clear();
        m_freePersistentSetSlots.clear();
        m_persistentSetLookup.clear();
        m_retiredDescriptorSets.clear();
        for (FrameContext& frame : m_frames)
        {
            if (frame.priorGraphics) m_device->DeferDestroySemaphore(frame.priorGraphics, retireFence);
            if (frame.initialized) m_device->DeferDestroySemaphore(frame.initialized, retireFence);
            if (frame.commandPool)
                m_device->DeferDestroyCommandPool(frame.commandPool, retireFence);
        }
    }
}

VulkanCommandList::FrameContext& VulkanCommandList::GetCurrentFrameContext()
{
    const uint32_t slot = m_frameCount > 0u ? (m_device->GetCurrentFrameSlot() % m_frameCount) : 0u;
    return m_frames[slot];
}


VkDescriptorPool VulkanCommandList::CreateDescriptorPool()
{
    const DescriptorRuntimeLayoutDesc runtimeLayout = m_device->GetDescriptorRuntimeLayout();
    std::string descriptorLayoutError;
    if (!ValidateDescriptorRuntimeLayout(runtimeLayout, &descriptorLayoutError))
    {
        Debug::LogError("VulkanCommandList[%s]: invalid engine descriptor runtime layout: %s",
                        QueueName(m_queueType),
                        descriptorLayoutError.c_str());
        return VK_NULL_HANDLE;
    }

    const FrameDescriptorArenaDesc& arenaDesc = runtimeLayout.frameArena;
    std::vector<VkDescriptorPoolSize> sizes;
    sizes.reserve(runtimeLayout.bindingLayout.rangeCount);

    const auto addPoolSize = [&](VkDescriptorType type, uint32_t count)
    {
        if (count == 0u)
            return;
        for (VkDescriptorPoolSize& existing : sizes)
        {
            if (existing.type == type)
            {
                existing.descriptorCount += count;
                return;
            }
        }
        sizes.push_back(VkDescriptorPoolSize{ type, count });
    };

    const BindingHeapRuntimeDesc* resourceHeap = FindBindingHeapRuntimeDesc(runtimeLayout, BindingHeapKind::Resource);
    const BindingHeapRuntimeDesc* samplerHeap = FindBindingHeapRuntimeDesc(runtimeLayout, BindingHeapKind::Sampler);
    const uint32_t resourceSetBudget = resourceHeap ? resourceHeap->frameVisibleDescriptorCapacity : arenaDesc.resourceDescriptorCount;
    const uint32_t samplerSetBudget = samplerHeap ? samplerHeap->frameVisibleDescriptorCapacity : arenaDesc.samplerDescriptorCount;
    const uint32_t resourceDescriptorsPerSet = std::max(1u, CountHeapDescriptorsPerSet(runtimeLayout, BindingHeapKind::Resource));
    const uint32_t samplerDescriptorsPerSet = std::max(1u, CountHeapDescriptorsPerSet(runtimeLayout, BindingHeapKind::Sampler));
    const uint32_t maxTransientResourceSets = std::max(1u, resourceSetBudget / resourceDescriptorsPerSet);
    const uint32_t maxTransientSamplerSets = std::max(1u, samplerSetBudget / samplerDescriptorsPerSet);
    const uint32_t maxSetsPerPool = std::min(arenaDesc.maxSetsPerFrame, std::min(maxTransientResourceSets, maxTransientSamplerSets));

    for (uint32_t i = 0u; i < runtimeLayout.bindingLayout.rangeCount; ++i)
    {
        const BindingRangeDesc& range = runtimeLayout.bindingLayout.ranges[i];
        const bool resourceHeapRange = range.type != DescriptorType::Sampler;
        const BindingHeapKind heap = resourceHeapRange ? BindingHeapKind::Resource : BindingHeapKind::Sampler;
        const uint32_t descriptorCount = range.descriptorCount * maxSetsPerPool;
        addPoolSize(ToVkDescriptorType(range.type, range.usesDynamicOffset), descriptorCount);
    }

    VkDescriptorPoolCreateInfo pool{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pool.maxSets = maxSetsPerPool;
    pool.poolSizeCount = static_cast<uint32_t>(sizes.size());
    pool.pPoolSizes = sizes.data();
    // Cached sets are freed one by one when they fall out of use.
    pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;

    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    if (vkCreateDescriptorPool(m_device->GetVkDevice(), &pool, nullptr, &descriptorPool) != VK_SUCCESS)
    {
        Debug::LogError("VulkanCommandList: vkCreateDescriptorPool failed");
        return VK_NULL_HANDLE;
    }

    m_descriptorPools.push_back(DescriptorPoolEntry{ descriptorPool, false });
    return descriptorPool;
}

const VulkanCommandList::FrameContext& VulkanCommandList::GetCurrentFrameContext() const
{
    const uint32_t slot = m_frameCount > 0u ? (m_device->GetCurrentFrameSlot() % m_frameCount) : 0u;
    return m_frames[slot];
}

void* VulkanCommandList::GetNativeCommandBuffer() const noexcept
{
    if (m_frames.empty())
        return nullptr;
    return static_cast<void*>(GetCurrentFrameContext().commandBuffer);
}

VkDescriptorSet VulkanCommandList::AllocateDescriptorSet(VkDescriptorPool& outPool)
{
    outPool = VK_NULL_HANDLE;
    VkDescriptorSetLayout layout = m_device->GetGlobalSetLayout();

    const auto tryAllocate = [&](DescriptorPoolEntry& entry, bool& fatal) -> VkDescriptorSet
    {
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo alloc{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        alloc.descriptorPool = entry.pool;
        alloc.descriptorSetCount = 1u;
        alloc.pSetLayouts = &layout;

        const VkResult result = vkAllocateDescriptorSets(m_device->GetVkDevice(), &alloc, &set);
        if (result == VK_SUCCESS)
            return set;
        if (result == VK_ERROR_OUT_OF_POOL_MEMORY || result == VK_ERROR_FRAGMENTED_POOL)
        {
            entry.exhausted = true;
        }
        else
        {
            Debug::LogError("VulkanCommandList: vkAllocateDescriptorSets failed (%d)", static_cast<int>(result));
            fatal = true;
        }
        return VK_NULL_HANDLE;
    };

    // Newest pools first: older ones mostly hold long-lived cached sets.
    for (size_t i = m_descriptorPools.size(); i-- > 0u;)
    {
        DescriptorPoolEntry& entry = m_descriptorPools[i];
        if (entry.exhausted || !entry.pool)
            continue;
        bool fatal = false;
        const VkDescriptorSet set = tryAllocate(entry, fatal);
        if (fatal)
            return VK_NULL_HANDLE;
        if (set != VK_NULL_HANDLE)
        {
            outPool = entry.pool;
            if (m_device)
                m_device->AddBackendDescriptorSetAllocation();
            return set;
        }
    }

    const VkDescriptorPool newPool = CreateDescriptorPool();
    if (newPool == VK_NULL_HANDLE)
        return VK_NULL_HANDLE;
    bool fatal = false;
    const VkDescriptorSet set = tryAllocate(m_descriptorPools.back(), fatal);
    if (set != VK_NULL_HANDLE)
    {
        outPool = newPool;
        if (m_device)
            m_device->AddBackendDescriptorSetAllocation();
    }
    return set;
}

VkDescriptorSet VulkanCommandList::FindPersistentDescriptorSet(const DescriptorMaterializationState& state, uint64_t hash)
{
    const auto range = m_persistentSetLookup.equal_range(hash);
    for (auto it = range.first; it != range.second; ++it)
    {
        PersistentDescriptorSet& entry = m_persistentSets[it->second];
        if (DescriptorMaterializationStatesEqual(entry.state, state))
        {
            entry.lastUsedFrame = m_device->GetFrameIndex();
            return entry.set;
        }
    }
    return VK_NULL_HANDLE;
}

void VulkanCommandList::AddPersistentDescriptorSet(const DescriptorMaterializationState& state, uint64_t hash,
                                                   VkDescriptorSet set, VkDescriptorPool pool)
{
    uint32_t index = 0u;
    if (!m_freePersistentSetSlots.empty())
    {
        index = m_freePersistentSetSlots.back();
        m_freePersistentSetSlots.pop_back();
    }
    else
    {
        index = static_cast<uint32_t>(m_persistentSets.size());
        m_persistentSets.emplace_back();
    }
    PersistentDescriptorSet& entry = m_persistentSets[index];
    entry.state = state;
    entry.set = set;
    entry.pool = pool;
    entry.hash = hash;
    entry.lastUsedFrame = m_device->GetFrameIndex();
    m_persistentSetLookup.emplace(hash, index);
}

void VulkanCommandList::RetireUnusedDescriptorSets()
{
    // Counted in frames, not recordings: every offscreen view of a frame is a
    // recording of its own, and the frame's main view must still find its sets.
    // Long enough for per-frame buffers that come back every third frame (ring
    // buffers, frame slots, transient targets), short enough that sets of
    // per-frame transient resources do not pile up.
    constexpr uint64_t kRetireAfterFrames = 8u;
    const uint64_t frameIndex = m_device->GetFrameIndex();
    if (frameIndex <= kRetireAfterFrames)
        return;
    const uint64_t oldestKept = frameIndex - kRetireAfterFrames;

    for (uint32_t index = 0u; index < static_cast<uint32_t>(m_persistentSets.size()); ++index)
    {
        PersistentDescriptorSet& entry = m_persistentSets[index];
        if (entry.set == VK_NULL_HANDLE || entry.lastUsedFrame >= oldestKept)
            continue;

        const auto range = m_persistentSetLookup.equal_range(entry.hash);
        for (auto it = range.first; it != range.second; ++it)
        {
            if (it->second == index)
            {
                m_persistentSetLookup.erase(it);
                break;
            }
        }
        m_retiredDescriptorSets.push_back(RetiredDescriptorSet{ entry.set, entry.pool, 0u });
        entry = PersistentDescriptorSet{};
        m_freePersistentSetSlots.push_back(index);
    }
}

void VulkanCommandList::FreeRetiredDescriptorSets()
{
    if (m_retiredDescriptorSets.empty())
        return;
    m_device->RefreshCompletedFrameFences();
    const uint64_t completed = m_device->GetCompletedFenceValue();
    size_t kept = 0u;
    for (size_t i = 0u; i < m_retiredDescriptorSets.size(); ++i)
    {
        const RetiredDescriptorSet retired = m_retiredDescriptorSets[i];
        if (retired.retireAfterFence == 0u || retired.retireAfterFence > completed)
        {
            m_retiredDescriptorSets[kept++] = retired;
            continue;
        }
        vkFreeDescriptorSets(m_device->GetVkDevice(), retired.pool, 1u, &retired.set);
        for (DescriptorPoolEntry& pool : m_descriptorPools)
        {
            if (pool.pool == retired.pool)
            {
                pool.exhausted = false;
                break;
            }
        }
    }
    m_retiredDescriptorSets.resize(kept);
}

void VulkanCommandList::ResetDescriptorState(FrameContext& frame)
{
    frame.bindingState = BuildDefaultDescriptorBindingState();
    frame.materializationState = BuildDefaultDescriptorMaterializationState();
    frame.lastBoundDescriptorSet = VK_NULL_HANDLE;
    frame.lastBoundPipelineLayout = VK_NULL_HANDLE;
    frame.lastBoundDescriptorBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    frame.lastBoundDynamicOffsets.fill(0u);
    frame.lastBoundDynamicOffsetCount = 0u;
    frame.hasBoundDescriptorSet = false;
    frame.pendingDynamicOffsets.fill(0u);
    frame.dynamicOffsetsDirty = true;

    frame.lastBoundPipeline = VK_NULL_HANDLE;
    frame.lastBoundPipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    frame.hasBoundPipeline = false;
    frame.lastBoundVertexBuffers.fill(VK_NULL_HANDLE);
    frame.lastBoundVertexOffsets.fill(0u);
    frame.hasBoundVertexBuffer.fill(false);
    frame.lastBoundIndexBuffer = VK_NULL_HANDLE;
    frame.lastBoundIndexOffset = 0u;
    frame.lastBoundIndexType = VK_INDEX_TYPE_UINT32;
    frame.hasBoundIndexBuffer = false;
}

void VulkanCommandList::BuildDescriptorBindingState(DescriptorBindingState& snapshot) const
{
    snapshot = BuildDefaultDescriptorBindingState();
    for (uint32_t i = 0u; i < CBSlots::COUNT; ++i)
        snapshot.constantBuffers[i] = BufferBinding{ m_constantBuffers[i].buffer, m_constantBuffers[i].offset, m_constantBuffers[i].size };
    for (uint32_t i = 0u; i < TexSlots::COUNT; ++i)
        snapshot.textures[i] = m_textures[i];
    for (uint32_t i = 0u; i < SamplerSlots::COUNT; ++i)
        snapshot.samplers[i] = m_samplers[i];
    for (uint32_t i = 0u; i < UAVSlots::COUNT; ++i)
        snapshot.unorderedAccessBuffers[i] = m_unorderedAccessBuffers[i];
    for (uint32_t i = 0u; i < BufSRVSlots::COUNT; ++i)
        snapshot.bufferSRVs[i] = m_bufferSRVs[i];
}

void VulkanCommandList::BuildDescriptorMaterializationState(DescriptorMaterializationState& bindings)
{
    bindings = BuildDefaultDescriptorMaterializationState();
    m_materializedHasDeadHandle = false;
    const PipelineBindingLayoutDesc& bindingLayout = m_device->GetBindingLayout();

    for (uint32_t i = 0u; i < CBSlots::COUNT; ++i)
    {
        BufferHandle bufferHandle = m_constantBuffers[i].buffer;
        auto* buffer = m_resources->buffers.Get(bufferHandle);
        if (!buffer)
        {
            const bool isOptionalPerPassSlot     = (i == CBSlots::PerPass     && !bufferHandle.IsValid());
            const bool isVulkanPushPerObjectSlot  = (i == CBSlots::PerObject   && !bufferHandle.IsValid());
            const bool isOptionalPerMaterialSlot  = (i == CBSlots::PerMaterial && !bufferHandle.IsValid());
            if (!isOptionalPerPassSlot && !isVulkanPushPerObjectSlot && !isOptionalPerMaterialSlot)
            {
                Debug::LogWarning("VulkanCommandList: CB slot %u buffer lookup failed (handle=%u idx=%u gen=%u, offset=%u size=%u), falling back to default CB",
                                  i,
                                  bufferHandle.value,
                                  bufferHandle.Index(),
                                  bufferHandle.Generation(),
                                  m_constantBuffers[i].offset,
                                  m_constantBuffers[i].size);
            }
            bufferHandle = m_fallbackCB;
            buffer = m_resources->buffers.Get(bufferHandle);
        }

        const uint32_t range = (m_constantBuffers[i].size != 0u)
            ? m_constantBuffers[i].size
            : (buffer ? static_cast<uint32_t>(buffer->byteSize) : 0u);
        const bool usesDynamicOffset = UsesDynamicOffsetForConstantBufferSlot(bindingLayout, i);
        const uint32_t materializedOffset = usesDynamicOffset ? 0u : m_constantBuffers[i].offset;
        bindings.constantBuffers[i] = BufferBinding{ bufferHandle, materializedOffset, range };
    }

    for (uint32_t i = 0u; i < TexSlots::COUNT; ++i)
    {
        if (!TexSlots::IsDeclared(i))
            continue;
        const TextureHandle textureHandle = m_textures[i].IsValid()
            ? m_textures[i]
            : ResolveTextureFallbackForSlot(i, m_fallbackTexture, m_fallbackCubeTexture, m_fallbackCubeArrayTexture,
                                             m_fallback2DArrayTexture);

        bindings.textures[i] = textureHandle;
        auto* tex = m_resources->textures.Get(textureHandle);
        if (!tex)
        {
            m_materializedHasDeadHandle = true;
            continue;
        }

        // Use the state after any transition. Reuse the same lookup and layout
        // for validation and the persistent descriptor key.
        const VkImageLayout layout = EnsureSampledTextureLayout(textureHandle, *tex);
        bindings.textureStates[i] = tex->stateRecord.currentState;
        bindings.textureRevisionKeys[i] = (static_cast<uint64_t>(bindings.textureStates[i]) << 32u)
                                        ^ static_cast<uint64_t>(layout);
    }

    for (uint32_t i = 0u; i < SamplerSlots::COUNT; ++i)
    {
        uint32_t samplerIndex = m_samplers[i];
        if (samplerIndex >= m_resources->samplers.size())
            samplerIndex = m_fallbackSampler;
        bindings.samplers[i] = samplerIndex;
    }

    for (uint32_t i = 0u; i < UAVSlots::COUNT; ++i)
    {
        bindings.unorderedAccessBuffers[i] = m_unorderedAccessBuffers[i];
        if (m_unorderedAccessBuffers[i].IsValid() && !m_resources->buffers.Get(m_unorderedAccessBuffers[i]))
            m_materializedHasDeadHandle = true;
    }

    for (uint32_t i = 0u; i < BufSRVSlots::COUNT; ++i)
    {
        // Slots without a binding in the set layout (t16..t23) get no write.
        if (!BufSRVSlots::IsDeclared(i))
        {
            bindings.bufferSRVs[i] = BufferHandle::Invalid();
            continue;
        }
        const BufferHandle handle = m_bufferSRVs[i];
        bindings.bufferSRVs[i] = m_resources->buffers.Get(handle) ? handle : m_fallbackBufferSRV;
    }
}

VkImageLayout VulkanCommandList::ResolveDescriptorImageLayout(TextureHandle texture) const
{
    const auto* tex = m_resources->textures.Get(texture);
    if (!tex)
        return VK_IMAGE_LAYOUT_UNDEFINED;

    return m_device->GetAuthoritativeTextureLayout(*tex);
}

void VulkanCommandList::Begin()
{
    if (m_recording)
        End();

    uint64_t blockingFenceValue = 0u;
    bool recordingAcquired = m_device->BeginQueueFrameRecording(m_queueType, this, &blockingFenceValue);
    if (!recordingAcquired && blockingFenceValue != 0u)
    {
        m_device->GetTimeline().Event("recordWaitBegin");
        const auto waitStart = std::chrono::steady_clock::now();
        m_device->WaitForFenceValue(blockingFenceValue);
        m_device->GetTimeline().Event("recordWaitEnd");
        m_device->AddBackendCpuStall(
            std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - waitStart).count());
        blockingFenceValue = 0u;
        recordingAcquired = m_device->BeginQueueFrameRecording(m_queueType, this, &blockingFenceValue);
    }

    if (!recordingAcquired)
    {
        if (blockingFenceValue != 0u)
        {
            Debug::LogError("VulkanCommandList: queue/frame-slot allocator reuse blocked on fence %llu for queue %u",
                            static_cast<unsigned long long>(blockingFenceValue),
                            static_cast<unsigned>(m_queueType));
        }
        else
        {
            Debug::LogError("VulkanCommandList: queue/frame-slot recording contract violated for queue %u",
                            static_cast<unsigned>(m_queueType));
        }
        return;
    }

    auto& frame = GetCurrentFrameContext();
    vkResetCommandPool(m_device->GetVkDevice(), frame.commandPool, 0u);
    frame.earlyRecorded = false;
    FreeRetiredDescriptorSets();
    RetireUnusedDescriptorSets();
    frame.descriptorArena.lastCompletedFenceValue = m_device->GetCompletedFenceValue();
    ++frame.descriptorArena.allocationEpoch;
    frame.materializedDescriptorSet = VK_NULL_HANDLE;
    frame.materializedAllocationEpoch = 0u;
    frame.descriptorsDirty = true;
    ResetDescriptorState(frame);

    VkCommandBufferBeginInfo beginInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(frame.commandBuffer, &beginInfo);
    m_timelineSpan = m_device->GetTimeline().BeginSpan(frame.commandBuffer, m_queueType);
    if (m_queueType == QueueType::Graphics)
    {
        m_device->WriteBeginTimestamp(frame.commandBuffer, m_device->GetCurrentFrameSlot());
        m_device->ResetPassTimestampsIfNeeded(frame.commandBuffer);
    }
    m_recording = true;
    m_insideRendering = false;
    m_currentRenderTarget = RenderTargetHandle::Invalid();
    m_currentPipeline = PipelineHandle::Invalid();
    m_draws = 0u;

    std::memset(m_constantBuffers, 0, sizeof(m_constantBuffers));
    std::memset(m_textures, 0, sizeof(m_textures));
    std::memset(m_samplers, 0, sizeof(m_samplers));
    std::memset(m_unorderedAccessBuffers, 0, sizeof(m_unorderedAccessBuffers));
    std::memset(m_bufferSRVs, 0, sizeof(m_bufferSRVs));
    std::memset(m_vertexBuffers, 0, sizeof(m_vertexBuffers));
    std::memset(m_vertexOffsets, 0, sizeof(m_vertexOffsets));
    m_indexBuffer = BufferHandle::Invalid();
    m_indexOffset = 0u;
    m_indexType = VK_INDEX_TYPE_UINT32;
    m_touchedTextures.clear();
    m_touchedRenderTargets.clear();
    m_touchedBuffers.clear();

    m_viewport = {};
    m_scissor = {};
}

uint32_t VulkanCommandList::WriteGpuTimestamp()
{
    if (!m_recording || m_queueType != QueueType::Graphics)
        return kInvalidGpuTimestamp;
    return m_device->WritePassTimestamp(GetCurrentFrameContext().commandBuffer);
}

void VulkanCommandList::End()
{
    if (m_insideRendering)
        EndRenderPass();

    // Only graphics submissions participate in swapchain synchronization.
    // An upload command buffer must not transition the acquired backbuffer.
    if (auto* swapchain = m_device->GetActiveSwapchain(); swapchain && m_queueType == QueueType::Graphics)
    {
        const TextureHandle backbuffer = swapchain->GetBackbufferTexture(swapchain->GetCurrentBackbufferIndex());
        if (backbuffer.IsValid())
        {
            TransitionTexture(backbuffer,
                              VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                              0u,
                              VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                              ResourceState::Present);
        }
    }

    auto& endFrame = GetCurrentFrameContext();
    if (m_queueType == QueueType::Graphics)
        m_device->WriteEndTimestamp(endFrame.commandBuffer, m_device->GetCurrentFrameSlot());
    m_device->GetTimeline().EndSpan(endFrame.commandBuffer, m_timelineSpan);
    const VkResult endResult = vkEndCommandBuffer(endFrame.commandBuffer);
    if (endResult != VK_SUCCESS)
        Debug::LogError("VulkanCommandList: vkEndCommandBuffer failed (%d)", static_cast<int>(endResult));
    m_recording = false;
    if (!m_device->EndQueueFrameRecording(m_queueType, this))
    {
        Debug::LogError("VulkanCommandList: failed to finalize recording lifecycle for queue %u",
                        static_cast<unsigned>(m_queueType));
    }
}

// Clearing the dense list at Begin() also invalidates old indices. Compare
// the full handle because a resource slot can be reused with a new generation.
template<class HandleT>
static void TrackUsage(HandleT handle, std::vector<HandleT>& touched, std::vector<uint32_t>& indices)
{
    if (!handle.IsValid())
        return;
    const uint32_t slot = handle.Index();
    if (slot >= indices.size())
        indices.resize(slot + 1u);
    const uint32_t index = indices[slot];
    if (index < touched.size() && touched[index] == handle)
        return;
    indices[slot] = static_cast<uint32_t>(touched.size());
    touched.push_back(handle);
}

void VulkanCommandList::MarkTextureUsage(TextureHandle texture)
{
    TrackUsage(texture, m_touchedTextures, m_textureUsageIndex);
}

void VulkanCommandList::MarkRenderTargetUsage(RenderTargetHandle rt)
{
    if (!rt.IsValid())
        return;
    if (std::find(m_touchedRenderTargets.begin(), m_touchedRenderTargets.end(), rt) == m_touchedRenderTargets.end())
        m_touchedRenderTargets.push_back(rt);

    auto* entry = m_resources->renderTargets.Get(rt);
    if (!entry)
        return;
    if (entry->colorHandle.IsValid())
        MarkTextureUsage(entry->colorHandle);
    if (entry->depthHandle.IsValid())
        MarkTextureUsage(entry->depthHandle);
}

void VulkanCommandList::MarkBufferUsage(BufferHandle buffer)
{
    TrackUsage(buffer, m_touchedBuffers, m_bufferUsageIndex);
}

void VulkanCommandList::StampSubmittedUsage(uint64_t submittedFenceValue)
{
    for (TextureHandle texture : m_touchedTextures)
    {
        auto* tex = m_resources->textures.Get(texture);
        if (!tex)
            continue;
        m_device->SetAuthoritativeTextureState(*tex,
                                               tex->stateRecord.currentState,
                                               ResourceStateAuthority::BackendResource,
                                               submittedFenceValue);
    }

    for (BufferHandle bufferHandle : m_touchedBuffers)
    {
        auto* buffer = m_resources->buffers.Get(bufferHandle);
        if (!buffer)
            continue;
        buffer->stateRecord.lastSubmissionFenceValue = std::max(buffer->stateRecord.lastSubmissionFenceValue, submittedFenceValue);
        buffer->stateRecord.authoritativeOwner = ResourceStateAuthority::BackendResource;
    }

    for (RenderTargetHandle renderTargetHandle : m_touchedRenderTargets)
    {
        auto* renderTarget = m_resources->renderTargets.Get(renderTargetHandle);
        if (!renderTarget)
            continue;

        if (renderTarget->colorHandle.IsValid())
        {
            auto* color = m_resources->textures.Get(renderTarget->colorHandle);
            if (color)
            {
                color->stateRecord.lastSubmissionFenceValue = std::max(color->stateRecord.lastSubmissionFenceValue, submittedFenceValue);
                color->stateRecord.authoritativeOwner = ResourceStateAuthority::BackendResource;
            }
        }

        if (renderTarget->depthHandle.IsValid())
        {
            auto* depth = m_resources->textures.Get(renderTarget->depthHandle);
            if (depth)
            {
                depth->stateRecord.lastSubmissionFenceValue = std::max(depth->stateRecord.lastSubmissionFenceValue, submittedFenceValue);
                depth->stateRecord.authoritativeOwner = ResourceStateAuthority::BackendResource;
            }
        }
    }
}

void VulkanCommandList::TransitionTexture(TextureHandle texture, VkImageLayout newLayout, VkAccessFlags dstAccess, VkPipelineStageFlags dstStage, ResourceState targetState)
{
    auto* tex = m_resources->textures.Get(texture);
    if (!tex)
        return;

    MarkTextureUsage(texture);
    if (tex->presentProxy && newLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR)
        newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;   // stand-in backbuffer, see VulkanTextureEntry
    const VkImageLayout oldLayout = m_device->GetAuthoritativeTextureLayout(*tex);
    if (tex->layout != oldLayout && tex->layout != VK_IMAGE_LAYOUT_UNDEFINED)
    {
        Debug::LogWarning("VulkanCommandList: texture layout mirror was out of sync with authoritative resource state; backend mirror corrected");
        tex->layout = oldLayout;
    }

    const bool reuse = tex->reuseBarrierPending;
    tex->reuseBarrierPending = false;
    // Inside a render pass its own attachments need (and allow) no barrier.
    const bool written = tex->attachmentWritten && !m_insideRendering;
    if (oldLayout == newLayout && !tex->contentsUndefined && !reuse && !written)
    {
        m_device->SetAuthoritativeTextureState(*tex,
                                               targetState,
                                               ResourceStateAuthority::BackendResource,
                                               tex->stateRecord.lastSubmissionFenceValue);
        return;
    }

    const bool allowDiscardTransition = tex->contentsUndefined && newLayout != VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    VkPipelineStageFlags srcStage = allowDiscardTransition ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : StageMaskForLayout(oldLayout);
    VkAccessFlags srcAccess = allowDiscardTransition ? 0u : AccessMaskForLayout(oldLayout);
    // Even a transition from UNDEFINED writes the acquired image. Chain it to
    // the semaphore wait in Submit, including the first use after a resize.
    if (m_queueType == QueueType::Graphics && tex->stateRecord.authoritativeOwner == ResourceStateAuthority::ExternalSwapchain)
        srcStage |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    if (reuse && !allowDiscardTransition && srcStage == VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT)
    {
        // The last use left no layout that names its stages (GENERAL,
        // UNDEFINED): wait for everything earlier on the queue.
        srcStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        srcAccess = VK_ACCESS_MEMORY_WRITE_BIT;
    }

    barrier.oldLayout = allowDiscardTransition ? VK_IMAGE_LAYOUT_UNDEFINED : oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcAccessMask = srcAccess;
    barrier.dstAccessMask = dstAccess;
    barrier.image = tex->image;
    barrier.subresourceRange.aspectMask = AspectMaskForFormat(tex->format);
    barrier.subresourceRange.baseMipLevel = 0u;
    barrier.subresourceRange.levelCount = tex->mipLevels;
    barrier.subresourceRange.baseArrayLayer = 0u;
    barrier.subresourceRange.layerCount = tex->arraySize;

    vkCmdPipelineBarrier(GetCurrentFrameContext().commandBuffer,
                         srcStage,
                         dstStage,
                         0u, 0u, nullptr, 0u, nullptr, 1u, &barrier);
    tex->contentsUndefined = false;
    tex->attachmentWritten = false;
    m_device->SetAuthoritativeTextureState(*tex,
                                           targetState,
                                           ResourceStateAuthority::BackendResource,
                                           tex->stateRecord.lastSubmissionFenceValue);
}

VkImageLayout VulkanCommandList::EnsureSampledTextureLayout(TextureHandle texture, const VulkanTextureEntry& entry)
{
    const VkImageLayout actualLayout = m_device->GetAuthoritativeTextureLayout(entry);
    if (entry.stateRecord.authoritativeOwner == ResourceStateAuthority::ExternalSwapchain)
        return actualLayout;
    const bool isDepthTexture = (AspectMaskForFormat(entry.format) & VK_IMAGE_ASPECT_DEPTH_BIT) != 0u;
    const VkImageLayout sampledLayout = isDepthTexture
        ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
        : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const ResourceState sampledState = isDepthTexture
        ? ResourceState::DepthRead
        : ResourceState::ShaderRead;
    // Both SHADER_READ_ONLY_OPTIMAL and DEPTH_STENCIL_READ_ONLY_OPTIMAL are valid
    // sampling layouts for depth textures. Accepting both avoids emitting a
    // layout-change barrier inside an active render pass when the RenderGraph
    // already transitioned depth to SHADER_READ_ONLY_OPTIMAL — a barrier that
    // would update the tracked layout and cause the subsequent restore transition
    // (ShaderRead→DepthWrite) to emit with the wrong srcLayout (UB on Vulkan).
    const bool alreadySamplable = isDepthTexture
        ? (actualLayout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL ||
           actualLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        : (actualLayout == sampledLayout);
    if (alreadySamplable)
        return actualLayout;

    static bool warnedInsideRendering = false;
    if (m_insideRendering && !warnedInsideRendering)
    {
        warnedInsideRendering = true;
        Debug::LogWarning("VulkanCommandList: sampled texture %u needs a layout transition inside an active render pass (bind it before BeginRenderPass)",
                          texture.value);
    }
    TransitionTexture(texture,
                      sampledLayout,
                      VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      sampledState);
    return m_device->GetAuthoritativeTextureLayout(entry);
}

void VulkanCommandList::BeginRenderPass(const RenderPassBeginInfo& info)
{
    if (m_insideRendering)
        EndRenderPass();

    RenderTargetHandle rtHandle = info.renderTarget;
    if (!rtHandle.IsValid())
    {
        if (auto* swapchain = m_device->GetActiveSwapchain())
            rtHandle = swapchain->GetBackbufferRenderTarget(swapchain->GetCurrentBackbufferIndex());
    }

    auto* rt = m_resources->renderTargets.Get(rtHandle);
    if (!rt)
    {
        Debug::LogError("VulkanCommandList: invalid render target");
        return;
    }

    auto* depthTarget = info.depthTarget.IsValid()
        ? m_resources->renderTargets.Get(info.depthTarget) : rt;
    const bool hasDepth = depthTarget && depthTarget->hasDepth && depthTarget->depthHandle.IsValid();
    const bool hasColor = !info.depthOnly && rt->hasColor && rt->colorHandle.IsValid();

    // Stale SRV-Bindings aus vorigen Passes bereinigen:
    // Wenn ein Texture-Handle noch in m_textures[] steht, der jetzt als
    // Color- oder Depth-Attachment eingehängt wird, würde FlushDescriptors
    // ihn als SAMPLED_IMAGE schreiben – entweder mit GENERAL (wenn der
    // RenderGraph ihn kurz auf Common gesetzt hat) oder mit einer Spec-
    // verletzung (Barrier auf aktives Attachment inside Dynamic Rendering).
    // Lösung: Slot vor BeginRenderPass invalidieren; der nächste Pass, der
    // die Texture wirklich lesen will, setzt sie erneut via SetShaderResource.
    // Extra colour targets (MRT): colour-only targets bound behind the main one.
    std::array<decltype(rt), kMaxExtraColorTargets> extraTargets{};
    uint32_t extraCount = 0u;
    if (hasColor)
    {
        const uint32_t requested = std::min(info.extraColorTargetCount, kMaxExtraColorTargets);
        for (uint32_t i = 0u; i < requested; ++i)
        {
            auto* extra = m_resources->renderTargets.Get(info.extraColorTargets[i]);
            if (!extra || !extra->hasColor || !extra->colorHandle.IsValid())
            {
                Debug::LogError("VulkanCommandList: invalid extra colour target %u", i);
                break;
            }
            extraTargets[extraCount++] = extra;
        }
    }
    auto isAttachment = [&](TextureHandle tex) {
        if ((hasColor && tex == rt->colorHandle) || (hasDepth && tex == depthTarget->depthHandle))
            return true;
        for (uint32_t i = 0u; i < extraCount; ++i)
            if (tex == extraTargets[i]->colorHandle)
                return true;
        return false;
    };

    {
        auto& frame = GetCurrentFrameContext();
        for (uint32_t i = 0u; i < TexSlots::COUNT; ++i)
        {
            if (!m_textures[i].IsValid())
                continue;
            if (isAttachment(m_textures[i]))
            {
                m_textures[i] = TextureHandle::Invalid();
                frame.descriptorsDirty = true;
            }
        }

        // Noch gebundene SRVs (auch aus frueheren Passes/Frames, z.B. eine
        // gepoolte Shadow-Map-Kopie) jetzt in ein Sample-Layout bringen:
        // innerhalb von Dynamic Rendering sind Layout-Barriers verboten
        // (VUID-vkCmdPipelineBarrier-None-09553 / oldLayout-01181).
        for (uint32_t i = 0u; i < TexSlots::COUNT; ++i)
        {
            if (const auto* tex = m_resources->textures.Get(m_textures[i]))
                EnsureSampledTextureLayout(m_textures[i], *tex);
        }
    }

    m_currentRenderTarget = rtHandle;
    MarkRenderTargetUsage(rtHandle);
    if (info.depthTarget.IsValid())
        MarkRenderTargetUsage(info.depthTarget);

    std::array<VkRenderingAttachmentInfo, 1u + kMaxExtraColorTargets> colorAttachments{};
    for (auto& a : colorAttachments)
        a.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    VkRenderingAttachmentInfo depthAttachment{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    auto fillColorAttachment = [&](VkRenderingAttachmentInfo& attachment, TextureHandle handle,
                                   const ClearValue& clear, bool clearIt) {
        auto* color = m_resources->textures.Get(handle);
        // LOAD_OP_LOAD and blending read the attachment as well as write it.
        TransitionTexture(handle, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          ToVkAccessFlags(ResourceState::RenderTarget), ToVkPipelineStage(ResourceState::RenderTarget),
                          ResourceState::RenderTarget);
        color->attachmentWritten = true;

        attachment.imageView = color->view;
        attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachment.loadOp = clearIt ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.clearValue.color = {{ clear.color[0], clear.color[1], clear.color[2], clear.color[3] }};
    };
    if (hasColor)
    {
        fillColorAttachment(colorAttachments[0], rt->colorHandle, info.colorClear, info.clearColor);
        for (uint32_t i = 0u; i < extraCount; ++i)
        {
            fillColorAttachment(colorAttachments[1u + i], extraTargets[i]->colorHandle, info.extraColorClears[i],
                                info.clearExtraColors);
            MarkRenderTargetUsage(info.extraColorTargets[i]);
        }
    }

    if (hasDepth)
    {
        auto* depth = m_resources->textures.Get(depthTarget->depthHandle);
        const ResourceState depthState = info.readOnlyDepth ? ResourceState::DepthRead : ResourceState::DepthWrite;
        const VkImageLayout depthLayout = ToVkImageLayout(depthState);
        TransitionTexture(depthTarget->depthHandle, depthLayout, ToVkAccessFlags(depthState),
                          ToVkPipelineStage(depthState), depthState);
        if (!info.readOnlyDepth)
            depth->attachmentWritten = true;

        depthAttachment.imageView = depth->view;
        depthAttachment.imageLayout = depthLayout;
        depthAttachment.loadOp = info.clearDepth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        depthAttachment.storeOp = info.readOnlyDepth ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE;
        // depthClear is written as for normal depth (1 = far); reversed depth
        // stores far as 0 (RendererTypes.hpp, kSceneDepthReversed).
        const float clearDepth = info.reversedZ ? 1.0f - info.depthClear.depth : info.depthClear.depth;
        depthAttachment.clearValue.depthStencil = { clearDepth, info.depthClear.stencil };
    }

    VkRenderingInfo rendering{ VK_STRUCTURE_TYPE_RENDERING_INFO };
    rendering.renderArea.offset = { 0, 0 };
    rendering.renderArea.extent = { rt->width, rt->height };
    rendering.layerCount = 1u;
    if (hasColor)
    {
        rendering.colorAttachmentCount = 1u + extraCount;
        rendering.pColorAttachments = colorAttachments.data();
    }
    if (hasDepth)
        rendering.pDepthAttachment = &depthAttachment;

    PFN_vkCmdBeginRenderingKHR beginRenderingKHR = reinterpret_cast<PFN_vkCmdBeginRenderingKHR>(
        vkGetDeviceProcAddr(m_device->GetVkDevice(), "vkCmdBeginRenderingKHR"));
    if (beginRenderingKHR)
    {
        beginRenderingKHR(GetCurrentFrameContext().commandBuffer, reinterpret_cast<const VkRenderingInfoKHR*>(&rendering));
    }
    else
    {
        Debug::LogError("VulkanCommandList: vkCmdBeginRenderingKHR not available");
        return;
    }
    m_insideRendering = true;

    if (m_viewport.width <= 0.0f || m_viewport.height <= 0.0f)
        SetViewport(0.0f, 0.0f, static_cast<float>(rt->width), static_cast<float>(rt->height), 0.0f, 1.0f);
    if (m_scissor.extent.width == 0u || m_scissor.extent.height == 0u)
        SetScissor(0, 0, rt->width, rt->height);
}

void VulkanCommandList::EndRenderPass()
{
    if (!m_insideRendering)
        return;
    PFN_vkCmdEndRenderingKHR endRenderingKHR = reinterpret_cast<PFN_vkCmdEndRenderingKHR>(
        vkGetDeviceProcAddr(m_device->GetVkDevice(), "vkCmdEndRenderingKHR"));
    if (!endRenderingKHR)
    {
        Debug::LogError("VulkanCommandList: vkCmdEndRenderingKHR not available");
        return;
    }
    endRenderingKHR(GetCurrentFrameContext().commandBuffer);
    m_insideRendering = false;
}

void VulkanCommandList::SetPipeline(PipelineHandle pipeline)
{
    auto* entry = m_resources->pipelines.Get(pipeline);
    if (!entry) return;

    m_currentPipeline = pipeline;

    const VkPipelineBindPoint bindPoint = entry->pipelineClass == PipelineClass::Compute
        ? VK_PIPELINE_BIND_POINT_COMPUTE
        : VK_PIPELINE_BIND_POINT_GRAPHICS;

    auto& frame = GetCurrentFrameContext();
    if (frame.hasBoundPipeline &&
        frame.lastBoundPipeline == entry->pipeline &&
        frame.lastBoundPipelineBindPoint == bindPoint)
    {
        return;
    }

    vkCmdBindPipeline(frame.commandBuffer, bindPoint, entry->pipeline);
    frame.lastBoundPipeline = entry->pipeline;
    frame.lastBoundPipelineBindPoint = bindPoint;
    frame.hasBoundPipeline = true;
}

void VulkanCommandList::SetVertexBuffer(uint32_t slot, BufferHandle buffer, uint32_t offset)
{
    if (slot >= 8u) return;

    m_vertexBuffers[slot] = buffer;
    m_vertexOffsets[slot] = offset;
    MarkBufferUsage(buffer);

    auto* entry = m_resources->buffers.Get(buffer);
    if (!entry) return;

    VkBuffer vkbuf = entry->buffer;
    VkDeviceSize vkoff = offset;

    auto& frame = GetCurrentFrameContext();
    if (frame.hasBoundVertexBuffer[slot] &&
        frame.lastBoundVertexBuffers[slot] == vkbuf &&
        frame.lastBoundVertexOffsets[slot] == vkoff)
    {
        return;
    }

    vkCmdBindVertexBuffers(frame.commandBuffer, slot, 1u, &vkbuf, &vkoff);
    frame.lastBoundVertexBuffers[slot] = vkbuf;
    frame.lastBoundVertexOffsets[slot] = vkoff;
    frame.hasBoundVertexBuffer[slot] = true;
}

void VulkanCommandList::SetIndexBuffer(BufferHandle buffer, bool is32bit, uint32_t offset)
{
    m_indexBuffer = buffer;
    m_indexOffset = offset;
    MarkBufferUsage(buffer);
    m_indexType = is32bit ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;

    auto* entry = m_resources->buffers.Get(buffer);
    if (!entry) return;

    auto& frame = GetCurrentFrameContext();
    if (frame.hasBoundIndexBuffer &&
        frame.lastBoundIndexBuffer == entry->buffer &&
        frame.lastBoundIndexOffset == offset &&
        frame.lastBoundIndexType == m_indexType)
    {
        return;
    }

    vkCmdBindIndexBuffer(frame.commandBuffer, entry->buffer, offset, m_indexType);
    frame.lastBoundIndexBuffer = entry->buffer;
    frame.lastBoundIndexOffset = offset;
    frame.lastBoundIndexType = m_indexType;
    frame.hasBoundIndexBuffer = true;
}

void VulkanCommandList::SetConstantBuffer(uint32_t slot, BufferHandle buffer, ShaderStageMask)
{
    if (slot >= CBSlots::COUNT) return;
    auto* entry = m_resources->buffers.Get(buffer);
    if (!entry) return;
    auto& frame = GetCurrentFrameContext();
    const bool usesDynamicOffset = UsesDynamicOffsetForConstantBufferSlot(m_device->GetBindingLayout(), slot);
    const uint32_t size = static_cast<uint32_t>(entry->byteSize);
    if (m_constantBuffers[slot].buffer != buffer || m_constantBuffers[slot].size != size)
        frame.descriptorsDirty = true;
    if (usesDynamicOffset && frame.pendingDynamicOffsets[slot] != 0u)
    {
        frame.pendingDynamicOffsets[slot] = 0u;
        frame.dynamicOffsetsDirty = true;
    }
    m_constantBuffers[slot].buffer = buffer;
    m_constantBuffers[slot].offset = 0u;
    m_constantBuffers[slot].size = size;
    MarkBufferUsage(buffer);
}

void VulkanCommandList::SetConstantBufferRange(uint32_t slot, BufferBinding binding, ShaderStageMask)
{
    if (slot >= CBSlots::COUNT || !binding.IsValid()) return;
    auto& frame = GetCurrentFrameContext();
    const bool usesDynamicOffset = UsesDynamicOffsetForConstantBufferSlot(m_device->GetBindingLayout(), slot);
    if (usesDynamicOffset)
    {
        if (m_constantBuffers[slot].buffer != binding.buffer || m_constantBuffers[slot].size != binding.size)
            frame.descriptorsDirty = true;
        if (frame.pendingDynamicOffsets[slot] != binding.offset)
        {
            frame.pendingDynamicOffsets[slot] = binding.offset;
            frame.dynamicOffsetsDirty = true;
        }
    }
    else
    {
        if (m_constantBuffers[slot].buffer != binding.buffer ||
            m_constantBuffers[slot].offset != binding.offset ||
            m_constantBuffers[slot].size != binding.size)
        {
            frame.descriptorsDirty = true;
        }
    }
    m_constantBuffers[slot].buffer = binding.buffer;
    m_constantBuffers[slot].offset = binding.offset;
    m_constantBuffers[slot].size = binding.size;
    MarkBufferUsage(binding.buffer);
}

void VulkanCommandList::SetPushConstants(uint32_t offset,
                                         const void* data,
                                         uint32_t size,
                                         ShaderStageMask stages)
{
    if (!m_recording || !data || size == 0u)
        return;

    const VkShaderStageFlags stageFlags = ToVkStageFlags(stages);
    if (stageFlags == 0u)
        return;

    vkCmdPushConstants(GetCurrentFrameContext().commandBuffer,
                       m_device->GetPipelineLayout(),
                       stageFlags,
                       offset,
                       size,
                       data);
}

void VulkanCommandList::SetShaderResource(uint32_t slot, TextureHandle texture, ShaderStageMask stages)
{
    if (slot >= TexSlots::COUNT || !TexSlots::IsDeclared(slot)) return;
    if (m_textures[slot] != texture)
        GetCurrentFrameContext().descriptorsDirty = true;
    m_textures[slot] = texture;
    if (texture.IsValid())
        MarkTextureUsage(texture);
}

void VulkanCommandList::SetShaderResource(uint32_t slot, BufferHandle buffer, ShaderStageMask stages)
{
    (void)stages;
    if (slot >= BufSRVSlots::COUNT || !BufSRVSlots::IsDeclared(slot)) return;
    if (m_bufferSRVs[slot] != buffer)
        GetCurrentFrameContext().descriptorsDirty = true;
    m_bufferSRVs[slot] = buffer;
    if (buffer.IsValid())
        MarkBufferUsage(buffer);
}

void VulkanCommandList::SetUnorderedAccess(uint32_t slot, TextureHandle texture, ShaderStageMask stages)
{
    (void)slot;
    (void)texture;
    (void)stages;
}

void VulkanCommandList::SetUnorderedAccess(uint32_t slot, BufferHandle buffer, ShaderStageMask stages)
{
    (void)stages;
    if (slot >= UAVSlots::COUNT) return;
    if (m_unorderedAccessBuffers[slot] != buffer)
        GetCurrentFrameContext().descriptorsDirty = true;
    m_unorderedAccessBuffers[slot] = buffer;
    if (buffer.IsValid())
        MarkBufferUsage(buffer);
}

void VulkanCommandList::SetSampler(uint32_t slot, uint32_t samplerIndex, ShaderStageMask)
{
    if (slot >= SamplerSlots::COUNT) return;
    if (m_samplers[slot] != samplerIndex)
        GetCurrentFrameContext().descriptorsDirty = true;
    m_samplers[slot] = samplerIndex;
}

void VulkanCommandList::SetViewport(float x, float y, float width, float height, float minDepth, float maxDepth)
{
    m_viewport.x = x;
    // Vulkan nutzt hier bewusst einen negativen Viewport, damit die
    // Rasterisierung mit der engine-weiten Clip-Space-Anpassung konsistent
    // bleibt und Front-Face/Culling nicht gespiegelt wirken.
    m_viewport.y = y + height;
    m_viewport.width = width;
    m_viewport.height = -height;
    m_viewport.minDepth = minDepth;
    m_viewport.maxDepth = maxDepth;
    vkCmdSetViewport(GetCurrentFrameContext().commandBuffer, 0u, 1u, &m_viewport);
}

void VulkanCommandList::SetScissor(int32_t x, int32_t y, uint32_t width, uint32_t height)
{
    m_scissor.offset = { x, y };
    m_scissor.extent = { width, height };
    vkCmdSetScissor(GetCurrentFrameContext().commandBuffer, 0u, 1u, &m_scissor);
}

void VulkanCommandList::FlushDescriptors()
{
    auto& frame = GetCurrentFrameContext();

    // Dynamic UBO offsets are maintained by SetConstantBuffer*(). Pack only
    // the slots that the layout actually exposes as dynamic descriptors.
    const PipelineBindingLayoutDesc& bindingLayout = m_device->GetBindingLayout();
    std::array<uint32_t, CBSlots::COUNT> dynamicOffsets{};
    const uint32_t dynamicOffsetCount = BuildPackedDynamicOffsets(bindingLayout,
                                                                  frame.pendingDynamicOffsets,
                                                                  dynamicOffsets);

    const bool allocationChanged = frame.materializedDescriptorSet == VK_NULL_HANDLE ||
                                   frame.materializedAllocationEpoch != frame.descriptorArena.allocationEpoch;

    VkDescriptorSet descriptorSet = frame.materializedDescriptorSet;
    if (frame.descriptorsDirty || allocationChanged)
    {
        DescriptorMaterializationState currentMaterialized{};
        BuildDescriptorMaterializationState(currentMaterialized);

        // This block is only entered when descriptorsDirty or allocationChanged
        // is set, so the invalidation reason always carries ExplicitDirty or
        // AllocationEpochChanged and is never None. The state comparisons below
        // only add detail for the verbose log; they never change the outcome,
        // so they are skipped unless verbose logging is active.
        DescriptorBindingInvalidationReason invalidationReason = DescriptorBindingInvalidationReason::None;
        if (allocationChanged)
            invalidationReason |= DescriptorBindingInvalidationReason::AllocationEpochChanged;
        if (frame.descriptorsDirty)
            invalidationReason |= DescriptorBindingInvalidationReason::ExplicitDirty;

        const bool traceInvalidation = Debug::MinLevel <= LogLevel::Verbose;
        if (traceInvalidation)
        {
            DescriptorBindingState previousBoundStateForComparison = frame.bindingState;
            BuildDescriptorBindingState(frame.bindingState);
            DescriptorBindingState currentBoundStateForComparison = frame.bindingState;
            for (uint32_t i = 0u; i < CBSlots::COUNT; ++i)
            {
                if (UsesDynamicOffsetForConstantBufferSlot(bindingLayout, i))
                {
                    previousBoundStateForComparison.constantBuffers[i].offset = 0u;
                    currentBoundStateForComparison.constantBuffers[i].offset = 0u;
                }
            }

            invalidationReason = ComputeDescriptorBindingInvalidation(previousBoundStateForComparison,
                                                                      currentBoundStateForComparison,
                                                                      frame.materializationState,
                                                                      currentMaterialized,
                                                                      allocationChanged,
                                                                      frame.descriptorsDirty);
            frame.materializationState = currentMaterialized;
        }
        frame.lastInvalidationReason = invalidationReason;
        frame.descriptorsDirty = invalidationReason != DescriptorBindingInvalidationReason::None;

        if (frame.descriptorsDirty)
        {
            const bool cacheable = !m_materializedHasDeadHandle;
            const uint64_t stateHash = cacheable ? HashDescriptorMaterializationState(currentMaterialized) : 0u;
            const VkDescriptorSet cachedSet = cacheable
                ? FindPersistentDescriptorSet(currentMaterialized, stateHash)
                : VK_NULL_HANDLE;

            if (cachedSet != VK_NULL_HANDLE)
            {
                descriptorSet = cachedSet;
                frame.materializedDescriptorSet = descriptorSet;
                frame.materializedAllocationEpoch = frame.descriptorArena.allocationEpoch;
                frame.descriptorsDirty = false;
            }
            else
            {
                if (m_device)
                    m_device->AddBackendDescriptorRematerialization();
                if (traceInvalidation)
                {
                    Debug::LogVerbose("VulkanCommandList[%s]: rematerialize descriptors (%s)",
                                      QueueName(m_queueType),
                                      DescribeDescriptorBindingInvalidation(invalidationReason).c_str());
                }
                VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
                descriptorSet = AllocateDescriptorSet(descriptorPool);
                if (descriptorSet == VK_NULL_HANDLE)
                {
                    Debug::LogError("VulkanCommandList: failed to allocate descriptor set");
                    return;
                }
                std::array<VkDescriptorBufferInfo, CBSlots::COUNT> cbInfos{};
                std::array<VkDescriptorImageInfo, TexSlots::COUNT + SamplerSlots::COUNT> imageInfos{};
                std::array<VkDescriptorBufferInfo, UAVSlots::COUNT> uavInfos{};
                std::array<VkDescriptorBufferInfo, BufSRVSlots::COUNT> bufSRVInfos{};
                // At most one write per slot, so a fixed-size stack array holds all
                // writes without a heap allocation per flush. The info arrays above
                // stay alive until vkUpdateDescriptorSets returns.
                constexpr uint32_t kMaxDescriptorWrites = CBSlots::COUNT + TexSlots::COUNT + SamplerSlots::COUNT +
                                                          UAVSlots::COUNT + BufSRVSlots::COUNT;
                std::array<VkWriteDescriptorSet, kMaxDescriptorWrites> writes;
                uint32_t writeCount = 0u;
                for (uint32_t i = 0u; i < CBSlots::COUNT; ++i)
                {
                    BufferBinding binding = currentMaterialized.constantBuffers[i];
                    auto* buffer = m_resources->buffers.Get(binding.buffer);
                    if (!buffer)
                    {
                        Debug::LogWarning("VulkanCommandList: descriptor materialization fallback for CB slot %u (handle=%u idx=%u gen=%u, dynamicOffset=%u size=%u)",
                                          i,
                                          binding.buffer.value,
                                          binding.buffer.Index(),
                                          binding.buffer.Generation(),
                                          frame.pendingDynamicOffsets[i],
                                          binding.size);
                        buffer = m_resources->buffers.Get(m_fallbackCB);
                        if (!buffer)
                            continue;
                        binding.buffer = m_fallbackCB;
                        binding.offset = 0u;
                        binding.size = static_cast<uint32_t>(buffer->byteSize);
                    }

                    const VkDeviceSize bufferSize = buffer->byteSize;
                    const VkDeviceSize offset = std::min<VkDeviceSize>(binding.offset, bufferSize);
                    VkDeviceSize range = binding.size != 0u
                        ? static_cast<VkDeviceSize>(binding.size)
                        : (bufferSize - offset);
                    if (offset + range > bufferSize)
                        range = (offset < bufferSize) ? (bufferSize - offset) : 0u;
                    if (range == 0u)
                        continue;

                    cbInfos[i].buffer = buffer->buffer;
                    cbInfos[i].offset = offset;
                    cbInfos[i].range = range;

                    VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                    write.dstSet = descriptorSet;
                    write.dstBinding = BindingRegisterRanges::CB(i);
                    write.descriptorType = ToVkDescriptorType(DescriptorType::ConstantBuffer,
                                                              UsesDynamicOffsetForConstantBufferSlot(bindingLayout, i));
                    write.descriptorCount = 1u;
                    write.pBufferInfo = &cbInfos[i];
                    writes[writeCount++] = write;
                }

                for (uint32_t i = 0u; i < TexSlots::COUNT; ++i)
                {
                    if (!TexSlots::IsDeclared(i))
                        continue;
                    auto* tex = m_resources->textures.Get(currentMaterialized.textures[i]);
                    if (!tex)
                        continue;

                    imageInfos[i].imageLayout = ResolveDescriptorImageLayout(currentMaterialized.textures[i]);
                    imageInfos[i].imageView = tex->sampleView ? tex->sampleView : tex->view;

                    VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                    write.dstSet = descriptorSet;
                    write.dstBinding = BindingRegisterRanges::SRV(i);
                    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                    write.descriptorCount = 1u;
                    write.pImageInfo = &imageInfos[i];
                    writes[writeCount++] = write;
                }

                for (uint32_t i = 0u; i < SamplerSlots::COUNT; ++i)
                {
                    const uint32_t samplerIndex = currentMaterialized.samplers[i];
                    if (samplerIndex >= m_resources->samplers.size())
                        continue;

                    imageInfos[TexSlots::COUNT + i].sampler = m_resources->samplers[samplerIndex].sampler;

                    VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                    write.dstSet = descriptorSet;
                    write.dstBinding = BindingRegisterRanges::SMP(i);
                    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
                    write.descriptorCount = 1u;
                    write.pImageInfo = &imageInfos[TexSlots::COUNT + i];
                    writes[writeCount++] = write;
                }

                for (uint32_t i = 0u; i < UAVSlots::COUNT; ++i)
                {
                    const BufferHandle bufHandle = currentMaterialized.unorderedAccessBuffers[i];
                    auto* buf = m_resources->buffers.Get(bufHandle);
                    if (!buf)
                        continue;

                    uavInfos[i].buffer = buf->buffer;
                    uavInfos[i].offset = 0u;
                    uavInfos[i].range  = buf->byteSize;

                    VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                    write.dstSet         = descriptorSet;
                    write.dstBinding     = BindingRegisterRanges::UAV(i);
                    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                    write.descriptorCount = 1u;
                    write.pBufferInfo    = &uavInfos[i];
                    writes[writeCount++] = write;
                }

                for (uint32_t i = 0u; i < BufSRVSlots::COUNT; ++i)
                {
                    const BufferHandle bufHandle = currentMaterialized.bufferSRVs[i];
                    auto* buf = m_resources->buffers.Get(bufHandle);
                    if (!buf)
                        continue;

                    bufSRVInfos[i].buffer = buf->buffer;
                    bufSRVInfos[i].offset = 0u;
                    bufSRVInfos[i].range  = buf->byteSize;

                    VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                    write.dstSet        = descriptorSet;
                    write.dstBinding    = BindingRegisterRanges::BufSRV(i);
                    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                    write.descriptorCount = 1u;
                    write.pBufferInfo   = &bufSRVInfos[i];
                    writes[writeCount++] = write;
                }

                if (writeCount > 0u)
                {
                    vkUpdateDescriptorSets(m_device->GetVkDevice(), writeCount, writes.data(), 0u, nullptr);
                    if (m_device)
                        m_device->AddBackendDescriptorSetUpdate();
                }

                if (cacheable)
                    AddPersistentDescriptorSet(currentMaterialized, stateHash, descriptorSet, descriptorPool);
                else
                    m_retiredDescriptorSets.push_back(RetiredDescriptorSet{ descriptorSet, descriptorPool, 0u });
                frame.materializedDescriptorSet = descriptorSet;
                frame.materializedAllocationEpoch = frame.descriptorArena.allocationEpoch;
                frame.descriptorsDirty = false;
            }
        }
        else
        {
            descriptorSet = frame.materializedDescriptorSet;
        }
    }

    if (descriptorSet == VK_NULL_HANDLE)
    {
        Debug::LogError("VulkanCommandList: descriptor set is null before draw/dispatch");
        return;
    }

    VkPipelineBindPoint bindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    if (const auto* currentPipeline = m_resources->pipelines.Get(m_currentPipeline))
        bindPoint = currentPipeline->pipelineClass == PipelineClass::Compute
            ? VK_PIPELINE_BIND_POINT_COMPUTE
            : VK_PIPELINE_BIND_POINT_GRAPHICS;

    const VkPipelineLayout pipelineLayout = m_device->GetPipelineLayout();

    const bool sameDescriptorSet = frame.hasBoundDescriptorSet &&
                                   frame.lastBoundDescriptorSet == descriptorSet &&
                                   frame.lastBoundPipelineLayout == pipelineLayout &&
                                   frame.lastBoundDescriptorBindPoint == bindPoint &&
                                   frame.lastBoundDynamicOffsetCount == dynamicOffsetCount;

    bool sameDynamicOffsets = sameDescriptorSet;
    if (sameDynamicOffsets)
    {
        for (uint32_t i = 0u; i < dynamicOffsetCount; ++i)
        {
            if (frame.lastBoundDynamicOffsets[i] != dynamicOffsets[i])
            {
                sameDynamicOffsets = false;
                break;
            }
        }
    }

    if (!sameDynamicOffsets)
    {
        vkCmdBindDescriptorSets(frame.commandBuffer,
                                bindPoint,
                                pipelineLayout,
                                0u,
                                1u,
                                &descriptorSet,
                                dynamicOffsetCount,
                                dynamicOffsets.data());

        frame.lastBoundDescriptorSet = descriptorSet;
        frame.lastBoundPipelineLayout = pipelineLayout;
        frame.lastBoundDescriptorBindPoint = bindPoint;
        frame.lastBoundDynamicOffsetCount = dynamicOffsetCount;
        for (uint32_t i = 0u; i < dynamicOffsetCount; ++i)
            frame.lastBoundDynamicOffsets[i] = dynamicOffsets[i];
        frame.hasBoundDescriptorSet = true;

        frame.dynamicOffsetsDirty = false;

        if (m_device)
            m_device->AddBackendDescriptorSetBind();
    }
    else
    {
        frame.dynamicOffsetsDirty = false;
    }
}

void VulkanCommandList::Draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance)
{
    auto& frame = GetCurrentFrameContext();
    const bool allocationChanged = frame.materializedDescriptorSet == VK_NULL_HANDLE ||
                                   frame.materializedAllocationEpoch != frame.descriptorArena.allocationEpoch;
    if (frame.descriptorsDirty || frame.dynamicOffsetsDirty || allocationChanged || !frame.hasBoundDescriptorSet)
        FlushDescriptors();
    vkCmdDraw(frame.commandBuffer, vertexCount, instanceCount, firstVertex, firstInstance);
    ++m_draws;
}

void VulkanCommandList::DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance)
{
    auto& frame = GetCurrentFrameContext();
    const bool allocationChanged = frame.materializedDescriptorSet == VK_NULL_HANDLE ||
                                   frame.materializedAllocationEpoch != frame.descriptorArena.allocationEpoch;
    if (frame.descriptorsDirty || frame.dynamicOffsetsDirty || allocationChanged || !frame.hasBoundDescriptorSet)
        FlushDescriptors();
    vkCmdDrawIndexed(frame.commandBuffer, indexCount, instanceCount, firstIndex, vertexOffset, firstInstance);
    ++m_draws;
}

void VulkanCommandList::DrawIndirect(BufferHandle args, uint64_t byteOffset, uint32_t drawCount, uint32_t stride)
{
    MarkBufferUsage(args);   // a later upload into it must wait for this draw
    const auto* entry = m_resources->buffers.Get(args);
    if (!entry || entry->buffer == VK_NULL_HANDLE || drawCount == 0u || !m_device->SupportsDrawIndirect())
        return;
    auto& frame = GetCurrentFrameContext();
    const bool allocationChanged = frame.materializedDescriptorSet == VK_NULL_HANDLE ||
                                   frame.materializedAllocationEpoch != frame.descriptorArena.allocationEpoch;
    if (frame.descriptorsDirty || frame.dynamicOffsetsDirty || allocationChanged || !frame.hasBoundDescriptorSet)
        FlushDescriptors();
    if (drawCount == 1u || m_device->SupportsMultiDrawIndirect())
        vkCmdDrawIndirect(frame.commandBuffer, entry->buffer, byteOffset, drawCount, stride);
    else
        for (uint32_t i = 0u; i < drawCount; ++i)
            vkCmdDrawIndirect(frame.commandBuffer, entry->buffer, byteOffset + uint64_t(i) * stride, 1u, stride);
    m_draws += drawCount;
}

void VulkanCommandList::DrawMeshTasks(uint32_t groups)
{
    if (!m_recording || !groups || groups > m_device->MaxMeshTaskGroups())
        return;
    FlushDescriptors();
    m_device->DrawMeshTasksProc()(GetCurrentFrameContext().commandBuffer, groups, 1u, 1u);
    ++m_draws;
}

void VulkanCommandList::DrawIndexedIndirect(BufferHandle args, uint64_t byteOffset, uint32_t drawCount, uint32_t stride)
{
    MarkBufferUsage(args);   // a later upload into it must wait for this draw
    const auto* entry = m_resources->buffers.Get(args);
    if (!entry || entry->buffer == VK_NULL_HANDLE || drawCount == 0u || !m_device->SupportsDrawIndirect())
        return;
    auto& frame = GetCurrentFrameContext();
    const bool allocationChanged = frame.materializedDescriptorSet == VK_NULL_HANDLE ||
                                   frame.materializedAllocationEpoch != frame.descriptorArena.allocationEpoch;
    if (frame.descriptorsDirty || frame.dynamicOffsetsDirty || allocationChanged || !frame.hasBoundDescriptorSet)
        FlushDescriptors();
    if (drawCount == 1u || m_device->SupportsMultiDrawIndirect())
        vkCmdDrawIndexedIndirect(frame.commandBuffer, entry->buffer, byteOffset, drawCount, stride);
    else
        for (uint32_t i = 0u; i < drawCount; ++i)
            vkCmdDrawIndexedIndirect(frame.commandBuffer, entry->buffer, byteOffset + uint64_t(i) * stride, 1u, stride);
    m_draws += drawCount;
}

bool VulkanCommandList::CanInitialize(BufferHandle first, BufferHandle second) const
{
    return m_queueType == QueueType::Graphics && m_recording && m_device->EarlyComputeQueue() &&
           !GetCurrentFrameContext().earlyRecorded &&
           std::find(m_touchedBuffers.begin(), m_touchedBuffers.end(), first) == m_touchedBuffers.end() &&
           std::find(m_touchedBuffers.begin(), m_touchedBuffers.end(), second) == m_touchedBuffers.end();
}

bool VulkanCommandList::TryInitialize(uint32_t groups)
{
    auto& frame = GetCurrentFrameContext();
    const auto* pipeline = m_resources->pipelines.Get(m_currentPipeline);
    if (!pipeline || pipeline->pipelineClass != PipelineClass::Compute || frame.earlyRecorded)
        return false;
    const auto device = m_device->GetVkDevice();
    VkSemaphoreCreateInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    if (!frame.priorGraphics && vkCreateSemaphore(device, &si, nullptr, &frame.priorGraphics) != VK_SUCCESS)
        return false;
    if (!frame.initialized && vkCreateSemaphore(device, &si, nullptr, &frame.initialized) != VK_SUCCESS)
        return false;
    if (!frame.early)
    {
        VkCommandBufferAllocateInfo ai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = frame.commandPool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1u;
        if (vkAllocateCommandBuffers(device, &ai, &frame.early) != VK_SUCCESS) return false;
    }
    FlushDescriptors();
    if (!frame.hasBoundDescriptorSet || frame.lastBoundDescriptorBindPoint != VK_PIPELINE_BIND_POINT_COMPUTE)
        return false;
    VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(frame.early, &begin) != VK_SUCCESS) return false;
    vkCmdBindPipeline(frame.early, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->pipeline);
    vkCmdBindDescriptorSets(frame.early, VK_PIPELINE_BIND_POINT_COMPUTE, frame.lastBoundPipelineLayout,
                             0u, 1u, &frame.lastBoundDescriptorSet, frame.lastBoundDynamicOffsetCount,
                             frame.lastBoundDynamicOffsets.data());
    vkCmdDispatch(frame.early, groups, 1u, 1u);
    // Also cover the inline fallback if the second queue cannot submit.
    VkMemoryBarrier publish{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    publish.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    publish.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(frame.early, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0u, 1u, &publish, 0u, nullptr, 0u, nullptr);
    frame.earlyRecorded = vkEndCommandBuffer(frame.early) == VK_SUCCESS;
    return frame.earlyRecorded;
}

void VulkanCommandList::Dispatch(uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ)
{
    const auto* entry = m_resources->pipelines.Get(m_currentPipeline);
    if (!entry || entry->pipelineClass != PipelineClass::Compute)
    {
        Debug::LogWarning("VulkanCommandList: Dispatch ignored without bound compute pipeline");
        return;
    }

    FlushDescriptors();
    vkCmdDispatch(GetCurrentFrameContext().commandBuffer, groupsX, groupsY, groupsZ);
    if (!m_dispatchGroupDepth) BarrierAfterDispatch();
}

void VulkanCommandList::DispatchIndirect(BufferHandle args, uint64_t byteOffset)
{
    const auto* pipeline = m_resources->pipelines.Get(m_currentPipeline);
    const auto* buffer = m_resources->buffers.Get(args);
    if (!pipeline || pipeline->pipelineClass != PipelineClass::Compute || !buffer || buffer->buffer == VK_NULL_HANDLE)
    {
        Debug::LogWarning("VulkanCommandList: DispatchIndirect ignored without bound compute pipeline or arguments");
        return;
    }
    MarkBufferUsage(args);   // a later upload into it must wait for this dispatch
    FlushDescriptors();
    vkCmdDispatchIndirect(GetCurrentFrameContext().commandBuffer, buffer->buffer, byteOffset);
    if (!m_dispatchGroupDepth) BarrierAfterDispatch();
}

void VulkanCommandList::BarrierAfterDispatch()
{
    VkCommandBuffer cmd = GetCurrentFrameContext().commandBuffer;
    VkMemoryBarrier uavBarrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    uavBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    // Later dispatches, fragment and vertex shaders and indirect draws read the
    // results (GPU culling writes per-object data and draw arguments).
    uavBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                               VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                             VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
                             (m_device->MaxMeshTaskGroups() ? VK_PIPELINE_STAGE_TASK_SHADER_BIT_EXT |
                                                               VK_PIPELINE_STAGE_MESH_SHADER_BIT_EXT : 0u),
                         0u,
                         1u, &uavBarrier,
                         0u, nullptr,
                         0u, nullptr);
}

void VulkanCommandList::TransitionResource(BufferHandle buffer, ResourceState before, ResourceState after)
{
    if (after == ResourceState::Unknown)
        return;

    auto* entry = m_resources->buffers.Get(buffer);
    if (!entry || entry->buffer == VK_NULL_HANDLE)
        return;

    const ResourceState beforeState = before != ResourceState::Unknown ? before : entry->stateRecord.currentState;
    if (beforeState == after)
        return;

    VkBufferMemoryBarrier barrier{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
    barrier.srcAccessMask = BufferAccess(beforeState, m_device->MaxMeshTaskGroups() != 0);
    barrier.dstAccessMask = BufferAccess(after, m_device->MaxMeshTaskGroups() != 0);
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = entry->buffer;
    barrier.offset = 0u;
    barrier.size = entry->byteSize;

    vkCmdPipelineBarrier(GetCurrentFrameContext().commandBuffer,
                         BufferStages(beforeState, m_device->MaxMeshTaskGroups() != 0),
                         BufferStages(after, m_device->MaxMeshTaskGroups() != 0),
                         0u,
                         0u, nullptr,
                         1u, &barrier,
                         0u, nullptr);

    entry->stateRecord.currentState = after;
    entry->stateRecord.authoritativeOwner = ResourceStateAuthority::BackendResource;
}

void VulkanCommandList::TransitionResource(TextureHandle texture, ResourceState before, ResourceState after)
{
    if (after == ResourceState::Unknown)
        return;

    // ResourceState::Common ist ein DX12-Konzept ("relaxed" Layout ohne spezifischen
    // Zugriffstyp). In Vulkan gibt es kein entsprechendes Layout – der nächste
    // konkrete Use-Transition (z.B. Common→RenderTarget) weiß selbst, welchen
    // Übergang er braucht. Einen expliziten Barrier nach GENERAL zu emittieren
    // verschmutzt das Layout-Tracking und führt dazu, dass Descriptor-Writes
    // VK_IMAGE_LAYOUT_GENERAL eintragen, obwohl das Image kurz danach in
    // SHADER_READ_ONLY_OPTIMAL liegt.
    // Lösung: Common als "behalte aktuelles Layout" behandeln – kein Barrier nötig.
    if (after == ResourceState::Common)
        return;

    auto* tex = m_resources->textures.Get(texture);
    if (!tex)
        return;

    // before=Common ebenfalls ignorieren: wir vertrauen dem aktuellen tex->layout
    // statt es auf GENERAL zu setzen. Der nächste echte Barrier (z.B. nach
    // COLOR_ATTACHMENT_OPTIMAL) kennt dann das korrekte Ausgangslayout.
    if (before != ResourceState::Unknown && before != ResourceState::Common)
    {
        tex->stateRecord.currentState = before;
        // Per texture, not per state: "Present" of the stand-in backbuffer is TRANSFER_SRC.
        tex->layout = m_device->GetAuthoritativeTextureLayout(*tex);
    }

    TransitionTexture(texture, ToVkImageLayout(after), ToVkAccessFlags(after), ToVkPipelineStage(after), after);
}

void VulkanCommandList::TransitionRenderTarget(RenderTargetHandle rt, ResourceState, ResourceState after)
{
    auto* entry = m_resources->renderTargets.Get(rt);
    if (!entry) return;
    if (entry->colorHandle.IsValid())
    {
        const ResourceState colorState = (after == ResourceState::DepthWrite || after == ResourceState::DepthRead) ? ResourceState::RenderTarget : after;
        TransitionResource(entry->colorHandle, ResourceState::Unknown, colorState);
    }
    if (entry->depthHandle.IsValid())
    {
        ResourceState depthState = after;
        if (after == ResourceState::RenderTarget)
            depthState = ResourceState::DepthWrite;
        TransitionResource(entry->depthHandle, ResourceState::Unknown, depthState);
    }
}

void VulkanCommandList::BeginTransientReuse(RenderTargetHandle rt)
{
    auto* entry = m_resources->renderTargets.Get(rt);
    if (!entry)
        return;
    for (TextureHandle handle : { entry->colorHandle, entry->depthHandle })
    {
        if (!handle.IsValid())
            continue;
        if (auto* tex = m_resources->textures.Get(handle))
            tex->reuseBarrierPending = true;
    }
}

void VulkanCommandList::CopyBuffer(BufferHandle dst, uint64_t dstOffset, BufferHandle src, uint64_t srcOffset, uint64_t size)
{
    auto* dstBuffer = m_resources->buffers.Get(dst);
    auto* srcBuffer = m_resources->buffers.Get(src);
    MarkBufferUsage(dst);
    MarkBufferUsage(src);
    if (!dstBuffer || !srcBuffer) return;
    VkBufferCopy region{ srcOffset, dstOffset, size };
    vkCmdCopyBuffer(GetCurrentFrameContext().commandBuffer, srcBuffer->buffer, dstBuffer->buffer, 1u, &region);
    if (dstBuffer->access == MemoryAccess::CpuRead)
    {
        // Readback: make the copy visible to the host once the frame fence signals.
        VkBufferMemoryBarrier toHost{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
        toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        toHost.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toHost.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toHost.buffer = dstBuffer->buffer;
        toHost.offset = dstOffset;
        toHost.size = size;
        vkCmdPipelineBarrier(GetCurrentFrameContext().commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_HOST_BIT, 0u, 0u, nullptr, 1u, &toHost, 0u, nullptr);
    }
}

void VulkanCommandList::CopyTexture(TextureHandle dst, uint32_t, TextureHandle src, uint32_t)
{
    auto* dstTex = m_resources->textures.Get(dst);
    auto* srcTex = m_resources->textures.Get(src);
    if (!dstTex || !srcTex) return;

    TransitionTexture(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, ResourceState::CopySource);
    TransitionTexture(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, ResourceState::CopyDest);

    VkImageCopy copy{};
    copy.srcSubresource.aspectMask = AspectMaskForFormat(srcTex->format);
    copy.srcSubresource.layerCount = 1u;
    copy.dstSubresource.aspectMask = AspectMaskForFormat(dstTex->format);
    copy.dstSubresource.layerCount = 1u;
    copy.extent.width = std::min(srcTex->width, dstTex->width);
    copy.extent.height = std::min(srcTex->height, dstTex->height);
    copy.extent.depth = 1u;
    vkCmdCopyImage(GetCurrentFrameContext().commandBuffer,
                   srcTex->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dstTex->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1u, &copy);
}

void VulkanCommandList::ReleaseQueueOwnership(BufferHandle buffer, QueueType dstQueue, ResourceState state)
{
    auto* entry = m_resources->buffers.Get(buffer);
    if (!entry || entry->buffer == VK_NULL_HANDLE)
        return;

    const uint32_t srcFamily = m_device->GetQueueFamilyIndex(m_queueType);
    const uint32_t dstFamily = m_device->GetQueueFamilyIndex(dstQueue);
    if (srcFamily == dstFamily || entry->owningQueueFamily == dstFamily)
        return;
    if (entry->owningQueueFamily != VK_QUEUE_FAMILY_IGNORED && entry->owningQueueFamily != srcFamily)
        return;

    VkBufferMemoryBarrier barrier{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
    barrier.srcAccessMask = BufferAccess(state, m_device->MaxMeshTaskGroups() != 0);
    barrier.dstAccessMask = 0u;
    barrier.srcQueueFamilyIndex = srcFamily;
    barrier.dstQueueFamilyIndex = dstFamily;
    barrier.buffer = entry->buffer;
    barrier.offset = 0u;
    barrier.size = entry->byteSize;

    vkCmdPipelineBarrier(GetCurrentFrameContext().commandBuffer,
                         BufferStages(state, m_device->MaxMeshTaskGroups() != 0),
                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                         0u,
                         0u, nullptr,
                         1u, &barrier,
                         0u, nullptr);
}

void VulkanCommandList::AcquireQueueOwnership(BufferHandle buffer, QueueType srcQueue, ResourceState state)
{
    auto* entry = m_resources->buffers.Get(buffer);
    if (!entry || entry->buffer == VK_NULL_HANDLE)
        return;

    const uint32_t srcFamily = m_device->GetQueueFamilyIndex(srcQueue);
    const uint32_t dstFamily = m_device->GetQueueFamilyIndex(m_queueType);
    if (srcFamily == dstFamily)
    {
        entry->owningQueueFamily = dstFamily;
        return;
    }
    if (entry->owningQueueFamily == dstFamily)
        return;

    VkBufferMemoryBarrier barrier{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
    barrier.srcAccessMask = 0u;
    barrier.dstAccessMask = BufferAccess(state, m_device->MaxMeshTaskGroups() != 0);
    barrier.srcQueueFamilyIndex = srcFamily;
    barrier.dstQueueFamilyIndex = dstFamily;
    barrier.buffer = entry->buffer;
    barrier.offset = 0u;
    barrier.size = entry->byteSize;

    vkCmdPipelineBarrier(GetCurrentFrameContext().commandBuffer,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         BufferStages(state, m_device->MaxMeshTaskGroups() != 0),
                         0u,
                         0u, nullptr,
                         1u, &barrier,
                         0u, nullptr);
    entry->owningQueueFamily = dstFamily;
}

void VulkanCommandList::ReleaseQueueOwnership(TextureHandle texture, QueueType dstQueue, ResourceState state)
{
    auto* entry = m_resources->textures.Get(texture);
    if (!entry || entry->image == VK_NULL_HANDLE)
        return;

    const uint32_t srcFamily = m_device->GetQueueFamilyIndex(m_queueType);
    const uint32_t dstFamily = m_device->GetQueueFamilyIndex(dstQueue);
    if (srcFamily == dstFamily || entry->owningQueueFamily == dstFamily)
        return;
    if (entry->owningQueueFamily != VK_QUEUE_FAMILY_IGNORED && entry->owningQueueFamily != srcFamily)
        return;

    VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    barrier.oldLayout = m_device->GetAuthoritativeTextureLayout(*entry);
    barrier.newLayout = barrier.oldLayout;
    barrier.srcAccessMask = ToVkAccessFlags(state);
    barrier.dstAccessMask = 0u;
    barrier.srcQueueFamilyIndex = srcFamily;
    barrier.dstQueueFamilyIndex = dstFamily;
    barrier.image = entry->image;
    barrier.subresourceRange.aspectMask = AspectMaskForFormat(entry->format);
    barrier.subresourceRange.baseMipLevel = 0u;
    barrier.subresourceRange.levelCount = entry->mipLevels;
    barrier.subresourceRange.baseArrayLayer = 0u;
    barrier.subresourceRange.layerCount = entry->arraySize;

    vkCmdPipelineBarrier(GetCurrentFrameContext().commandBuffer,
                         ToVkPipelineStage(state),
                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                         0u,
                         0u, nullptr,
                         0u, nullptr,
                         1u, &barrier);
}

void VulkanCommandList::AcquireQueueOwnership(TextureHandle texture, QueueType srcQueue, ResourceState state)
{
    auto* entry = m_resources->textures.Get(texture);
    if (!entry || entry->image == VK_NULL_HANDLE)
        return;

    const uint32_t srcFamily = m_device->GetQueueFamilyIndex(srcQueue);
    const uint32_t dstFamily = m_device->GetQueueFamilyIndex(m_queueType);
    if (srcFamily == dstFamily)
    {
        entry->owningQueueFamily = dstFamily;
        return;
    }
    if (entry->owningQueueFamily == dstFamily)
        return;

    VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    barrier.oldLayout = m_device->GetAuthoritativeTextureLayout(*entry);
    barrier.newLayout = barrier.oldLayout;
    barrier.srcAccessMask = 0u;
    barrier.dstAccessMask = ToVkAccessFlags(state);
    barrier.srcQueueFamilyIndex = srcFamily;
    barrier.dstQueueFamilyIndex = dstFamily;
    barrier.image = entry->image;
    barrier.subresourceRange.aspectMask = AspectMaskForFormat(entry->format);
    barrier.subresourceRange.baseMipLevel = 0u;
    barrier.subresourceRange.levelCount = entry->mipLevels;
    barrier.subresourceRange.baseArrayLayer = 0u;
    barrier.subresourceRange.layerCount = entry->arraySize;

    vkCmdPipelineBarrier(GetCurrentFrameContext().commandBuffer,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         ToVkPipelineStage(state),
                         0u,
                         0u, nullptr,
                         0u, nullptr,
                         1u, &barrier);
    entry->owningQueueFamily = dstFamily;
}

void VulkanCommandList::ReleaseQueueOwnership(RenderTargetHandle rt, QueueType dstQueue, ResourceState state)
{
    auto* entry = m_resources->renderTargets.Get(rt);
    if (!entry)
        return;
    if (entry->colorHandle.IsValid())
        ReleaseQueueOwnership(entry->colorHandle, dstQueue, state == ResourceState::DepthRead || state == ResourceState::DepthWrite ? ResourceState::RenderTarget : state);
    if (entry->depthHandle.IsValid())
        ReleaseQueueOwnership(entry->depthHandle, dstQueue, state == ResourceState::RenderTarget ? ResourceState::DepthWrite : state);
}

void VulkanCommandList::AcquireQueueOwnership(RenderTargetHandle rt, QueueType srcQueue, ResourceState state)
{
    auto* entry = m_resources->renderTargets.Get(rt);
    if (!entry)
        return;
    if (entry->colorHandle.IsValid())
        AcquireQueueOwnership(entry->colorHandle, srcQueue, state == ResourceState::DepthRead || state == ResourceState::DepthWrite ? ResourceState::RenderTarget : state);
    if (entry->depthHandle.IsValid())
        AcquireQueueOwnership(entry->depthHandle, srcQueue, state == ResourceState::RenderTarget ? ResourceState::DepthWrite : state);
}

void VulkanCommandList::Submit(QueueType queue)
{
    Submit(CommandSubmissionDesc{queue, queue == QueueType::Graphics, queue == QueueType::Graphics});
}

void VulkanCommandList::Submit(const CommandSubmissionDesc& submission)
{
    const auto submitStart = std::chrono::steady_clock::now();
    m_lastSubmittedFenceValue = 0u;
    if (m_recording)
        End();
    if (m_device->IsDeviceLost())
        return;

    if (!m_device->CanSubmitQueueFrame(m_queueType, this))
    {
        Debug::LogError("VulkanCommandList: submit rejected because command-list lifecycle is not executable for queue %u",
                        static_cast<unsigned>(m_queueType));
        return;
    }

    auto& frame = GetCurrentFrameContext();
    auto* swapchain = m_device->GetActiveSwapchain();
    QueueType queueType = submission.queue;
    if (queueType != m_queueType)
    {
        Debug::LogWarning("VulkanCommandList: submission queue %u differs from command-list queue %u - using command-list queue", static_cast<unsigned>(queueType), static_cast<unsigned>(m_queueType));
        queueType = m_queueType;
    }

    const VkQueue submitQueue = m_device->GetQueueHandle(queueType);
    if (submitQueue == VK_NULL_HANDLE)
    {
        Debug::LogError("VulkanCommandList: no native queue available for queue type %u", static_cast<unsigned>(queueType));
        return;
    }
    const VkPipelineStageFlags waitStage = queueType == QueueType::Compute
        ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
        : (queueType == QueueType::Transfer ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.commandBufferCount = 1u;
    VkCommandBuffer commands[] = { frame.commandBuffer, VK_NULL_HANDLE };
    submit.pCommandBuffers = commands;

    std::vector<VkSemaphore> waitSemaphores;
    std::vector<VkPipelineStageFlags> waitStages;
    std::vector<VkSemaphore> signalSemaphores;

    for (uint32_t producerSubmissionId : submission.waitSubmissionIds)
    {
        const VkSemaphore semaphore = m_device->FindSubmissionSignalSemaphore(producerSubmissionId);
        if (semaphore == VK_NULL_HANDLE)
            continue;
        waitSemaphores.push_back(semaphore);
        waitStages.push_back(waitStage);
    }

    const auto sync = SwapchainSyncForSubmission(submission.waitForSwapchainAcquire,
                                                 submission.signalSwapchainReady,
                                                 swapchain && swapchain->HasDeferredAcquire());
    const bool useSwapchainSync = queueType == QueueType::Graphics && swapchain && (sync.waitForImage || sync.signalPresent);
    uint32_t copySpan = VulkanGpuTimeline::kNoSpan;
    if (useSwapchainSync && sync.copyToImage)
    {
        // The slot fence covers both commands and the wait on its acquire semaphore.
        commands[1] = swapchain->PrepareDeferredCopy(copySpan);
        if (commands[1])
            submit.commandBufferCount = 2u;
    }
    if (useSwapchainSync && swapchain->HasAcquiredImage())
    {
        const VkSemaphore acquireSemaphore = swapchain->GetImageAvailableSemaphore();
        if (sync.waitForImage && acquireSemaphore != VK_NULL_HANDLE)
        {
            waitSemaphores.push_back(acquireSemaphore);
            waitStages.push_back(commands[1] ? VK_PIPELINE_STAGE_TRANSFER_BIT : waitStage);
        }
        if (sync.signalPresent)
        {
            const VkSemaphore renderFinished = swapchain->GetRenderFinishedSemaphore();
            if (renderFinished != VK_NULL_HANDLE)
                signalSemaphores.push_back(renderFinished);
        }
    }

    if (submission.exportsQueueSignal)
    {
        const VkSemaphore queueSignalSemaphore = m_device->CreateSubmissionSignalSemaphore(submission.submissionId, queueType);
        if (queueSignalSemaphore != VK_NULL_HANDLE)
            signalSemaphores.push_back(queueSignalSemaphore);
    }

    // Use a second queue of the same family. The previous graphics work
    // releases the buffers, then graphics can start its raster stages while
    // initialization runs. The frame fence covers both command buffers.
    VkCommandBuffer fallback[] = { frame.early, commands[0], commands[1] };
    if (frame.earlyRecorded)
    {
        VkSubmitInfo release{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        release.signalSemaphoreCount = 1;
        release.pSignalSemaphores = &frame.priorGraphics;
        const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        VkSubmitInfo init{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        init.waitSemaphoreCount = init.signalSemaphoreCount = init.commandBufferCount = 1;
        init.pWaitSemaphores = &frame.priorGraphics;
        init.pWaitDstStageMask = &stage;
        init.pCommandBuffers = &frame.early;
        init.pSignalSemaphores = &frame.initialized;
        const auto released = m_device->TrackResult(vkQueueSubmit(submitQueue, 1, &release, VK_NULL_HANDLE));
        if (released != VK_SUCCESS) {
            Debug::LogError("VulkanCommandList: early release failed (%d)", int(released));
            return;
        }
        const auto result = m_device->TrackResult(vkQueueSubmit(m_device->EarlyComputeQueue(), 1, &init, VK_NULL_HANDLE));
        if (result != VK_SUCCESS)
        {
            Debug::LogWarning("VulkanCommandList: using inline initialization (%d)", int(result));
            submit.pCommandBuffers = fallback;
            ++submit.commandBufferCount;
        }
        else
        {
            static const bool logged = [] { Debug::Log("Vulkan: early compute submitted on queue 1"); return true; }();
            (void)logged;
            m_device->GetTimeline().Event("earlyComputeSubmit");
        }
        waitSemaphores.push_back(result == VK_SUCCESS ? frame.initialized : frame.priorGraphics);
        waitStages.push_back(stage);
    }

    if (!waitSemaphores.empty())
    {
        submit.waitSemaphoreCount = static_cast<uint32_t>(waitSemaphores.size());
        submit.pWaitSemaphores = waitSemaphores.data();
        submit.pWaitDstStageMask = waitStages.data();
    }
    if (!signalSemaphores.empty())
    {
        submit.signalSemaphoreCount = static_cast<uint32_t>(signalSemaphores.size());
        submit.pSignalSemaphores = signalSemaphores.data();
    }

    // Heavy load: let the GPU finish the previous frame before this one is queued.
    // The driver (windowed) frees shown swapchain images only once the GPU runs
    // dry; never running dry, it ran out of images every few frames and the acquire
    // waited for the whole queue (stress scene: 55 ms GPU gaps every fifth frame).
    // Recording still overlaps the GPU; the queue is only empty for the wake-up.
    if (useSwapchainSync && sync.waitForImage && swapchain->DrainsBeforeSubmit() && swapchain->m_lastFrameSubmitFence != 0u)
    {
        m_device->GetTimeline().Event("drainWaitBegin");
        m_device->WaitForFenceValue(swapchain->m_lastFrameSubmitFence);
        m_device->GetTimeline().Event("drainWaitEnd");
    }

    const VkFence submitFence = m_device->GetCurrentFrameFence(queueType);
    if (submitFence != VK_NULL_HANDLE)
        vkResetFences(m_device->GetVkDevice(), 1u, &submitFence);

    if (m_device->IsDeviceLost())
        return;
    const VkResult result = m_device->TrackResult(vkQueueSubmit(submitQueue, 1u, &submit, submitFence));
    if (result != VK_SUCCESS)
    {
        if (m_device)
        {
            const auto submitEnd = std::chrono::steady_clock::now();
            m_device->AddBackendQueueSubmitTime(
                std::chrono::duration<float, std::milli>(submitEnd - submitStart).count());
        }
        if (frame.earlyRecorded && !m_device->IsDeviceLost())
        {
            vkDeviceWaitIdle(m_device->GetVkDevice());
            vkDestroySemaphore(m_device->GetVkDevice(), frame.initialized, nullptr);
            vkDestroySemaphore(m_device->GetVkDevice(), frame.priorGraphics, nullptr);
            frame.initialized = frame.priorGraphics = VK_NULL_HANDLE;
        }
        Debug::LogError("VulkanCommandList: vkQueueSubmit failed (%d)", static_cast<int>(result));
        return;
    }

    if (m_timelineSpan != VulkanGpuTimeline::kNoSpan)
        m_device->GetTimeline().MarkSubmit(m_timelineSpan);
    else    // no GPU timestamps here (transfer queue): at least the CPU mark
        m_device->GetTimeline().Event(queueType == QueueType::Transfer ? "transferSubmit" : "untimedSubmit");
    if (copySpan != VulkanGpuTimeline::kNoSpan)
        m_device->GetTimeline().MarkSubmit(copySpan);
    m_timelineSpan = VulkanGpuTimeline::kNoSpan;
    const uint64_t submittedFenceValue = m_device->AllocateSubmittedFenceValue(queueType);
    m_lastSubmittedFenceValue = submittedFenceValue;
    StampSubmittedUsage(submittedFenceValue);
    GetCurrentFrameContext().descriptorArena.lastSubmittedFenceValue = submittedFenceValue;
    for (RetiredDescriptorSet& retired : m_retiredDescriptorSets)
        if (retired.retireAfterFence == 0u)
            retired.retireAfterFence = submittedFenceValue;
    m_device->MarkCurrentFrameSubmitted(queueType, submittedFenceValue);
    if (useSwapchainSync)
        swapchain->m_lastFrameSubmitFence = submittedFenceValue;
    m_device->AddSubmittedDrawCalls(m_draws);
    m_draws = 0u;
    if (useSwapchainSync && swapchain->HasAcquiredImage())
        swapchain->NotifyCurrentImageSubmitted(submittedFenceValue);
    if (m_device)
    {
        const auto submitEnd = std::chrono::steady_clock::now();
        m_device->AddBackendQueueSubmitTime(
            std::chrono::duration<float, std::milli>(submitEnd - submitStart).count());
    }
}

} // namespace engine::renderer::vulkan
