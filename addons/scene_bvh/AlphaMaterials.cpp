#include "AlphaMaterials.hpp"
#include "MaterialParameters.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "renderer/MaterialGraphCutout.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"
#include "src/renderer/FloatConvert.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine::renderer::addons::scene_bvh {

namespace {

using collision::SceneBvhAlpha;
using collision::SceneBvhAlphaMode;

constexpr size_t kLayerTexels = static_cast<size_t>(AlphaMaterials::kLayerSize) * AlphaMaterials::kLayerSize;

// The whole file name: "leaf_shadow.ps.hlsl" is not "shadow.ps.hlsl".
[[nodiscard]] bool IsShaderFile(const assets::ShaderAsset& shader, std::string_view file)
{
    std::string_view path = shader.path.empty() ? std::string_view(shader.debugName) : std::string_view(shader.path);
    const size_t slash = path.find_last_of("/\\");
    if (slash != std::string_view::npos)
        path.remove_prefix(slash + 1u);
    return path == file;
}

// Texture formats without an alpha channel read as 1.
[[nodiscard]] bool HasNoAlpha(assets::TextureFormat format)
{
    using F = assets::TextureFormat;
    return format == F::R8_UNORM || format == F::RG8_UNORM || format == F::BC4 || format == F::BC5 ||
           format == F::R11G11B10F;
}

} // namespace

bool ResampleAlpha(const assets::TextureAsset& texture, uint32_t size, uint8_t* out)
{
    if (HasNoAlpha(texture.format))
    {
        std::memset(out, 255, static_cast<size_t>(size) * size);
        return true;
    }
    const bool half = texture.format == assets::TextureFormat::RGBA16F;
    if (!half && texture.format != assets::TextureFormat::RGBA8_UNORM && texture.format != assets::TextureFormat::RGBA8_SRGB)
        return false;
    if (texture.width == 0u || texture.height == 0u || size == 0u)
        return false;
    const size_t texelBytes = half ? 8u : 4u;
    uint32_t width = texture.width, height = texture.height;
    size_t offset = 0u;
    for (uint32_t mip = 1u; mip < std::max(1u, texture.mipLevels); ++mip)
    {
        const uint32_t w = std::max(1u, texture.width >> mip), h = std::max(1u, texture.height >> mip);
        if (w < size || h < size)
            break;
        offset += static_cast<size_t>(width) * height * texelBytes;
        width = w;
        height = h;
    }
    if (texture.pixelData.size() < offset + static_cast<size_t>(width) * height * texelBytes)
        return false;
    const uint8_t* source = texture.pixelData.data() + offset;
    const auto alpha = [&](uint32_t x, uint32_t y) -> float
    {
        const uint8_t* texel = source + (static_cast<size_t>(y) * width + x) * texelBytes;
        if (!half)
            return static_cast<float>(texel[3]);
        uint16_t bits = 0u;
        std::memcpy(&bits, texel + 6u, sizeof(bits));
        return std::clamp(internal::HalfToFloat(bits), 0.f, 1.f) * 255.f;
    };
    if (width == size && height == size)
    {
        for (uint32_t y = 0u; y < size; ++y)
            for (uint32_t x = 0u; x < size; ++x)
                out[static_cast<size_t>(y) * size + x] = static_cast<uint8_t>(alpha(x, y) + 0.5f);
        return true;
    }
    // Bilinear taps spread over the texel; repeats at the border like the sampler.
    const float stepX = static_cast<float>(width) / static_cast<float>(size);
    const float stepY = static_cast<float>(height) / static_cast<float>(size);
    const uint32_t tapsX = std::max(1u, static_cast<uint32_t>(std::ceil(stepX)));
    const uint32_t tapsY = std::max(1u, static_cast<uint32_t>(std::ceil(stepY)));
    const auto tap = [&](float fx, float fy)
    {
        const float x = fx - 0.5f, y = fy - 0.5f;
        const float x0 = std::floor(x), y0 = std::floor(y);
        const auto wrap = [](float v, uint32_t n) { return static_cast<uint32_t>((static_cast<int64_t>(v) + n) % n); };
        const uint32_t ix0 = wrap(x0, width), ix1 = (ix0 + 1u) % width;
        const uint32_t iy0 = wrap(y0, height), iy1 = (iy0 + 1u) % height;
        const float u = x - x0, v = y - y0;
        return (alpha(ix0, iy0) * (1.f - u) + alpha(ix1, iy0) * u) * (1.f - v) +
               (alpha(ix0, iy1) * (1.f - u) + alpha(ix1, iy1) * u) * v;
    };
    const float weight = 1.f / static_cast<float>(tapsX * tapsY);
    for (uint32_t y = 0u; y < size; ++y)
        for (uint32_t x = 0u; x < size; ++x)
        {
            float sum = 0.f;
            for (uint32_t ty = 0u; ty < tapsY; ++ty)
                for (uint32_t tx = 0u; tx < tapsX; ++tx)
                    sum += tap((static_cast<float>(x) + (static_cast<float>(tx) + 0.5f) / static_cast<float>(tapsX)) * stepX,
                               (static_cast<float>(y) + (static_cast<float>(ty) + 0.5f) / static_cast<float>(tapsY)) * stepY);
            out[static_cast<size_t>(y) * size + x] = static_cast<uint8_t>(std::clamp(sum * weight, 0.f, 255.f) + 0.5f);
        }
    return true;
}

