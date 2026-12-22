#pragma once
// =============================================================================
// KROM Engine - collision/WideBvh.hpp
//
// 4-wide form of the binary BVHs (MeshBvh, the TLAS of SceneBvh) for GPU ray
// traversal (surface cache GI, shaders/scene_bvh_trace.hlsl). The binary
// trees stay the source: they are built and refitted as before, and this form
// is derived from them when they changed (SceneBvh::WideTlasNodes() and
// friends). One node holds the boxes of up to four children, so a ray loads
// one node instead of two for each step and the tree is about half as deep.
//
// Collapse: an inner node takes its two children and keeps replacing the inner
// child with the largest surface area by that child's two children until it
// has four (or only leaves are left).
//
// Depth bound: the traversal (one stack for TLAS and BLAS, nearest child on
// top) holds at most 3 entries per wide level above the current node plus the
// current node's four children, so a TLAS of depth T and a BLAS of depth B need
// 3 * (T + B) + 1 entries. The build keeps every tree within its limit
// (kBvh4MaxTlasDepth, kBvh4MaxBlasDepth): where the collapse would be too deep
// it opens the deep child first, and where that is not enough it packs the
// subtree's leaves into a balanced 4-ary tree; a BLAS with more leaves than
// 4^limit also merges neighbouring triangle ranges into bigger leaves. So the
// stack never overflows and no hit is lost, for any input tree. A TLAS leaf is
// exactly one instance and is never merged: a TLAS stays within its limit up
// to 4^kBvh4MaxTlasDepth (about a million) instances.
//
// Child slots: count 0 = inner node (child = node index, local to the tree);
// count > 0 = leaf with the binary leaf's range (child = first triangle, or the
// instance in a TLAS); child kBvh4EmptyChild = unused slot (box all zero).
//
// WideBvhTraceClosest / WideBvhTraceAny are the CPU reference of the HLSL
// traversal (same order, stack and overflow rule); the tests compare them with
// the binary traversal and with the GPU. The overflow rule (drop the farthest,
// count it) only guards trees that were not built here.
// =============================================================================
#include "collision/MeshBvh.hpp"
#include "core/Math.hpp"
#include <cstdint>
#include <vector>

