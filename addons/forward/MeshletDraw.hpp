#pragma once

#include "addons/forward/GpuDrawSettings.hpp"
#include <string_view>

namespace engine::renderer::addons::forward {

// A shader opts in explicitly. A custom shader with a similar vertex layout
// can displace positions and must keep its own vertex stage.
inline uint32_t MeshVertexVariant(std::string_view source, const VertexLayout& layout,
                                  uint32_t stride, uint32_t& uvOffset) noexcept
{
    source = source.substr(0u, 128u);
    const uint32_t variant = source.find("// KROM_MESH_VARIANT_PBR") != source.npos ? 1u :
                             source.find("// KROM_MESH_VARIANT_LIT") != source.npos ? 2u :
                             source.find("// KROM_MESH_VARIANT_UNLIT") != source.npos ? 3u : 0u;
    if (!variant || layout.bindings.size() != 1u || layout.bindings.front().binding != 0u ||
        layout.bindings.front().inputRate != VertexInputRate::PerVertex ||
        layout.bindings.front().stride != stride || stride < 32u || stride % 4u)
        return 0u;
    bool position = false, normal = false, tangent = variant == 3u, uv = false;
    for (const auto& a : layout.attributes)
    {
        if (a.binding != 0u)
            return 0u;
        switch (a.semantic)
        {
        case VertexSemantic::Position:
            position = a.format == Format::RGB32_FLOAT && a.offset == 0u;
            break;
        case VertexSemantic::Normal:
            normal = a.format == Format::RGB32_FLOAT && a.offset == 12u;
            break;
        case VertexSemantic::Tangent:
            tangent = a.format == Format::RGBA32_FLOAT && a.offset == 24u && stride >= 40u;
            break;
        case VertexSemantic::TexCoord0:
            uv = a.format == Format::RG32_FLOAT && a.offset % 4u == 0u && a.offset <= stride - 8u;
            uvOffset = a.offset;
            break;
        case VertexSemantic::BoneWeight:
        case VertexSemantic::BoneIndex:
            return 0u;
        default: break;
        }
    }
    return position && normal && tangent && uv ? variant : 0u;
}

// A small simplified draw often costs more to dispatch and cull than
// to draw indexed. Keep object occlusion and honour explicit path tests.
inline bool PreferIndexedLod(MeshletPath path, uint8_t level, uint32_t indexCount) noexcept
{
    return path == MeshletPath::Auto && level != 0u && indexCount <= 3u * 1024u;
}

inline uint32_t MeshDrawGroups(MeshletPath mode, uint32_t count, uint32_t limit) noexcept
{
    if (!count || mode == MeshletPath::Compute || mode == MeshletPath::Direct)
        return 0u;
    const uint32_t groups = 1u + (count - 1u) / 32u;
    return groups <= limit ? groups : 0u;
}

} // namespace engine::renderer::addons::forward
