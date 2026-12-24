#include "collision/WideBvh.hpp"
#include "collision/SceneBvh.hpp"

#include <algorithm>
#include <utility>
#include <vector>

namespace engine::collision {

namespace {

float HalfArea(const BvhNode& n) noexcept
{
    const float dx = n.max[0] - n.min[0], dy = n.max[1] - n.min[1], dz = n.max[2] - n.min[2];
    return dx * dy + dy * dz + dz * dx;
}

// Depth-bounded collapse. The traversal stack holds at most 3 entries for each
// wide level above the current node plus the four children of the current node
// (see kBvh4TraversalStackSize), so the wide depth is what has to be bounded:
// any binary tree, however deep, comes out at most `maxDepth` wide levels deep.
//
// minDepth[n] is the smallest wide depth this builder can give the subtree of
// binary node n (0 for a leaf). Two ways to get there:
//  - collapse: the node and up to three of its descendants become one wide
//    node; with both children opened the depth is 1 + the worst grandchild;
//  - pack: the subtree's leaves (in tree order) are grouped into a balanced
//    4-ary tree, ceil(log4(leaves)) deep. Used only where the collapse would be
//    too deep, so normal trees keep their SAH structure.
// If even packing does not fit (more than 4^maxDepth leaves), adjacent leaves
// with contiguous ranges are merged into bigger leaves (BLAS only, where a
// leaf is a triangle range; a TLAS leaf is exactly one instance).
struct LeafItem
{
    float    min[3];
    float    max[3];
    uint32_t a;
    uint32_t count;
};

class WideBuilder
{
public:
    WideBuilder(const BvhNode* nodes, size_t nodeCount, std::vector<Bvh4Node>& out, uint32_t base,
                const WideBvhBuildOptions& options)
        : m_nodes(nodes), m_nodeCount(nodeCount), m_out(out), m_base(base), m_options(options)
    {
        ComputeMinDepth();
    }

    uint32_t Build()
    {
        if (m_nodes[0].count > 0u)
        {
            // Root is a leaf: one node with that leaf in slot 0.
            Bvh4Node node;
            SetSlot(node, 0u, m_nodes[0].min, m_nodes[0].max, m_nodes[0].a, m_nodes[0].count);
            m_out.push_back(node);
            m_depth = 1u;
            return 1u;
        }
        const uint32_t budget = std::max(1u, m_options.maxDepth);
        if (m_minDepth[0] <= budget)
            Collapse(0u, budget, 1u);
        else
            Pack(0u, budget, 1u);   // fits only with merged leaf ranges; m_depth says
        return m_depth;
    }

    [[nodiscard]] uint32_t Depth() const noexcept { return m_depth; }

private:
    static uint32_t PackDepth(uint64_t leaves) noexcept
    {
        uint32_t depth = 1u;
        for (uint64_t capacity = 4u; capacity < leaves; capacity *= 4u)
            ++depth;
        return depth;
    }

    static float HalfAreaOf(const BvhNode& n) noexcept { return HalfArea(n); }

    bool IsLeaf(uint32_t n) const noexcept { return m_nodes[n].count > 0u; }

    // What a child contributes to its parent's collapse depth: itself as a
    // kid, or (opened) its worse child.
    uint32_t Contribution(uint32_t c) const noexcept
    {
        if (IsLeaf(c))
            return 0u;
        const uint32_t ga = m_nodes[c].a;
        return std::min(m_minDepth[c], std::max(m_minDepth[ga], m_minDepth[ga + 1u]));
    }

    uint32_t CollapseDepth(uint32_t n) const noexcept
    {
        const uint32_t a = m_nodes[n].a;
        return 1u + std::max(Contribution(a), Contribution(a + 1u));
    }

