#pragma once
// Reading the texels of a texture asset on the CPU.
#include "assets/AssetRegistry.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace engine::assets {

// Bytes of one texel; 0: a format nobody reads on the CPU (compressed, packed).
[[nodiscard]] inline size_t ReadableTexelBytes(TextureFormat format) noexcept
{
    switch (format)
    {
    case TextureFormat::R8_UNORM: return 1u;
    case TextureFormat::RG8_UNORM: return 2u;
    case TextureFormat::RGBA8_UNORM:
    case TextureFormat::RGBA8_SRGB: return 4u;
    case TextureFormat::RGBA16F: return 8u;
    default: return 0u;
    }
}

struct TextureMipChoice
{
    uint32_t width = 0u, height = 0u;
    size_t offset = 0u;
};
// The smallest mip that is not below size in either direction, else the largest.
[[nodiscard]] inline TextureMipChoice ChooseTextureMip(const TextureAsset& texture, uint32_t size, size_t texelBytes) noexcept
{
    TextureMipChoice mip{ texture.width, texture.height, 0u };
    for (uint32_t level = 1u; level < std::max(1u, texture.mipLevels); ++level)
    {
        const uint32_t w = std::max(1u, texture.width >> level), h = std::max(1u, texture.height >> level);
        if (w < size || h < size)
            break;
        mip.offset += static_cast<size_t>(mip.width) * mip.height * texelBytes;
        mip.width = w;
        mip.height = h;
    }
    return mip;
}

// The texture as a reader that asks for size sees it: only the mip it would
// take. Without texels where the format is not readable or they are incomplete.
[[nodiscard]] inline TextureAsset CopyTextureForReading(const TextureAsset& texture, uint32_t size)
{
    TextureAsset out{};
    out.state = texture.state;
    out.debugName = texture.debugName;
    out.width = texture.width;
    out.height = texture.height;
    out.format = texture.format;
    out.metadata = texture.metadata;
    out.isCubemap = texture.isCubemap;
    const size_t texelBytes = ReadableTexelBytes(texture.format);
    if (texelBytes == 0u || texture.isCubemap)
        return out;
    const TextureMipChoice mip = ChooseTextureMip(texture, size, texelBytes);
    const size_t bytes = static_cast<size_t>(mip.width) * mip.height * texelBytes;
    if (texture.pixelData.size() < mip.offset + bytes)
        return out;
    out.width = mip.width;
    out.height = mip.height;
    const auto begin = texture.pixelData.begin() + static_cast<std::ptrdiff_t>(mip.offset);
    out.pixelData.assign(begin, begin + static_cast<std::ptrdiff_t>(bytes));
    return out;
}

} // namespace engine::assets
