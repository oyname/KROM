// =============================================================================
// KROM Engine - addons/mcp/McpImage.cpp
// PNG: one fixed-Huffman deflate block with a simple LZ77 matcher. Small code,
// usually 2-4x smaller than stored blocks for rendered frames.
// =============================================================================
#include "addons/mcp/McpImage.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>

namespace engine::mcp {

namespace {

uint32_t Crc32(const uint8_t* data, size_t size, uint32_t crc = 0u)
{
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t n = 0; n < 256u; ++n)
        {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k)
                c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (size_t i = 0; i < size; ++i)
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

uint32_t Adler32(const std::vector<uint8_t>& data)
{
    uint32_t a = 1u, b = 0u;
    for (const uint8_t byte : data)
    {
        a = (a + byte) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

void PutU32(std::vector<uint8_t>& out, uint32_t value)
{
    out.push_back(static_cast<uint8_t>(value >> 24));
    out.push_back(static_cast<uint8_t>(value >> 16));
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value));
}

void PutChunk(std::vector<uint8_t>& png, const char type[4], const std::vector<uint8_t>& data)
{
    PutU32(png, static_cast<uint32_t>(data.size()));
    const size_t typeStart = png.size();
    png.insert(png.end(), type, type + 4);
    png.insert(png.end(), data.begin(), data.end());
    PutU32(png, Crc32(png.data() + typeStart, png.size() - typeStart));
}

struct BitWriter
{
    std::vector<uint8_t>& out;
    uint32_t buffer = 0u;
    int      count = 0;