void AlphaMaterials::BeginUpdate(const MaterialSystem* materials, const assets::AssetRegistry* registry, uint64_t frame)
{
    if (materials != m_materials || registry != m_registry)
    {
        // Handles of another material system mean other materials.
        m_entries.clear();
        m_reported.clear();
        for (Layer& layer : m_layers)
            layer.source = TextureHandle::Invalid();
        m_materials = materials;
        m_registry = registry;
        ++m_version;
    }
    else if (frame == m_frame)
        return;
    m_frame = frame;

    for (auto it = m_entries.begin(); it != m_entries.end();)
    {
        if (frame > it->second.lastUsed + kKeepFrames)
        {
            it = m_entries.erase(it);
            ++m_version;   // a world that rested meanwhile asks again
        }
        else
            ++it;
    }
    for (const auto& [id, entry] : m_entries)
        if (entry.layer >= 0)
            m_layers[static_cast<size_t>(entry.layer)].lastUsed = frame;
    bool free = m_layers.size() < kMaxLayers;
    for (Layer& layer : m_layers)
    {
        if (layer.source.IsValid() && frame > layer.lastUsed + kKeepFrames)
            layer.source = TextureHandle::Invalid();
        free |= !layer.source.IsValid();
    }
    if (!m_materials)
        return;
    for (auto& [id, entry] : m_entries)
    {
        const MaterialHandle material(id);
        if (m_materials->GetRevision(material) == entry.revision && !(entry.noLayer && free))
            continue;
        const SceneBvhAlpha before = entry.alpha;
        Evaluate(material, entry);
        if (!(entry.alpha == before))
            ++m_version;
    }
}

SceneBvhAlpha AlphaMaterials::Resolve(MaterialHandle material)
{
    if (!m_materials || !m_registry || !material.IsValid())
        return {};
    const auto [it, added] = m_entries.try_emplace(material.value);
    it->second.lastUsed = m_frame;
    if (added)
        Evaluate(material, it->second);
    return it->second.alpha;
}

void AlphaMaterials::Touch(const std::vector<MaterialHandle>& used)
{
    for (const MaterialHandle material : used)
        if (const auto it = m_entries.find(material.value); it != m_entries.end())
            it->second.lastUsed = m_frame;
}

