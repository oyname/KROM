#pragma once
// CPU reference of the SSR march (kTracePsHlsl in SsrPass.cpp) for the tests:
// the step sequence, the "in front / behind / hit" bookkeeping and, in Hi-Z
// mode, the skipping of runs of steps with SegmentInFront. The scene test is
// the shader's: diff = view depth of the ray point minus the scene's (sky: very
// far), in front at diff <= 0, a hit at diff < thickness + t * 0.02 unless the
// ray ran hidden. Left out is only the shader's start-plane height test (it
// does not take part in the skipping). Keep in step with the shader.
#include "addons/hiz/HiZ.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace engine::renderer::addons::ssr {

struct SsrTraceCpuResult
{
    int      hitStep = -1;      // step index (1..steps) of the hit, -1 none
    float    frontT = 0.0f;     // last ray parameter in front of the scene
    uint32_t depthFetches = 0u; // march steps that read the depth
    uint32_t pyramidLooks = 0u; // SegmentInFront calls
    uint32_t iterations = 0u;   // loop iterations (the shader allows steps)
};

// depth: reversed ndc depth per pixel (sky = 0), width x height, of a reversed
// infinite projection: ndc depth = nearPlane / view depth, view depth = clip w.
// Ray: clip(t) = clipO + clipR * t. pyramid null: linear march; else Hi-Z mode
// with that pyramid (BuildHiZCpu of the same depth, layout ComputeHiZLayout).
inline SsrTraceCpuResult SsrTraceCpu(const float* depth, uint32_t width, uint32_t height,
                                     const hiz::HiZLayout* layout, const std::vector<hiz::HiZTexel>* pyramid,
                                     const float clipO[4], const float clipR[4], int steps, float maxDistance,
                                     float jitter, float nearPlane, float thickness, int maxLeapLevel = 5)
{
    struct Ndc { bool ok; float x, y, z, u, v; };
    auto at = [&](float t) {
        const float w = clipO[3] + clipR[3] * t;
        Ndc n{ false, -1.0f, 1.0f, 0.0f, 0.0f, 0.0f };
        if (w <= 1e-4f)
            return n;
        n.x = (clipO[0] + clipR[0] * t) / w;
        n.y = (clipO[1] + clipR[1] * t) / w;
        n.z = (clipO[2] + clipR[2] * t) / w;
        n.u = n.x * 0.5f + 0.5f;
        n.v = 0.5f - n.y * 0.5f;
        n.ok = n.u >= 0.0f && n.v >= 0.0f && n.u <= 1.0f && n.v <= 1.0f;
        return n;
    };
    auto pixelOf = [](float uv, uint32_t size) {
        return std::min(static_cast<uint32_t>(std::max(uv * static_cast<float>(size), 0.0f)), size - 1u);
    };
    auto stepT = [&](int i) {
        const float f = (static_cast<float>(i) - 1.0f + jitter) / static_cast<float>(steps);
        return std::max(f * f * maxDistance, 1e-3f);
    };
    auto nearAt = [&](uint32_t mip, uint32_t x, uint32_t y) {
        const hiz::HiZMip& m = layout->mips[mip];
        x = std::min(x, m.width - 1u);
        y = std::min(y, m.height - 1u);
        return (*pyramid)[m.firstElement + y * m.width + x].nearDepth;
    };
    // SegmentInFront of the shader.
    auto segmentInFront = [&](float t0, float t1) {
        const float w0 = clipO[3] + clipR[3] * t0;
        const float w1 = clipO[3] + clipR[3] * t1;
        if (w0 <= 1e-4f || w1 <= 1e-4f)
            return false;
        const Ndc a = at(t0);
        const Ndc b = at(t1);
        const float loU = std::min(a.u, b.u), loV = std::min(a.v, b.v);
        const float hiU = std::max(a.u, b.u), hiV = std::max(a.v, b.v);
        if (loU < 0.0f || loV < 0.0f || hiU > 1.0f || hiV > 1.0f)
            return false;
        const float rayFar = std::min(a.z, b.z);
        const float sw = static_cast<float>(layout->depthWidth), sh = static_cast<float>(layout->depthHeight);
        const uint32_t p0x = static_cast<uint32_t>(std::min(loU * sw, sw - 1.0f));
        const uint32_t p0y = static_cast<uint32_t>(std::min(loV * sh, sh - 1.0f));
        const uint32_t p1x = static_cast<uint32_t>(std::min(hiU * sw, sw - 1.0f));
        const uint32_t p1y = static_cast<uint32_t>(std::min(hiV * sh, sh - 1.0f));
        // The smallest mip whose texel holds the whole rectangle (one load).
        const uint32_t extent = std::max(p1x - p0x, p1y - p0y);
        uint32_t mip = 0u;
        if (extent > 1u)
            while ((extent >> (mip + 1u)) != 0u)
                ++mip;   // firstbithigh(extent)
        mip = std::min(mip, layout->mipCount - 1u);
        auto same = [&](uint32_t m) {
            return (p0x >> (m + 1u)) == (p1x >> (m + 1u)) && (p0y >> (m + 1u)) == (p1y >> (m + 1u));
        };
        if (!same(mip))
        {
            if (mip + 1u >= layout->mipCount)
                return false;
            ++mip;
            if (!same(mip))
                return false;
        }
        return rayFar > nearAt(mip, p0x >> (mip + 1u), p0y >> (mip + 1u));
    };

    const bool hizMode = layout && pyramid && layout->mipCount > 0u;
    SsrTraceCpuResult r;
    bool occluded = false;
    int leap = 0;
    int i = 1;
    for (int iter = 0; iter < steps && i <= steps; ++iter)
    {
        ++r.iterations;
        if (hizMode && leap > 0)
        {
            const int last = std::min(i + (1 << leap) - 1, steps);
            ++r.pyramidLooks;
            if (segmentInFront(stepT(i), stepT(last)))
            {
                r.frontT = stepT(last);
                occluded = false;
                i = last + 1;
                leap = std::min(leap + 1, maxLeapLevel);
                continue;
            }
            --leap;   // a shorter run next time; this iteration takes the single step
        }
        const int step = i++;
        const float t = stepT(step);
        const Ndc q = at(t);
        if (!q.ok)
            break;
        ++r.depthFetches;
        const float d = depth[pixelOf(q.v, height) * width + pixelOf(q.u, width)];
        const float rayDepth = clipO[3] + clipR[3] * t;
        const float sceneDepth = d <= 0.0f ? 1e30f : nearPlane / d;   // sky: very far
        const float diff = rayDepth - sceneDepth;
        if (diff <= 0.0f)
        {
            r.frontT = t;
            occluded = false;
            if (hizMode)
                leap = std::max(leap, 1);
            continue;
        }
        leap = 0;
        if (!occluded && diff < thickness + t * 0.02f)
        {
            r.hitStep = step;
            break;
        }
        occluded = true;
    }
    return r;
}

} // namespace engine::renderer::addons::ssr
