#pragma once
// =============================================================================
// KROM Engine - renderer/IBLBaker.hpp
//
// Import / Bake layer for Image-Based Lighting.
// Owns all CPU-side IBL math: equirect → cube, irradiance convolution,
// GGX prefilter mip chain. Returns RGBA16F-packed IBLBakedData ready for
// IBLCacheSerializer::Write or IBLResourceLoader::Upload.
//
// No IDevice interaction. Fully backend-neutral.
// =============================================================================
#include "renderer/IBLTypes.hpp"
#include "renderer/Environment.hpp"
#include "assets/AssetRegistry.hpp"
#include <cstdint>

// Forward declaration — avoids pulling the full JobSystem header into every
// translation unit that includes IBLBaker.hpp.
namespace engine::jobs { class JobSystem; }

namespace engine::renderer {

struct IBLSourceStatistics
{
    double meanLuminance = 0.0;
    float maxLuminance = 0.f;
    double changedPixelFraction = 0.0;
};

// Optional CPU bake measurements. No effect on filtering or cache identity.
struct IBLBakeDiagnostics
{
    IBLSourceStatistics source;
    IBLSourceStatistics compressed;
    IBLSourceStatistics lighting;
    float skyMedianLuminance = 0.f;
    float removedSunPeakLuminance = 0.f;
    double removedSunSolidAngle = 0.0;
    float sourcePeakAfterFiltering = 0.f;
};

struct IBLBakeParams
{
    uint32_t environmentSize    = 512u;
    uint32_t irradianceSize     = 64u;
    uint32_t irradianceSamples  = 64u;
    uint32_t prefilterBaseSize  = 128u;
    uint32_t prefilterMipCount  = kIBLPrefilterMipCount;  // shared constant (= 6)
    uint32_t prefilterSamples   = 128u;
    uint32_t brdfLutSize        = 256u;
    uint32_t brdfLutSamples     = 256u;

    // Optional: provide an initialized JobSystem to parallelize expensive bake
    // steps (environment conversion, irradiance convolution, prefilter mip chain). null → single-threaded.
    jobs::JobSystem* jobSystem  = nullptr;
    IBLBakeDiagnostics* diagnostics = nullptr;
    bool removeSunFromLighting = true;
    float rotationDeg = 0.f;   // BakeFromTexture: yaw of the sky
};

class IBLBaker
{
public:
    // -------------------------------------------------------------------------
    // Hashing — deterministic 64-bit source identifiers for cache key.
    // -------------------------------------------------------------------------

    // Hash of raw asset pixel bytes, intensity, sun-removal mode and rotation (FNV-1a chained).
    [[nodiscard]] static uint64_t HashTextureSource(
        const assets::TextureAsset& asset, float intensity, bool removeSunFromLighting = true,
        float rotationDeg = 0.f) noexcept;

    // Hash of each ProceduralSkyDesc field individually in a fixed order.
    // Does NOT hash raw struct bytes — padding-safe and layout-stable.
    [[nodiscard]] static uint64_t HashProceduralSky(
        const ProceduralSkyDesc& sky, float intensity) noexcept;

    // -------------------------------------------------------------------------
    // Baking — CPU convolution → RGBA16F-packed IBLBakedData.
    // Returns IsValid()==false on error.
    // Pass params.jobSystem != nullptr to enable multi-threaded baking.
    // -------------------------------------------------------------------------

    [[nodiscard]] static IBLBakedData BakeFromTexture(
        const assets::TextureAsset& asset,
        float                       intensity,
        const IBLBakeParams&        params = {});

    [[nodiscard]] static IBLBakedData BakeFromProceduralSky(
        const ProceduralSkyDesc& sky,
        float                    intensity,
        const IBLBakeParams&     params = {});

    // Bake from six captured cube faces (linear RGB floats, 3 per pixel).
    // Layout: face-major in the order +X, -X, +Y, -Y, +Z, -Z; within a face
    // rows top to bottom. Pixel (x, y) of face f looks along the direction the
    // runtime samples for that texel (D3D cube convention: +X face has +Y up and
    // -Z to the right). The faces become the environment cube directly, so
    // params.environmentSize is ignored and faceSize is used instead.
    [[nodiscard]] static IBLBakedData BakeFromCubeFaces(
        const float*         rgbFaces,
        uint32_t             faceSize,
        const IBLBakeParams& params = {});
};

} // namespace engine::renderer
