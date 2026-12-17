// Hi-Z test of a world-space box, shared by the instance culling (gpu_cull.hlsl)
// and the meshlet culling (meshlet_cull.hlsl). CPU reference:
// GpuCullBoxVisibleCpu (addons/forward/GpuOcclusion.cpp).
#ifndef KROM_GPU_CULL_BOX_HLSL
#define KROM_GPU_CULL_BOX_HLSL

#include "hiz_common.hlsl"

// Whether the box may be visible against the pyramid: its nearest depth (max of
// reversed depth over the corners) against the farthest depth (Far channel) of
// the at most 2x2 texels that cover its screen rectangle. Boxes crossing the
// near plane count as visible; boxes off screen as hidden.
bool BoxVisible(float3 c, float3 e, float4x4 vp, HiZLayout layout, StructuredBuffer<float2> pyramid, float2 depthSize)
{
    float2 lo = float2(1e30f, 1e30f);
    float2 hi = float2(-1e30f, -1e30f);
    float nearest = 0.0f;
    [unroll]
    for (uint k = 0u; k < 8u; ++k)
    {
        const float3 s = float3((k & 1u) ? 1.0f : -1.0f, (k & 2u) ? 1.0f : -1.0f, (k & 4u) ? 1.0f : -1.0f);
        const float4 p = mul(vp, float4(c + e * s, 1.0f));
        if (p.w <= 1e-5f)
            return true;
        const float3 ndc = p.xyz / p.w;
        const float2 uv = float2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
        lo = min(lo, uv);
        hi = max(hi, uv);
        nearest = max(nearest, ndc.z);
    }
    if (nearest >= 1.0f)
        return true;
    if (hi.x < 0.0f || hi.y < 0.0f || lo.x > 1.0f || lo.y > 1.0f || nearest <= 0.0f)
        return false;
    const float2 maxPixel = depthSize - 1.0f;
    const uint2 p0 = uint2(clamp(lo * depthSize, float2(0.0f, 0.0f), maxPixel));
    const uint2 p1 = uint2(clamp(hi * depthSize, float2(0.0f, 0.0f), maxPixel));
    // Level whose texels (2^(mip+1) pixels) are at least as large as the rectangle:
    // it touches at most 2x2 of them.
    const float size = max(float(p1.x - p0.x), float(p1.y - p0.y)) * 0.5f;
    uint mip = size <= 1.0f ? 0u : uint(ceil(log2(size)));
    mip = min(mip, layout.size.z - 1u);
    uint2 t0 = HiZTexelOf(p0, mip);
    uint2 t1 = HiZTexelOf(p1, mip);
    if ((t1.x - t0.x > 1u || t1.y - t0.y > 1u) && mip + 1u < layout.size.z)
    {
        ++mip;
        t0 = HiZTexelOf(p0, mip);
        t1 = HiZTexelOf(p1, mip);
    }
    float farthest = 1.0f;
    for (uint y = t0.y; y <= min(t1.y, t0.y + 1u); ++y)
        for (uint x = t0.x; x <= min(t1.x, t0.x + 1u); ++x)
            farthest = min(farthest, HiZFar(pyramid, layout, mip, int2(x, y)));
    return nearest >= farthest;
}

#endif
