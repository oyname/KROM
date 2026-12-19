#include "AlphaMaterials.hpp"
#include "MaterialParameters.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "assets/TextureMips.hpp"
#include "jobs/JobSystem.hpp"
#include "renderer/MaterialGraphCutout.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"
#include "src/renderer/FloatConvert.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <exception>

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

[[nodiscard]] float SrgbToLinear(float c)
{
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

// Where a graph's textures are in the material (AddMaterialGraphParameters).
constexpr std::array<uint32_t, assets::kMaterialGraphMaxTextures> kGraphTextureSlots{
    13u, 9u, TexSlots::GraphTexture2, TexSlots::GraphTexture3 };

static_assert(AlphaMaterials::kLayerSize <= assets::AssetRegistry::kReplacedTextureSize);

// The value of the texture from which on a material is there: gain * value +
// bias >= cutoff. Without a share of the texture the level alone decides.
[[nodiscard]] float Threshold(float cutoff, float gain, float bias)
{
    if (gain > 0.f)
        return (cutoff - bias) / gain;
    return bias >= cutoff ? -1.f : 2.f;
}

// A parameter that is not a number has no defined result in the shaders.
[[nodiscard]] bool IsFinite(const MaterialGraphValues& graph)
{
    const auto finite = [](const math::Vec4& v)
    {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
    };
    return finite(graph.outputs) && std::all_of(graph.nodes.begin(), graph.nodes.end(), finite) &&
           std::all_of(graph.uv.begin(), graph.uv.end(), finite) &&
           finite({ graph.directScale.x, graph.directScale.y, graph.directOffset.x, graph.directOffset.y });
}

} // namespace

struct AlphaMaterials::Bake
{
    GraphShape shape{};
    std::array<assets::TextureAsset, kGraphOpacityTextures> sources{};   // copies: one mip each
    std::array<bool, kGraphOpacityTextures> srgb{};
    std::vector<uint8_t> texels;   // empty when it failed
    std::atomic<bool> done{ false };
    uint64_t lastUsed = 0u;   // render thread
};

bool ReadGraphImage(const assets::TextureAsset& texture, uint32_t size, bool srgb, MaterialGraphImage& out)
{
    const size_t texelBytes = assets::ReadableTexelBytes(texture.format);
    if (texelBytes == 0u || texture.width == 0u || texture.height == 0u || size == 0u || texture.isCubemap)
        return false;
    const bool half = texture.format == assets::TextureFormat::RGBA16F;
    const size_t channels = half ? 4u : texelBytes;
    const assets::TextureMipChoice mip = assets::ChooseTextureMip(texture, size, texelBytes);
    if (texture.pixelData.size() < mip.offset + static_cast<size_t>(mip.width) * mip.height * texelBytes)
        return false;
    std::array<float, 256> color{};
    for (size_t i = 0u; i < color.size(); ++i)
        color[i] = srgb ? SrgbToLinear(static_cast<float>(i) / 255.f) : static_cast<float>(i) / 255.f;
    const auto read = [&](uint32_t x, uint32_t y) -> math::Vec4
    {
        const uint8_t* source = texture.pixelData.data() + mip.offset + (static_cast<size_t>(y) * mip.width + x) * texelBytes;
        if (half)
        {
            uint16_t bits[4] = {};
            std::memcpy(bits, source, sizeof(bits));
            return { internal::HalfToFloat(bits[0]), internal::HalfToFloat(bits[1]), internal::HalfToFloat(bits[2]),
                     internal::HalfToFloat(bits[3]) };
        }
        return { color[source[0]], channels > 1u ? color[source[1]] : 0.f, channels > 2u ? color[source[2]] : 0.f,
                 channels > 3u ? static_cast<float>(source[3]) / 255.f : 1.f };
    };
    // Whole blocks, so that the image still repeats without a seam.
    const auto block = [&](uint32_t extent)
    {
        uint32_t n = std::max(1u, extent / size);
        while (extent % n != 0u)
            --n;
        return n;
    };
    const uint32_t blockX = block(mip.width), blockY = block(mip.height);
    const float weight = 1.f / static_cast<float>(blockX * blockY);
    out.width = mip.width / blockX;
    out.height = mip.height / blockY;
    out.texels.resize(static_cast<size_t>(out.width) * out.height);
    for (uint32_t y = 0u; y < out.height; ++y)
        for (uint32_t x = 0u; x < out.width; ++x)
        {
            math::Vec4 sum{ 0.f, 0.f, 0.f, 0.f };
            for (uint32_t by = 0u; by < blockY; ++by)
                for (uint32_t bx = 0u; bx < blockX; ++bx)
                    sum = sum + read(x * blockX + bx, y * blockY + by);
            out.texels[static_cast<size_t>(y) * out.width + x] = sum * weight;
        }
    return true;
}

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
    const assets::TextureMipChoice mip = assets::ChooseTextureMip(texture, size, texelBytes);
    const uint32_t width = mip.width, height = mip.height;
    const size_t offset = mip.offset;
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

