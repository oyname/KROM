#pragma once
#include "assets/MeshletTypes.hpp"
#include "addons/hiz/HiZ.hpp"
#include "renderer/RendererTypes.hpp"
#include <cstdint>
#include <vector>

namespace engine::renderer::addons::forward {

// Meshlet culling, the second stage of the GPU occlusion culling (GpuOcclusion.hpp,
// shaders/meshlet_cull.hlsl). CPU side: what the shader gets and the CPU reference
// of its test. Matrices as FrameConstants and PerObjectConstants: float[16] with
// element (row r, column c) at c * 4 + r, applied as mul(M, p) in the shaders.

// Per job, the input of the shader (MeshletJob), 16 bytes.
struct MeshletCullJob
{
    uint32_t itemIndex;
    uint32_t firstIndex;
    uint32_t capacity;
    uint32_t meshletCount;
};
static_assert(sizeof(MeshletCullJob) == 16u);

// cbuffer MeshletView (b3).
struct alignas(16) MeshletCullViewConstants
{
    float viewProj[16];
    float planes[6][4];
    float cameraPosition[4];
    uint32_t counts[4];      // jobs, items, flags, unused
    float depthSize[4];
    hiz::HiZLayoutConstants layout;
};
static_assert(sizeof(MeshletCullViewConstants) % 16u == 0u);

// cbuffer MeshletObject (b2), one 256-byte record per job (constant buffer ranges).
struct alignas(16) MeshletCullObjectConstants
{
    float world[16];
    uint32_t object[4];      // meshlets, job, flags, unused
    float scale[4];          // largest axis scale
};
static_assert(sizeof(MeshletCullObjectConstants) <= kConstantBufferAlignment);

inline constexpr uint32_t kMeshletViewStats = 1u;
inline constexpr uint32_t kMeshletObjectCone = 1u;

// The six planes of the clip volume of viewProj (x, y in [-w, w], z in [0, w]),
// normalized, inside: dot(n, p) + d >= 0. A degenerate plane (infinite far plane)
// becomes (0, 0, 0, 1) and culls nothing.
void MeshletFrustumPlanes(const float viewProj[16], float planes[6][4]) noexcept;

// Length of the longest of the three axes of the upper 3x3 of world (radius scale).
[[nodiscard]] float MeshletMaxAxisScale(const float world[16]) noexcept;

// Whether the cone test may cull meshlets of an object: only front faces
// counter-clockwise with back faces culled (the meshoptimizer convention in the
// right-handed space of the engine), solid fill, and a world matrix that neither
// mirrors (negative determinant) nor scales the axes differently (the cone would
// not stay a cone).
[[nodiscard]] bool MeshletConeAllowed(const float world[16], const RasterizerState& rasterizer) noexcept;

enum class MeshletCullResult : uint8_t { Visible, Empty, Frustum, Cone, Occluded };

// CPU reference of the test of shaders/meshlet_cull.hlsl. pyramid null: phase 1
// (no Hi-Z test), else phase 2 against it.
struct MeshletCullView
{
    const float* viewProj = nullptr;
    float planes[6][4]{};
    float cameraPosition[3]{};
    const hiz::HiZLayout* layout = nullptr;
    const std::vector<hiz::HiZTexel>* pyramid = nullptr;
    float depthWidth = 0.0f;
    float depthHeight = 0.0f;
};
[[nodiscard]] MeshletCullResult MeshletCullCpu(const assets::Meshlet& meshlet, const assets::MeshletBounds& bounds,
                                               const float world[16], float maxScale, bool coneAllowed,
                                               const MeshletCullView& view);

// Ranges of the index buffers for the candidates of a frame: capacity per
// candidate (its triangles * 3, 0 = not a candidate) laid out one after the other
// as long as the total stays within budget indices. A candidate that does not fit
// gets kMeshletNoRange and draws as before; later smaller ones may still fit.
inline constexpr uint32_t kMeshletNoRange = ~0u;
struct MeshletRangePlan
{
    std::vector<uint32_t> firstIndex;   // per candidate, kMeshletNoRange = none
    uint64_t totalIndices = 0u;
    uint32_t placed = 0u;
    uint32_t overBudget = 0u;
};
[[nodiscard]] MeshletRangePlan PlanMeshletRanges(const std::vector<uint32_t>& capacities, uint64_t budget);

} // namespace engine::renderer::addons::forward
