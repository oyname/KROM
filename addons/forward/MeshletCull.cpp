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

float Dot3(const float a[3], const float b[3]) noexcept
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

void Cross3(const float a[3], const float b[3], float out[3]) noexcept
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

// Determinant of the upper 3x3.
float Det3(const float m[16]) noexcept
{
    const float a = At(m, 0u, 0u), b = At(m, 0u, 1u), c = At(m, 0u, 2u);
    const float d = At(m, 1u, 0u), e = At(m, 1u, 1u), f = At(m, 1u, 2u);
    const float g = At(m, 2u, 0u), h = At(m, 2u, 1u), i = At(m, 2u, 2u);
    return a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
}

// The 3x3 is invertible enough for the cone test: its determinant does not vanish
// against the product of the axis lengths (no axis is (nearly) parallel to the
// plane of the other two), and no axis is a hundred thousand times shorter than
// another (the camera in object space would lose its precision in float).
bool Invertible3(const float m[16]) noexcept
{
    const double a0 = AxisLength(m, 0u), a1 = AxisLength(m, 1u), a2 = AxisLength(m, 2u);
    const double det = static_cast<double>(Det3(m));
    const double volume = a0 * a1 * a2;
    const double shortest = std::min({ a0, a1, a2 }), longest = std::max({ a0, a1, a2 });
    return std::isfinite(det) && std::isfinite(volume) && volume > 0.0 && std::fabs(det) > 1e-6 * volume &&
           shortest * 1e5 >= longest;
}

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
    // The largest stretch is the root of the largest eigenvalue of G = M^T M (the
    // dot products of the axes); its largest absolute row sum bounds that from
    // above (Gershgorin) and is exactly the longest axis when the axes are
    // orthogonal, so rotation with any scale loses nothing.
    float axes[3][3];
    for (uint32_t c = 0u; c < 3u; ++c)
        for (uint32_t r = 0u; r < 3u; ++r)
            axes[c][r] = At(world, r, c);
    float bound = 0.0f;
    for (uint32_t i = 0u; i < 3u; ++i)
    {
        float row = 0.0f;
        for (uint32_t j = 0u; j < 3u; ++j)
            row += std::fabs(Dot3(axes[i], axes[j]));
        bound = std::max(bound, row);
    }
    return std::sqrt(bound);
}

bool MeshletConeAllowed(const float world[16], const RasterizerState& rasterizer) noexcept
{
    if (rasterizer.cullMode != CullMode::Back || rasterizer.frontFace != WindingOrder::CCW ||
        rasterizer.fillMode != FillMode::Solid)
        return false;
    return Det3(world) > 0.0f && Invertible3(world);
}

MeshletProjection MeshletClassifyProjection(const float viewProj[16], const float forward[3],
                                            float direction[3]) noexcept
{
    direction[0] = direction[1] = direction[2] = 0.0f;
    float row[4][3];
    for (uint32_t r = 0u; r < 4u; ++r)
        for (uint32_t c = 0u; c < 3u; ++c)
            row[r][c] = At(viewProj, r, c);
    const float scale = std::max(Length(row[0]), Length(row[1]));
    if (!std::isfinite(scale) || scale <= 0.0f)
        return MeshletProjection::Unknown;
    // Perspective: clip w depends on the position (w row = distance along the view).
    if (Length(row[3]) > 1e-5f * scale)
        return MeshletProjection::Perspective;
    // Orthographic: the rays run where clip x and y stay constant, along the cross
    // product of their rows; forward only gives the sign.
    float d[3];
    Cross3(row[0], row[1], d);
    const float dl = Length(d);
    const float fl = forward ? Length(forward) : 0.0f;
    if (!(dl > 0.0f) || !(fl > 0.0f) || !std::isfinite(dl) || !std::isfinite(fl))
        return MeshletProjection::Unknown;
    const float cosine = Dot3(d, forward) / (dl * fl);
    if (std::fabs(cosine) < 0.5f)
        return MeshletProjection::Unknown;   // forward does not match the projection
    const float sign = cosine > 0.0f ? 1.0f : -1.0f;
    for (uint32_t c = 0u; c < 3u; ++c)
        direction[c] = sign * d[c] / dl;
    return MeshletProjection::Orthographic;
}

