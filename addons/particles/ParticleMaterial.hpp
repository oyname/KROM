#pragma once
// =============================================================================
// KROM Engine - addons/particles/ParticleMaterial.hpp
// What a material file (.mat) contributes to particles.
//
// Templates "unlit", "lit" and "pbr-lit" use the built-in fragment shader
// (shaders/particle.ps.hlsl) with base color, emission and material graph.
// "custom" uses the fragment shader of the material; it gets the inputs of
// shaders/krom_particle.hlsl. The vertex stage always is the one of the
// engine. Blending, soft edges and light belong to the emitter.
// See doc/PARTICLE_MATERIALS.md.
// =============================================================================

#include "addons/particles/ParticleComponents.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Types.hpp"
#include "renderer/MaterialTypes.hpp"
#include "renderer/ShaderConstantBufferReflection.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace engine::assets {
class AssetPipeline;
}

namespace engine::particles {

inline constexpr uint32_t kParticleMaterialTextures = 4u;

// PerMaterial (b2) of shaders/particle.ps.hlsl. The part behind uvTransform is
// only declared with a graph.
struct ParticleMaterialConstants
{
    math::Vec4 baseColorFactor{1.f, 1.f, 1.f, 1.f};
    math::Vec4 emissiveFactor{0.f, 0.f, 0.f, 0.f};
    float      metallicFactor = 0.f;
    float      roughnessFactor = 1.f;
    float      alphaCutoff = -1.f;
    int32_t    featureMask = 0;
    math::Vec4 uvTransform{1.f, 1.f, 0.f, 0.f};
    math::Vec4 surfaceParams{1.f, 1.f, 0.5f, 0.f};   // normal strength (below 0: green up), occlusion strength, specular
    math::Vec4 graphOutputs{-1.f, -1.f, 0.f, 0.f};
    std::array<math::Vec4, assets::kMaterialGraphMaxNodes> graphNodes{};
    std::array<math::Vec4, assets::kMaterialGraphMaxTextures * 2u> graphUV{};
};
static_assert(sizeof(ParticleMaterialConstants) == 16u * (6u + assets::kMaterialGraphMaxNodes +
                                                          assets::kMaterialGraphMaxTextures * 2u));

struct ParticleMaterialTexture
{
    uint32_t      slot = 0u;
    TextureHandle texture = TextureHandle::Invalid();   // GPU texture; invalid = white
};

// State of a material file for one frame.
struct ParticleMaterialData
{
    bool graph = false;
    // The material brings its own picture: an emitter without an image then
    // shows it uncut instead of through the soft disc.
    bool ownImage = false;
    bool lit = false;           // light and gloss of the scene; "unlit" shines by itself
    bool doubleSided = false;   // spheres and models also show their inside
    ParticleMaterialConstants constants{};
    std::vector<ParticleMaterialTexture> textures;

    // Template "custom": fragment shader and what it reads by name.
    const assets::ShaderAsset*   shader = nullptr;
    const assets::MaterialAsset* asset = nullptr;
};

// CPU part of the built-in templates, without textures (for tests).
[[nodiscard]] ParticleMaterialData DescribeParticleMaterial(const assets::MaterialAsset& asset);

// Constant block of a custom shader: every reflected field gets the material
// value of the same name (parameters of the file first, then baseColorFactor
// and the other standard fields); unknown names stay 0.
[[nodiscard]] std::vector<uint8_t> PackParticleMaterialConstants(const assets::MaterialAsset& asset,
                                                                 const renderer::ReflectedConstantBuffer& layout);

// Numbers (.mat "float") of the file which the shader reads.
[[nodiscard]] std::vector<ParticleMaterialValue> CollectParticleMaterialValues(const assets::MaterialAsset& asset,
                                                                               const renderer::ReflectedConstantBuffer& layout);

// Writes other values for such numbers into the constant block; unknown names are left out.
void SetParticleMaterialValues(std::span<uint8_t> constants, const renderer::ReflectedConstantBuffer& layout,
                               std::span<const ParticleMaterialValue> values);

// Textures of a custom shader by name: the texture parameters of the file and
// the standard ones (albedo, normal, orm, emissive). resolve gives the GPU
// texture of a path. Slots the engine uses itself (krom_particle.hlsl) are left out.
using ParticleTextureResolver = std::function<TextureHandle(const std::string& path, assets::TextureLoadRole role)>;
[[nodiscard]] std::vector<ParticleMaterialTexture> CollectParticleMaterialTextures(
    const assets::MaterialAsset& asset, const renderer::ReflectedTextureBindings& bindings,
    const ParticleTextureResolver& resolve);

// Reads a material through the asset pipeline. Call it outside of a render pass:
// it may upload textures. false = file missing or broken; error says why.
class ParticleMaterialSource
{
public:
    virtual ~ParticleMaterialSource() = default;
    // refresh: also look for a newer file on disk.
    virtual bool Load(const std::string& path, bool refresh, ParticleMaterialData& out, std::string& error) = 0;
    [[nodiscard]] virtual TextureHandle Texture(const std::string& path, assets::TextureLoadRole role) = 0;
    // Model of an emitter; nullptr = missing or broken. Stays valid until the next call.
    [[nodiscard]] virtual const assets::MeshAsset* Model(const std::string& path) { (void)path; return nullptr; }
};

} // namespace engine::particles
