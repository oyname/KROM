#include "AlphaMaterials.hpp"
#include "MaterialParameters.hpp"
#include "OpacityBakeResult.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "assets/TextureMips.hpp"
#include "jobs/JobSystem.hpp"
#include "renderer/MaterialGraphCutout.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"
#include "src/renderer/FloatConvert.hpp"
#include <algorithm>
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
    if (gain <= 0.f)
        return bias >= cutoff ? -1.f : 2.f;
    // Every simple mix interpolates between the sample and white. Both
    // endpoints are exactly white for a white texel. Inverting a rounded
    // bias near 1 can otherwise put the threshold above 1.
    if (cutoff > 1.f)
        return 2.f;
    if (cutoff == 1.f)
        return 1.f;
    if (cutoff <= 0.f)
        return 0.f;
    return gain < 0.5f ? static_cast<float>(1.0 - (1.0 - cutoff) / gain) : (cutoff - bias) / gain;
}

// R8 opacity layers and the sign shortcuts assume normalized alpha. HDR
// colour is fine, but an out-of-range alpha cannot be represented this way.
[[nodiscard]] bool HalfAlphaRange(const assets::TextureAsset& texture, const assets::TextureMipChoice& mip,
                                  float& low, float& high)
{
    const size_t count = static_cast<size_t>(mip.width) * mip.height;
    if (!count || mip.offset > texture.pixelData.size() || count > (texture.pixelData.size() - mip.offset) / 8u)
        return false;
    for (size_t i = 0u; i < count; ++i)
    {
        uint16_t bits;
        std::memcpy(&bits, texture.pixelData.data() + mip.offset + i * 8u + 6u, sizeof(bits));
        const float a = internal::HalfToFloat(bits);
        if (!std::isfinite(a))
            return false;
        low = i == 0u ? a : std::min(low, a);
        high = i == 0u ? a : std::max(high, a);
    }
    return true;
}

[[nodiscard]] bool NormalizedAlpha(const assets::TextureAsset& texture, const assets::TextureMipChoice& mip)
{
    float low = 0.f, high = 1.f;
    return texture.format != assets::TextureFormat::RGBA16F ||
           (HalfAlphaRange(texture, mip, low, high) && low >= 0.f && high <= 1.f);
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
    std::array<size_t, kGraphOpacityTextures> sourceSlots{};
    detail::OpacityBakeResult result;
    size_t bytes = 0u;         // immutable after dispatch
    bool retired = false;      // render thread only, no longer reserves a layer
};

