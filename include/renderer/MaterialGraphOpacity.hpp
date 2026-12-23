#pragma once
// =============================================================================
// The opacity a material graph gives an alpha-tested material, worked out on
// the CPU for the rays through the scene BVH (addons/scene_bvh/AlphaMaterials).
// Reference: EvaluateMaterialGraph in shaders/pbr_material_graph.hlsl.
//
// Most graphs sample one texture at scaled and moved mesh coordinates. That
// fits the values an instance of the BVH has anyway (Source::Texture), also
// while time moves them. What does not fit but only depends on the mesh
// coordinates is evaluated into an opacity plane once (Source::Baked).
// =============================================================================
#include "assets/MaterialGraph.hpp"
#include "renderer/MaterialInstance.hpp"
#include <array>
#include <cstdint>
#include <functional>

namespace engine::renderer {

// The graph part of PerMaterial, as the shaders read it.
struct MaterialGraphValues
{
    math::Vec4 outputs{-1.f, -1.f, 0.f, 0.f};
    std::array<math::Vec4, assets::kMaterialGraphMaxNodes> nodes{};
    std::array<math::Vec4, assets::kMaterialGraphMaxTextures * 2> uv{};
    // The material's own transform, where a graph links only one half of it
    // (KromGraphDirectUV). ReadMaterialGraphValues reads the values of Lit and
    // Unlit; the PBR shaders take the material's uvScale and uvOffset instead.
    math::Vec2 directScale{1.f, 1.f};
    math::Vec2 directOffset{0.f, 0.f};
    bool hasAlbedo = false;
    bool boxProjection = false;

    [[nodiscard]] int NodeCount() const noexcept;
    [[nodiscard]] int BaseColor() const noexcept;   // instruction, or -1
};

[[nodiscard]] MaterialGraphValues ReadMaterialGraphValues(const MaterialInstance& instance) noexcept;

// Which instructions the cut-out shape depends on (bit per instruction).
struct MaterialGraphShapeNeeds
{
    uint32_t alpha = 0u;     // by their alpha
    uint32_t values = 0u;    // by their color
    bool animated = false;   // on the time too
};
// Instructions whose alpha is 1 everywhere.
[[nodiscard]] uint32_t MaterialGraphOpaqueNodes(const MaterialGraphValues& graph) noexcept;
[[nodiscard]] MaterialGraphShapeNeeds MaterialGraphShape(const MaterialGraphValues& graph, uint32_t opaque) noexcept;

// Whether the mean colour, emission or metallic share changes with the time.
// Textures that only move over the surface keep their mean and do not count.
[[nodiscard]] bool MaterialGraphLightAnimated(const MaterialGraphValues& graph) noexcept;

// Texture slots of the opacity: the graph's own, then the albedo texture.
inline constexpr int kGraphOpacityAlbedo = static_cast<int>(assets::kMaterialGraphMaxTextures);
inline constexpr size_t kGraphOpacityTextures = assets::kMaterialGraphMaxTextures + 1u;

struct MaterialGraphOpacity
{
    enum class Source : uint8_t
    {
        Opaque,        // alpha 1 everywhere
        Texture,       // alpha of `slot` at uv * uvScale + uvOffset, times gain plus bias
        Baked,         // a function of the mesh coordinates alone: BakeMaterialGraphOpacity
        Unsupported,   // see reason
    };
    Source source = Source::Opaque;
    int slot = -1;
    math::Vec2 uvScale{1.f, 1.f};
    math::Vec2 uvOffset{0.f, 0.f};
    float gain = 1.f;
    float bias = 0.f;
    bool animated = false;        // Texture: the values hold for this time only
    bool animatedLevel = false;   // ... gain and bias among them
    bool repeats = true;          // Baked: the plane of 0..1 repeats outside of it
    const char* reason = "";
};

// The factors of the material (baseColorFactor.a, opacityFactor) are not part
// of it. time: timeData.x of the frame. source and slot do not depend on it.
[[nodiscard]] MaterialGraphOpacity EvaluateMaterialGraphOpacity(const MaterialGraphValues& graph, float time) noexcept;

// Only what the shape depends on; the rest is zero. Two materials (or one
// before and after an edit) with the same shape compare equal. usedTextures:
// bit per compact slot (kGraphOpacityAlbedo included). originalSlots maps
// those slots back to material bindings.
using GraphTextureSlots = std::array<size_t, kGraphOpacityTextures>;
[[nodiscard]] MaterialGraphValues CanonicalGraphShape(const MaterialGraphValues& graph, uint32_t& usedTextures,
                                                      GraphTextureSlots* originalSlots = nullptr) noexcept;
[[nodiscard]] bool SameGraphValues(const MaterialGraphValues& a, const MaterialGraphValues& b) noexcept;

// One texture for the bake: linear color, repeated. Empty: white, as an unbound one.
struct MaterialGraphImage
{
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::function<math::Vec4(size_t)> texel;   // owns the selected mip in its native format
    [[nodiscard]] math::Vec4 Sample(float u, float v) const noexcept;   // bilinear
};
using MaterialGraphImages = std::array<MaterialGraphImage, kGraphOpacityTextures>;

// The graph's alpha over mesh coordinates 0..1, size squared texels. For
// graphs EvaluateMaterialGraphOpacity calls Baked; any thread.
void BakeMaterialGraphOpacity(const MaterialGraphValues& graph, const MaterialGraphImages& images,
                              uint32_t size, uint8_t* out);

} // namespace engine::renderer
