#include "collision/WideBvh.hpp"
#include "collision/SceneBvh.hpp"

#include <algorithm>

namespace engine::collision {

namespace {

float HalfArea(const BvhNode& n) noexcept
{
    const float dx = n.max[0] - n.min[0], dy = n.max[1] - n.min[1], dz = n.max[2] - n.min[2];
    return dx * dy + dy * dz + dz * dx;
}

// Builds the wide node for binary node `bin`; returns its index in out.
uint32_t Collapse(const BvhNode* nodes, size_t nodeCount, uint32_t bin, std::vector<Bvh4Node>& out, uint32_t base)
{
    const uint32_t index = static_cast<uint32_t>(out.size());
    out.emplace_back();
    uint32_t kids[4] = {};
    uint32_t n = 0u;
    if (nodes[bin].count > 0u)
        kids[n++] = bin;
    else
    {
        kids[n++] = nodes[bin].a;
        kids[n++] = nodes[bin].a + 1u;
        while (n < 4u)
        {
            // Open the inner child with the largest surface area.
            int best = -1;
            float bestArea = -1.f;
            for (uint32_t i = 0u; i < n; ++i)
                if (nodes[kids[i]].count == 0u && HalfArea(nodes[kids[i]]) > bestArea)
                {
                    bestArea = HalfArea(nodes[kids[i]]);
                    best = static_cast<int>(i);
                }
            if (best < 0)
                break;
            const uint32_t open = kids[best];
            kids[best] = nodes[open].a;
            kids[n++] = nodes[open].a + 1u;
        }
    }
    uint32_t child[4] = { kBvh4EmptyChild, kBvh4EmptyChild, kBvh4EmptyChild, kBvh4EmptyChild };
    uint32_t count[4] = {};
    for (uint32_t i = 0u; i < n; ++i)
    {
        const BvhNode& k = nodes[kids[i]];
        if (k.count > 0u)
        {
            child[i] = k.a;
            count[i] = k.count;
        }
        else
            child[i] = Collapse(nodes, nodeCount, kids[i], out, base) - base;
    }
    Bvh4Node& node = out[index];   // out may have grown: take the reference now
    for (uint32_t i = 0u; i < n; ++i)
    {
        const BvhNode& k = nodes[kids[i]];
        node.minX[i] = k.min[0]; node.minY[i] = k.min[1]; node.minZ[i] = k.min[2];
        node.maxX[i] = k.max[0]; node.maxY[i] = k.max[1]; node.maxZ[i] = k.max[2];
        node.child[i] = child[i];
        node.count[i] = count[i];
    }
    return index;
}

// The four slab tests of a node, as in the HLSL version.
uint32_t HitChildren(const Bvh4Node& n, const math::Vec3& o, const math::Vec3& inv, float tMin, float tMax,
                     float tNear[4]) noexcept
{
    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < 4u; ++i)
    {
        if (n.child[i] == kBvh4EmptyChild)
            continue;
        const float ax = (n.minX[i] - o.x) * inv.x, bx = (n.maxX[i] - o.x) * inv.x;
        const float ay = (n.minY[i] - o.y) * inv.y, by = (n.maxY[i] - o.y) * inv.y;
        const float az = (n.minZ[i] - o.z) * inv.z, bz = (n.maxZ[i] - o.z) * inv.z;
        const float t0 = std::max(std::max(std::min(ax, bx), std::min(ay, by)), std::max(std::min(az, bz), tMin));
        const float t1 = std::min(std::min(std::max(ax, bx), std::max(ay, by)), std::min(std::max(az, bz), tMax));
        tNear[i] = t0;
        if (t0 <= t1)
            mask |= 1u << i;
    }
    return mask;
}

// Pushes the hit slots of `node`, the nearest on top. Inner slots push their node
// (plus `offset`), leaf slots a leaf reference. A full stack drops the farthest.
void PushChildren(const Bvh4Node& n, uint32_t nodeIndex, uint32_t mask, const float tNear[4],
                  uint32_t* stack, uint32_t& sp, BvhTraversalStats* stats) noexcept
{
    uint32_t order[4];
    uint32_t hits = 0u;
    for (uint32_t i = 0u; i < 4u; ++i)
        if (mask & (1u << i))
            order[hits++] = i;
    // Farthest first, so the nearest ends up on top.
    std::sort(order, order + hits, [&](uint32_t a, uint32_t b) { return tNear[a] > tNear[b]; });
    uint32_t skip = 0u;
    if (sp + hits > kBvh4TraversalStackSize)
    {
        skip = sp + hits - kBvh4TraversalStackSize;
        if (stats) stats->stackOverflows += skip;
    }
    for (uint32_t k = skip; k < hits; ++k)
    {
        const uint32_t i = order[k];
        stack[sp++] = n.count[i] > 0u ? (kBvh4LeafRef | (nodeIndex << 2u) | i) : n.child[i];
    }
    if (stats) stats->maxStackDepth = std::max(stats->maxStackDepth, sp);
}

math::Vec3 RowsPoint(const float r[12], const math::Vec3& p) noexcept
{
    return { r[0] * p.x + r[1] * p.y + r[2] * p.z + r[3],
             r[4] * p.x + r[5] * p.y + r[6] * p.z + r[7],
             r[8] * p.x + r[9] * p.y + r[10] * p.z + r[11] };
}

math::Vec3 RowsDirection(const float r[12], const math::Vec3& d) noexcept
{
    return { r[0] * d.x + r[1] * d.y + r[2] * d.z,
             r[4] * d.x + r[5] * d.y + r[6] * d.z,
             r[8] * d.x + r[9] * d.y + r[10] * d.z };
}

// Template over closest (keeps the nearest hit) and any (stops at the first).
template <bool kAny>
bool Trace(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes, const BvhTriangle* triangles,
           const GpuBvhInstance* instances, const math::Vec3& origin, const math::Vec3& direction,
           float tMin, float tMax, WideBvhHit* outHit, BvhTraversalStats* stats)
{
    if (tlasNodeCount == 0u)
        return false;
    const math::Vec3 invDir = BvhSafeInverse(direction);
    uint32_t stack[kBvh4TraversalStackSize];
    uint32_t sp = 0u;
    stack[sp++] = 0u;
    float closest = tMax;
    bool found = false;
    WideBvhHit best{};
    float tNear[4];

    while (sp > 0u)
    {
        const uint32_t entry = stack[--sp];
        if ((entry & kBvh4LeafRef) == 0u)
        {
            const Bvh4Node& n = tlas[entry];
            if (stats) ++stats->nodesVisited;
            PushChildren(n, entry, HitChildren(n, origin, invDir, tMin, closest, tNear), tNear, stack, sp, stats);
            continue;
        }
        // Leaf slot of the TLAS: one instance. Ray into object space, then its BLAS.
        const Bvh4Node& parent = tlas[(entry & ~kBvh4LeafRef) >> 2u];
        const uint32_t instanceIndex = parent.child[entry & 3u];
        const GpuBvhInstance& inst = instances[instanceIndex];
        const math::Vec3 lo = RowsPoint(inst.worldToObject, origin);
        const math::Vec3 ld = RowsDirection(inst.worldToObject, direction);
        const math::Vec3 linv = BvhSafeInverse(ld);
        const Bvh4Node* blas = blasNodes + inst.blasNodeOffset;
        if (sp >= kBvh4TraversalStackSize)
        {
            if (stats) ++stats->stackOverflows;
            continue;
        }
        const uint32_t base = sp;
        stack[sp++] = 0u;
        while (sp > base)
        {
            const uint32_t be = stack[--sp];
            if ((be & kBvh4LeafRef) == 0u)
            {
                const Bvh4Node& n = blas[be];
                if (stats) ++stats->nodesVisited;
                PushChildren(n, be, HitChildren(n, lo, linv, tMin, closest, tNear), tNear, stack, sp, stats);
                continue;
            }
            const Bvh4Node& leafNode = blas[(be & ~kBvh4LeafRef) >> 2u];
            const uint32_t slot = be & 3u;
            for (uint32_t i = 0u; i < leafNode.count[slot]; ++i)
            {
                const uint32_t triIndex = inst.blasTriangleOffset + leafNode.child[slot] + i;
                const BvhTriangle& tri = triangles[triIndex];
                if (stats) ++stats->triangleTests;
                float t = 0.f, u = 0.f, v = 0.f;
                if (BvhRayTriangle(tri, lo, ld, tMin, closest, t, u, v))
                {
                    if constexpr (kAny)
                        return true;
                    closest = t;
                    best = WideBvhHit{ t, u, v, instanceIndex, triIndex };
                    found = true;
                }
            }
        }
    }
    if (found && outHit)
        *outHit = best;
    return found;
}

} // namespace

