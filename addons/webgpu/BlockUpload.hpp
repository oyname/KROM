#pragma once
#include "Context.hpp"
#include <algorithm>

namespace kromgpu
{
inline bool IsBC(wgpu::TextureFormat format)
{
    using F=wgpu::TextureFormat;
    return format==F::BC5RGUnorm || format==F::BC7RGBAUnorm || format==F::BC7RGBAUnormSrgb;
}

// WebGPU validates the physical extent of a compressed mip, including its tail.
inline size_t WriteBC(const wgpu::Texture& texture, unsigned level, unsigned layer,
                      const void* data, size_t available)
{
    const auto w=std::max(1u,texture.GetWidth()>>level);
    const auto h=std::max(1u,texture.GetHeight()>>level);
    wgpu::Extent3D size{(w+3)&~3u,(h+3)&~3u,1};
    wgpu::TexelCopyBufferLayout layout{};
    layout.bytesPerRow=(size.width/4)*16;
    const auto bytes=size_t(layout.bytesPerRow)*(size.height/4);
    if (!data || bytes>available || layer>=texture.GetDepthOrArrayLayers()) return 0;
    wgpu::TexelCopyTextureInfo dst{};
    dst.texture=texture;
    dst.mipLevel=level;
    dst.origin.z=layer;
    Get().device.GetQueue().WriteTexture(&dst,data,bytes,&layout,&size);
    return bytes;
}
}