    // Post-order without recursion (binary trees can be thousands deep).
    void ComputeMinDepth()
    {
        m_minDepth.assign(m_nodeCount, 0u);
        m_leafCount.assign(m_nodeCount, 0u);
        std::vector<std::pair<uint32_t, bool>> todo;
        todo.push_back({ 0u, false });
        while (!todo.empty())
        {
            const auto [n, expanded] = todo.back();
            todo.pop_back();
            if (IsLeaf(n))
            {
                m_leafCount[n] = 1u;
                m_minDepth[n] = 0u;
                continue;
            }
            const uint32_t a = m_nodes[n].a;
            if (!expanded)
            {
                todo.push_back({ n, true });
                todo.push_back({ a + 1u, false });
                todo.push_back({ a, false });
                continue;
            }
            m_leafCount[n] = m_leafCount[a] + m_leafCount[a + 1u];
            m_minDepth[n] = std::min(PackDepth(m_leafCount[n]), CollapseDepth(n));
        }
    }

    static void SetSlot(Bvh4Node& node, uint32_t i, const float mn[3], const float mx[3], uint32_t child, uint32_t count)
    {
        node.minX[i] = mn[0]; node.minY[i] = mn[1]; node.minZ[i] = mn[2];
        node.maxX[i] = mx[0]; node.maxY[i] = mx[1]; node.maxZ[i] = mx[2];
        node.child[i] = child;
        node.count[i] = count;
    }

    // Wide node for binary inner node `bin`, at most `budget` levels deep
    // (precondition: m_minDepth[bin] <= budget). Returns its index in m_out.
    uint32_t Collapse(uint32_t bin, uint32_t budget, uint32_t level)
    {
        if (CollapseDepth(bin) > budget)
            return Pack(bin, budget, level);
        m_depth = std::max(m_depth, level);
        const uint32_t index = static_cast<uint32_t>(m_out.size());
        m_out.emplace_back();
        uint32_t kids[4] = {};
        uint32_t n = 0u;
        kids[n++] = m_nodes[bin].a;
        kids[n++] = m_nodes[bin].a + 1u;
        const auto fits = [&](uint32_t k) { return IsLeaf(k) || m_minDepth[k] + 1u <= budget; };
        const auto childrenFit = [&](uint32_t k)
        {
            return !IsLeaf(k) && fits(m_nodes[k].a) && fits(m_nodes[k].a + 1u);
        };
        // First the kids that would be too deep: their children fit
        // (CollapseDepth(bin) <= budget), so opening them is enough.
        for (uint32_t i = 0u; i < 2u; ++i)
        {
            const uint32_t k = kids[i];
            if (fits(k))
                continue;
            kids[i] = m_nodes[k].a;
            kids[n++] = m_nodes[k].a + 1u;
        }
        // Then open the inner kid with the largest surface area until there
        // are four, as long as its children fit as well.
        while (n < 4u)
        {
            int best = -1;
            float bestArea = -1.f;
            for (uint32_t i = 0u; i < n; ++i)
                if (childrenFit(kids[i]) && HalfAreaOf(m_nodes[kids[i]]) > bestArea)
                {
                    bestArea = HalfAreaOf(m_nodes[kids[i]]);
                    best = static_cast<int>(i);
                }
            if (best < 0)
                break;
            const uint32_t open = kids[best];
            kids[best] = m_nodes[open].a;
            kids[n++] = m_nodes[open].a + 1u;
        }
        uint32_t child[4] = { kBvh4EmptyChild, kBvh4EmptyChild, kBvh4EmptyChild, kBvh4EmptyChild };
        uint32_t count[4] = {};
        for (uint32_t i = 0u; i < n; ++i)
        {
            const BvhNode& k = m_nodes[kids[i]];
            if (k.count > 0u)
            {
                child[i] = k.a;
                count[i] = k.count;
            }
            else
                child[i] = Collapse(kids[i], budget - 1u, level + 1u) - m_base;
        }
        Bvh4Node& node = m_out[index];   // m_out may have grown: take the reference now
        for (uint32_t i = 0u; i < n; ++i)
            SetSlot(node, i, m_nodes[kids[i]].min, m_nodes[kids[i]].max, child[i], count[i]);
        return index;
    }

