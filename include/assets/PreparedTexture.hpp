#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>

namespace engine::assets::prepared
{
// v1: little endian. Complete, tightly packed 2D mip chain. One role per file.
enum Role : uint32_t { Color = 1, Linear = 2, Normal = 3 };
struct Header
{
    char magic[8] = {'K','R','O','M','B','C',1,0};
    uint32_t role{}, width{}, height{}, levels{}, sourceCrc{}, payloadCrc{};
    float mean[4]{}; // linear-space GI input, sampled before compression
};
static_assert(sizeof(Header)==48);

inline uint32_t Checksum(std::span<const uint8_t> bytes)
{
    static constexpr auto table = [] {
        std::array<uint32_t,256> entries{};
        for (uint32_t i=0; i<256; ++i)
        {
            uint32_t value=i;
            for (int j=0; j<8; ++j) value=(value>>1)^((value&1)?0xedb88320u:0u);
            entries[i]=value;
        }
        return entries;
    }();
    uint32_t crc=~0u;
    for (auto v:bytes) crc=table[(v^crc)&255]^(crc>>8);
    return ~crc;
}

inline bool Parse(std::span<const uint8_t> data, Header& h)
{
    if (data.size()<sizeof h || std::memcmp(data.data(),Header{}.magic,8)) return false;
    std::memcpy(&h,data.data(),sizeof h);
    if (h.role<Color || h.role>Normal || !h.width || !h.height || h.width>16384 || h.height>16384)
        return false;
    uint32_t levels=0;
    size_t bytes=0;
    for (auto w=h.width,v=h.height;;w=std::max(1u,w/2),v=std::max(1u,v/2))
    {
        bytes+=((w+3)/4)*((v+3)/4)*16u;
        ++levels;
        if (w==1 && v==1) break;
    }
    return levels==h.levels && data.size()==sizeof h+bytes &&
           Checksum(data.subspan(sizeof h))==h.payloadCrc;
}
}
