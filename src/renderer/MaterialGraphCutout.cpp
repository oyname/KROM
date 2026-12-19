#include "renderer/MaterialGraphCutout.hpp"
#include "renderer/MaterialGraphOpacity.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"

namespace engine::renderer {

MaterialGraphCutout EvaluateMaterialGraphCutout(const MaterialInstance& instance) noexcept
{
    const MaterialGraphValues graph = ReadMaterialGraphValues(instance);
    const uint32_t opaque = MaterialGraphOpaqueNodes(graph);
    const MaterialGraphShapeNeeds needs = MaterialGraphShape(graph, opaque);
    MaterialGraphCutout cutout{};
    if (const int base = graph.BaseColor(); base >= 0)
    {
        // The graph's color replaces the albedo texture with its alpha.
        cutout.constantAlpha = ((opaque >> base) & 1u) != 0u;
        cutout.active = !cutout.constantAlpha || graph.hasAlbedo;
    }
    else
        cutout.active = graph.hasAlbedo && !graph.boxProjection && needs.values != 0u;
    if (!cutout.active)
        return {};
    cutout.animated = needs.animated;
    return cutout;
}

MaterialGraphCutout GetMaterialGraphCutout(const MaterialSystem& materials, MaterialHandle material) noexcept
{
    const ShaderVariantFlag flags = MaterialRuntimeBridge::BuildShaderVariantFlags(materials, material);
    const MaterialInstance* instance = materials.GetInstance(material);
    if (!instance || !HasFlag(flags, ShaderVariantFlag::AlphaTest) || !HasFlag(flags, ShaderVariantFlag::MaterialGraph))
        return {};
    return EvaluateMaterialGraphCutout(*instance);
}

} // namespace engine::renderer
