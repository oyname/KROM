#include "assets/ImageDecoder.hpp"
#include <cstring>
#include <limits>
#ifdef __EMSCRIPTEN__
#include "assets/PreparedTexture.hpp"
#include <emscripten.h>
#include "../../third_party/bc/bc7decomp.h"
#include <cmath>
#endif

#define STB_IMAGE_IMPLEMENTATION
#include "../../third_party/stb/stb_image.h"

namespace engine::assets {

#ifdef __EMSCRIPTEN__
// CPU readers and devices without the requested feature use the top mip.
// Alpha-bearing and precision-sensitive images never take this path.
static bool DecodePrepared(std::span<const uint8_t> data, DecodedImage& image)
{
    prepared::Header h{};
    if (!prepared::Parse(data,h)) return false;
    image.width=h.width;
    image.height=h.height;
    image.format=DecodedImageFormat::RGBA8;
    image.bytes.resize(size_t(h.width)*h.height*4);
    auto channel=[](const uint8_t* src,int index) -> uint8_t {
        const int a=src[0], b=src[1], shift=index*3;
        const int offset=2+shift/8;
        const int code=((src[offset] | ((offset<7 ? src[offset+1] : 0)<<8))>>(shift%8))&7;
        if (code<2) return src[code];
        if (a<=b && code>=6) return code==6 ? 0 : 255;
        const int n=a>b ? 7 : 5;
        return uint8_t(((n+1-code)*a+(code-1)*b+n/2)/n);
    };
    const auto* src=data.data()+sizeof h;
    for (uint32_t y=0;y<h.height;y+=4)
        for (uint32_t x=0;x<h.width;x+=4,src+=16)
        {
            bc7decomp::color_rgba colors[16];
            if (h.role!=prepared::Normal && !bc7decomp::unpack_bc7(src,colors)) return false;
            for (uint32_t j=0;j<4 && y+j<h.height;++j)
                for (uint32_t i=0;i<4 && x+i<h.width;++i)
                {
                    auto* dst=image.bytes.data()+4*((y+j)*h.width+x+i);
                    const int index=int(j*4+i);
                    if (h.role!=prepared::Normal) std::memcpy(dst,&colors[index],4);
                    else
                    {
                        dst[0]=channel(src,index);
                        dst[1]=channel(src+8,index);
                        const float u=dst[0]/127.5f-1, v=dst[1]/127.5f-1;
                        dst[2]=uint8_t(std::lround((1+std::sqrt(std::max(0.f,1-u*u-v*v)))*127.5f));
                        dst[3]=255;
                    }
                }
        }
    return true;
}
#endif

bool ImageDecoder::IsHdrFromMemory(const uint8_t* data, size_t size) noexcept
{
    if (!data || size == 0u || size > static_cast<size_t>(std::numeric_limits<int>::max()))
        return false;
    return stbi_is_hdr_from_memory(data, static_cast<int>(size)) != 0;
}

bool ImageDecoder::DecodeFromMemory(const uint8_t* data, size_t size, DecodedImage& outImage) noexcept
{
    outImage = {};
    if (!data || size == 0u || size > static_cast<size_t>(std::numeric_limits<int>::max()))
        return false;

#ifdef __EMSCRIPTEN__
    if (size>=8 && !std::memcmp(data,prepared::Header{}.magic,8))
    {
        if (DecodePrepared({data,size},outImage)) return true;
        EM_ASM({ if (Module['kromOriginalTextures']) Module['kromOriginalTextures']("Invalid BC image"); });
        return false;
    }
#endif
    const int fileSize = static_cast<int>(size);
    int width = 0;
    int height = 0;
    int srcChannels = 0;

    if (IsHdrFromMemory(data, size))
    {
        float* pixels = stbi_loadf_from_memory(data, fileSize, &width, &height, &srcChannels, 4);
        if (!pixels || width <= 0 || height <= 0)
        {
            if (pixels) stbi_image_free(pixels);
            return false;
        }

        const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
        outImage.width = static_cast<uint32_t>(width);
        outImage.height = static_cast<uint32_t>(height);
        outImage.channelCount = 4u;
        outImage.format = DecodedImageFormat::RGBA32F;
        outImage.bytes.resize(pixelCount * sizeof(float));
        std::memcpy(outImage.bytes.data(), pixels, outImage.bytes.size());
        stbi_image_free(pixels);
        return true;
    }

    stbi_uc* pixels = stbi_load_from_memory(data, fileSize, &width, &height, &srcChannels, 4);
    if (!pixels || width <= 0 || height <= 0)
    {
        if (pixels) stbi_image_free(pixels);
        return false;
    }

    const size_t pixelBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    outImage.width = static_cast<uint32_t>(width);
    outImage.height = static_cast<uint32_t>(height);
    outImage.channelCount = 4u;
    outImage.format = DecodedImageFormat::RGBA8;
    outImage.bytes.assign(pixels, pixels + pixelBytes);
    stbi_image_free(pixels);
    return true;
}

}