    void Bits(uint32_t value, int bits)
    {
        buffer |= value << count;
        count += bits;
        while (count >= 8)
        {
            out.push_back(static_cast<uint8_t>(buffer & 0xFFu));
            buffer >>= 8;
            count -= 8;
        }
    }
    // Huffman codes are stored most significant bit first.
    void Code(uint32_t code, int bits)
    {
        uint32_t reversed = 0u;
        for (int i = 0; i < bits; ++i)
            reversed = (reversed << 1) | ((code >> i) & 1u);
        Bits(reversed, bits);
    }
    void Flush()
    {
        if (count > 0)
            out.push_back(static_cast<uint8_t>(buffer & 0xFFu));
        buffer = 0u;
        count = 0;
    }
};

constexpr std::array<uint16_t, 29> kLengthBase{3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
constexpr std::array<uint8_t, 29>  kLengthExtra{0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
constexpr std::array<uint16_t, 30> kDistBase{1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
constexpr std::array<uint8_t, 30>  kDistExtra{0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};

void WriteSymbol(BitWriter& bits, uint32_t symbol)
{
    if (symbol < 144u)      bits.Code(0x30u + symbol, 8);
    else if (symbol < 256u) bits.Code(0x190u + (symbol - 144u), 9);
    else if (symbol < 280u) bits.Code(symbol - 256u, 7);
    else                    bits.Code(0xC0u + (symbol - 280u), 8);
}

void WriteMatch(BitWriter& bits, uint32_t length, uint32_t distance)
{
    size_t li = kLengthBase.size() - 1u;
    while (kLengthBase[li] > length) --li;
    WriteSymbol(bits, 257u + static_cast<uint32_t>(li));
    if (kLengthExtra[li]) bits.Bits(length - kLengthBase[li], kLengthExtra[li]);
    size_t di = kDistBase.size() - 1u;
    while (kDistBase[di] > distance) --di;
    bits.Code(static_cast<uint32_t>(di), 5);
    if (kDistExtra[di]) bits.Bits(distance - kDistBase[di], kDistExtra[di]);
}

std::vector<uint8_t> ZlibCompress(const std::vector<uint8_t>& data)
{
    std::vector<uint8_t> out{0x78u, 0x01u};
    BitWriter bits{out};
    bits.Bits(1u, 1); // BFINAL
    bits.Bits(1u, 2); // BTYPE = fixed Huffman

    constexpr uint32_t kWindow = 32768u;
    constexpr uint32_t kHashBits = 15u;
    std::vector<int64_t> head(size_t(1) << kHashBits, -1);
    const size_t n = data.size();
    size_t i = 0;
    while (i < n)
    {
        uint32_t bestLength = 0u, bestDistance = 0u;
        if (i + 3u <= n)
        {
            const uint32_t h = ((uint32_t(data[i]) << 16 | uint32_t(data[i + 1]) << 8 | data[i + 2]) * 2654435761u) >> (32u - kHashBits);
            const int64_t candidate = head[h];
            head[h] = static_cast<int64_t>(i);
            if (candidate >= 0 && i - static_cast<size_t>(candidate) <= kWindow)
            {
                const size_t c = static_cast<size_t>(candidate);
                const size_t maxLength = std::min<size_t>(258u, n - i);
                size_t length = 0;
                while (length < maxLength && data[c + length] == data[i + length]) ++length;
                if (length >= 3u)
                {
                    bestLength = static_cast<uint32_t>(length);
                    bestDistance = static_cast<uint32_t>(i - c);
                }
            }
        }
        if (bestLength >= 3u)
        {
            WriteMatch(bits, bestLength, bestDistance);
            // Index a few positions inside the match so later data finds it.
            const size_t end = i + bestLength;
            for (size_t k = i + 1; k < end && k + 3u <= n; k += 4)
            {
                const uint32_t h = ((uint32_t(data[k]) << 16 | uint32_t(data[k + 1]) << 8 | data[k + 2]) * 2654435761u) >> (32u - kHashBits);
                head[h] = static_cast<int64_t>(k);
            }
            i = end;
        }
        else
        {
            WriteSymbol(bits, data[i]);
            ++i;
        }
    }
    WriteSymbol(bits, 256u); // end of block
    bits.Flush();
    PutU32(out, Adler32(data));
    return out;
}

} // namespace

void DownscaleRgba(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height, uint32_t maxWidth,
                   std::vector<uint8_t>& outRgba, uint32_t& outWidth, uint32_t& outHeight)
{
    if (maxWidth == 0u || width <= maxWidth || width == 0u || height == 0u)
    {
        outRgba = rgba;
        outWidth = width;
        outHeight = height;
        return;
    }
    outWidth = maxWidth;
    outHeight = std::max<uint32_t>(1u, static_cast<uint32_t>((uint64_t(height) * maxWidth + width / 2u) / width));
    outRgba.assign(size_t(outWidth) * outHeight * 4u, 0u);
    for (uint32_t y = 0; y < outHeight; ++y)
    {
        const uint32_t y0 = uint32_t(uint64_t(y) * height / outHeight);
        const uint32_t y1 = std::max(y0 + 1u, uint32_t(uint64_t(y + 1u) * height / outHeight));
        for (uint32_t x = 0; x < outWidth; ++x)
        {
            const uint32_t x0 = uint32_t(uint64_t(x) * width / outWidth);
            const uint32_t x1 = std::max(x0 + 1u, uint32_t(uint64_t(x + 1u) * width / outWidth));
            uint32_t sum[4]{};
            for (uint32_t sy = y0; sy < y1; ++sy)
                for (uint32_t sx = x0; sx < x1; ++sx)
                    for (uint32_t c = 0; c < 4u; ++c)
                        sum[c] += rgba[(size_t(sy) * width + sx) * 4u + c];
            const uint32_t count = (y1 - y0) * (x1 - x0);
            for (uint32_t c = 0; c < 4u; ++c)
                outRgba[(size_t(y) * outWidth + x) * 4u + c] = static_cast<uint8_t>((sum[c] + count / 2u) / count);
        }
    }
}

std::vector<uint8_t> EncodePngRgb(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height)
{
    // Scanlines with a per-row filter (None, Sub or Up, whichever looks smallest).
    const size_t stride = size_t(width) * 3u;
    std::vector<uint8_t> raw;
    raw.reserve((stride + 1u) * height);
    std::vector<uint8_t> previous(stride, 0u), current(stride), sub(stride), up(stride);
    for (uint32_t y = 0; y < height; ++y)
    {
        for (uint32_t x = 0; x < width; ++x)
            for (uint32_t c = 0; c < 3u; ++c)
                current[size_t(x) * 3u + c] = rgba[(size_t(y) * width + x) * 4u + c];
        uint64_t costNone = 0, costSub = 0, costUp = 0;
        for (size_t i = 0; i < stride; ++i)
        {
            sub[i] = static_cast<uint8_t>(current[i] - (i >= 3u ? current[i - 3u] : 0u));
            up[i] = static_cast<uint8_t>(current[i] - previous[i]);
            costNone += std::abs(static_cast<int8_t>(current[i]));
            costSub += std::abs(static_cast<int8_t>(sub[i]));
            costUp += std::abs(static_cast<int8_t>(up[i]));
        }
        if (costSub <= costUp && costSub <= costNone)
        {
            raw.push_back(1u);
            raw.insert(raw.end(), sub.begin(), sub.end());
        }
        else if (costUp <= costNone)
        {
            raw.push_back(2u);
            raw.insert(raw.end(), up.begin(), up.end());
        }
        else
        {
            raw.push_back(0u);
            raw.insert(raw.end(), current.begin(), current.end());
        }
        previous.swap(current);
    }

    std::vector<uint8_t> png{0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    std::vector<uint8_t> ihdr;
    PutU32(ihdr, width);
    PutU32(ihdr, height);
    ihdr.insert(ihdr.end(), {8u, 2u, 0u, 0u, 0u}); // 8 bit, RGB
    PutChunk(png, "IHDR", ihdr);
    PutChunk(png, "IDAT", ZlibCompress(raw));
    PutChunk(png, "IEND", {});
    return png;
}

std::string Base64Encode(const std::vector<uint8_t>& data)
{
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((data.size() + 2u) / 3u * 4u);
    size_t i = 0;
    for (; i + 2u < data.size(); i += 3u)
    {
        const uint32_t v = uint32_t(data[i]) << 16 | uint32_t(data[i + 1]) << 8 | data[i + 2];
        out += kTable[(v >> 18) & 63u];
        out += kTable[(v >> 12) & 63u];
        out += kTable[(v >> 6) & 63u];
        out += kTable[v & 63u];
    }
    if (i < data.size())
    {
        uint32_t v = uint32_t(data[i]) << 16;
        if (i + 1u < data.size()) v |= uint32_t(data[i + 1]) << 8;
        out += kTable[(v >> 18) & 63u];
        out += kTable[(v >> 12) & 63u];
        out += i + 1u < data.size() ? kTable[(v >> 6) & 63u] : '=';
        out += '=';
    }
    return out;
}

} // namespace engine::mcp