void AlphaMaterials::Evaluate(MaterialHandle material, Entry& entry)
{
    entry.alpha = {};
    entry.revision = m_materials->GetRevision(material);
    entry.layer = -1;
    entry.unsupported = false;
    entry.noLayer = false;
    const MaterialInstance* inst = m_materials->GetInstance(material);
    const CompiledMaterialDesc* compiled = m_materials->GetCompiledDesc(material);
    const MaterialParameterLayout* layout = m_materials->GetParameterLayout(material);
    if (!inst || !compiled || !layout || !compiled->renderState.renderPolicy.alphaTest)
        return;

    const auto unsupported = [&](const char* why)
    {
        entry.unsupported = true;
        if (!m_reported.insert(material.value).second)
            return;
        const MaterialDesc* desc = m_materials->GetDesc(material);
        Debug::LogWarning("AlphaMaterials.cpp: rays see alpha-tested material '%s' as opaque: %s",
                          desc ? desc->name.c_str() : "?", why);
    };
    const MaterialRuntimeDesc* runtime = MaterialRuntimeBridge::GetRuntimeDesc(*m_materials, material);
    const assets::ShaderAsset* shadow = runtime ? m_registry->shaders.Get(runtime->shadowFragmentShader) : nullptr;
    const bool pbr = shadow && IsShaderFile(*shadow, "shadow_pbr.ps.hlsl");
    const bool unlit = shadow && IsShaderFile(*shadow, "quad_unlit.ps.hlsl");
    if (!shadow || (!pbr && !unlit && !IsShaderFile(*shadow, "shadow.ps.hlsl")))
    {
        unsupported(shadow ? "it has its own shadow shader" : "it has no alpha-tested shadow shader");
        return;
    }
    const MaterialGraphCutout graph = GetMaterialGraphCutout(*m_materials, material);
    if (graph.active && !graph.constantAlpha)
    {
        unsupported("its material graph changes the opacity or the texture coordinates");
        return;
    }

    const float factor = ReadFloat(*inst, "baseColorFactor", 1.f, 3u) * ReadFloat(*inst, "opacityFactor", 1.f);
    const float cutoff = ReadFloat(*inst, "alphaCutoff", compiled->renderState.renderPolicy.alphaCutoff);
    const auto constant = [&](float opacity)
    {
        entry.alpha.mode = opacity >= cutoff ? SceneBvhAlphaMode::Opaque : SceneBvhAlphaMode::Invisible;
    };
    // Without a texture only the factors decide: also where the graph's plain
    // color replaces it, and for Unlit where the material does not use it.
    const bool textured = !graph.active && (!unlit || HasFlag(compiled->features, MaterialFeatureFlags::BaseColorMap));
    const TextureHandle texture = textured ? MaterialTexture(*layout, *inst, TexSlots::Albedo) : TextureHandle::Invalid();
    if (!texture.IsValid() || !(factor > 0.f))
    {
        constant(factor);
        return;
    }
    bool full = false;
    entry.layer = AcquireLayer(texture, full);
    if (entry.layer < 0)
    {
        entry.noLayer = full;
        unsupported(full ? "too many different opacity textures" : "its albedo texture has no readable alpha");
        return;
    }
    const Layer& layer = m_layers[static_cast<size_t>(entry.layer)];
    // Filtering cannot leave the range of the texels: no lookup where they all decide alike.
    const float lowest = static_cast<float>(layer.minimum) / 255.f * factor;
    const float highest = static_cast<float>(layer.maximum) / 255.f * factor;
    if (lowest >= cutoff || highest < cutoff)
    {
        constant(lowest);
        return;
    }
    SceneBvhAlpha& alpha = entry.alpha;
    alpha.mode = SceneBvhAlphaMode::MeshUv;
    alpha.layer = static_cast<uint32_t>(entry.layer);
    alpha.threshold = cutoff / factor;
    if (!pbr)
        return;   // the shadow shader of Lit and Unlit takes the mesh's coordinates as they are
    const float tile = ReadFloat(*inst, "boxTileSize", 0.f);
    if (tile > 0.f)
    {
        alpha.mode = SceneBvhAlphaMode::BoxUv;
        alpha.boxTileSize = tile;
        return;
    }
    for (uint32_t k = 0u; k < 2u; ++k)
    {
        alpha.uvScale[k] = ReadFloat(*inst, "uvScale", 1.f, k);
        alpha.uvOffset[k] = ReadFloat(*inst, "uvOffset", 0.f, k);
    }
}

int32_t AlphaMaterials::AcquireLayer(TextureHandle source, bool& outFull)
{
    int32_t free = -1;
    for (size_t i = 0u; i < m_layers.size(); ++i)
    {
        if (m_layers[i].source == source)
        {
            m_layers[i].lastUsed = m_frame;
            return static_cast<int32_t>(i);
        }
        if (free < 0 && !m_layers[i].source.IsValid())
            free = static_cast<int32_t>(i);
    }
    if (free < 0 && m_layers.size() >= kMaxLayers)
    {
        outFull = true;
        return -1;
    }
    std::vector<uint8_t> texels(kLayerTexels);
    if (!Decode(source, texels.data()))
        return -1;
    if (free < 0)
    {
        free = static_cast<int32_t>(m_layers.size());
        m_layers.emplace_back();
        m_texels.resize(m_layers.size() * kLayerTexels);
    }
    const auto [minimum, maximum] = std::minmax_element(texels.begin(), texels.end());
    m_layers[static_cast<size_t>(free)] = Layer{ source, *minimum, *maximum, true, m_frame };
    std::memcpy(m_texels.data() + static_cast<size_t>(free) * kLayerTexels, texels.data(), kLayerTexels);
    return free;
}

