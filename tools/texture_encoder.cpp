// Offline only. Uses the same decoder, linear-light color filtering and normal mips as KROM.
#include "assets/PreparedTexture.hpp"
#include "assets/TextureImporter.hpp"
#include "bc7enc.h"
#include "rgbcx.h"
#include <cmath>
#include <fstream>
#include <iostream>

using namespace engine::assets;
namespace bc = engine::assets::prepared;
namespace fs = std::filesystem;

static int Skip(const char* reason)
{
    std::cout << reason << "\n";
    return 2;
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    if (argc!=4) return 1;
    const auto role=fs::path(argv[1]);
    bc::Header h{};
    if (role=="color") h.role=bc::Color;
    else if (role=="linear") h.role=bc::Linear;
    else if (role=="normal") h.role=bc::Normal;
    else return 1;
    std::ifstream input(fs::path(argv[2]),std::ios::binary|std::ios::ate);
    if (!input || input.tellg()<=0 || input.tellg()>0x7fffffff) return 1;
    TextureImportRequest request{};
    request.fileBytes.resize(size_t(input.tellg()));
    if (!input.seekg(0).read(reinterpret_cast<char*>(request.fileBytes.data()),request.fileBytes.size())) return 1;
    // Explicit roles override file-name heuristics, including a color slot named "mask".
    request.sourcePath="color.png";
    request.role=h.role==bc::Normal ? TextureLoadRole::NormalMap :
                 h.role==bc::Linear ? TextureLoadRole::LinearData : TextureLoadRole::Auto;
    TextureAsset image{};
    if (!TextureImporter::Import(request,image) || image.format!=TextureFormat::RGBA8_UNORM)
        return Skip("unsupported source format");
    h.width=image.width;
    h.height=image.height;
    h.levels=image.mipLevels;
    if (h.width>16384 || h.height>16384) return Skip("oversized texture");
    const auto* pixels=image.pixelData.data();
    const auto count=size_t(h.width)*h.height;
    h.sourceCrc=bc::Checksum({pixels,count*4});
    for (size_t i=0; i<count; ++i)
    {
        const auto* p=pixels+i*4;
        if (p[3]!=255) return Skip("preserve alpha");
        if (h.role==bc::Normal)
        {
            float x=p[0]/127.5f-1, y=p[1]/127.5f-1, z=p[2]/127.5f-1;
            if (z<0 || std::abs(x*x+y*y+z*z-1)>0.06f)
                return Skip("normal is not positive-Z unit RGB");
        }
    }
    const auto nx=std::min(64u,h.width), ny=std::min(64u,h.height);
    for (uint32_t y=0;y<ny;++y)
        for (uint32_t x=0;x<nx;++x)
        {
            const auto* p=pixels+4*(((2*y+1)*h.height/(2*ny))*h.width+(2*x+1)*h.width/(2*nx));
            for (int c=0;c<4;++c)
            {
                const float f=p[c]/255.f;
                h.mean[c]+=h.role==bc::Color && c<3 ?
                    (f<=.04045f ? f/12.92f : std::pow((f+.055f)/1.055f,2.4f)) : f;
            }
        }
    for (auto& f:h.mean) f/=float(nx*ny);

    bc7enc_compress_block_init();
    bc7enc_compress_block_params settings{};
    bc7enc_compress_block_params_init(&settings);
    settings.m_max_partitions=32;
    if (h.role==bc::Linear) bc7enc_compress_block_params_init_linear_weights(&settings);
    if (h.role==bc::Normal) rgbcx::init();
    std::vector<uint8_t> blocks;
    blocks.reserve(image.pixelData.size()/4+256);
    uint32_t w=h.width,v=h.height;
    for (uint32_t mip=0;mip<h.levels;++mip)
    {
        for (uint32_t y=0;y<v;y+=4)
            for (uint32_t x=0;x<w;x+=4)
            {
                alignas(16) uint8_t block[64];
                for (uint32_t j=0;j<4;++j)
                    for (uint32_t i=0;i<4;++i)
                        std::memcpy(block+4*(4*j+i),pixels+4*(std::min(v-1,y+j)*w+std::min(w-1,x+i)),4);
                const auto offset=blocks.size();
                blocks.resize(offset+16);
                if (h.role==bc::Normal) rgbcx::encode_bc5_hq(blocks.data()+offset,block);
                else bc7enc_compress_block(blocks.data()+offset,block,&settings);
            }
        pixels+=w*v*4;
        w=std::max(1u,w/2);
        v=std::max(1u,v/2);
    }
    h.payloadCrc=bc::Checksum(blocks);
    std::ofstream out(fs::path(argv[3]),std::ios::binary);
    out.write(reinterpret_cast<const char*>(&h),sizeof h);
    out.write(reinterpret_cast<const char*>(blocks.data()),blocks.size());
    out.close();
    return out ? 0 : 1;
}
