#pragma once
// Reads material values and textures for passes that do not draw with the
// material (surface cache materials, alpha test of the scene BVH).
#include "assets/MaterialGraph.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include <array>
#include <cstdint>
#include <string_view>

namespace engine::renderer::addons::scene_bvh {

// Where a graph's textures are in the material (AddMaterialGraphParameters).
inline constexpr std::array<uint32_t, assets::kMaterialGraphMaxTextures> kGraphTextureSlots{
    13u, 9u, TexSlots::GraphTexture2, TexSlots::GraphTexture3 };

// The values of a material live in its parameter list (parameterOverrides). The
// parameter blob holds no constants: MaterialSystem::GetCBData fills the
// constant buffer of a draw from the list. Reading the blob gave zero for every
// material, so no surface reflected any light in the cache: only the sky lit a
// scene, and an enclosed room stayed black whatever lamp was in it.
[[nodiscard]] inline const MaterialParam* FindParameter(const MaterialInstance& inst, std::string_view name)
{
    for (const MaterialParam& param : inst.parameterOverrides)
        if (param.name == name)
            return &param;
    return nullptr;
}

[[nodiscard]] inline float ReadFloat(const MaterialInstance& inst, std::string_view name, float fallback,
                                     uint32_t component = 0u)
{
    const MaterialParam* param = FindParameter(inst, name);
    return param ? param->value.f[component] : fallback;
}

// The texture of a slot: from the parameter list, also when it holds none (the
// blob follows only with the next draw), else what the blob holds.
[[nodiscard]] inline TextureHandle MaterialTexture(const MaterialParameterLayout& layout, const MaterialInstance& inst,
                                                   uint32_t binding)
{
    const int32_t index = layout.FindSlotIndexByBinding(binding, MaterialParameterType::Texture2D);
    if (index < 0)
        return TextureHandle::Invalid();
    if (const MaterialParam* param = FindParameter(inst, layout.slots[static_cast<uint32_t>(index)].Name());
        param)
        return param->texture;
    return inst.parameters.GetTexture(static_cast<uint32_t>(index));
}

} // namespace engine::renderer::addons::scene_bvh
