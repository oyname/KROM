#pragma once
// =============================================================================
// Opacity of the alpha-tested materials for rays (scene BVH).
//
// Each albedo texture an alpha-tested material uses gets a layer of one R8 2D
// array (its alpha, kLayerSize squared). Resolve() turns a material into the
// values the traversal tests with (collision::SceneBvhAlpha). The reference is
// the raster shadow pass (shaders/shadow.ps.hlsl, shadow_pbr.ps.hlsl,
// quad_unlit.ps.hlsl):
//
//   texture alpha * baseColorFactor.a * opacityFactor >= alphaCutoff
//
// so one layer serves every cutoff and factor. What it cannot express stays
// opaque and is reported once: an own shadow shader, a material graph that
// changes the opacity or its coordinates (renderer/MaterialGraphCutout.hpp), a
// block-compressed albedo texture, more than kMaxLayers textures at a time.
//
// Render thread only (extraction). Per frame: BeginUpdate, Resolve, Commit.
// =============================================================================
#include "addons/mesh_renderer/MeshSceneBvh.hpp"
#include "renderer/IDevice.hpp"
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace engine::assets { struct TextureAsset; }

namespace engine::renderer::addons::scene_bvh {

class AlphaMaterials final : public mesh_renderer::IAlphaMaterials
{
public:
    static constexpr uint32_t kLayerSize = 512u;
    static constexpr uint32_t kMinLayers = 4u;
    static constexpr uint32_t kMaxLayers = 64u;
    // A material no scene BVH used for this many frames is dropped, its layer
    // with the last one. Longer than any frame is in flight.
    static constexpr uint64_t kKeepFrames = 120u;

    struct Stats
    {
        uint32_t materials = 0u;     // alpha-tested materials in use
        uint32_t layers = 0u;        // in use
        uint32_t capacity = 0u;      // of the array
        uint32_t unsupported = 0u;   // materials that stay opaque
    };

    void BeginUpdate(const MaterialSystem* materials, const assets::AssetRegistry* registry, uint64_t frame);
    // Uploads new layers. False: the array could not be created.
    bool Commit(IDevice& device);
    void Release(IDevice& device);

    [[nodiscard]] collision::SceneBvhAlpha Resolve(MaterialHandle material) override;
    void Touch(const std::vector<MaterialHandle>& used) override;
    [[nodiscard]] uint64_t Version() const noexcept override { return m_version; }

    [[nodiscard]] TextureHandle Texture() const noexcept { return m_texture; }
    [[nodiscard]] Stats GetStats() const noexcept;
    // The layers as the GPU has them, for the CPU traversal. uvs is left to the caller.
    [[nodiscard]] collision::BvhAlphaContext CpuLayers() const noexcept;

private:
    struct Entry
    {
        collision::SceneBvhAlpha alpha{};
        uint64_t revision = 0u;
        uint64_t lastUsed = 0u;
        int32_t  layer = -1;          // keeps the layer alive even if the result needs no texture
        bool     unsupported = false;
        bool     noLayer = false;     // the array was full: tried again when a layer is free
    };
    struct Layer
    {
        TextureHandle source{};       // invalid: free
        uint8_t  minimum = 255u;
        uint8_t  maximum = 0u;
        bool     dirty = true;
        uint64_t lastUsed = 0u;
    };

    void Evaluate(MaterialHandle material, Entry& entry);
    // Layer of a texture, or -1: unsupported, or (outFull) no layer free.
    int32_t AcquireLayer(TextureHandle source, bool& outFull);
    bool Decode(TextureHandle source, uint8_t* out) const;

    const MaterialSystem* m_materials = nullptr;
    const assets::AssetRegistry* m_registry = nullptr;
    uint64_t m_frame = 0u;
    uint64_t m_version = 0u;
    std::unordered_map<uint32_t, Entry> m_entries;   // by MaterialHandle::value
    std::unordered_set<uint32_t> m_reported;         // materials already warned about
    std::vector<Layer> m_layers;
    std::vector<uint8_t> m_texels;                   // all layers, one after the other
    TextureHandle m_texture{};
    uint32_t m_capacity = 0u;                        // layers of m_texture
    // Replaced by a larger one; a view of the same frame may still use it.
    TextureHandle m_retired{};
    uint64_t m_retiredFrame = 0u;
};

// Alpha channel of an RGBA8 or RGBA16F image with mips, resampled to size
// squared: from the smallest mip that is not below it, averaged where that is
// larger. False: the format holds no alpha this can read.
[[nodiscard]] bool ResampleAlpha(const assets::TextureAsset& texture, uint32_t size, uint8_t* out);

} // namespace engine::renderer::addons::scene_bvh