bool MeshletLocalCamera(const float world[16], const MeshletCullView& view, float out[4]) noexcept
{
    out[0] = out[1] = out[2] = out[3] = 0.0f;
    if (view.projection == MeshletProjection::Unknown || !Invertible3(world))
        return false;
    // Inverse of the 3x3 as adjugate / determinant, in double: with very different
    // axis lengths float would cancel too many digits.
    const double a = At(world, 0u, 0u), b = At(world, 0u, 1u), c = At(world, 0u, 2u);
    const double d = At(world, 1u, 0u), e = At(world, 1u, 1u), f = At(world, 1u, 2u);
    const double g = At(world, 2u, 0u), h = At(world, 2u, 1u), i = At(world, 2u, 2u);
    const double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    const double inv = 1.0 / det;
    const double m[3][3] = {
        { (e * i - f * h) * inv, (c * h - b * i) * inv, (b * f - c * e) * inv },
        { (f * g - d * i) * inv, (a * i - c * g) * inv, (c * d - a * f) * inv },
        { (d * h - e * g) * inv, (b * g - a * h) * inv, (a * e - b * d) * inv } };
    double v[3];
    if (view.projection == MeshletProjection::Orthographic)
    {
        v[0] = view.viewDirection[0];
        v[1] = view.viewDirection[1];
        v[2] = view.viewDirection[2];
    }
    else
    {
        for (uint32_t r = 0u; r < 3u; ++r)
            v[r] = static_cast<double>(view.cameraPosition[r]) - At(world, r, 3u);
        out[3] = 1.0f;
    }
    for (uint32_t r = 0u; r < 3u; ++r)
        out[r] = static_cast<float>(m[r][0] * v[0] + m[r][1] * v[1] + m[r][2] * v[2]);
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

bool MeshletJobSetObject(MeshletCullJob& job, const float world[16], bool coneAllowed,
                         const MeshletCullView& coneView) noexcept
{
    for (uint32_t r = 0u; r < 3u; ++r)
        for (uint32_t c = 0u; c < 4u; ++c)
            job.world[r][c] = At(world, r, c);
    job.scale[0] = MeshletMaxAxisScale(world);
    job.scale[1] = job.scale[2] = job.scale[3] = 0.0f;
    const bool cone = coneAllowed && MeshletLocalCamera(world, coneView, job.cameraLocal);
    job.flags = cone ? kMeshletJobCone : 0u;
    return cone;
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
    float camera[4];
    if (coneAllowed && bounds.coneCutoff < 1.0f && MeshletLocalCamera(world, view, camera))
    {
        // As the shader, in object space: from the camera to the apex, or along the
        // rays of an orthographic view.
        float v[3];
        for (uint32_t c = 0u; c < 3u; ++c)
            v[c] = camera[3] > 0.5f ? bounds.coneApex[c] - camera[c] : camera[c];
        const float axisLength = Length(bounds.coneAxis);
        const float viewLength = Length(v);
        if (axisLength > 1e-8f && viewLength > 1e-8f &&
            Dot3(v, bounds.coneAxis) / (viewLength * axisLength) >= bounds.coneCutoff)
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

MeshletRangePlan PlanMeshletRanges(const std::vector<uint32_t>& capacities, uint64_t budget,
                                   const std::vector<uint32_t>* threads, uint64_t maxThreads)
{
    MeshletRangePlan plan{};
    plan.firstIndex.assign(capacities.size(), kMeshletNoRange);
    for (size_t i = 0u; i < capacities.size(); ++i)
    {
        const uint32_t capacity = capacities[i];
        if (capacity == 0u)
            continue;
        // The shader addresses indices as uint32 byte offsets (index * 4).
        const uint64_t candidateThreads = threads && i < threads->size() ? (*threads)[i] : 0u;
        if (plan.totalIndices + capacity > budget || plan.totalIndices + capacity > (0xFFFFFFFFull / 4u) ||
            plan.totalThreads + candidateThreads > maxThreads)
        {
            ++plan.overBudget;
            continue;
        }
        plan.firstIndex[i] = static_cast<uint32_t>(plan.totalIndices);
        plan.totalIndices += capacity;
        plan.totalThreads += candidateThreads;
        ++plan.placed;
    }
    return plan;
}

} // namespace engine::renderer::addons::forward
