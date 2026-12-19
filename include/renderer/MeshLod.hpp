#pragma once

#include "renderer/RenderFrameTypes.hpp"
#include "renderer/RenderWorldViews.hpp"
#include "assets/AssetRegistry.hpp"
#include <algorithm>
#include <cmath>

namespace engine::renderer {

// Convert a screen error to local units using the nearest point of the
// world box. The unjittered projection keeps static LODs stable with TAA.
inline float MeshLodTolerance(const RenderView& view, float width, float height,
                              const DrawItem& item, const float world[16]) noexcept
{
    if (!item.realBounds || !item.hasBounds || !(width > 0.f && height > 0.f) ||
        !(view.meshLodErrorPixels > 0.f) || !std::isfinite(view.meshLodErrorPixels))
        return 0.f;
    const auto& p = view.projection.m;
    const float focal = 0.5f * std::max(width * std::abs(p[0][0]), height * std::abs(p[1][1]));
    if (!(focal > 0.f)) return 0.f;

    // Largest absolute row sum of M^T M bounds the squared scale, even
    // with shear and mirrored transforms.
    float stretchSquared = 0.f;
    for (unsigned i = 0; i < 3; ++i)
    {
        const float* a = world + i * 4;
        float sum = 0.f;
        for (unsigned j = 0; j < 3; ++j)
        {
            const float* b = world + j * 4;
            sum += std::abs(a[0]*b[0] + a[1]*b[1] + a[2]*b[2]);
        }
        if (!std::isfinite(sum)) return 0.f;
        stretchSquared = std::max(stretchSquared, sum);
    }
    if (!(stretchSquared > 0.f)) return 0.f;

    float distance = 1.f;
    if (p[2][3] == -1.f && p[3][3] == 0.f)
    {
        const auto& v = view.view.m;
        const auto& c = item.boundsCenter;
        const auto& e = item.boundsExtents;
        const float depth = -(v[0][2]*c.x + v[1][2]*c.y + v[2][2]*c.z + v[3][2]);
        distance = depth - std::abs(v[0][2])*e.x - std::abs(v[1][2])*e.y - std::abs(v[2][2])*e.z;
        if (!(distance > view.nearPlane) || !std::isfinite(distance)) return 0.f;
        // A displacement along Z also moves a point away from the image centre.
        const float x = v[0][0]*c.x + v[1][0]*c.y + v[2][0]*c.z + v[3][0];
        const float y = v[0][1]*c.x + v[1][1]*c.y + v[2][1]*c.z + v[3][1];
        distance /= std::sqrt(1.f + (x*x + y*y) / (distance*distance));
    }
    else if (p[2][3] != 0.f || p[3][3] != 1.f)
        return 0.f;
    return view.meshLodErrorPixels * distance / (focal * std::sqrt(stretchSquared));
}

inline uint8_t SelectMeshLod(const assets::SubMeshData& sub, float tolerance) noexcept
{
    uint8_t result = 0u;
    if (!(tolerance > 0.f) || !std::isfinite(tolerance)) return result;
    for (const auto& level : sub.lods)
    {
        if (result == UINT8_MAX || !(level.error >= 0.f && level.error <= tolerance))
            break;
        ++result;
    }
    return result;
}

} // namespace engine::renderer
