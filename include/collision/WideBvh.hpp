#pragma once
// =============================================================================
// KROM Engine - collision/WideBvh.hpp
//
// 4-wide form of the binary BVHs (MeshBvh, the TLAS of SceneBvh) for GPU ray
// traversal (surface cache GI, shaders/surface_cache_trace.hlsl). The binary
// trees stay the source: they are built and refitted as before, and this form
// is derived from them when they changed (SceneBvh::WideTlasNodes() and
// friends). One node holds the boxes of up to four children, so a ray loads
// one node instead of two for each step and the tree is about half as deep.
//
// Collapse: an inner node takes its two children and keeps replacing the inner
// child with the largest surface area by that child's two children until it
// has four (or only leaves are left).
//
// Child slots: count 0 = inner node (child = node index, local to the tree);
// count > 0 = leaf with the binary leaf's range (child = first triangle, or the
// instance in a TLAS); child kBvh4EmptyChild = unused slot (box all zero).
//
// WideBvhTraceClosest / WideBvhTraceAny are the CPU reference of the HLSL
// traversal (same order, stack and overflow rule); the tests compare them with
// the binary traversal and with the GPU.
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
inline constexpr uint32_t kBvh4TraversalStackSize = 48u;

// GPU layout: 8 x 16 bytes, the boxes of the four children as structure of arrays.
struct Bvh4Node
{
    float    minX[4] = {}, minY[4] = {}, minZ[4] = {};
    float    maxX[4] = {}, maxY[4] = {}, maxZ[4] = {};
    uint32_t child[4] = { kBvh4EmptyChild, kBvh4EmptyChild, kBvh4EmptyChild, kBvh4EmptyChild };
    uint32_t count[4] = {};
};
static_assert(sizeof(Bvh4Node) == 128u, "Bvh4Node must stay 128 bytes (GPU layout)");

// Appends the 4-wide form of the binary tree nodes[0..nodeCount) (root at 0) to
// out. Returns the number of nodes appended (0 for an empty tree); child
// indices are relative to the first appended node. A tree whose root is a leaf
// gets one node with that leaf in slot 0.
uint32_t AppendWideBvh(const BvhNode* nodes, size_t nodeCount, std::vector<Bvh4Node>& out);
inline uint32_t AppendWideBvh(const std::vector<BvhNode>& nodes, std::vector<Bvh4Node>& out)
{
    return AppendWideBvh(nodes.data(), nodes.size(), out);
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
bool WideBvhTraceClosest(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                         const BvhTriangle* triangles, const GpuBvhInstance* instances,
                         const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                         WideBvhHit& outHit, BvhTraversalStats* stats = nullptr);
bool WideBvhTraceAny(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                     const BvhTriangle* triangles, const GpuBvhInstance* instances,
                     const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                     BvhTraversalStats* stats = nullptr);

} // namespace engine::collision
