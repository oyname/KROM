#pragma once

#include <algorithm>
#include <cstdint>

namespace engine::renderer::vulkan {

// Kept independent of the Vulkan loader so reduced configurations can test
// the selection rules. Geometry and payload match shaders/meshlet_draw.hlsl.
template<class Limits>
uint32_t MeshTaskGroupLimit(bool task, bool mesh, const Limits& p) noexcept
{
    constexpr uint32_t lanes = 32u;
    constexpr uint32_t payload = (2u + lanes) * 4u;
    // Conservative: reserve one 16-byte vector for each of the eight PBR
    // outputs, and one for the triangle indices, including granularity padding.
    const auto padded = [](uint32_t count, uint32_t granularity) {
        const uint64_t g = std::max(1u, granularity);
        return (count + g - 1u) / g * g;
    };
    const uint64_t output = padded(64u, p.meshOutputPerVertexGranularity) * 128u +
                            padded(124u, p.meshOutputPerPrimitiveGranularity) * 16u;
    if (!task || !mesh || p.maxMeshOutputVertices < 64u || p.maxMeshOutputPrimitives < 124u ||
        p.maxMeshOutputComponents < 32u || p.maxMeshOutputMemorySize < output ||
        p.maxMeshPayloadAndOutputMemorySize < output + payload ||
        p.maxTaskWorkGroupSize[0] < lanes || p.maxTaskWorkGroupInvocations < lanes ||
        p.maxMeshWorkGroupSize[0] < lanes || p.maxMeshWorkGroupInvocations < lanes ||
        p.maxMeshWorkGroupCount[0] < lanes || p.maxMeshWorkGroupTotalCount < lanes ||
        p.maxTaskPayloadSize < payload || p.maxTaskSharedMemorySize < 4u ||
        p.maxTaskPayloadAndSharedMemorySize < payload + 4u || p.maxMeshPayloadAndSharedMemorySize < payload)
        return 0u;
    return std::min(p.maxTaskWorkGroupCount[0], p.maxTaskWorkGroupTotalCount);
}

} // namespace engine::renderer::vulkan
