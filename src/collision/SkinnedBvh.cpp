#include "collision/SkinnedBvh.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace engine::collision {

namespace {

constexpr AABB kEmptyBox{ { FLT_MAX, FLT_MAX, FLT_MAX }, { -FLT_MAX, -FLT_MAX, -FLT_MAX } };

[[nodiscard]] bool Valid(const AABB& b) noexcept
{
    return b.min.x <= b.max.x && b.min.y <= b.max.y && b.min.z <= b.max.z;
}

void Grow(AABB& b, const math::Vec3& p) noexcept
{
    b.min = { std::min(b.min.x, p.x), std::min(b.min.y, p.y), std::min(b.min.z, p.z) };
    b.max = { std::max(b.max.x, p.x), std::max(b.max.y, p.y), std::max(b.max.z, p.z) };
}

void Grow(AABB& b, const AABB& o) noexcept
{
    if (!Valid(o))
        return;
    Grow(b, o.min);
    Grow(b, o.max);
}

[[nodiscard]] math::Vec3 Transform(const GpuBoneMatrix& m, const float p[3]) noexcept
{
    const float* r = m.rows;
    return { r[0] * p[0] + r[1] * p[1] + r[2] * p[2] + r[3],
             r[4] * p[0] + r[5] * p[1] + r[6] * p[2] + r[7],
             r[8] * p[0] + r[9] * p[1] + r[10] * p[2] + r[11] };
}

[[nodiscard]] AABB Transform(const GpuBoneMatrix& m, const AABB& b) noexcept
{
    const float c[3] = { (b.min.x + b.max.x) * 0.5f, (b.min.y + b.max.y) * 0.5f, (b.min.z + b.max.z) * 0.5f };
    const float e[3] = { (b.max.x - b.min.x) * 0.5f, (b.max.y - b.min.y) * 0.5f, (b.max.z - b.min.z) * 0.5f };
    const math::Vec3 center = Transform(m, c);
    const float* r = m.rows;
    const auto extent = [&](int row) {
        return std::fabs(r[row * 4]) * e[0] + std::fabs(r[row * 4 + 1]) * e[1] + std::fabs(r[row * 4 + 2]) * e[2];
    };
    const math::Vec3 half{ extent(0), extent(1), extent(2) };
    return { center - half, center + half };
}

[[nodiscard]] math::Vec3 SkinnedPosition(const GpuSkinVertex& v, const GpuBoneMatrix* bones, uint32_t boneCount) noexcept
{
    for (const uint32_t bone : v.bones)
        if (bone >= boneCount)
            return { v.position[0], v.position[1], v.position[2] };   // as the vertex shaders: bind pose
    math::Vec3 p{ 0.f, 0.f, 0.f };
    for (int k = 0; k < 4; ++k)
        p = p + Transform(bones[v.bones[k]], v.position) * v.weights[k];
    return p;
}

} // namespace

std::shared_ptr<const SkinnedBvhSource> MakeSkinnedBvhSource(
    const MeshBvh& bvh, const std::vector<float>& positions, const std::vector<uint32_t>& indices,
    const std::vector<float>& boneWeights, const std::vector<uint32_t>& boneIndices)
{
    const size_t count = positions.size() / 3u;
    if (count == 0u || boneWeights.size() < count * 4u || boneIndices.size() < count * 4u)
        return nullptr;
    auto source = std::make_shared<SkinnedBvhSource>();
    source->bindBounds = kEmptyBox;

    source->triangles.resize(bvh.Triangles().size());
    std::vector<uint8_t> used(count, 0u);
    for (size_t i = 0u; i < source->triangles.size(); ++i)
    {
        GpuSkinTriangle& t = source->triangles[i];
        t.primitive = bvh.Triangles()[i].primitive;
        const size_t first = static_cast<size_t>(t.primitive) * 3u;
        for (size_t k = 0u; k < 3u; ++k)
        {
            // A mesh without indices is a plain triangle list.
            const size_t vertex = indices.empty() ? first + k : (first + k < indices.size() ? indices[first + k] : count);
            if (vertex >= count)
                return nullptr;
            t.vertices[k] = static_cast<uint32_t>(vertex);
            used[vertex] = 1u;
        }
    }

    source->vertices.resize(count);
    for (size_t i = 0u; i < count; ++i)
    {
        GpuSkinVertex& v = source->vertices[i];
        std::copy_n(&positions[i * 3u], 3u, v.position);
        std::copy_n(&boneWeights[i * 4u], 4u, v.weights);
        std::copy_n(&boneIndices[i * 4u], 4u, v.bones);
        if (!used[i])
            continue;   // no triangle of the BVH: must not widen the boxes
        const math::Vec3 p{ v.position[0], v.position[1], v.position[2] };
        Grow(source->bindBounds, p);
        float sum = 0.f;
        for (int k = 0; k < 4; ++k)
        {
            // Beyond any palette: such a vertex keeps its bind pose.
            if (v.bones[k] >= 0xFFFFu)
            {
                source->bonesNeeded = UINT32_MAX;
                continue;
            }
            source->bonesNeeded = std::max(source->bonesNeeded, v.bones[k] + 1u);
            sum += v.weights[k];
            if (v.weights[k] == 0.f)
                continue;
            if (source->boneBounds.size() <= v.bones[k])
                source->boneBounds.resize(v.bones[k] + 1u, kEmptyBox);
            Grow(source->boneBounds[v.bones[k]], p);
        }
        source->minWeightSum = std::min(source->minWeightSum, sum);
        source->maxWeightSum = std::max(source->maxWeightSum, sum);
    }
    return source;
}