    // Balanced 4-ary tree over the leaves of `bin`, in tree order (neighbours
    // stay together). Merges contiguous leaf ranges if there are more leaves
    // than `budget` levels can hold and the options allow it.
    uint32_t Pack(uint32_t bin, uint32_t budget, uint32_t level)
    {
        std::vector<LeafItem> items;
        items.reserve(m_leafCount[bin]);
        std::vector<uint32_t> todo{ bin };
        while (!todo.empty())
        {
            const uint32_t n = todo.back();
            todo.pop_back();
            if (IsLeaf(n))
            {
                const BvhNode& b = m_nodes[n];
                items.push_back(LeafItem{ { b.min[0], b.min[1], b.min[2] }, { b.max[0], b.max[1], b.max[2] }, b.a, b.count });
                continue;
            }
            todo.push_back(m_nodes[n].a + 1u);   // left first
            todo.push_back(m_nodes[n].a);
        }
        uint64_t capacity = 1u;
        for (uint32_t i = 0u; i < budget && capacity < items.size(); ++i)
            capacity *= 4u;
        if (m_options.mergeLeafRanges && items.size() > capacity)
        {
            const size_t group = (items.size() + capacity - 1u) / capacity;
            std::vector<LeafItem> merged;
            merged.reserve(static_cast<size_t>(capacity));
            for (size_t i = 0u; i < items.size(); ++i)
            {
                const LeafItem& it = items[i];
                LeafItem* last = merged.empty() ? nullptr : &merged.back();
                const bool join = last && (i % group) != 0u &&
                                  static_cast<uint64_t>(last->a) + last->count == it.a &&
                                  static_cast<uint64_t>(last->count) + it.count <= UINT32_MAX;
                if (!join)
                {
                    merged.push_back(it);
                    continue;
                }
                for (int k = 0; k < 3; ++k)
                {
                    last->min[k] = std::min(last->min[k], it.min[k]);
                    last->max[k] = std::max(last->max[k], it.max[k]);
                }
                last->count += it.count;
            }
            items.swap(merged);
        }
        if (items.empty())
        {
            m_depth = std::max(m_depth, level);
            const uint32_t index = static_cast<uint32_t>(m_out.size());
            m_out.emplace_back();
            return index;
        }
        return PackItems(items, 0u, items.size(), level);
    }

    uint32_t PackItems(const std::vector<LeafItem>& items, size_t lo, size_t hi, uint32_t level)
    {
        m_depth = std::max(m_depth, level);
        const uint32_t index = static_cast<uint32_t>(m_out.size());
        m_out.emplace_back();
        const size_t n = hi - lo;
        const size_t group = n <= 4u ? 1u : (n + 3u) / 4u;
        Bvh4Node slots;
        uint32_t slot = 0u;
        for (size_t first = lo; first < hi; first += group, ++slot)
        {
            const size_t last = std::min(hi, first + group);
            if (last - first == 1u)
            {
                const LeafItem& it = items[first];
                SetSlot(slots, slot, it.min, it.max, it.a, it.count);
                continue;
            }
            float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
            for (size_t i = first; i < last; ++i)
                for (int k = 0; k < 3; ++k)
                {
                    mn[k] = std::min(mn[k], items[i].min[k]);
                    mx[k] = std::max(mx[k], items[i].max[k]);
                }
            const uint32_t childIndex = PackItems(items, first, last, level + 1u);
            SetSlot(slots, slot, mn, mx, childIndex - m_base, 0u);
        }
        m_out[index] = slots;
        return index;
    }

