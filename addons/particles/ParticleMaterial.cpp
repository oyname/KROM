#include "addons/particles/ParticleMaterial.hpp"

#include "assets/MaterialGraph.hpp"
#include "renderer/ShaderBindingModel.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <initializer_list>

namespace engine::particles {
namespace {

// Feature bits of shaders/particle.ps.hlsl (KROM_PARTICLE_MATERIAL_*).
constexpr int32_t kBaseTexture = 1;
constexpr int32_t kEmissiveTexture = 2;
constexpr int32_t kOwnColor = 4;
constexpr int32_t kNormalTexture = 8;
constexpr int32_t kOrmTexture = 16;
constexpr int32_t kOcclusionTexture = 32;

// Is type among the nodes that id depends on?
bool GraphUses(const assets::MaterialGraph& graph, uint32_t id, assets::MaterialNodeType type)
{
    std::vector<uint32_t> open{id}, seen;
    while (!open.empty())
    {
        const uint32_t current = open.back();
        open.pop_back();
        const assets::MaterialGraphNode* node = current != 0u ? graph.Find(current) : nullptr;
        if (!node || std::find(seen.begin(), seen.end(), current) != seen.end())
            continue;
        if (node->type == type)
            return true;
        seen.push_back(current);
        open.insert(open.end(), {node->a, node->b, node->c, node->uvScaleLink, node->uvOffsetLink, node->uvScrollLink});
    }
    return false;
}

// Does the base color show a texture directly (also behind an Opacity node)?
bool GraphShowsTexture(const assets::MaterialGraph& graph)
{
    const assets::MaterialGraphNode* node = graph.Find(graph.baseColor);
    for (size_t i = 0u; node && node->type == assets::MaterialNodeType::Opacity && i < assets::kMaterialGraphMaxNodes; ++i)
        node = graph.Find(node->a);
    return node && node->type == assets::MaterialNodeType::Texture && !node->texturePath.empty();
}

bool EngineOwnsSlot(uint32_t slot)
{
    using renderer::TexSlots;
    using renderer::BufSRVSlots;
    for (const uint32_t used : {TexSlots::ShadowMap, TexSlots::IBLIrradiance, TexSlots::PassSRV0,
                                BufSRVSlots::LightBuffer, BufSRVSlots::TileHeaders, BufSRVSlots::LightIndices,
                                BufSRVSlots::ShadowLights, BufSRVSlots::ShadowViews,
                                TexSlots::FeatureCubeArray, TexSlots::FeatureTexture, TexSlots::Feature2DBase + 2u})
        if (slot == used)
            return true;
    return false;
}

// "tAlbedo", "uAlbedo", "albedo" and "albedoMap" name the same texture.
std::string PlainTextureName(std::string_view name)
{
    if (name.size() > 1u && (name[0] == 't' || name[0] == 'u') && std::isupper(static_cast<unsigned char>(name[1])))
        name.remove_prefix(1u);
    std::string plain(name);
    std::transform(plain.begin(), plain.end(), plain.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (plain.size() > 3u && plain.ends_with("map"))
        plain.resize(plain.size() - 3u);
    return plain;
}

} // namespace

ParticleMaterialData DescribeParticleMaterial(const assets::MaterialAsset& asset)
{
    ParticleMaterialData data{};
    data.asset = &asset;
    ParticleMaterialConstants& c = data.constants;
    c.baseColorFactor = asset.baseColorFactor;
    const math::Vec3 emissive = asset.RuntimeEmissive();
    c.emissiveFactor = {emissive.x, emissive.y, emissive.z, 0.f};
    c.metallicFactor = asset.PbrMetallic();
    c.roughnessFactor = asset.PbrRoughness();
    c.surfaceParams = {asset.PbrNormalStrength(), asset.PbrOcclusion(), asset.PbrSpecular(), 0.f};
    data.doubleSided = asset.doubleSided;
    data.lit = asset.templateName != "unlit" && asset.templateName != "custom";
    c.alphaCutoff = asset.alphaMode == assets::MaterialAlphaMode::Mask ? asset.alphaCutoff : -1.f;
    c.uvTransform = {asset.uvScale.x, asset.uvScale.y, asset.uvOffset.x, asset.uvOffset.y};
    if (!asset.baseColorTexture.path.empty())
        c.featureMask |= kBaseTexture;
    if (!asset.emissiveTexture.path.empty())
        c.featureMask |= kEmissiveTexture;
    if (!asset.PbrNormalPath().empty())
        c.featureMask |= kNormalTexture;
    if (!asset.PbrOrmPath().empty())
        c.featureMask |= kOrmTexture;
    if (!asset.occlusionTexture.path.empty())
        c.featureMask |= kOcclusionTexture;

    const assets::CompiledMaterialGraph graph = assets::CompileMaterialGraph(asset.graph);
    data.graph = asset.templateName != "custom" && graph.Active();
    // A linked base color replaces the image of the material.
    const bool graphColor = data.graph && graph.outputs.x >= 0.f;
    data.ownImage = graphColor ? GraphShowsTexture(asset.graph) : !asset.baseColorTexture.path.empty();
    if (data.graph)
    {
        if (GraphUses(asset.graph, asset.graph.baseColor, assets::MaterialNodeType::ParticleColor) ||
            GraphUses(asset.graph, asset.graph.emissive, assets::MaterialNodeType::ParticleColor))
            c.featureMask |= kOwnColor;
        // Same packing as renderer::SetMaterialGraph.
        c.graphOutputs = graph.outputs;
        c.graphNodes = graph.instructions;
        const std::array directUV{graph.directUVLinks, asset.uvScale, asset.uvOffset,
                                  math::Vec2{static_cast<float>(graph.normalOutput + 1),
                                             static_cast<float>(graph.specularOutput + 1)}};
        for (size_t i = 0u; i < assets::kMaterialGraphMaxTextures; ++i)
        {
            c.graphUV[i * 2u] = graph.textureUV[i];
            c.graphUV[i * 2u + 1u] = {graph.textureScroll[i].x, graph.textureScroll[i].y, directUV[i].x, directUV[i].y};
        }
    }
    return data;
}

std::vector<uint8_t> PackParticleMaterialConstants(const assets::MaterialAsset& asset,
                                                   const renderer::ReflectedConstantBuffer& layout)
{
    std::vector<uint8_t> bytes(layout.byteSize, 0u);
    const auto write = [&](const renderer::ReflectedCBField& field, const void* value, size_t size) {
        if (field.byteOffset < bytes.size())
            std::memcpy(bytes.data() + field.byteOffset, value,
                        std::min({size, size_t(field.byteSize), bytes.size() - field.byteOffset}));
    };
    const math::Vec3 emissive = asset.RuntimeEmissive();
    int32_t featureMask = 0;   // as for custom materials on meshes (UnlitMaterial.cpp)
    if (!asset.baseColorTexture.path.empty()) featureMask |= 2;
    if (!asset.emissiveTexture.path.empty()) featureMask |= 1 << 11;
    const struct { const char* name; std::array<float, 4> value; } standard[] = {
        {"baseColorFactor", {asset.baseColorFactor.x, asset.baseColorFactor.y, asset.baseColorFactor.z, asset.baseColorFactor.w}},
        {"emissiveFactor", {emissive.x, emissive.y, emissive.z, 1.f}},
        {"metallicFactor", {asset.metallicFactor}},
        {"roughnessFactor", {asset.roughnessFactor}},
        {"normalStrength", {asset.PbrNormalStrength()}},
        {"normalScale", {asset.normalScale}},
        {"occlusionStrength", {asset.occlusionStrength}},
        {"opacityFactor", {asset.baseColorFactor.w}},
        {"alphaCutoff", {asset.alphaCutoff}},
        {"uvScale", {asset.uvScale.x, asset.uvScale.y}},
        {"uvOffset", {asset.uvOffset.x, asset.uvOffset.y}},
    };
    for (const renderer::ReflectedCBField& field : layout.fields)
    {
        if (field.name == "materialFeatureMask")
        {
            write(field, &featureMask, sizeof(featureMask));
            continue;
        }
        const auto known = std::find_if(std::begin(standard), std::end(standard),
                                        [&](const auto& entry) { return field.name == entry.name; });
        if (known != std::end(standard))
        {
            write(field, known->value.data(), sizeof(known->value));
            continue;
        }
        const auto param = std::find_if(asset.params.begin(), asset.params.end(),
                                        [&](const assets::MaterialParam& p) { return p.name == field.name; });
        if (param == asset.params.end())
            continue;
        using Type = assets::MaterialParam::Type;
        if (param->type == Type::Int)
            write(field, &param->value.i, sizeof(int32_t));
        else if (param->type == Type::Bool)
        {
            const int32_t value = param->value.b ? 1 : 0;
            write(field, &value, sizeof(value));
        }
        else if (param->type != Type::Texture)
        {
            const size_t count = param->type == Type::Float ? 1u : param->type == Type::Vec2 ? 2u : param->type == Type::Vec3 ? 3u : 4u;
            write(field, param->value.f, count * sizeof(float));
        }
    }
    return bytes;
}

std::vector<ParticleMaterialValue> CollectParticleMaterialValues(const assets::MaterialAsset& asset,
                                                                 const renderer::ReflectedConstantBuffer& layout)
{
    std::vector<ParticleMaterialValue> values;
    for (const assets::MaterialParam& param : asset.params)
        if (param.type == assets::MaterialParam::Type::Float &&
            std::any_of(layout.fields.begin(), layout.fields.end(), [&](const auto& field) { return field.name == param.name; }))
            values.push_back({param.name, param.value.f[0]});
    return values;
}

void SetParticleMaterialValues(std::span<uint8_t> constants, const renderer::ReflectedConstantBuffer& layout,
                               std::span<const ParticleMaterialValue> values)
{
    for (const ParticleMaterialValue& value : values)
        for (const renderer::ReflectedCBField& field : layout.fields)
            if (field.name == value.name && field.byteSize == sizeof(float) &&
                size_t(field.byteOffset) + sizeof(float) <= constants.size())
                std::memcpy(constants.data() + field.byteOffset, &value.value, sizeof(float));
}

std::vector<ParticleMaterialTexture> CollectParticleMaterialTextures(
    const assets::MaterialAsset& asset, const renderer::ReflectedTextureBindings& bindings,
    const ParticleTextureResolver& resolve)
{
    const assets::MaterialAsset linked = asset.WithGraphTextures();
    std::vector<ParticleMaterialTexture> textures;
    for (const auto& [name, slot] : bindings)
    {
        if (EngineOwnsSlot(slot) || name == "tIBLPrefiltered")   // the latter: KROM_PARTICLE_SURFACE
            continue;
        using Role = assets::TextureLoadRole;
        std::string path;
        Role role = Role::Auto;
        const auto param = std::find_if(asset.params.begin(), asset.params.end(), [&, &wanted = name](const assets::MaterialParam& p) {
            return p.type == assets::MaterialParam::Type::Texture && p.name == wanted;
        });
        if (param != asset.params.end())
            path = param->texturePath;
        else
        {
            const std::string plain = PlainTextureName(name);
            if (plain == "albedo" || plain == "basecolor")
                path = linked.baseColorTexture.path;
            else if (plain == "normal")
            {
                path = linked.normalTexture.path;
                role = Role::NormalMap;
            }
            else if (plain == "orm")
            {
                path = linked.metallicRoughnessTexture.path;
                role = Role::LinearData;
            }
            else if (plain == "emissive")
                path = linked.emissiveTexture.path;
        }
        textures.push_back({slot, path.empty() || !resolve ? TextureHandle::Invalid() : resolve(path, role)});
    }
    std::sort(textures.begin(), textures.end(), [](const auto& a, const auto& b) { return a.slot < b.slot; });
    return textures;
}

} // namespace engine::particles
