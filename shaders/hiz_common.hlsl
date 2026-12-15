#ifndef KROM_HIZ_COMMON_HLSL
#define KROM_HIZ_COMMON_HLSL
// Hi-Z pyramid of a view (addons/hiz/HiZ.hpp): the one convention every user follows.
//
// Storage: one StructuredBuffer<float2>, every mip level after the other, rows
// left to right. A texel holds two raw depth values of the area it covers:
//   x = HiZNear: the depth nearest to the camera
//   y = HiZFar:  the depth farthest from the camera
// Depth is reversed (near plane = 1, far plane and sky = 0): the nearest depth is
// the MAX of the raw values, the farthest the MIN. With MSAA, mip 0 already
// reduces over all samples.
//
// Size: mip 0 is half the depth size, rounded up; every further mip halves the
// one before, rounded up, down to 1x1. Depth pixel p therefore lies in texel
// p >> (mip + 1) of every mip (HiZTexelOf), and a texel covers the depth pixels
// [t << (mip + 1), (t + 1) << (mip + 1)) cut at the depth size. An odd last
// column or row covers one pixel less; nothing is left out.
//
// Users bind the buffer (KROM_BUFFER_SRV) and a HiZLayout, normally in their own
// constants: HiZLayout comes from HiZLayoutConstants (addons/hiz/HiZ.hpp).

static const uint kHiZMaxMips = 16u;

struct HiZLayout
{
    uint4 size;              // x, y = depth size in pixels, z = mip count, w = unused
    uint4 mips[kHiZMaxMips]; // per mip: x = width, y = height, z = first element, w = unused
};

uint2 HiZMipSize(HiZLayout layout, uint mip)
{
    return layout.mips[min(mip, layout.size.z - 1u)].xy;
}

uint2 HiZTexelOf(uint2 depthPixel, uint mip)
{
    return depthPixel >> (mip + 1u);
}

// Element index of a texel; the texel is clamped into the mip.
uint HiZIndex(HiZLayout layout, uint mip, int2 texel)
{
    const uint4 m = layout.mips[min(mip, layout.size.z - 1u)];
    const uint2 t = uint2(clamp(texel, int2(0, 0), int2(m.xy) - 1));
    return m.z + t.y * m.x + t.x;
}

#define HiZLoad(pyramid, layout, mip, texel) ((pyramid)[HiZIndex((layout), (mip), (texel))])
#define HiZNear(pyramid, layout, mip, texel) (HiZLoad((pyramid), (layout), (mip), (texel)).x)
#define HiZFar(pyramid, layout, mip, texel)  (HiZLoad((pyramid), (layout), (mip), (texel)).y)

#endif