bool ReadGraphImage(assets::TextureAsset texture, uint32_t size, bool srgb, MaterialGraphImage& out)
{
    const size_t texelBytes = assets::ReadableTexelBytes(texture.format);
    if (texelBytes == 0u || texture.width == 0u || texture.height == 0u || size == 0u || texture.isCubemap)
        return false;
    const bool half = texture.format == assets::TextureFormat::RGBA16F;
    const size_t channels = half ? 4u : texelBytes;
    const assets::TextureMipChoice mip = assets::ChooseTextureMip(texture, size, texelBytes);
    if (mip.offset > texture.pixelData.size() ||
        static_cast<size_t>(mip.width) * mip.height > (texture.pixelData.size() - mip.offset) / texelBytes ||
        !NormalizedAlpha(texture, mip))
        return false;
    std::array<float, 256> color{};
    for (size_t i = 0u; i < color.size(); ++i)
        color[i] = srgb ? SrgbToLinear(static_cast<float>(i) / 255.f) : static_cast<float>(i) / 255.f;
    // Apply the graph's UV transform before filtering. A constant UV may
    // address just one texel of a large image, even for a 512-square bake.
    out.width = mip.width;
    out.height = mip.height;
    auto pixels = std::make_shared<const std::vector<uint8_t>>(std::move(texture.pixelData));
    out.texel = [pixels, mip, texelBytes, half, color, channels](size_t i) -> math::Vec4
    {
        const uint8_t* source = pixels->data() + mip.offset + i * texelBytes;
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
    if (offset > texture.pixelData.size() || static_cast<size_t>(width) * height > (texture.pixelData.size() - offset) / texelBytes ||
        !NormalizedAlpha(texture, mip))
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
        RetireBakes();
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
    for (Layer& layer : m_layers)
        if (!layer.Free() && frame > layer.lastUsed + kKeepFrames)
            layer.Clear();
    const bool free = HasSpace();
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
    // Keep an outstanding result alive across unrelated material revisions.
    auto pending = std::move(entry.pending);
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
    if (pbr)
    {
        values.directScale = { ReadFloat(*inst, "uvScale", 1.f, 0u), ReadFloat(*inst, "uvScale", 1.f, 1u) };
        values.directOffset = { ReadFloat(*inst, "uvOffset", 0.f, 0u), ReadFloat(*inst, "uvOffset", 0.f, 1u) };
    }
    if (!IsFinite(values) || !std::isfinite(factor) || !std::isfinite(cutoff) || !std::isfinite(tile))
    {
        unsupported("a parameter is not a number");
        return;
    }
    if (GetMaterialGraphCutout(*m_materials, material).active)
    {
        values.boxProjection = tile > 0.f;
        uint32_t used = 0u;
        GraphTextureSlots original{};
        shape.values = CanonicalGraphShape(values, used, &original);
        source = EvaluateMaterialGraphOpacity(shape.values, m_time);
        for (size_t slot = 0u; slot < kGraphOpacityTextures; ++slot)
            if ((used >> slot) & 1u)
                shape.textures[slot] = MaterialTexture(*layout, *inst, original[slot] < kGraphTextureSlots.size()
                                                       ? kGraphTextureSlots[original[slot]] : TexSlots::Albedo);
    }
    else if (sampled)
    {
        source.source = MaterialGraphOpacity::Source::Texture;
        source.slot = kGraphOpacityAlbedo;
        shape.textures[kGraphOpacityAlbedo] = MaterialTexture(*layout, *inst, TexSlots::Albedo);
        if (pbr && !(tile > 0.f))
        {
            source.uvScale = values.directScale;
            source.uvOffset = values.directOffset;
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
    if (source.source == Source::Unsupported)
    {
        unsupported(source.reason);
        return;
    }
    if (factor < 0.f)
    {
        for (const TextureHandle texture : shape.textures)
        {
            if (!texture.IsValid() || (source.source == Source::Texture &&
                texture != shape.textures[static_cast<size_t>(source.slot)]))
                continue;
            const auto* asset = m_registry->FindTextureByGpuTexture(texture);
            float low = 0.f, high = 1.f;
            if (!asset || (asset->format == assets::TextureFormat::RGBA16F &&
                           !HalfAlphaRange(*asset, assets::ChooseTextureMip(*asset, kLayerSize, 8u), low, high)))
            {
                unsupported("its alpha range is unknown");
                return;
            }
            if (low < 0.f || high > 1.f)
            {
                // For a single sample the actual extrema can still prove a
                // constant result. A negative factor reverses their order.
                if (source.source == Source::Texture && !source.animatedLevel)
                {
                    const float minimum = (high * source.gain + source.bias) * factor;
                    const float maximum = (low * source.gain + source.bias) * factor;
                    if (minimum >= cutoff || maximum < cutoff)
                    {
                        constant(minimum);
                        return;
                    }
                }
                unsupported("its alpha is outside [0,1] with a negative opacity factor");
                return;
            }
        }
        // The opacity is between the factor and 0, and the texture counts the wrong way round.
        if (cutoff <= factor || cutoff > 0.f)
            constant(factor);
        else
            unsupported("its opacity factor is negative");
        return;
    }
    if (pending && !(pending->shape == shape))
        pending.reset();

    if (source.source == Source::Baked)
    {
        if (!source.repeats && tile > 0.f)
        {
            unsupported("its material graph does not repeat like its box projection");
            return;
        }
        switch (AcquireBaked(shape, entry))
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
        case Acquired::TooLarge:
            unsupported("its source mips exceed the opacity bake memory budget");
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
    const float threshold = Threshold(cutoff / factor, source.gain, source.bias);
    const float lowest = static_cast<float>(layer.minimum) / 255.f;
    const float highest = static_cast<float>(layer.maximum) / 255.f;
    if (!source.animatedLevel && !unitUv && (lowest >= threshold || highest < threshold))
    {
        entry.alpha.mode = lowest >= threshold ? SceneBvhAlphaMode::Opaque : SceneBvhAlphaMode::Invisible;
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
    alpha.threshold = threshold;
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
    const int32_t layer = HasSpace() ? FreeLayer() : -1;
    if (layer < 0)
    {
        outFull = true;
        return -1;
    }
    std::vector<uint8_t> texels(kLayerTexels);
    if (!Decode(source, texels.data()))
        return -1;
    FillLayer(layer, texels.data());
    m_layers[static_cast<size_t>(layer)].source = source;
    return layer;
}

uint32_t AlphaMaterials::RunningBakes() const noexcept
{
    uint32_t count = 0u;
    for (const auto& weak : m_bakes)
        if (auto bake = weak.lock(); bake && !bake->result.Done())
            ++count;
    return count;
}

bool AlphaMaterials::HasSpace() const noexcept
{
    size_t used = static_cast<size_t>(std::count_if(m_layers.begin(), m_layers.end(),
        [](const Layer& layer) { return !layer.Free(); }));
    for (const auto& weak : m_bakes)
        if (auto bake = weak.lock(); bake && !bake->retired)
            ++used;
    return used < kMaxLayers;
}

void AlphaMaterials::RetireBakes()
{
    // Detached workers still count towards the concurrency and memory limits.
    for (const auto& weak : m_bakes)
        if (auto bake = weak.lock())
            bake->retired = true;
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

AlphaMaterials::Acquired AlphaMaterials::AcquireBaked(const GraphShape& shape, Entry& entry)
{
    for (size_t i = 0u; i < m_layers.size(); ++i)
        if (m_layers[i].shape && *m_layers[i].shape == shape)
        {
            m_layers[i].lastUsed = m_frame;
            entry.layer = static_cast<int32_t>(i);
            return Acquired::Yes;
        }
    std::erase_if(m_bakes, [](const auto& weak) {
        const auto bake = weak.lock();
        return !bake || (bake->retired && bake->result.Done());
    });
    std::shared_ptr<Bake> bake;
    for (const auto& weak : m_bakes)
        if (auto candidate = weak.lock(); candidate && !candidate->retired && candidate->shape == shape)
        {
            bake = std::move(candidate);
            break;
        }
    if (!bake)
    {
        if (!HasSpace())
            return Acquired::Full;
        if (RunningBakes() >= kMaxBakes)
            return Acquired::Pending;
        try
        {
            const Acquired started = StartBake(shape, bake);
            if (started != Acquired::Yes)
                return started;
        }
        catch (const std::exception& e)
        {
            Debug::LogError("AlphaMaterials.cpp: starting a bake failed: %s", e.what());
            return Acquired::Failed;
        }
    }
    if (!bake->result.Done())
    {
        entry.pending = std::move(bake);
        return Acquired::Pending;
    }
    if (bake->result.texels.empty())
        return Acquired::Failed;
    const int32_t layer = FreeLayer();
    if (layer < 0)
        return Acquired::Full;
    FillLayer(layer, bake->result.texels.data());
    m_layers[static_cast<size_t>(layer)].shape = std::make_shared<const GraphShape>(bake->shape);
    bake->retired = true;
    entry.layer = layer;
    return Acquired::Yes;
}

AlphaMaterials::Acquired AlphaMaterials::StartBake(const GraphShape& shape, std::shared_ptr<Bake>& bake)
{
    bake = std::make_shared<Bake>();
    bake->shape = shape;
    std::array<const assets::TextureAsset*, kGraphOpacityTextures> sources{};
    for (size_t slot = 0u; slot < shape.textures.size(); ++slot)
    {
        const TextureHandle texture = shape.textures[slot];
        if (!texture.IsValid())
            continue;
        // The same image may be sampled at several different UVs.
        const auto first = std::find(shape.textures.begin(), shape.textures.end(), texture);
        bake->sourceSlots[slot] = static_cast<size_t>(first - shape.textures.begin());
        if (bake->sourceSlots[slot] != slot)
            continue;
        const auto* asset = m_registry->FindTextureByGpuTexture(texture);
        if (!asset || asset->isCubemap || !asset->width || !asset->height)
            return Acquired::No;
        const size_t stride = assets::ReadableTexelBytes(asset->format);
        if (!stride)
            return Acquired::No;
        const auto mip = assets::ChooseTextureMip(*asset, kLayerSize, stride);
        const size_t count = static_cast<size_t>(mip.width) * mip.height;
        if (count > (kMaxBakeBytes - bake->bytes) / stride)
            return Acquired::TooLarge;
        bake->bytes += count * stride;
        sources[slot] = asset;
    }
    size_t bytes = bake->bytes;
    for (const auto& weak : m_bakes)
        if (auto other = weak.lock(); other && !other->result.Done())
            bytes += other->bytes;
    if (bytes > kMaxBakeBytes)
        return Acquired::Pending;
    // Copied here: the asset may be reloaded while the job runs.
    for (size_t slot = 0u; slot < shape.textures.size(); ++slot)
    {
        const TextureHandle texture = shape.textures[slot];
        if (!sources[slot])
            continue;
        bake->sources[slot] = assets::CopyTextureForReading(*sources[slot], kLayerSize);
        if (bake->sources[slot].pixelData.empty())
            return Acquired::No;
        bake->srgb[slot] = m_registry->IsGpuTextureSrgb(texture);
    }
    auto run = [bake]
    {
        bake->result.Run([&]() -> std::vector<uint8_t> {
            // Release every source, including unread ones, before publishing completion.
            auto inputs = std::move(bake->sources);
            MaterialGraphImages images{};
            for (size_t slot = 0u; slot < images.size(); ++slot)
            {
                if (!bake->shape.textures[slot].IsValid())
                    continue;
                if (bake->sourceSlots[slot] != slot)
                    images[slot] = images[bake->sourceSlots[slot]];
                else if (!ReadGraphImage(std::move(inputs[slot]), kLayerSize, bake->srgb[slot], images[slot]))
                    return {};
            }
            std::vector<uint8_t> texels(kLayerTexels);
            BakeMaterialGraphOpacity(bake->shape.values, images, kLayerSize, texels.data());
            return texels;
        });
    };
    m_bakes.emplace_back(bake);
    if (!m_jobs || !m_jobs->IsParallel() || !m_jobs->Dispatch(run, jobs::JobPriority::Background))
        run();
    return Acquired::Yes;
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
    RetireBakes();
    auto bakes = std::move(m_bakes);
    *this = AlphaMaterials{};
    m_bakes = std::move(bakes);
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
