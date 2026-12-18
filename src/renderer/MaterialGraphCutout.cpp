#include "renderer/MaterialGraphCutout.hpp"
#include "assets/MaterialGraph.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <string_view>

namespace engine::renderer {

namespace {

// The graph part of PerMaterial, as pbr_material_graph.hlsl reads it.
struct GraphValues
{
    math::Vec4 outputs{-1.f, -1.f, 0.f, 0.f};
    std::array<math::Vec4, assets::kMaterialGraphMaxNodes> nodes{};
    std::array<math::Vec4, assets::kMaterialGraphMaxTextures * 2> uv{};
    bool hasAlbedo = false;
    bool boxProjection = false;
};

template<size_t N>
bool ReadIndexed(const MaterialParam& param, std::string_view prefix, std::array<math::Vec4, N>& out) noexcept
{
    std::string_view name = param.name;
    if (!name.starts_with(prefix))
        return false;
    name.remove_prefix(prefix.size());
    size_t index = 0u;
    const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), index);
    if (error == std::errc{} && end == name.data() + name.size() && index < N)
        out[index] = {param.value.f[0], param.value.f[1], param.value.f[2], param.value.f[3]};
    return true;
}

GraphValues ReadGraph(const MaterialInstance& instance) noexcept
{
    GraphValues graph{};
    for (const MaterialParam& param : instance.parameterOverrides)
    {
        if (param.name == "graphOutputs")
            graph.outputs = {param.value.f[0], param.value.f[1], param.value.f[2], param.value.f[3]};
        else if (param.name == "albedo")
            graph.hasAlbedo = param.texture.IsValid();
        else if (param.name == "boxTileSize")
            graph.boxProjection = param.value.f[0] > 0.f;
        else if (!ReadIndexed(param, "graphNode", graph.nodes))
            (void)ReadIndexed(param, "graphUV", graph.uv);
    }
    return graph;
}

// Instruction of an encoded link (index + 1, 5 bits); -1 without one.
int Link(float encoded, int shift = 0) noexcept
{
    return ((static_cast<int>(encoded) >> shift) & 31) - 1;
}

} // namespace

MaterialGraphCutout EvaluateMaterialGraphCutout(const MaterialInstance& instance) noexcept
{
    const GraphValues graph = ReadGraph(instance);
    const int count = std::clamp(static_cast<int>(graph.outputs.z), 0, static_cast<int>(graph.nodes.size()));
    const auto opOf = [&](int i) { return static_cast<int>(graph.nodes[static_cast<size_t>(i)].w); };

    // Inputs come before the nodes that use them. An alpha other than 1 only
    // comes from a texture sample and passes through the math nodes.
    uint32_t opaque = 0u;
    const auto isOpaque = [&](int i) { return i < 0 || ((opaque >> i) & 1u) != 0u; };
    for (int i = 0; i < count; ++i)
    {
        const float inputs = graph.nodes[static_cast<size_t>(i)].x;
        bool one = true;
        switch (opOf(i))
        {
        case 1: // Texture
            one = false;
            break;
        case 2: case 3: case 4: case 6: case 7:     // two inputs
        case 8: case 9: case 10: case 11:           // one input, b is not linked
            one = isOpaque(Link(inputs)) && isOpaque(Link(inputs, 5));
            break;
        default: // constants, coordinates, time, normals and Separate
            break;
        }
        opaque |= one ? 1u << i : 0u;
    }

    MaterialGraphCutout cutout{};
    uint32_t alpha = 0u;    // instructions whose alpha the shape depends on
    uint32_t values = 0u;   // ... whose color does
    const auto add = [](uint32_t& mask, int i) { if (i >= 0) mask |= 1u << i; };
    if (const int base = static_cast<int>(graph.outputs.x); base >= 0 && base < count)
    {
        // The graph's color replaces the albedo texture with its alpha.
        cutout.constantAlpha = isOpaque(base);
        cutout.active = !cutout.constantAlpha || graph.hasAlbedo;
        add(alpha, base);
    }
    else if (graph.hasAlbedo && !graph.boxProjection)
    {
        // Links of the material's own UV transform (KromGraphDirectUV).
        add(values, Link(graph.uv[1].z));
        add(values, Link(graph.uv[1].w));
        cutout.active = values != 0u;
    }
    if (!cutout.active)
        return {};

    for (int i = count - 1; i >= 0 && !cutout.animated; --i)
    {
        const bool needsValue = ((values >> i) & 1u) != 0u;
        if (!needsValue && (((alpha >> i) & 1u) == 0u || isOpaque(i)))
            continue;
        const math::Vec4& node = graph.nodes[static_cast<size_t>(i)];
        switch (opOf(i))
        {
        case 0: case 13: case 14: // constant, mesh UV, world position
            break;
        case 12: // Time
            cutout.animated = true;
            break;
        case 1: case 15: case 17: // texture samples and their coordinates
        {
            add(values, Link(node.y));
            add(values, Link(node.z));
            add(values, Link(node.z, 5));
            const size_t slot = static_cast<size_t>(std::clamp(node.x, 0.f, assets::kMaterialGraphMaxTextures - 1.f));
            const math::Vec4& scroll = graph.uv[slot * 2u + 1u];
            cutout.animated = Link(node.z, 10) >= 0 || scroll.x != 0.f || scroll.y != 0.f;
            break;
        }
        case 4: // Mix: the mask blends the alphas too
            add(values, Link(node.x, 10));
            [[fallthrough]];
        default:
            add(needsValue ? values : alpha, Link(node.x));
            add(needsValue ? values : alpha, Link(node.x, 5));
            break;
        }
    }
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
