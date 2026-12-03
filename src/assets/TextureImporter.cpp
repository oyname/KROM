#include "assets/TextureImporter.hpp"
#include "core/PathUtf8.hpp"
#include "core/Debug.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <sstream>
#include <vector>

namespace engine::assets {

namespace {

TextureMetadata MetadataForRole(TextureMetadata metadata, TextureLoadRole role)
{
    if (role != TextureLoadRole::Auto)
    {
        const bool normal = role == TextureLoadRole::NormalMap;
        metadata.semantic = normal ? TextureSemantic::Normal : TextureSemantic::Data;
        metadata.normalEncoding = normal ? NormalEncoding::RGB : NormalEncoding::None;
        metadata.colorSpace = ColorSpace::Linear;
    }
    return metadata;
}
std::string ToLower(std::string s)
{
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

[[nodiscard]] bool IsLikelyNormalMapName(const std::string& lower) noexcept
{
    return lower.find("normal") != std::string::npos
        || lower.find("_nor") != std::string::npos
        || lower.find("nor_") != std::string::npos
        || lower.find("_nrm") != std::string::npos
        || lower.find("nrm_") != std::string::npos;
}

[[nodiscard]] uint32_t ComputeMipLevelCount(uint32_t width, uint32_t height) noexcept
{
    uint32_t levels = 1u;
    while (width > 1u || height > 1u)
    {
        width = std::max(1u, width >> 1u);
        height = std::max(1u, height >> 1u);
        ++levels;
    }
    return levels;
}

[[nodiscard]] float SrgbToLinear(float v) noexcept
{
    v = std::clamp(v, 0.0f, 1.0f);
    return (v <= 0.04045f) ? (v / 12.92f) : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

[[nodiscard]] float LinearToSrgb(float v) noexcept
{
    v = std::clamp(v, 0.0f, 1.0f);
    return (v <= 0.0031308f) ? (v * 12.92f) : (1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f);
}

// Byte <-> float tables for the mip box filter. They give exactly the values the
// per-channel formulas give (SrgbToLinear, LinearToSrgb and the normal decode),
// without a std::pow per channel and sample: that made the mip chain of one 4K
// color texture take 1.5 s in Release and 6 s in Debug.
struct MipTables
{
    float srgbToLinear[256];
    float normalDecode[256];
    // encodeThreshold[k]: smallest linear value that EncodeSrgbReference turns into
    // a byte >= k (k = 1..255); encodeThreshold[0] = 0.
    float encodeThreshold[256];
    // Encoded byte at the start of each bucket of linear values; buckets are the
    // float bit pattern >> kBucketShift, so a lookup needs at most a few steps.
    static constexpr uint32_t kBucketShift = 15u;
    static constexpr uint32_t kOneBits = 0x3F800000u; // 1.0f
    uint8_t bucketStart[(kOneBits >> kBucketShift) + 1u];
};

[[nodiscard]] uint32_t FloatBits(float v) noexcept
{
    uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

[[nodiscard]] float BitsToFloat(uint32_t bits) noexcept
{
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

// The encode the tables reproduce: linear [0,1] -> sRGB byte, rounded.
[[nodiscard]] uint8_t EncodeSrgbReference(float linear) noexcept
{
    return static_cast<uint8_t>(std::clamp(LinearToSrgb(linear) * 255.0f + 0.5f, 0.0f, 255.0f));
}

[[nodiscard]] MipTables BuildMipTables() noexcept
{
    MipTables t{};
    for (uint32_t i = 0u; i < 256u; ++i)
    {
        t.srgbToLinear[i] = SrgbToLinear(static_cast<float>(i) / 255.0f);
        t.normalDecode[i] = static_cast<float>(i) / 255.0f * 2.0f - 1.0f;
    }
    // Non-negative floats order like their bit patterns, so each threshold is a
    // binary search over the bits of [0, 1]. The encode rises monotonically.
    t.encodeThreshold[0] = 0.0f;
    for (uint32_t k = 1u; k < 256u; ++k)
    {
        uint32_t lo = 0u;
        uint32_t hi = MipTables::kOneBits;
        while (lo < hi)
        {
            const uint32_t mid = lo + (hi - lo) / 2u;
            if (EncodeSrgbReference(BitsToFloat(mid)) >= k)
                hi = mid;
            else
                lo = mid + 1u;
        }
        t.encodeThreshold[k] = BitsToFloat(lo);
    }
    uint32_t value = 0u;
    for (uint32_t b = 0u; b <= (MipTables::kOneBits >> MipTables::kBucketShift); ++b)
    {
        const float bucketLow = BitsToFloat(b << MipTables::kBucketShift);
        while (value < 255u && t.encodeThreshold[value + 1u] <= bucketLow)
            ++value;
        t.bucketStart[b] = static_cast<uint8_t>(value);
    }
    return t;
}

[[nodiscard]] const MipTables& GetMipTables() noexcept
{
    static const MipTables tables = BuildMipTables();
    return tables;
}

// Same result as EncodeSrgbReference for every non-negative input.
[[nodiscard]] inline uint8_t EncodeSrgb(const MipTables& t, float linear) noexcept
{
    const uint32_t bits = FloatBits(linear);
    if (bits >= MipTables::kOneBits)
        return 255u;
    uint32_t value = t.bucketStart[bits >> MipTables::kBucketShift];
    while (value < 255u && t.encodeThreshold[value + 1u] <= linear)
        ++value;
    return static_cast<uint8_t>(value);
}

[[nodiscard]] inline uint8_t EncodeUnitNormal(float v) noexcept
{
    const float scaled = (v * 0.5f + 0.5f) * 255.0f + 0.5f;
    return static_cast<uint8_t>(scaled < 0.0f ? 0.0f : (scaled > 255.0f ? 255.0f : scaled));
}

[[nodiscard]] inline uint8_t Average4(uint8_t a, uint8_t b, uint8_t c, uint8_t d) noexcept
{
    return static_cast<uint8_t>((static_cast<uint32_t>(a) + b + c + d + 2u) / 4u);
}

// Float32ToFloat16 on the bit pattern, integer operations only: a 4K HDR has
// 32 M channel values, and std::isnan/std::clamp/std::memcpy per value made the
// conversion take seconds in Debug. Same result as the float version.
[[nodiscard]] inline uint16_t Float32BitsToFloat16(uint32_t bits) noexcept
{
    const uint32_t sign = (bits >> 16u) & 0x8000u;
    const uint32_t magnitude = bits & 0x7FFFFFFFu;
    if (magnitude > 0x7F800000u)
        return static_cast<uint16_t>(0x7E00u);            // NaN
    if (magnitude == 0x7F800000u)
        return static_cast<uint16_t>(sign | 0x7C00u);     // infinity
    if (magnitude >= 0x477FE000u)
        return static_cast<uint16_t>(sign | 0x7BFFu);     // clamped to the half maximum 65504
    const uint32_t exp32 = magnitude >> 23u;
    if (exp32 <= 112u)
        return static_cast<uint16_t>(sign);               // zero, denormal or below the half range
    uint32_t halfExp = exp32 - 112u;
    uint32_t halfMant = ((magnitude & 0x7FFFFFu) + 0x00001000u) >> 13u;
    if (halfMant == 0x0400u)
    {
        halfMant = 0u;
        ++halfExp;
    }
    return static_cast<uint16_t>(sign | (halfExp << 10u) | (halfMant & 0x03FFu));
}

enum class MipFilter { Linear, SrgbColor, Normal };

// One mip level from the previous one: 2x2 box filter, the last row/column
// repeated for odd sizes.
void DownsampleLevel(const uint8_t* src, uint32_t srcWidth, uint32_t srcHeight,
                     uint8_t* dst, uint32_t dstWidth, uint32_t dstHeight,
                     MipFilter filter, const MipTables& t) noexcept
{
    const size_t srcPitch = static_cast<size_t>(srcWidth) * 4u;
    for (uint32_t y = 0u; y < dstHeight; ++y)
    {
        const uint32_t sy0 = y * 2u < srcHeight ? y * 2u : srcHeight - 1u;
        const uint32_t sy1 = y * 2u + 1u < srcHeight ? y * 2u + 1u : srcHeight - 1u;
        const uint8_t* row0 = src + sy0 * srcPitch;
        const uint8_t* row1 = src + sy1 * srcPitch;
        uint8_t* out = dst + static_cast<size_t>(y) * dstWidth * 4u;
        for (uint32_t x = 0u; x < dstWidth; ++x, out += 4)
        {
            const uint32_t sx0 = x * 2u < srcWidth ? x * 2u : srcWidth - 1u;
            const uint32_t sx1 = x * 2u + 1u < srcWidth ? x * 2u + 1u : srcWidth - 1u;
            const uint8_t* p00 = row0 + sx0 * 4u;
            const uint8_t* p10 = row0 + sx1 * 4u;
            const uint8_t* p01 = row1 + sx0 * 4u;
            const uint8_t* p11 = row1 + sx1 * 4u;

            if (filter == MipFilter::Normal)
            {
                // Normalize3 of each sample, the sum, then Normalize3 of the
                // average: written out, as Debug builds pay for every call here.
                const uint8_t* samples[4] = { p00, p10, p01, p11 };
                float sum[3] = { 0.0f, 0.0f, 0.0f };
                for (uint32_t i = 0u; i < 4u; ++i)
                {
                    float v[3] = { t.normalDecode[samples[i][0]], t.normalDecode[samples[i][1]], t.normalDecode[samples[i][2]] };
                    const float len2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
                    if (len2 <= 1e-12f)
                    {
                        v[0] = 0.0f; v[1] = 0.0f; v[2] = 1.0f;
                    }
                    else
                    {
                        const float invLen = 1.0f / std::sqrt(len2);
                        v[0] *= invLen; v[1] *= invLen; v[2] *= invLen;
                    }
                    for (uint32_t c = 0u; c < 3u; ++c)
                        sum[c] = i == 0u ? v[c] : sum[c] + v[c];
                }
                float n[3] = { 0.25f * sum[0], 0.25f * sum[1], 0.25f * sum[2] };
                const float len2 = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
                if (len2 <= 1e-12f)
                {
                    n[0] = 0.0f; n[1] = 0.0f; n[2] = 1.0f;
                }
                else
                {
                    const float invLen = 1.0f / std::sqrt(len2);
                    n[0] *= invLen; n[1] *= invLen; n[2] *= invLen;
                }
                out[0] = EncodeUnitNormal(n[0]);
                out[1] = EncodeUnitNormal(n[1]);
                out[2] = EncodeUnitNormal(n[2]);
            }
            else if (filter == MipFilter::SrgbColor)
            {
                for (uint32_t c = 0u; c < 3u; ++c)
                {
                    const float avg = 0.25f * (t.srgbToLinear[p00[c]] + t.srgbToLinear[p10[c]]
                                             + t.srgbToLinear[p01[c]] + t.srgbToLinear[p11[c]]);
                    out[c] = EncodeSrgb(t, avg);
                }
            }
            else
            {
                out[0] = Average4(p00[0], p10[0], p01[0], p11[0]);
                out[1] = Average4(p00[1], p10[1], p01[1], p11[1]);
                out[2] = Average4(p00[2], p10[2], p01[2], p11[2]);
            }
            out[3] = Average4(p00[3], p10[3], p01[3], p11[3]);
        }
    }
}

[[nodiscard]] std::vector<uint8_t> GenerateMipChainRGBA8(const std::vector<uint8_t>& baseLevel,
                                                         uint32_t width,
                                                         uint32_t height,
                                                         const TextureMetadata& metadata,
                                                         uint32_t& outMipLevels)
{
    outMipLevels = 1u;
    if (width == 0u || height == 0u || baseLevel.size() != static_cast<size_t>(width) * static_cast<size_t>(height) * 4u)
        return baseLevel;

    if (!metadata.generateMipmaps || (width == 1u && height == 1u))
        return baseLevel;

    outMipLevels = ComputeMipLevelCount(width, height);
    size_t totalBytes = 0u;
    for (uint32_t mip = 0u; mip < outMipLevels; ++mip)
        totalBytes += static_cast<size_t>(std::max(1u, width >> mip)) * std::max(1u, height >> mip) * 4u;

    std::vector<uint8_t> packed(totalBytes);
    std::memcpy(packed.data(), baseLevel.data(), baseLevel.size());

    const MipFilter filter = metadata.semantic == TextureSemantic::Normal ? MipFilter::Normal
        : metadata.colorSpace == ColorSpace::SRGB ? MipFilter::SrgbColor
        : MipFilter::Linear;
    const MipTables& tables = GetMipTables();

    // Each level reads the one before it from the packed chain.
    size_t srcOffset = 0u;
    uint32_t srcWidth = width;
    uint32_t srcHeight = height;
    for (uint32_t mip = 1u; mip < outMipLevels; ++mip)
    {
        const uint32_t dstWidth = std::max(1u, srcWidth >> 1u);
        const uint32_t dstHeight = std::max(1u, srcHeight >> 1u);
        const size_t dstOffset = srcOffset + static_cast<size_t>(srcWidth) * srcHeight * 4u;
        DownsampleLevel(packed.data() + srcOffset, srcWidth, srcHeight,
                        packed.data() + dstOffset, dstWidth, dstHeight, filter, tables);
        srcOffset = dstOffset;
        srcWidth = dstWidth;
        srcHeight = dstHeight;
    }
    return packed;
}

} 

void TextureImporter::ApplyMetadata(TextureAsset& texture, const TextureMetadata& metadata) noexcept
{
    texture.metadata = metadata;
    texture.gpuStatus.dirty = true;
}

void TextureImporter::FlipNormalMapGreenChannel(TextureAsset& texture) noexcept
{
    if (texture.format != TextureFormat::RGBA8_UNORM)
        return;
    for (size_t i = 1u; i < texture.pixelData.size(); i += 4u)
        texture.pixelData[i] = static_cast<uint8_t>(255u - texture.pixelData[i]);
    texture.gpuStatus.dirty = true;
}

bool TextureImporter::Import(const TextureImportRequest& request, TextureAsset& outTexture)
{
    outTexture = {};
    if (request.sourcePath.extension() == ".tex")
        return ImportTextTexture(request, outTexture);

    DecodedImage decoded;
    if (!ImageDecoder::DecodeFromMemory(request.fileBytes.data(), request.fileBytes.size(), decoded))
    {
        Debug::LogError("TextureImporter: image decode failed for '%s'", PathToUtf8(request.sourcePath.filename()).c_str());
        return false;
    }
    return ImportDecodedImage(request, decoded, outTexture);
}

bool TextureImporter::ImportTextTexture(const TextureImportRequest& request, TextureAsset& outTexture)
{
    std::string source(reinterpret_cast<const char*>(request.fileBytes.data()), request.fileBytes.size());
    std::istringstream iss(source);

    uint32_t w = 0u;
    uint32_t h = 0u;
    if (!(iss >> w >> h) || w == 0u || h == 0u)
    {
        Debug::LogError("TextureImporter: .tex header parse failed for '%s'", PathToUtf8(request.sourcePath.filename()).c_str());
        return false;
    }

    outTexture.width = w;
    outTexture.height = h;
    outTexture.depth = 1u;
    outTexture.arraySize = 1u;
    outTexture.format = TextureFormat::RGBA8_UNORM;
    outTexture.metadata.semantic = TextureSemantic::Data;
    outTexture.metadata.normalEncoding = NormalEncoding::None;
    outTexture.metadata.colorSpace = ColorSpace::Linear;
    std::vector<uint8_t> basePixels(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 255u);

    for (uint32_t i = 0u; i < w * h; ++i)
    {
        int r = 255;
        int g = 255;
        int b = 255;
        int a = 255;
        if (!(iss >> r >> g >> b >> a))
            break;
        basePixels[i * 4u + 0u] = static_cast<uint8_t>(r);
        basePixels[i * 4u + 1u] = static_cast<uint8_t>(g);
        basePixels[i * 4u + 2u] = static_cast<uint8_t>(b);
        basePixels[i * 4u + 3u] = static_cast<uint8_t>(a);
    }

    outTexture.metadata = MetadataForRole(outTexture.metadata, request.role);
    outTexture.pixelData = GenerateMipChainRGBA8(basePixels, w, h, outTexture.metadata, outTexture.mipLevels);

    return true;
}

bool TextureImporter::ImportDecodedImage(const TextureImportRequest& request, const DecodedImage& image, TextureAsset& outTexture)
{
    if (!image.IsValid())
        return false;

    outTexture.width = image.width;
    outTexture.height = image.height;
    outTexture.depth = 1u;
    outTexture.arraySize = 1u;

    switch (image.format)
    {
    case DecodedImageFormat::RGBA32F:
    {
        const size_t pixelCount = static_cast<size_t>(image.width) * static_cast<size_t>(image.height) * 4u;
        if (image.bytes.size() != pixelCount * sizeof(float))
            return false;

        outTexture.format = TextureFormat::RGBA16F;
        outTexture.metadata = InferMetadata(request.sourcePath, true);
        outTexture.pixelData.resize(pixelCount * sizeof(uint16_t));
        outTexture.mipLevels = 1u;

        const uint32_t* src = reinterpret_cast<const uint32_t*>(image.bytes.data());
        uint16_t* dst = reinterpret_cast<uint16_t*>(outTexture.pixelData.data());
        for (size_t i = 0; i < pixelCount; ++i)
            dst[i] = Float32BitsToFloat16(src[i]);

        Debug::LogVerbose("TextureImporter: imported HDR texture '%s' %ux%u -> RGBA16F",
            PathToUtf8(request.sourcePath.filename()).c_str(), outTexture.width, outTexture.height);
        return true;
    }
    case DecodedImageFormat::RGBA8:
    {
        outTexture.format = TextureFormat::RGBA8_UNORM;
        outTexture.metadata = MetadataForRole(InferMetadata(request.sourcePath, false), request.role);
        outTexture.pixelData = GenerateMipChainRGBA8(image.bytes, image.width, image.height, outTexture.metadata, outTexture.mipLevels);
        Debug::LogVerbose("TextureImporter: imported texture '%s' %ux%u semantic=%u encoding=%u sRGB=%d",
            PathToUtf8(request.sourcePath.filename()).c_str(), outTexture.width, outTexture.height,
            static_cast<unsigned>(outTexture.metadata.semantic),
            static_cast<unsigned>(outTexture.metadata.normalEncoding),
            IsSRGBColorSpace(outTexture.metadata) ? 1 : 0);
        return true;
    }
    default:
        return false;
    }
}

TextureMetadata TextureImporter::InferMetadata(const std::filesystem::path& path, bool isHdr) noexcept
{
    TextureMetadata metadata{};
    const std::string lower = ToLower(PathToUtf8(path.filename()));

    if (isHdr)
    {
        metadata.semantic = TextureSemantic::HDR;
        metadata.colorSpace = ColorSpace::Linear;
        metadata.normalEncoding = NormalEncoding::None;
        return metadata;
    }

    if (IsLikelyNormalMapName(lower))
    {
        metadata.semantic = TextureSemantic::Normal;
        metadata.normalEncoding = NormalEncoding::RGB;
        metadata.colorSpace = ColorSpace::Linear;
        return metadata;
    }

    if (lower.find("rough") != std::string::npos
        || lower.find("metal") != std::string::npos
        || lower.find("ao") != std::string::npos
        || lower.find("mask") != std::string::npos
        || lower.find("depth") != std::string::npos)
    {
        metadata.semantic = TextureSemantic::Data;
        metadata.normalEncoding = NormalEncoding::None;
        metadata.colorSpace = ColorSpace::Linear;
        return metadata;
    }

    metadata.semantic = TextureSemantic::Color;
    metadata.normalEncoding = NormalEncoding::None;
    metadata.colorSpace = ColorSpace::SRGB;
    return metadata;
}

uint16_t TextureImporter::Float32ToFloat16(float value) noexcept
{
    if (std::isnan(value))
        return static_cast<uint16_t>(0x7E00u);

    if (std::isinf(value))
        return std::signbit(value) ? static_cast<uint16_t>(0xFC00u) : static_cast<uint16_t>(0x7C00u);

    constexpr float kHalfMax = 65504.0f;
    const float clamped = std::clamp(value, -kHalfMax, kHalfMax);
    uint32_t bits = 0u;
    std::memcpy(&bits, &clamped, sizeof(bits));

    const uint32_t sign = (bits >> 16u) & 0x8000u;
    const uint32_t exp32 = (bits >> 23u) & 0xFFu;
    const uint32_t mant32 = bits & 0x7FFFFFu;

    if (exp32 == 0u)
        return static_cast<uint16_t>(sign);

    int32_t exp16 = static_cast<int32_t>(exp32) - 127 + 15;
    if (exp16 <= 0)
        return static_cast<uint16_t>(sign);
    if (exp16 >= 31)
        return static_cast<uint16_t>(sign | 0x7BFFu);

    const uint32_t mantRounded = mant32 + 0x00001000u;
    uint32_t halfExp = static_cast<uint32_t>(exp16);
    uint32_t halfMant = mantRounded >> 13u;

    if (halfMant == 0x0400u)
    {
        halfMant = 0u;
        ++halfExp;
        if (halfExp >= 31u)
            return static_cast<uint16_t>(sign | 0x7BFFu);
    }

    return static_cast<uint16_t>(sign | (halfExp << 10u) | (halfMant & 0x03FFu));
}

}