namespace engine::collision {

struct GpuBvhInstance;

inline constexpr uint32_t kBvh4EmptyChild = 0xFFFFFFFFu;
// Stack entry of a leaf slot: (node << 2 | slot) | kBvh4LeafRef.
inline constexpr uint32_t kBvh4LeafRef = 0x80000000u;
// Fixed traversal stack depth, shared with the HLSL version (KROM_BVH4_STACK_SIZE).
inline constexpr uint32_t kBvh4TraversalStackSize = 64u;
// Build limits of the wide depth (levels of wide nodes, root = 1); together they
// fit the stack (see the depth bound above).
inline constexpr uint32_t kBvh4MaxTlasDepth = 10u;
inline constexpr uint32_t kBvh4MaxBlasDepth = 11u;
static_assert(3u * (kBvh4MaxTlasDepth + kBvh4MaxBlasDepth) + 1u <= kBvh4TraversalStackSize,
              "wide BVH depth limits must fit the traversal stack");

// GPU layout: 8 x 16 bytes, the boxes of the four children as structure of arrays.
struct Bvh4Node
{
    float    minX[4] = {}, minY[4] = {}, minZ[4] = {};
    float    maxX[4] = {}, maxY[4] = {}, maxZ[4] = {};
    uint32_t child[4] = { kBvh4EmptyChild, kBvh4EmptyChild, kBvh4EmptyChild, kBvh4EmptyChild };
    uint32_t count[4] = {};
};
static_assert(sizeof(Bvh4Node) == 128u, "Bvh4Node must stay 128 bytes (GPU layout)");

struct WideBvhBuildOptions
{
    uint32_t maxDepth = kBvh4MaxBlasDepth;
    // Leaves are ranges of consecutive primitives (BLAS) and may be merged to
    // stay within maxDepth. false for a TLAS (one instance per leaf).
    bool     mergeLeafRanges = true;
};
inline constexpr WideBvhBuildOptions kWideBlasOptions{ kBvh4MaxBlasDepth, true };
inline constexpr WideBvhBuildOptions kWideTlasOptions{ kBvh4MaxTlasDepth, false };

struct WideBvhBuildResult
{
    uint32_t nodes = 0u;   // nodes appended
    uint32_t depth = 0u;   // wide levels (<= maxDepth unless a TLAS has > 4^maxDepth leaves)
};

// Appends the 4-wide form of the binary tree nodes[0..nodeCount) (root at 0) to
// out, at most options.maxDepth levels deep. nodes = 0 for an empty tree; child
// indices are relative to the first appended node. A tree whose root is a leaf
// gets one node with that leaf in slot 0.
WideBvhBuildResult AppendWideBvh(const BvhNode* nodes, size_t nodeCount, std::vector<Bvh4Node>& out,
                                 const WideBvhBuildOptions& options);
inline WideBvhBuildResult AppendWideBvh(const std::vector<BvhNode>& nodes, std::vector<Bvh4Node>& out,
                                        const WideBvhBuildOptions& options)
{
    return AppendWideBvh(nodes.data(), nodes.size(), out, options);
}

// Union of the used child boxes of a node (the bounds of its subtree).
[[nodiscard]] AABB WideBvhNodeBounds(const Bvh4Node& node) noexcept;

struct WideBvhHit
{
    float    t = 0.f;
    float    u = 0.f;
    float    v = 0.f;
    uint32_t instance = 0u;   // index into the instance table
    uint32_t triangle = 0u;   // packed index into the triangle pool
};

// Two-level traversal over wide nodes. instances carry blasNodeOffset into
// blasNodes (wide) and blasTriangleOffset into triangles, as uploaded to the GPU.
// With alpha, hits an alpha-tested material cuts away do not count.
bool WideBvhTraceClosest(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                         const BvhTriangle* triangles, const GpuBvhInstance* instances,
                         const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                         WideBvhHit& outHit, BvhTraversalStats* stats = nullptr, const BvhAlphaContext* alpha = nullptr);
bool WideBvhTraceAny(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                     const BvhTriangle* triangles, const GpuBvhInstance* instances,
                     const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                     BvhTraversalStats* stats = nullptr, const BvhAlphaContext* alpha = nullptr);
// Is instance `target` the first hit of the ray? As WideBvhTraceClosest and a look at the
// instance, but the search ends at the box of the target and at the first hit in front of it.
bool WideBvhTraceReaches(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                         const BvhTriangle* triangles, const GpuBvhInstance* instances,
                         const math::Vec3& origin, const math::Vec3& direction, uint32_t target,
                         BvhTraversalStats* stats = nullptr, const BvhAlphaContext* alpha = nullptr);

// Shadow queries skip non-casters and respect the material's sidedness.
bool WideBvhTraceShadowClosest(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                         const BvhTriangle* triangles, const GpuBvhInstance* instances,
                         const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                         WideBvhHit& outHit, BvhTraversalStats* stats = nullptr, const BvhAlphaContext* alpha = nullptr);
bool WideBvhTraceShadow(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                     const BvhTriangle* triangles, const GpuBvhInstance* instances,
                     const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                     BvhTraversalStats* stats = nullptr, const BvhAlphaContext* alpha = nullptr);
// Any hit on a caster, front or back (TraceShadowBothFaces: point and spot lights).
bool WideBvhTraceShadowBothFaces(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                     const BvhTriangle* triangles, const GpuBvhInstance* instances,
                     const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                     BvhTraversalStats* stats = nullptr, const BvhAlphaContext* alpha = nullptr);
// Contact shadows: casters only, but both faces count, so the hit is where the
// ray enters the occluder (TraceContactClosest in shaders/scene_bvh_trace.hlsl).
bool WideBvhTraceContactClosest(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                                const BvhTriangle* triangles, const GpuBvhInstance* instances,
                                const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                                WideBvhHit& outHit, BvhTraversalStats* stats = nullptr, const BvhAlphaContext* alpha = nullptr);

} // namespace engine::collision
