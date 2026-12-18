#pragma once
#include "assets/MeshletTypes.hpp"
#include "addons/hiz/HiZ.hpp"
#include "renderer/RendererTypes.hpp"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace engine::renderer::addons::forward {

// Meshlet culling, the second stage of the GPU occlusion culling (GpuOcclusion.hpp,
// shaders/meshlet_cull.hlsl). CPU side: what the shader gets and the CPU reference
// of its test. Matrices as FrameConstants and PerObjectConstants: float[16] with
// element (row r, column c) at c * 4 + r, applied as mul(M, p) in the shaders.

// Per job, the input of the shader (StructuredBuffer<MeshletJob>), 128 bytes. All
// jobs of a view run in one dispatch: thread firstThread + i tests meshlet i of
// the job; meshletFirst, vertexFirst and triangleByteOffset locate the submesh's
// data in the meshlet pool (GpuResourceRuntime::MeshletPoolBuffers).
struct alignas(16) MeshletCullJob
{
    uint32_t itemIndex;            // record of the item in each region
    uint32_t firstIndex;           // range in index buffer A and B
    uint32_t capacity;             // indices of the range (all triangles * 3)
    uint32_t meshletCount;
    uint32_t firstThread;          // sum of the meshlets of the jobs before
    uint32_t meshletFirst;
    uint32_t vertexFirst;
    uint32_t triangleByteOffset;
    uint32_t flags;                // kMeshletJobCone
    uint32_t pad[3];
    float world[3][4];             // rows 0..2 of the world matrix
    float cameraLocal[4];          // cone test in object space: camera (w 1) or ray direction (w 0)
    float scale[4];                // x: bound of the largest stretch of world (radius scale)
};
static_assert(sizeof(MeshletCullJob) == 128u);
// Offsets as in shaders/meshlet_cull.hlsl (float4 / uint4 members, std430 = HLSL).
static_assert(offsetof(MeshletCullJob, firstThread) == 16u);
static_assert(offsetof(MeshletCullJob, flags) == 32u);
static_assert(offsetof(MeshletCullJob, world) == 48u);
static_assert(offsetof(MeshletCullJob, cameraLocal) == 96u);
static_assert(offsetof(MeshletCullJob, scale) == 112u);

// cbuffer MeshletView (b3).
struct alignas(16) MeshletCullViewConstants
{
    float viewProj[16];
    float planes[6][4];
    float cameraPosition[4];
    uint32_t counts[4];      // jobs, items, flags, threads (meshlets of all jobs)
    float depthSize[4];
    hiz::HiZLayoutConstants layout;
};
static_assert(sizeof(MeshletCullViewConstants) % 16u == 0u);

inline constexpr uint32_t kMeshletViewStats = 1u;
// Culling frozen (GpuDrawSettings::occlusionFreeze): the planes and the cone
// camera are those of the frozen frame, no Hi-Z test (the pyramid is this
// frame's, it does not fit the frozen camera).
inline constexpr uint32_t kMeshletViewNoHiZ = 2u;
inline constexpr uint32_t kMeshletJobCone = 1u;
// Threads of one dispatch at most (65535 groups of 64).
inline constexpr uint32_t kMeshletMaxThreads = 65535u * 64u;

// The six planes of the clip volume of viewProj (x, y in [-w, w], z in [0, w]),
// normalized, inside: dot(n, p) + d >= 0. A degenerate plane (infinite far plane)
// becomes (0, 0, 0, 1) and culls nothing.
void MeshletFrustumPlanes(const float viewProj[16], float planes[6][4]) noexcept;

// Upper bound of the largest stretch of the upper 3x3 of world (radius scale):
// the axis length for rotation with any axis scale, also safe with shear.
[[nodiscard]] float MeshletMaxAxisScale(const float world[16]) noexcept;

// Whether the cone test may cull meshlets of an object: only front faces
// counter-clockwise with back faces culled (the meshoptimizer convention in the
// right-handed space of the engine), solid fill, and a world matrix that does not
// mirror (negative determinant) and is invertible. The test runs in object space
// (MeshletLocalCamera), where whether a face points away from the camera is the
// same as in world space for any such matrix, also with non-uniform scale or shear.
[[nodiscard]] bool MeshletConeAllowed(const float world[16], const RasterizerState& rasterizer) noexcept;

// How the rays of a view run: from one camera position (perspective) or parallel
// (orthographic, along direction). Unknown: neither can be read from viewProj
// and forward; the cone test is then off for the view.
enum class MeshletProjection : uint8_t { Perspective, Orthographic, Unknown };
[[nodiscard]] MeshletProjection MeshletClassifyProjection(const float viewProj[16], const float forward[3],
                                                          float direction[3]) noexcept;

enum class MeshletCullResult : uint8_t { Visible, Empty, Frustum, Cone, Occluded };

// CPU reference of the test of shaders/meshlet_cull.hlsl. pyramid null: phase 1
// (no Hi-Z test), else phase 2 against it.
struct MeshletCullView
{
    const float* viewProj = nullptr;
    float planes[6][4]{};
    float cameraPosition[3]{};
    MeshletProjection projection = MeshletProjection::Perspective;
    float viewDirection[3]{};   // orthographic: direction of the rays
    const hiz::HiZLayout* layout = nullptr;
    const std::vector<hiz::HiZTexel>* pyramid = nullptr;
    float depthWidth = 0.0f;
    float depthHeight = 0.0f;
};
// The camera of view in the object space of world: the position (out w 1) or for
// an orthographic view the ray direction (out w 0). False when the cone test is
// not possible (world not invertible, projection unknown).
[[nodiscard]] bool MeshletLocalCamera(const float world[16], const MeshletCullView& view, float out[4]) noexcept;

// Fills world rows, radius scale, cone camera and flags of a job (cone only when
// allowed and MeshletLocalCamera succeeds); returns whether the cone test is on.
bool MeshletJobSetObject(MeshletCullJob& job, const float world[16], bool coneAllowed,
                         const MeshletCullView& coneView) noexcept;

[[nodiscard]] MeshletCullResult MeshletCullCpu(const assets::Meshlet& meshlet, const assets::MeshletBounds& bounds,
                                               const float world[16], float maxScale, bool coneAllowed,
                                               const MeshletCullView& view);

// Ranges of the index buffers for the candidates of a frame: capacity per
// candidate (its triangles * 3, 0 = not a candidate) laid out one after the other
// as long as the total stays within budget indices and, with threads (meshlets per
// candidate), the threads of all placed ones within maxThreads (one dispatch). A
// candidate that does not fit gets kMeshletNoRange and draws as before; later
// smaller ones may still fit.
inline constexpr uint32_t kMeshletNoRange = ~0u;
struct MeshletRangePlan
{
    std::vector<uint32_t> firstIndex;   // per candidate, kMeshletNoRange = none
    uint64_t totalIndices = 0u;
    uint64_t totalThreads = 0u;
    uint32_t placed = 0u;
    uint32_t overBudget = 0u;
};
[[nodiscard]] MeshletRangePlan PlanMeshletRanges(const std::vector<uint32_t>& capacities, uint64_t budget,
                                                 const std::vector<uint32_t>* threads = nullptr,
                                                 uint64_t maxThreads = kMeshletMaxThreads);

} // namespace engine::renderer::addons::forward