bool AlphaMaterials::Decode(TextureHandle source, uint8_t* out) const
{
    const assets::TextureAsset* found = nullptr;
    m_registry->textures.ForEach([&](TextureHandle, const assets::TextureAsset& asset)
    {
        if (asset.gpuTexture == source)
            found = &asset;
    });
    return found && ResampleAlpha(*found, kLayerSize, out);
}

bool AlphaMaterials::Commit(IDevice& device)
{
    if (m_retired.IsValid() && m_frame != m_retiredFrame)
    {
        device.DestroyTexture(m_retired);
        m_retired = TextureHandle::Invalid();
    }
    if (m_layers.empty())
        return true;
    if (!m_texture.IsValid() || m_capacity < m_layers.size())
    {
        uint32_t capacity = kMinLayers;
        while (capacity < m_layers.size())
            capacity *= 2u;
        TextureDesc desc{};
        desc.width = kLayerSize;
        desc.height = kLayerSize;
        desc.arraySize = capacity;
        desc.dimension = TextureDimension::Tex2DArray;
        desc.format = Format::R8_UNORM;
        desc.usage = ResourceUsage::ShaderResource | ResourceUsage::CopyDest;
        desc.initialState = ResourceState::ShaderRead;
        desc.debugName = "SceneBvh_Opacity";
        const TextureHandle grown = device.CreateTexture(desc);
        if (!grown.IsValid())
        {
            Debug::LogError("AlphaMaterials.cpp: opacity array with %u layers could not be created", capacity);
            return false;
        }
        if (m_retired.IsValid())
            device.DestroyTexture(m_retired);
        m_retired = m_texture;
        m_retiredFrame = m_frame;
        m_texture = grown;
        m_capacity = capacity;
        for (Layer& layer : m_layers)
            layer.dirty = true;
        // Every layer gets data, also the spare ones: a texture counts as
        // initialized only when all of it was uploaded (Vulkan).
        const std::vector<uint8_t> opaque(kLayerTexels, uint8_t{ 255u });
        for (uint32_t i = static_cast<uint32_t>(m_layers.size()); i < capacity; ++i)
            device.UploadTextureData(m_texture, opaque.data(), opaque.size(), 0u, i);
    }
    for (size_t i = 0u; i < m_layers.size(); ++i)
    {
        if (!m_layers[i].dirty)
            continue;
        device.UploadTextureData(m_texture, m_texels.data() + i * kLayerTexels, kLayerTexels, 0u, static_cast<uint32_t>(i));
        m_layers[i].dirty = false;
    }
    return true;
}

void AlphaMaterials::Release(IDevice& device)
{
    for (const TextureHandle texture : { m_texture, m_retired })
        if (texture.IsValid())
            device.DestroyTexture(texture);
    const uint64_t version = m_version;
    *this = AlphaMaterials{};
    m_version = version + 1u;
}

AlphaMaterials::Stats AlphaMaterials::GetStats() const noexcept
{
    Stats stats{};
    stats.materials = static_cast<uint32_t>(m_entries.size());
    for (const auto& [id, entry] : m_entries)
        stats.unsupported += entry.unsupported ? 1u : 0u;
    for (const Layer& layer : m_layers)
        stats.layers += layer.source.IsValid() ? 1u : 0u;
    stats.capacity = m_capacity;
    return stats;
}

collision::BvhAlphaContext AlphaMaterials::CpuLayers() const noexcept
{
    collision::BvhAlphaContext context{};
    context.layers = m_texels.data();
    context.layerSize = kLayerSize;
    context.layerCount = static_cast<uint32_t>(m_layers.size());
    return context;
}

} // namespace engine::renderer::addons::scene_bvh