void AlphaMaterials::BeginUpdate(const MaterialSystem* materials, const assets::AssetRegistry* registry, uint64_t frame,
                                 float time)
{
    m_time = time;
    if (materials != m_materials || registry != m_registry)
    {
        // Handles of another material system mean other materials.
        m_entries.clear();
        m_reported.clear();
        m_bakes.clear();
        for (Layer& layer : m_layers)
            layer.Clear();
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
        if (!layer.Free() && frame > layer.lastUsed + kKeepFrames)
            layer.Clear();
        free |= layer.Free();
    }
    std::erase_if(m_bakes, [&](const auto& bake) { return frame > bake->lastUsed + kKeepFrames; });
    if (!m_materials)
        return;
    for (auto& [id, entry] : m_entries)
    {
        const MaterialHandle material(id);
        if (m_materials->GetRevision(material) == entry.revision && !(entry.noLayer && free) && !entry.baking)
        {
            if (entry.animation)
                Animate(entry);
            continue;
        }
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

void AlphaMaterials::ReportNoRepeat(MaterialHandle material)
{
    if (const auto it = m_entries.find(material.value); it != m_entries.end())
        it->second.unsupported = true;
    if (!m_materials || !m_reported.insert(material.value).second)
        return;
    const MaterialDesc* desc = m_materials->GetDesc(material);
    Debug::LogWarning("AlphaMaterials.cpp: rays see alpha-tested material '%s' as opaque on some meshes: its material "
                      "graph does not repeat like their texture coordinates do", desc ? desc->name.c_str() : "?");
}

void AlphaMaterials::Animate(Entry& entry) const
{
    const MaterialGraphOpacity graph = EvaluateMaterialGraphOpacity(entry.animation->shape.values, m_time);
    SceneBvhAlpha& alpha = entry.alpha;
    alpha.threshold = Threshold(entry.animation->cutoff, graph.gain, graph.bias);
    if (alpha.mode != SceneBvhAlphaMode::MeshUv)
        return;
    alpha.uvScale[0] = graph.uvScale.x;
    alpha.uvScale[1] = graph.uvScale.y;
    alpha.uvOffset[0] = graph.uvOffset.x;
    alpha.uvOffset[1] = graph.uvOffset.y;
}

void AlphaMaterials::Evaluate(MaterialHandle material, Entry& entry)
{
    const SceneBvhAlpha previousAlpha = entry.alpha;
    const int32_t previousLayer = entry.layer;
    std::unique_ptr<Animation> previousAnimation = std::move(entry.animation);
    entry.alpha = {};
    entry.revision = m_materials->GetRevision(material);
    entry.layer = -1;
    entry.unsupported = false;
    entry.noLayer = false;
    entry.baking = false;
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

    const float factor = ReadFloat(*inst, "baseColorFactor", 1.f, 3u) * ReadFloat(*inst, "opacityFactor", 1.f);
    const float cutoff = ReadFloat(*inst, "alphaCutoff", compiled->renderState.renderPolicy.alphaCutoff);
    const auto constant = [&](float opacity)
    {
        entry.alpha.mode = opacity >= cutoff ? SceneBvhAlphaMode::Opaque : SceneBvhAlphaMode::Invisible;
    };
    const float tile = pbr ? ReadFloat(*inst, "boxTileSize", 0.f) : 0.f;
    const bool sampled = !unlit || HasFlag(compiled->features, MaterialFeatureFlags::BaseColorMap);

    // Without a graph that cuts the shape: the albedo texture as it is.
    MaterialGraphOpacity source{};
    GraphShape shape{};
    MaterialGraphValues values = ReadMaterialGraphValues(*inst);
    if (!IsFinite(values) || !std::isfinite(factor) || !std::isfinite(cutoff) || !std::isfinite(tile))
    {
        unsupported("a parameter is not a number");
        return;
    }
    if (GetMaterialGraphCutout(*m_materials, material).active)
    {
        values.boxProjection = tile > 0.f;
        if (pbr)
        {
            values.directScale = { ReadFloat(*inst, "uvScale", 1.f, 0u), ReadFloat(*inst, "uvScale", 1.f, 1u) };
            values.directOffset = { ReadFloat(*inst, "uvOffset", 0.f, 0u), ReadFloat(*inst, "uvOffset", 0.f, 1u) };
        }
        source = EvaluateMaterialGraphOpacity(values, m_time);
        uint32_t used = 0u;
        shape.values = CanonicalGraphShape(values, used);
        for (size_t slot = 0u; slot < kGraphOpacityTextures; ++slot)
            if ((used >> slot) & 1u)
                shape.textures[slot] = MaterialTexture(*layout, *inst, slot < kGraphTextureSlots.size()
                                                       ? kGraphTextureSlots[slot] : TexSlots::Albedo);
    }
    else if (sampled)
    {
        source.source = MaterialGraphOpacity::Source::Texture;
        source.slot = kGraphOpacityAlbedo;
        shape.textures[kGraphOpacityAlbedo] = MaterialTexture(*layout, *inst, TexSlots::Albedo);
        if (pbr && !(tile > 0.f))
        {
            source.uvScale = { ReadFloat(*inst, "uvScale", 1.f, 0u), ReadFloat(*inst, "uvScale", 1.f, 1u) };
            source.uvOffset = { ReadFloat(*inst, "uvOffset", 0.f, 0u), ReadFloat(*inst, "uvOffset", 0.f, 1u) };
        }
    }
    using Source = MaterialGraphOpacity::Source;
    const bool fromAlbedo = source.slot == kGraphOpacityAlbedo;
    // A texture that is not bound is white, and white stays white in every graph.
    const bool white = source.source == Source::Texture && !shape.textures[static_cast<size_t>(source.slot)].IsValid();
    if (source.source == Source::Opaque || white || (fromAlbedo && !sampled) || factor == 0.f)
    {
        constant(factor);
        return;
    }
    if (factor < 0.f)
    {
        // The opacity is between the factor and 0, and the texture counts the wrong way round.
        if (cutoff <= factor || cutoff > 0.f)
            constant(factor);
        else
            unsupported("its opacity factor is negative");
        return;
    }
    if (source.source == Source::Unsupported)
    {
        unsupported(source.reason);
        return;
    }

    if (source.source == Source::Baked)
    {
        if (!source.repeats && tile > 0.f)
        {
            unsupported("its material graph does not repeat like its box projection");
            return;
        }
        switch (AcquireBaked(shape, entry.layer))
        {
        case Acquired::Yes:
            break;
        case Acquired::Pending:
            // The holes it had are closer to the new ones than none.
            entry.alpha = previousAlpha;
            entry.layer = previousLayer;
            entry.animation = std::move(previousAnimation);
            if (entry.animation)
                Animate(entry);
            entry.baking = true;
            return;
        case Acquired::Full:
            entry.noLayer = true;
            unsupported("too many different opacity textures");
            return;
        case Acquired::No:
            unsupported("a texture of its material graph cannot be read (compressed or packed)");
            return;
        case Acquired::Failed:
            unsupported("its material graph could not be evaluated");
            return;
        }
        source.gain = 1.f;
        source.bias = 0.f;
        source.uvScale = { 1.f, 1.f };
        source.uvOffset = { 0.f, 0.f };
    }
    else
    {
        bool full = false;
        entry.layer = AcquireLayer(shape.textures[static_cast<size_t>(source.slot)], full);
        if (entry.layer < 0)
        {
            entry.noLayer = full;
            unsupported(full ? "too many different opacity textures"
                        : fromAlbedo ? "its albedo texture has no readable alpha"
                                     : "the texture of its material graph has no readable alpha");
            return;
        }
    }

    const Layer& layer = m_layers[static_cast<size_t>(entry.layer)];
    const bool unitUv = source.source == Source::Baked && !source.repeats;
    // Filtering cannot leave the range of the texels: no lookup where they all decide alike.
    // A graph that does not repeat may decide differently outside of the layer.
    const float lowest = (static_cast<float>(layer.minimum) / 255.f * source.gain + source.bias) * factor;
    const float highest = (static_cast<float>(layer.maximum) / 255.f * source.gain + source.bias) * factor;
    if (!source.animatedLevel && !unitUv && (lowest >= cutoff || highest < cutoff))
    {
        constant(lowest);
        return;
    }
    SceneBvhAlpha& alpha = entry.alpha;
    alpha.mode = tile > 0.f ? SceneBvhAlphaMode::BoxUv : SceneBvhAlphaMode::MeshUv;
    alpha.layer = static_cast<uint32_t>(entry.layer);
    alpha.content = layer.content;
    alpha.boxTileSize = tile > 0.f ? tile : 0.f;
    alpha.unitUv = unitUv;
    if (source.animated)
    {
        entry.animation = std::make_unique<Animation>(Animation{ shape, cutoff / factor });
        const bool same = previousAnimation && previousAlpha.animation != 0u && previousLayer == entry.layer && previousAlpha.content == layer.content &&
                          previousAnimation->cutoff == entry.animation->cutoff &&
                          previousAnimation->shape == entry.animation->shape;
        alpha.animation = same ? previousAlpha.animation : ++m_lastAnimation;
        Animate(entry);
        return;
    }
    alpha.threshold = Threshold(cutoff / factor, source.gain, source.bias);
    if (alpha.mode != SceneBvhAlphaMode::MeshUv)
        return;
    alpha.uvScale[0] = source.uvScale.x;
    alpha.uvScale[1] = source.uvScale.y;
    alpha.uvOffset[0] = source.uvOffset.x;
    alpha.uvOffset[1] = source.uvOffset.y;
}

int32_t AlphaMaterials::AcquireLayer(TextureHandle source, bool& outFull)
{
    for (size_t i = 0u; i < m_layers.size(); ++i)
        if (m_layers[i].source == source)
        {
            m_layers[i].lastUsed = m_frame;
            return static_cast<int32_t>(i);
        }
    std::vector<uint8_t> texels(kLayerTexels);
    const int32_t layer = FreeLayer();
    if (layer < 0)
    {
        outFull = true;
        return -1;
    }
    if (!Decode(source, texels.data()))
        return -1;
    FillLayer(layer, texels.data());
    m_layers[static_cast<size_t>(layer)].source = source;
    return layer;
}

uint32_t AlphaMaterials::RunningBakes() const noexcept
{
    return static_cast<uint32_t>(std::count_if(m_bakes.begin(), m_bakes.end(),
        [](const auto& bake) { return !bake->done.load(std::memory_order_acquire); }));
}

int32_t AlphaMaterials::FreeLayer()
{
    for (size_t i = 0u; i < m_layers.size(); ++i)
        if (m_layers[i].Free())
            return static_cast<int32_t>(i);
    return m_layers.size() < kMaxLayers ? static_cast<int32_t>(m_layers.size()) : -1;
}

void AlphaMaterials::FillLayer(int32_t layer, const uint8_t* texels)
{
    const size_t index = static_cast<size_t>(layer);
    if (index == m_layers.size())
    {
        m_layers.emplace_back();
        m_texels.resize(m_layers.size() * kLayerTexels);
    }
    const auto [minimum, maximum] = std::minmax_element(texels, texels + kLayerTexels);
    Layer& out = m_layers[index];
    out.Clear();
    out.minimum = *minimum;
    out.maximum = *maximum;
    out.dirty = true;
    out.lastUsed = m_frame;
    out.content = ++m_lastContent;
    std::memcpy(m_texels.data() + index * kLayerTexels, texels, kLayerTexels);
}

AlphaMaterials::Acquired AlphaMaterials::AcquireBaked(const GraphShape& shape, int32_t& outLayer)
{
    for (size_t i = 0u; i < m_layers.size(); ++i)
        if (m_layers[i].shape && *m_layers[i].shape == shape)
        {
            m_layers[i].lastUsed = m_frame;
            outLayer = static_cast<int32_t>(i);
            return Acquired::Yes;
        }
    auto it = std::find_if(m_bakes.begin(), m_bakes.end(), [&](const auto& bake) { return bake->shape == shape; });
    if (it == m_bakes.end())
    {
        // Each one at work has a free layer waiting for it.
        const size_t used = static_cast<size_t>(std::count_if(m_layers.begin(), m_layers.end(),
            [](const Layer& layer) { return !layer.Free(); }));
        if (used + m_bakes.size() >= kMaxLayers)
            return Acquired::Full;
        if (RunningBakes() >= kMaxBakes)
            return Acquired::Pending;
        std::shared_ptr<Bake> bake = StartBake(shape);
        if (!bake)
            return Acquired::No;
        it = m_bakes.insert(m_bakes.end(), std::move(bake));
    }
    Bake& bake = **it;
    bake.lastUsed = m_frame;
    if (!bake.done.load(std::memory_order_acquire))
        return Acquired::Pending;
    if (bake.texels.empty())
    {
        m_bakes.erase(it);
        return Acquired::Failed;
    }
    const int32_t layer = FreeLayer();
    if (layer < 0)
        return Acquired::Full;
    FillLayer(layer, bake.texels.data());
    m_layers[static_cast<size_t>(layer)].shape = std::make_shared<const GraphShape>(bake.shape);
    m_bakes.erase(it);
    outLayer = layer;
    return Acquired::Yes;
}

std::shared_ptr<AlphaMaterials::Bake> AlphaMaterials::StartBake(const GraphShape& shape) const
{
    auto bake = std::make_shared<Bake>();
    bake->shape = shape;
    // Copied here: the asset may be reloaded while the job runs.
    for (size_t slot = 0u; slot < shape.textures.size(); ++slot)
    {
        const TextureHandle texture = shape.textures[slot];
        if (!texture.IsValid())
            continue;
        const assets::TextureAsset* asset = m_registry->FindTextureByGpuTexture(texture);
        if (!asset)
            return nullptr;
        bake->sources[slot] = assets::CopyTextureForReading(*asset, kLayerSize);
        if (bake->sources[slot].pixelData.empty())
            return nullptr;
        bake->srgb[slot] = m_registry->IsGpuTextureSrgb(texture);
    }
    auto run = [bake]
    {
        try
        {
            MaterialGraphImages images{};
            bool read = true;
            for (size_t slot = 0u; slot < images.size() && read; ++slot)
                if (bake->shape.textures[slot].IsValid())
                    read = ReadGraphImage(bake->sources[slot], kLayerSize, bake->srgb[slot], images[slot]);
            if (read)
            {
                std::vector<uint8_t> texels(kLayerTexels);
                BakeMaterialGraphOpacity(bake->shape.values, images, kLayerSize, texels.data());
                bake->texels = std::move(texels);
            }
        }
        catch (const std::exception& e)
        {
            Debug::LogError("AlphaMaterials.cpp: evaluating a material graph failed: %s", e.what());
        }
        bake->sources = {};
        bake->done.store(true, std::memory_order_release);
    };
    if (!m_jobs || !m_jobs->IsParallel() || !m_jobs->Dispatch(run, jobs::JobPriority::Background))
        run();
    return bake;
}

bool AlphaMaterials::Decode(TextureHandle source, uint8_t* out) const
{
    const assets::TextureAsset* found = m_registry->FindTextureByGpuTexture(source);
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
    const uint64_t version = m_version, animation = m_lastAnimation, content = m_lastContent;
    *this = AlphaMaterials{};
    m_version = version + 1u;
    m_lastContent = content;
    m_lastAnimation = animation;   // a scene BVH may still know the old numbers
}

AlphaMaterials::Stats AlphaMaterials::GetStats() const noexcept
{
    Stats stats{};
    stats.materials = static_cast<uint32_t>(m_entries.size());
    for (const auto& [id, entry] : m_entries)
    {
        stats.unsupported += entry.unsupported ? 1u : 0u;
        stats.animated += entry.animation ? 1u : 0u;
        stats.baking += entry.baking ? 1u : 0u;
    }
    for (const Layer& layer : m_layers)
    {
        stats.layers += layer.Free() ? 0u : 1u;
        stats.baked += layer.shape ? 1u : 0u;
    }
    stats.bakeJobs = RunningBakes();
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