uint32_t AppendWideBvh(const BvhNode* nodes, size_t nodeCount, std::vector<Bvh4Node>& out)
{
    if (nodeCount == 0u)
        return 0u;
    const size_t before = out.size();
    // About one wide node for every three binary inner nodes.
    out.reserve(before + nodeCount / 3u + 1u);
    Collapse(nodes, nodeCount, 0u, out, static_cast<uint32_t>(before));
    return static_cast<uint32_t>(out.size() - before);
}

AABB WideBvhNodeBounds(const Bvh4Node& node) noexcept
{
    AABB box{ { 1e30f, 1e30f, 1e30f }, { -1e30f, -1e30f, -1e30f } };
    for (uint32_t i = 0u; i < 4u; ++i)
    {
        if (node.child[i] == kBvh4EmptyChild)
            continue;
        box.min.x = std::min(box.min.x, node.minX[i]); box.max.x = std::max(box.max.x, node.maxX[i]);
        box.min.y = std::min(box.min.y, node.minY[i]); box.max.y = std::max(box.max.y, node.maxY[i]);
        box.min.z = std::min(box.min.z, node.minZ[i]); box.max.z = std::max(box.max.z, node.maxZ[i]);
    }
    return box;
}

bool WideBvhTraceClosest(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                         const BvhTriangle* triangles, const GpuBvhInstance* instances,
                         const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                         WideBvhHit& outHit, BvhTraversalStats* stats)
{
    return Trace<false>(tlas, tlasNodeCount, blasNodes, triangles, instances, origin, direction, tMin, tMax, &outHit, stats);
}

bool WideBvhTraceAny(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                     const BvhTriangle* triangles, const GpuBvhInstance* instances,
                     const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                     BvhTraversalStats* stats)
{
    return Trace<true>(tlas, tlasNodeCount, blasNodes, triangles, instances, origin, direction, tMin, tMax, nullptr, stats);
}

} // namespace engine::collision
