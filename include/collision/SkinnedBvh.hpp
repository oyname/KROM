#pragma once
// =============================================================================
// KROM Engine - collision/SkinnedBvh.hpp
//
// A skinned mesh in the scene BVH. Its BLAS is built once in the bind pose;
// every instance owns a copy whose triangles and node boxes follow the pose.
// The GPU does that each frame (shaders/scene_bvh_skin.hlsl):
//   1. skin:  every BLAS triangle from its bind pose vertices and the palette
//   2. refit: the boxes of the wide nodes (collision/WideBvh.hpp), one dispatch
//             per level, deepest first
// The tree itself stays that of the bind pose. SkinTriangles / RefitWideNodes
// are the CPU reference; keep both in step.
//
// The TLAS is built on the CPU, so it needs the box of the pose before the GPU
// has skinned anything: PosedBounds() gives a box that surely holds it. A
// skinned vertex is a weighted mean of its bones' transforms, so it lies within
// the union of the boxes each bone moves.
// =============================================================================
#include "collision/MeshBvh.hpp"
#include "collision/WideBvh.hpp"
#include "core/Math.hpp"
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace engine::collision {

// GPU layouts (16-byte rows).
struct GpuSkinVertex
{
    float    position[3] = {};   // bind pose
    uint32_t _pad = 0u;
    uint32_t bones[4] = {};
    float    weights[4] = {};
};
static_assert(sizeof(GpuSkinVertex) == 48u, "GpuSkinVertex must stay 48 bytes (GPU layout)");

struct GpuSkinTriangle
{
    uint32_t vertices[3] = {};
    uint32_t primitive = 0u;     // BvhTriangle::primitive
};
static_assert(sizeof(GpuSkinTriangle) == 16u, "GpuSkinTriangle must stay 16 bytes (GPU layout)");

// Rows 0..2 of an affine matrix (column vectors).
struct GpuBoneMatrix
{
    float rows[12] = {};
};
static_assert(sizeof(GpuBoneMatrix) == 48u, "GpuBoneMatrix must stay 48 bytes (GPU layout)");

// One thread group of the skinning kernel: up to kSkinGroupTriangles triangles.
inline constexpr uint32_t kSkinGroupTriangles = 64u;
struct GpuSkinJob
{
    uint32_t firstTarget = 0u;     // into the packed BLAS triangles
    uint32_t firstTriangle = 0u;   // into the skin triangles
    uint32_t count = 0u;
    uint32_t firstVertex = 0u;     // into the skin vertices
    uint32_t firstBone = 0u;       // into the palette
    uint32_t boneCount = 0u;
    uint32_t _pad[2] = {};
};
static_assert(sizeof(GpuSkinJob) == 32u, "GpuSkinJob must stay 32 bytes (GPU layout)");

struct GpuRefitJob
{
    uint32_t node = 0u;            // into the packed wide BLAS nodes
    uint32_t nodeOffset = 0u;      // of its BLAS
    uint32_t triangleOffset = 0u;
    uint32_t _pad = 0u;
};
static_assert(sizeof(GpuRefitJob) == 16u, "GpuRefitJob must stay 16 bytes (GPU layout)");

// What skinning needs of one submesh, in the order of its BLAS. Shared by all
// instances of the mesh.
struct SkinnedBvhSource
{
    std::vector<GpuSkinVertex>   vertices;
    std::vector<GpuSkinTriangle> triangles;
    std::vector<AABB>            boneBounds;   // bind pose box of what a bone moves; min > max: nothing
    AABB     bindBounds{};
    uint32_t bonesNeeded = 0u;                 // highest bone index + 1
    float    minWeightSum = 1.f;
    float    maxWeightSum = 1.f;
};

// Null when the submesh has no (complete) skinning data or does not fit the BVH.
[[nodiscard]] std::shared_ptr<const SkinnedBvhSource> MakeSkinnedBvhSource(
    const MeshBvh& bvh, const std::vector<float>& positions, const std::vector<uint32_t>& indices,
    const std::vector<float>& boneWeights, const std::vector<uint32_t>& boneIndices);

// Box (object space) that holds the posed mesh.
[[nodiscard]] AABB PosedBounds(const SkinnedBvhSource& source, std::span<const GpuBoneMatrix> bones) noexcept;

[[nodiscard]] GpuBoneMatrix MakeBoneMatrix(const math::Mat4& matrix) noexcept;

// The jobs that skin one instance, appended.
void AppendSkinJobs(uint32_t firstTarget, uint32_t firstTriangle, uint32_t triangleCount, uint32_t firstVertex,
                    uint32_t firstBone, uint32_t boneCount, std::vector<GpuSkinJob>& out);
// The inner nodes of the wide BLAS at nodeOffset, appended to the list of their
// depth (levels[0]: roots). Refit from the last level to the first.
void AppendRefitJobs(const std::vector<Bvh4Node>& nodes, uint32_t nodeOffset, uint32_t triangleOffset,
                     std::vector<std::vector<GpuRefitJob>>& levels);

// CPU reference of the kernels.
void SkinTriangles(const GpuSkinJob& job, const GpuSkinVertex* vertices, const GpuSkinTriangle* triangles,
                   const GpuBoneMatrix* bones, BvhTriangle* target) noexcept;
void RefitWideNode(const GpuRefitJob& job, const BvhTriangle* triangles, Bvh4Node* nodes) noexcept;

} // namespace engine::collision
