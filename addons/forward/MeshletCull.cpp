#include "MeshletCull.hpp"
#include "GpuOcclusion.hpp"
#include <algorithm>
#include <cmath>

namespace engine::renderer::addons::forward {

namespace {

// Element (row r, column c) of a matrix in the FrameConstants layout.
float At(const float m[16], uint32_t r, uint32_t c) noexcept
{
    return m[c * 4u + r];
}

void Transform(const float m[16], const float p[3], float w, float out[3]) noexcept
{
    for (uint32_t r = 0u; r < 3u; ++r)
        out[r] = At(m, r, 0u) * p[0] + At(m, r, 1u) * p[1] + At(m, r, 2u) * p[2] + At(m, r, 3u) * w;
}

float Length(const float v[3]) noexcept
{
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

float AxisLength(const float m[16], uint32_t c) noexcept
{
    const float v[3] = { At(m, 0u, c), At(m, 1u, c), At(m, 2u, c) };
    return Length(v);
}

// Axis lengths that differ by less than this count as one uniform scale.
constexpr float kUniformScaleTolerance = 1e-3f;

} // namespace

void MeshletFrustumPlanes(const float viewProj[16], float planes[6][4]) noexcept
{
    float row[4][4];
    for (uint32_t r = 0u; r < 4u; ++r)
        for (uint32_t c = 0u; c < 4u; ++c)
            row[r][c] = At(viewProj, r, c);
    for (uint32_t c = 0u; c < 4u; ++c)
    {
        planes[0][c] = row[3][c] + row[0][c];   // left
        planes[1][c] = row[3][c] - row[0][c];   // right
        planes[2][c] = row[3][c] + row[1][c];   // bottom
        planes[3][c] = row[3][c] - row[1][c];   // top
        planes[4][c] = row[2][c];               // z >= 0
        planes[5][c] = row[3][c] - row[2][c];   // z <= w
    }
    for (uint32_t p = 0u; p < 6u; ++p)
    {
        const float len = Length(planes[p]);
        if (len <= 1e-12f || !std::isfinite(len))
        {
            planes[p][0] = planes[p][1] = planes[p][2] = 0.0f;
            planes[p][3] = 1.0f;
            continue;
        }
        for (uint32_t c = 0u; c < 4u; ++c)
            planes[p][c] /= len;
    }
}

float MeshletMaxAxisScale(const float world[16]) noexcept
{
    return std::max({ AxisLength(world, 0u), AxisLength(world, 1u), AxisLength(world, 2u) });
}

bool MeshletConeAllowed(const float world[16], const RasterizerState& rasterizer) noexcept
{
    if (rasterizer.cullMode != CullMode::Back || rasterizer.frontFace != WindingOrder::CCW ||
        rasterizer.fillMode != FillMode::Solid)
        return false;
    const float a = At(world, 0u, 0u), b = At(world, 0u, 1u), c = At(world, 0u, 2u);
    const float d = At(world, 1u, 0u), e = At(world, 1u, 1u), f = At(world, 1u, 2u);
    const float g = At(world, 2u, 0u), h = At(world, 2u, 1u), i = At(world, 2u, 2u);
    const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (!(det > 0.0f))
        return false;
    const float sx = AxisLength(world, 0u), sy = AxisLength(world, 1u), sz = AxisLength(world, 2u);
    const float hi = std::max({ sx, sy, sz });
    const float lo = std::min({ sx, sy, sz });
    return hi > 0.0f && (hi - lo) <= kUniformScaleTolerance * hi;
}

MeshletCullResult MeshletCullCpu(const assets::Meshlet& meshlet, const assets::MeshletBounds& bounds,
                                 const float world[16], float maxScale, bool coneAllowed,
                                 const MeshletCullView& view)
{
    if (meshlet.triangleCount == 0u)
        return MeshletCullResult::Empty;
    float center[3];
    Transform(world, bounds.center, 1.0f, center);
    const float radius = bounds.radius * maxScale;
    for (uint32_t p = 0u; p < 6u; ++p)
    {
        const float* pl = view.planes[p];
        if (pl[0] * center[0] + pl[1] * center[1] + pl[2] * center[2] + pl[3] < -radius)
            return MeshletCullResult::Frustum;
    }
    if (coneAllowed && bounds.coneCutoff < 1.0f)
    {
        float apex[3], axis[3];
        Transform(world, bounds.coneApex, 1.0f, apex);
        Transform(world, bounds.coneAxis, 0.0f, axis);
        const float v[3] = { apex[0] - view.cameraPosition[0], apex[1] - view.cameraPosition[1],
                             apex[2] - view.cameraPosition[2] };
        const float axisLength = Length(axis);
        const float viewLength = Length(v);
        if (axisLength > 1e-8f && viewLength > 1e-8f &&
            (v[0] * axis[0] + v[1] * axis[1] + v[2] * axis[2]) / (viewLength * axisLength) >= bounds.coneCutoff)
            return MeshletCullResult::Cone;
    }
    if (view.pyramid && view.layout && view.viewProj)
    {
        const float extents[3] = { radius, radius, radius };
        if (!GpuCullBoxVisibleCpu(center, extents, view.viewProj, *view.layout, *view.pyramid, view.depthWidth,
                                  view.depthHeight))
            return MeshletCullResult::Occluded;
    }
    return MeshletCullResult::Visible;
}

MeshletRangePlan PlanMeshletRanges(const std::vector<uint32_t>& capacities, uint64_t budget)
{
    MeshletRangePlan plan{};
    plan.firstIndex.assign(capacities.size(), kMeshletNoRange);
    for (size_t i = 0u; i < capacities.size(); ++i)
    {
        const uint32_t capacity = capacities[i];
        if (capacity == 0u)
            continue;
        // The shader addresses indices as uint32 byte offsets (index * 4).
        if (plan.totalIndices + capacity > budget || plan.totalIndices + capacity > (0xFFFFFFFFull / 4u))
        {
            ++plan.overBudget;
            continue;
        }
        plan.firstIndex[i] = static_cast<uint32_t>(plan.totalIndices);
        plan.totalIndices += capacity;
        ++plan.placed;
    }
    return plan;
}

} // namespace engine::renderer::addons::forward