AABB PosedBounds(const SkinnedBvhSource& source, std::span<const GpuBoneMatrix> bones) noexcept
{
    AABB box = kEmptyBox;
    const size_t count = std::min(bones.size(), source.boneBounds.size());
    for (size_t i = 0u; i < count; ++i)
        if (Valid(source.boneBounds[i]))
            Grow(box, Transform(bones[i], source.boneBounds[i]));
    // Weights that do not add up to one move a vertex along the line through the origin.
    if (Valid(box) && (source.minWeightSum < 0.999f || source.maxWeightSum > 1.001f))
    {
        const AABB mean = box;
        for (const float sum : { source.minWeightSum, source.maxWeightSum })
        {
            Grow(box, mean.min * sum);
            Grow(box, mean.max * sum);
        }
    }
    if (bones.size() < source.bonesNeeded || !Valid(box))
        Grow(box, source.bindBounds);
    // Room for the rounding of the two ways to the same position.
    const math::Vec3 size = box.max - box.min;
    const float reach = std::max({ std::fabs(box.min.x), std::fabs(box.min.y), std::fabs(box.min.z),
                                   std::fabs(box.max.x), std::fabs(box.max.y), std::fabs(box.max.z),
                                   size.x, size.y, size.z });
    const float margin = reach * 1e-5f + 1e-6f;
    const math::Vec3 m{ margin, margin, margin };
    return { box.min - m, box.max + m };
}

GpuBoneMatrix MakeBoneMatrix(const math::Mat4& matrix) noexcept
{
    GpuBoneMatrix out{};
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 4; ++col)
            out.rows[row * 4 + col] = matrix.m[col][row];
    return out;
}

void AppendSkinJobs(uint32_t firstTarget, uint32_t firstTriangle, uint32_t triangleCount, uint32_t firstVertex,
                    uint32_t firstBone, uint32_t boneCount, std::vector<GpuSkinJob>& out)
{
    for (uint32_t done = 0u; done < triangleCount; done += kSkinGroupTriangles)
    {
        GpuSkinJob& job = out.emplace_back();
        job.firstTarget = firstTarget + done;
        job.firstTriangle = firstTriangle + done;
        job.count = std::min(triangleCount - done, kSkinGroupTriangles);
        job.firstVertex = firstVertex;
        job.firstBone = firstBone;
        job.boneCount = boneCount;
    }
}

void AppendRefitJobs(const std::vector<Bvh4Node>& nodes, uint32_t nodeOffset, uint32_t triangleOffset,
                     std::vector<std::vector<GpuRefitJob>>& levels)
{
    std::vector<uint32_t> current{ 0u }, next;
    for (size_t depth = 0u; !current.empty(); ++depth)
    {
        if (levels.size() <= depth)
            levels.emplace_back();
        next.clear();
        for (const uint32_t local : current)
        {
            if (nodeOffset + local >= nodes.size())
                continue;
            levels[depth].push_back({ nodeOffset + local, nodeOffset, triangleOffset, 0u });
            const Bvh4Node& node = nodes[nodeOffset + local];
            for (uint32_t i = 0u; i < 4u; ++i)
                if (node.child[i] != kBvh4EmptyChild && node.count[i] == 0u)
                    next.push_back(node.child[i]);
        }
        current.swap(next);
    }
}

void SkinTriangles(const GpuSkinJob& job, const GpuSkinVertex* vertices, const GpuSkinTriangle* triangles,
                   const GpuBoneMatrix* bones, BvhTriangle* target) noexcept
{
    for (uint32_t i = 0u; i < job.count; ++i)
    {
        const GpuSkinTriangle& t = triangles[job.firstTriangle + i];
        BvhTriangle out{};
        out.primitive = t.primitive;
        float* corners[3] = { out.v0, out.v1, out.v2 };
        for (int k = 0; k < 3; ++k)
        {
            const math::Vec3 p = SkinnedPosition(vertices[job.firstVertex + t.vertices[k]],
                                                 bones + job.firstBone, job.boneCount);
            corners[k][0] = p.x;
            corners[k][1] = p.y;
            corners[k][2] = p.z;
        }
        target[job.firstTarget + i] = out;
    }
}

void RefitWideNode(const GpuRefitJob& job, const BvhTriangle* triangles, Bvh4Node* nodes) noexcept
{
    Bvh4Node& node = nodes[job.node];
    for (uint32_t i = 0u; i < 4u; ++i)
    {
        if (node.child[i] == kBvh4EmptyChild)
            continue;
        AABB box = kEmptyBox;
        if (node.count[i] == 0u)
            box = WideBvhNodeBounds(nodes[job.nodeOffset + node.child[i]]);
        else
            for (uint32_t k = 0u; k < node.count[i]; ++k)
            {
                const BvhTriangle& t = triangles[job.triangleOffset + node.child[i] + k];
                for (const float* corner : { t.v0, t.v1, t.v2 })
                    Grow(box, math::Vec3{ corner[0], corner[1], corner[2] });
            }
        node.minX[i] = box.min.x; node.minY[i] = box.min.y; node.minZ[i] = box.min.z;
        node.maxX[i] = box.max.x; node.maxY[i] = box.max.y; node.maxZ[i] = box.max.z;
    }
}

} // namespace engine::collision
