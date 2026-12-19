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
// so one layer serves every cutoff and factor. A material graph that cuts the
// shape (renderer/MaterialGraphOpacity.hpp) takes one of two ways:
//   - It samples one texture at scaled and moved mesh coordinates: the layer of
//     that texture, with the transform of the graph. Where time moves it, the
//     values are worked out again every frame (SceneBvhAlpha::animation).
//   - Anything else that only depends on the mesh coordinates is evaluated into
//     a layer of its own by a worker job. The material keeps what it had until
//     the job is done (opaque at first).
// What neither covers stays opaque and is reported once: an own shadow shader,
// a graph that uses the position in the world or animates more than the place of
// one texture, block-compressed textures, more than kMaxLayers layers at a time.
//
// Render thread only (extraction). Per frame: BeginUpdate, Resolve, Commit.
// =============================================================================
#include "addons/mesh_renderer/MeshSceneBvh.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/MaterialGraphOpacity.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace engine::assets { struct TextureAsset; }
namespace engine::jobs { class JobSystem; }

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
    // Graphs evaluated at a time; the others wait. Each holds copies of its textures.
    static constexpr uint32_t kMaxBakes = 4u;
    static constexpr size_t kMaxBakeBytes = 256u * 1024u * 1024u;   // source mips, all workers together

    struct Stats
    {
        uint32_t materials = 0u;     // alpha-tested materials in use
        uint32_t layers = 0u;        // in use
        uint32_t capacity = 0u;      // of the array
        uint32_t unsupported = 0u;   // materials that stay opaque
        uint32_t animated = 0u;      // materials whose holes move
        uint32_t baked = 0u;         // layers evaluated from a graph
        uint32_t baking = 0u;        // materials that wait for such a layer
        uint32_t bakeJobs = 0u;      // evaluations at work
    };

    // Evaluates graphs on the workers; without one, in place.
    void SetJobSystem(jobs::JobSystem* jobs) noexcept { m_jobs = jobs; }
    // time: timeData.x of the frame's shaders.
    void BeginUpdate(const MaterialSystem* materials, const assets::AssetRegistry* registry, uint64_t frame,
                     float time = 0.f);
    // Uploads new layers. False: the array could not be created.
    bool Commit(IDevice& device);
    void Release(IDevice& device);

    [[nodiscard]] collision::SceneBvhAlpha Resolve(MaterialHandle material) override;
    void Touch(const std::vector<MaterialHandle>& used) override;
    void ReportNoRepeat(MaterialHandle material) override;
    [[nodiscard]] uint64_t Version() const noexcept override { return m_version; }

    [[nodiscard]] TextureHandle Texture() const noexcept { return m_texture; }
    [[nodiscard]] Stats GetStats() const noexcept;
    // The layers as the GPU has them, for the CPU traversal. uvs is left to the caller.
    [[nodiscard]] collision::BvhAlphaContext CpuLayers() const noexcept;

private:
    // The shape of a graph: what a baked layer, or an animation, stands for.
    struct GraphShape
    {
        MaterialGraphValues values{};   // CanonicalGraphShape
        std::array<TextureHandle, kGraphOpacityTextures> textures{};   // invalid where not used
        [[nodiscard]] bool operator==(const GraphShape& o) const noexcept
        {
            return textures == o.textures && SameGraphValues(values, o.values);
        }
    };
    // Shared with the worker job; outlives this object while the job runs.
    struct Bake;
    struct Animation
    {
        GraphShape shape{};
        float cutoff = 0.f;   // divided by the factors
    };
    struct Entry
    {
        collision::SceneBvhAlpha alpha{};
        uint64_t revision = 0u;
        uint64_t lastUsed = 0u;
        int32_t  layer = -1;          // keeps the layer alive even if the result needs no texture
        bool     unsupported = false;
        bool     noLayer = false;     // the array was full: tried again when a layer is free
        bool     baking = false;      // tried again every frame
        std::shared_ptr<Bake> pending;   // reserves a layer until the last consumer leaves
        std::unique_ptr<Animation> animation;   // set while alpha.animation is
    };
    struct Layer
    {
        TextureHandle source{};       // a texture, or
        std::shared_ptr<const GraphShape> shape;   // ... a graph; neither: free
        uint8_t  minimum = 255u;
        uint8_t  maximum = 0u;
        bool     dirty = true;
        uint64_t lastUsed = 0u;
        uint64_t content = 0u;        // SceneBvhAlpha::content
        [[nodiscard]] bool Free() const noexcept { return !source.IsValid() && !shape; }
        void Clear() noexcept { source = TextureHandle::Invalid(); shape.reset(); }
    };
    enum class Acquired : uint8_t { Yes, No, Failed, Full, Pending, TooLarge };

    void Evaluate(MaterialHandle material, Entry& entry);
    // The alpha at m_time of an entry with an animation. threshold and transform only.
    void Animate(Entry& entry) const;
    // Layer of a texture, or -1: unsupported, or (outFull) no layer free.
    int32_t AcquireLayer(TextureHandle source, bool& outFull);
    // Layer of an evaluated graph; starts the evaluation where there is none.
    Acquired AcquireBaked(const GraphShape& shape, Entry& entry);
    Acquired StartBake(const GraphShape& shape, std::shared_ptr<Bake>& bake);
    [[nodiscard]] bool HasSpace() const noexcept;
    void RetireBakes();
    [[nodiscard]] uint32_t RunningBakes() const noexcept;
    // A layer nobody uses, or a new one; -1 when the array is full.
    int32_t FreeLayer();
    void FillLayer(int32_t layer, const uint8_t* texels);
    bool Decode(TextureHandle source, uint8_t* out) const;

    const MaterialSystem* m_materials = nullptr;
    const assets::AssetRegistry* m_registry = nullptr;
    jobs::JobSystem* m_jobs = nullptr;
    float m_time = 0.f;
    uint64_t m_lastAnimation = 0u;
    uint64_t m_lastContent = 0u;
    std::vector<std::weak_ptr<Bake>> m_bakes;   // owned by workers and waiting entries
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

// Linear color of an R8, RG8, RGBA8 or RGBA16F image: its smallest mip that is
// not below size. Keep its original coordinates even for images without mips.
// srgb: the GPU decodes the color. False: cannot be read.
[[nodiscard]] bool ReadGraphImage(assets::TextureAsset texture, uint32_t size, bool srgb, MaterialGraphImage& out);

} // namespace engine::renderer::addons::scene_bvh
