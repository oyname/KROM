#pragma once
// =============================================================================
// KROM Engine - addons/sprite2d/SpriteRenderer.hpp
// Draws a SpriteDrawList into the HDR scene colour of one view, in the late
// scene pass right before the particles: tested against the depth of the 3D
// scene, never written. One draw call per batch (same picture, filter, blend).
// 2D light in the shader: ambient plus up to 16 point lights for lit batches,
// with the sheet's normal map when it has one.
// =============================================================================
#include "addons/sprite2d/SpriteBatch.hpp"
#include "renderer/FrameRingBuffer.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderPipelineTypes.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace engine::assets { enum class ShaderTargetProfile : uint8_t; }

namespace engine::sprite2d {

// Picture for a texture: RGBA8 row by row from the top.
struct SpriteImage
{
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::vector<uint8_t> rgba;
    bool srgb = true;
};

// Loads the picture of an asset path; false = cannot be loaded (logged once).
using SpriteImageLoader = std::function<bool(const std::string& path, SpriteImage& out)>;

// Pixels with exactly this colour become transparent (old pictures without alpha).
void ApplySpriteColorKey(SpriteImage& image, const uint8_t key[3]) noexcept;

class SpriteRenderer
{
public:
    SpriteRenderer() = default;
    ~SpriteRenderer() { OnDeviceShutdown(); }
    SpriteRenderer(const SpriteRenderer&) = delete;
    SpriteRenderer& operator=(const SpriteRenderer&) = delete;

    void SetImageLoader(SpriteImageLoader loader) { m_loader = std::move(loader); }
    // Colour key of a picture path, applied when its texture is made.
    void SetColorKey(const std::string& path, bool use, const uint8_t key[3]);

    // viewProjection including the clip-space adjustment of the device.
    // Outside of a render pass: creates missing textures and uploads the
    // vertices. False when there is nothing to draw.
    bool Prepare(renderer::IDevice& device, const math::Mat4& viewProjection, const SpriteDrawList& list);
    // Inside the late scene pass.
    void Draw(const renderer::RGExecContext& execCtx);
    void ClearTextures() noexcept;
    void OnDeviceShutdown() noexcept;

    // Texture of a picture once made (for tests and the editor); Invalid otherwise.
    [[nodiscard]] TextureHandle Texture(const std::string& path) const;

private:
    struct Batch
    {
        TextureHandle texture = TextureHandle::Invalid();
        TextureHandle normal = TextureHandle::Invalid();   // Invalid = flat
        SpriteFilter  filter = SpriteFilter::Point;
        SpriteBlend   blend = SpriteBlend::Alpha;
        bool          lit = false;
        uint32_t      first = 0u, count = 0u;
    };

    bool EnsurePipelines(renderer::IDevice& device);
    TextureHandle EnsureTexture(renderer::IDevice& device, const std::string& path, bool normalMap);

    renderer::IDevice* m_device = nullptr;
    uint32_t m_pointSampler = 0u;
    uint32_t m_linearSampler = 0u;
    SpriteImageLoader m_loader;
    struct ColorKey { bool use = false; uint8_t rgb[3] = {}; };
    std::unordered_map<std::string, ColorKey> m_colorKeys;
    std::unordered_map<std::string, TextureHandle> m_textures;   // Invalid = failed, not tried again
    std::unordered_map<std::string, TextureHandle> m_normalTextures;
    ShaderHandle m_vertexShader = ShaderHandle::Invalid();
    ShaderHandle m_fragmentShader = ShaderHandle::Invalid();
    std::array<PipelineHandle, kSpriteBlendCount> m_pipelines{};
    bool m_shadersFailed = false;
    TextureHandle m_white = TextureHandle::Invalid();   // normal map slot of sprites without one
    renderer::FrameRingBuffer m_vertexBuffers;
    renderer::FrameRingBuffer m_constantBuffers;
    std::vector<Batch> m_batches;
    bool m_ready = false;
};

// Compiles the sprite shaders for a target without a device (tests).
[[nodiscard]] bool CompileSpriteShaders(assets::ShaderTargetProfile target, std::string* error);

} // namespace engine::sprite2d