    const BvhNode*               m_nodes;
    size_t                       m_nodeCount;
    std::vector<Bvh4Node>&       m_out;
    uint32_t                     m_base;
    WideBvhBuildOptions          m_options;
    std::vector<uint32_t>        m_minDepth;
    std::vector<uint32_t>        m_leafCount;
    uint32_t                     m_depth = 0u;
};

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
    uint32_t order[4] = { 0u, 1u, 2u, 3u };
    uint32_t hits = 0u;
    float key[4];
    for (uint32_t i = 0u; i < 4u; ++i)
    {
        const bool hit = (mask & (1u << i)) != 0u;
        key[i] = hit ? tNear[i] : -3.0e38f;
        hits += hit ? 1u : 0u;
    }
    // Farthest first, so the nearest ends up on top. The sorting network of
    // Bvh4HitOrder (shaders/scene_bvh_trace.hlsl), not std::sort: at equal distances
    // the order decides which of two coinciding triangles is the hit.
    const auto swapDesc = [&](uint32_t a, uint32_t b)
    {
        if (key[a] < key[b])
        {
            std::swap(key[a], key[b]);
            std::swap(order[a], order[b]);
        }
    };
    swapDesc(0u, 1u);
    swapDesc(2u, 3u);
    swapDesc(0u, 2u);
    swapDesc(1u, 3u);
    swapDesc(1u, 2u);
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
// kQuery: kTraceVisibility, kTraceShadow or kTraceContact (BVH_QUERY_* in
// shaders/scene_bvh_trace.hlsl).
constexpr int kTraceVisibility = 0;
constexpr int kTraceShadow = 1;
constexpr int kTraceContact = 2;

// kReach: only whether `target` is the nearest hit; a hit before tEnter that is not on it ends the search.
template <bool kAny, int kQuery = kTraceVisibility, bool kReach = false>
bool Trace(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes, const BvhTriangle* triangles,
           const GpuBvhInstance* instances, const math::Vec3& origin, const math::Vec3& direction,
           float tMin, float tMax, WideBvhHit* outHit, BvhTraversalStats* stats, const BvhAlphaContext* alpha,
           [[maybe_unused]] uint32_t target = 0u, [[maybe_unused]] float tEnter = 0.f)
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
        constexpr bool kCastersOnly = kQuery != kTraceVisibility;
        constexpr bool kShadowSides = kQuery == kTraceShadow;
        if constexpr (kCastersOnly)
            if (inst.flags & kSceneBvhInstanceNoShadow)
                continue;
        if constexpr (!kCastersOnly)
            if (inst.flags & kSceneBvhInstanceShadowOnly)
                continue;
        // The ray points towards the light. The raster shadow pass sees the opposite side.
        // Contact queries want the entry point and take both faces.
        const bool ignoreFront = kShadowSides && !(inst.flags & kSceneBvhInstanceDoubleSided);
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
                if (BvhRayTriangle(tri, lo, ld, tMin, closest, t, u, v, ignoreFront) &&
                    (!alpha || BvhAlphaHit(inst, tri, leafNode.child[slot] + i, lo + ld * t, u, v, *alpha)))
                {
                    if constexpr (kAny)
                        return true;
                    if constexpr (kReach)
                        if (t < tEnter && instanceIndex != target)
                            return false;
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

WideBvhBuildResult AppendWideBvh(const BvhNode* nodes, size_t nodeCount, std::vector<Bvh4Node>& out,
                                 const WideBvhBuildOptions& options)
{
    if (nodeCount == 0u)
        return {};
    const size_t before = out.size();
    // About one wide node for every three binary inner nodes.
    out.reserve(before + nodeCount / 3u + 1u);
    WideBuilder builder(nodes, nodeCount, out, static_cast<uint32_t>(before), options);
    builder.Build();
    return WideBvhBuildResult{ static_cast<uint32_t>(out.size() - before), builder.Depth() };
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
                         WideBvhHit& outHit, BvhTraversalStats* stats, const BvhAlphaContext* alpha)
{
    return Trace<false>(tlas, tlasNodeCount, blasNodes, triangles, instances, origin, direction, tMin, tMax, &outHit, stats, alpha);
}

bool WideBvhTraceAny(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                     const BvhTriangle* triangles, const GpuBvhInstance* instances,
                     const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                     BvhTraversalStats* stats, const BvhAlphaContext* alpha)
{
    return Trace<true>(tlas, tlasNodeCount, blasNodes, triangles, instances, origin, direction, tMin, tMax, nullptr, stats, alpha);
}

bool WideBvhTraceReaches(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                         const BvhTriangle* triangles, const GpuBvhInstance* instances,
                         const math::Vec3& origin, const math::Vec3& direction, uint32_t target,
                         BvhTraversalStats* stats, const BvhAlphaContext* alpha)
{
    if (tlasNodeCount == 0u)
        return false;
    // The stretch of the ray inside the box of the target, in its object space.
    const GpuBvhInstance& goal = instances[target];
    const AABB box = WideBvhNodeBounds(blasNodes[goal.blasNodeOffset]);
    const math::Vec3 o = RowsPoint(goal.worldToObject, origin);
    const math::Vec3 inv = BvhSafeInverse(RowsDirection(goal.worldToObject, direction));
    const float a[3] = { (box.min.x - o.x) * inv.x, (box.min.y - o.y) * inv.y, (box.min.z - o.z) * inv.z };
    const float b[3] = { (box.max.x - o.x) * inv.x, (box.max.y - o.y) * inv.y, (box.max.z - o.z) * inv.z };
    float tEnter = std::max({ std::min(a[0], b[0]), std::min(a[1], b[1]), std::min(a[2], b[2]) });
    float tExit = std::min({ std::max(a[0], b[0]), std::max(a[1], b[1]), std::max(a[2], b[2]) });
    // The distance to a triangle rounds differently from that to its box.
    const float slack = 1e-3f + 1e-3f * std::fabs(tExit);
    tEnter -= slack;
    tExit += slack;
    if (tExit < std::max(tEnter, 0.f))
        return false;
    WideBvhHit hit{};
    return Trace<false, kTraceVisibility, true>(tlas, tlasNodeCount, blasNodes, triangles, instances, origin, direction,
                                                0.f, tExit, &hit, stats, alpha, target, tEnter) &&
           hit.instance == target;
}

// Shadow queries skip non-casters and respect the material's sidedness.
bool WideBvhTraceShadowClosest(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                         const BvhTriangle* triangles, const GpuBvhInstance* instances,
                         const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                         WideBvhHit& outHit, BvhTraversalStats* stats, const BvhAlphaContext* alpha)
{
    return Trace<false, kTraceShadow>(tlas, tlasNodeCount, blasNodes, triangles, instances, origin, direction, tMin, tMax, &outHit, stats, alpha);
}

bool WideBvhTraceContactClosest(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                                const BvhTriangle* triangles, const GpuBvhInstance* instances,
                                const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                                WideBvhHit& outHit, BvhTraversalStats* stats, const BvhAlphaContext* alpha)
{
    return Trace<false, kTraceContact>(tlas, tlasNodeCount, blasNodes, triangles, instances, origin, direction, tMin, tMax, &outHit, stats, alpha);
}

bool WideBvhTraceShadowBothFaces(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                     const BvhTriangle* triangles, const GpuBvhInstance* instances,
                     const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                     BvhTraversalStats* stats, const BvhAlphaContext* alpha)
{
    return Trace<true, kTraceContact>(tlas, tlasNodeCount, blasNodes, triangles, instances, origin, direction, tMin, tMax, nullptr, stats, alpha);
}

bool WideBvhTraceShadow(const Bvh4Node* tlas, uint32_t tlasNodeCount, const Bvh4Node* blasNodes,
                     const BvhTriangle* triangles, const GpuBvhInstance* instances,
                     const math::Vec3& origin, const math::Vec3& direction, float tMin, float tMax,
                     BvhTraversalStats* stats, const BvhAlphaContext* alpha)
{
    return Trace<true, kTraceShadow>(tlas, tlasNodeCount, blasNodes, triangles, instances, origin, direction, tMin, tMax, nullptr, stats, alpha);
}

} // namespace engine::collision
