#include "addons/particles/ParticleRenderer.hpp"

#include "assets/AssetPipeline.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <utility>

namespace engine::particles {
namespace {

// The outputs up to texCoord match the inputs of fragment shaders written for
// meshes (quad_unlit.ps.hlsl), the rest is KromParticleInput (krom_particle.hlsl).
constexpr const char* kParticleVsHlsl = R"(
cbuffer ParticlePass : register(b3)
{
    float4x4 particleViewProjection;
    float4   particleDepthParams;
    uint     particleBlendMode;
    uint     particleSceneFlags;
    float2   _particlePad;
};

#include "krom_platform.hlsl"

struct VSIn
{
    VK_LOC(0) float3 position : POSITION;
    VK_LOC(1) float3 normal   : NORMAL;
    VK_LOC(2) float4 particle : TANGENT;
    VK_LOC(4) float2 imageUV  : TEXCOORD0;
    VK_LOC(5) float2 texCoord : TEXCOORD1;
    VK_LOC(6) float4 color    : COLOR0;
    VK_LOC(3) float3 nextImage : BITANGENT;
};

struct VSOut
{
    float4 positionCS : SV_POSITION;
    float3 positionWS : TEXCOORD1;
    float3 normalWS   : TEXCOORD2;
    float2 texCoord   : TEXCOORD0;
    float2 imageUV    : TEXCOORD4;
    float4 color      : COLOR0;
    float4 particle   : TEXCOORD3;
    float3 nextImage  : TEXCOORD5;
};

VSOut main(VSIn input)
{
    VSOut output;
    output.positionCS = mul(particleViewProjection, float4(input.position, 1.0));
    output.positionWS = input.position;
    output.normalWS = input.normal;
    output.texCoord = input.texCoord;
    output.imageUV = input.imageUV;
    output.color = input.color;
    output.particle = input.particle;
    output.nextImage = input.nextImage;
    return output;
}
)";

// Block ParticlePass (b3) above and in shaders/krom_particle.hlsl.
struct ParticlePassConstants
{
    math::Mat4 viewProjection;
    math::Vec4 depthParams;
    uint32_t   blendMode = 0u;
    uint32_t   sceneFlags = 0u;
    float      pad[2]{};
};
static_assert(sizeof(ParticlePassConstants) == 96u);

// KROM_PARTICLE_SCENE_* in shaders/krom_particle.hlsl.
constexpr uint32_t kSceneDepth = 1u;
constexpr uint32_t kSceneFrame = 2u;
constexpr uint32_t kSceneShadow = 4u;
constexpr uint32_t kSceneTiles = 8u;
constexpr uint32_t kSceneSky = 16u;
// tParticleSceneDepth; the slot belongs to surfaces (far shadow), not to particles.
constexpr uint32_t kSceneDepthSlot = renderer::TexSlots::Feature2DBase + 2u;

// Built-in variants of shaders/particle.ps.hlsl: scene + 2 * (material + graph).
constexpr size_t BuiltinProgram(bool scene, bool material, bool graph) noexcept
{
    return (scene ? 1u : 0u) + 2u * (material ? (graph ? 2u : 1u) : 0u);
}

[[nodiscard]] assets::ShaderAsset MakeBuiltinFragmentShader(size_t program)
{
    assets::ShaderAsset shader{};
    shader.debugName = "ParticlePS" + std::to_string(program);
    shader.stage = assets::ShaderStage::Fragment;
    shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    shader.entryPoint = "main";
    if (program % 2u != 0u)
        shader.sourceCode += "#define KROM_PARTICLE_SCENE 1\n";
    if (program >= 2u)
        shader.sourceCode += "#define KROM_PARTICLE_MATERIAL 1\n";
    if (program >= 4u)
        shader.sourceCode += "#define KROM_MATERIAL_GRAPH 1\n";
    shader.sourceCode += "#include \"particle.ps.hlsl\"\n";
    return shader;
}

[[nodiscard]] assets::ShaderAsset MakeVertexShader()
{
    assets::ShaderAsset shader{};
    shader.debugName = "ParticleVS";
    shader.stage = assets::ShaderStage::Vertex;
    shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    shader.entryPoint = "main";
    shader.sourceCode = kParticleVsHlsl;
    return shader;
}

constexpr uint32_t kMaterialCheckFrames = 30u;
constexpr uint32_t kInitialVertexCapacity = 6u * 256u;
constexpr uint32_t kDefaultTextureSize = 64u;

[[nodiscard]] uint32_t NextCapacity(uint32_t required) noexcept
{
    uint32_t capacity = kInitialVertexCapacity;
    while (capacity < required)
        capacity <<= 1u;
    return capacity;
}

[[nodiscard]] uint32_t AlignConstants(size_t bytes) noexcept
{
    constexpr size_t alignment = renderer::kConstantBufferAlignment;
    return static_cast<uint32_t>((bytes + alignment - 1u) / alignment * alignment);
}

[[nodiscard]] uint64_t HashText(uint64_t hash, std::string_view text) noexcept
{
    for (const char c : text)
        hash = (hash ^ static_cast<uint8_t>(c)) * 1099511628211ull;
    return hash;
}

[[nodiscard]] ShaderHandle CreateParticleShader(renderer::IDevice& device, const assets::ShaderAsset& shader,
                                                assets::CompiledShaderArtifact& compiled, std::string& error)
{
    const assets::ShaderTargetProfile target = renderer::ShaderCompiler::ResolveTargetProfile(device);
    const renderer::ShaderStageMask stage = shader.stage == assets::ShaderStage::Vertex
        ? renderer::ShaderStageMask::Vertex : renderer::ShaderStageMask::Fragment;
    if (!renderer::ShaderCompiler::CompileForTarget(shader, target, compiled, &error))
        return ShaderHandle::Invalid();
    if (!compiled.bytecode.empty())
        return device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(), stage, shader.debugName);
    if (target == assets::ShaderTargetProfile::Vulkan_SPIRV)
    {
        error = "no SPIR-V bytecode";
        return ShaderHandle::Invalid();
    }
    return device.CreateShaderFromSource(compiled.sourceText.empty() ? shader.sourceCode : compiled.sourceText, stage,
                                         compiled.entryPoint.empty() ? "main" : compiled.entryPoint, shader.debugName);
}

[[nodiscard]] TextureHandle CreateParticleTexture(renderer::IDevice& device, const ParticleImage& image,
                                                  const char* debugName)
{
    if (image.width == 0u || image.height == 0u ||
        image.rgba.size() < static_cast<size_t>(image.width) * image.height * 4u)
    {
        return TextureHandle::Invalid();
    }
    renderer::TextureDesc desc{};
    desc.width = image.width;
    desc.height = image.height;
    desc.format = image.srgb ? renderer::Format::RGBA8_UNORM_SRGB : renderer::Format::RGBA8_UNORM;
    desc.usage = renderer::ResourceUsage::ShaderResource | renderer::ResourceUsage::CopyDest;
    desc.initialState = renderer::ResourceState::ShaderRead;
    desc.debugName = debugName;
    const TextureHandle texture = device.CreateTexture(desc);
    if (texture.IsValid())
        device.UploadTextureData(texture, image.rgba.data(), image.rgba.size(), 0u, 0u);
    return texture;
}

} // namespace

bool CompileParticleShaders(assets::ShaderTargetProfile target, std::string* error)
{
    assets::CompiledShaderArtifact compiled{};
    if (!renderer::ShaderCompiler::CompileForTarget(MakeVertexShader(), target, compiled, error))
        return false;
    for (size_t program = 0u; program < 6u; ++program)
    {
        assets::CompiledShaderArtifact fragment{};
        if (!renderer::ShaderCompiler::CompileForTarget(MakeBuiltinFragmentShader(program), target, fragment, error))
            return false;
    }
    return true;
}

bool LoadParticleImage(assets::AssetPipeline& pipeline, const assets::AssetRegistry& registry,
                       const std::string& path, ParticleImage& out)
{
    const TextureHandle handle = pipeline.LoadTexture(path);
    const assets::TextureAsset* asset = handle.IsValid() ? registry.textures.Get(handle) : nullptr;
    if (!asset)
        return false;
    const bool rgba8 = asset->format == assets::TextureFormat::RGBA8_UNORM ||
                       asset->format == assets::TextureFormat::RGBA8_SRGB;
    const size_t bytes = static_cast<size_t>(asset->width) * asset->height * 4u;
    if (!rgba8 || asset->width == 0u || asset->height == 0u || asset->pixelData.size() < bytes)
        return false;
    out.width = asset->width;
    out.height = asset->height;
    out.rgba.assign(asset->pixelData.begin(), asset->pixelData.begin() + static_cast<std::ptrdiff_t>(bytes));
    out.srgb = asset->format == assets::TextureFormat::RGBA8_SRGB ||
               asset->metadata.colorSpace == assets::ColorSpace::SRGB;
    return true;
}

namespace {

class AssetMaterialSource final : public ParticleMaterialSource
{
public:
    AssetMaterialSource(const std::unique_ptr<assets::AssetPipeline>& pipeline, const assets::AssetRegistry& registry)
        : m_pipeline(pipeline), m_registry(registry)
    {}

    bool Load(const std::string& path, bool refresh, ParticleMaterialData& out, std::string& error) override
    {
        if (!m_pipeline)
        {
            error = "no asset pipeline";
            return false;
        }
        MaterialHandle& handle = m_materials[path];
        if (refresh || !handle.IsValid())
            handle = m_pipeline->LoadMaterial(path);
        const assets::MaterialAsset* asset = m_registry.materials.Get(handle);
        if (!asset || asset->state != assets::AssetState::Loaded)
        {
            handle = MaterialHandle::Invalid();
            error = "cannot load the file";
            return false;
        }
        out = DescribeParticleMaterial(*asset);
        if (asset->templateName == "custom")
        {
            out.shader = Shader(*asset, refresh);
            if (out.shader)
                return true;
            error = asset->fragmentShaderPath.empty() ? "the material has no fragment shader"
                                                      : "cannot load the shader '" + asset->fragmentShaderPath + "'";
        }
        // Built-in look (also when the custom shader is missing).
        using Role = assets::TextureLoadRole;
        // Every texture slot of the shader is set, unused ones to white: earlier
        // passes may have left something there that does not fit (multisampled).
        out.textures.push_back({renderer::TexSlots::Albedo, Texture(asset->baseColorTexture.path, Role::Auto)});
        out.textures.push_back({renderer::TexSlots::Emissive, Texture(asset->emissiveTexture.path, Role::Auto)});
        if (out.graph)
        {
            constexpr uint32_t kSlots[] = {13u, renderer::TexSlots::PassSRV1, renderer::TexSlots::GraphTexture2,
                                           renderer::TexSlots::GraphTexture3};   // pbr_material_graph.hlsl
            static_assert(std::size(kSlots) == assets::kMaterialGraphMaxTextures);
            const assets::CompiledMaterialGraph graph = assets::CompileMaterialGraph(asset->graph);
            for (size_t i = 0u; i < std::size(kSlots); ++i)
                out.textures.push_back({kSlots[i], Texture(graph.textures[i], graph.textureNormal[i] ? Role::NormalMap
                    : graph.textureLinear[i] ? Role::LinearData : Role::Auto)});
        }
        return true;
    }

    TextureHandle Texture(const std::string& path, assets::TextureLoadRole role) override
    {
        if (!m_pipeline || path.empty())
            return TextureHandle::Invalid();
        // LoadTexture looks at the file; once per texture is enough here.
        const std::string key = path + '\n' + std::to_string(static_cast<int>(role));
        const auto [entry, inserted] = m_textures.try_emplace(key, TextureHandle::Invalid());
        if (inserted)
        {
            entry->second = m_pipeline->LoadTexture(path, role);
            m_pipeline->UploadPendingGpuAssets();
        }
        return entry->second.IsValid() ? m_pipeline->GetGpuTexture(entry->second) : TextureHandle::Invalid();
    }

private:
    const assets::ShaderAsset* Shader(const assets::MaterialAsset& material, bool refresh)
    {
        if (material.fragmentShaderPath.empty())
            return nullptr;
        const assets::ShaderAsset* shader = m_registry.shaders.Get(material.fragmentShader);
        if (refresh && shader && !shader->resolvedPath.empty())
        {
            // An edited shader shows without restarting; the material file is unchanged then.
            std::error_code failed;
            const auto written = std::filesystem::last_write_time(PathFromUtf8(shader->resolvedPath), failed);
            const auto [entry, inserted] = m_shaderTimes.try_emplace(shader->resolvedPath, written);
            if (!failed && !inserted && entry->second != written)
            {
                entry->second = written;
                shader = m_registry.shaders.Get(m_pipeline->LoadShader(material.fragmentShaderPath, assets::ShaderStage::Fragment));
            }
        }
        return shader && shader->state == assets::AssetState::Loaded ? shader : nullptr;
    }

    const std::unique_ptr<assets::AssetPipeline>& m_pipeline;
    const assets::AssetRegistry& m_registry;
    std::unordered_map<std::string, MaterialHandle> m_materials;
    std::unordered_map<std::string, TextureHandle> m_textures;
    std::unordered_map<std::string, std::filesystem::file_time_type> m_shaderTimes;
};

} // namespace

std::unique_ptr<ParticleMaterialSource> MakeAssetMaterialSource(const std::unique_ptr<assets::AssetPipeline>& pipeline,
                                                                const assets::AssetRegistry& registry)
{
    return std::make_unique<AssetMaterialSource>(pipeline, registry);
}

ParticleImage MakeSoftDiscImage(uint32_t size)
{
    // Weiss, Alpha voll in der Mitte und quadratisch zum Rand hin auslaufend.
    ParticleImage image{};
    image.width = size;
    image.height = size;
    image.srgb = false;
    image.rgba.resize(static_cast<size_t>(size) * size * 4u);
    for (uint32_t y = 0u; y < size; ++y)
    {
        for (uint32_t x = 0u; x < size; ++x)
        {
            const float px = (static_cast<float>(x) + 0.5f) / static_cast<float>(size) * 2.f - 1.f;
            const float py = (static_cast<float>(y) + 0.5f) / static_cast<float>(size) * 2.f - 1.f;
            float coverage = std::clamp(1.f - (px * px + py * py), 0.f, 1.f);
            coverage *= coverage;
            uint8_t* p = &image.rgba[(static_cast<size_t>(y) * size + x) * 4u];
            p[0] = p[1] = p[2] = 255u;
            p[3] = static_cast<uint8_t>(coverage * 255.f + 0.5f);
        }
    }
    return image;
}

ParticleRenderer::~ParticleRenderer()
{
    OnDeviceShutdown();
}

void ParticleRenderer::SetTextureLoader(ParticleTextureLoader loader)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_loader = std::move(loader);
}

void ParticleRenderer::SetMaterialSource(std::unique_ptr<ParticleMaterialSource> source)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_materialSource = std::move(source);
}

std::string ParticleRenderer::MaterialError(const std::string& path) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_materials.find(path);
    return it != m_materials.end() ? it->second.error : std::string{};
}

void ParticleRenderer::SetCamera(const math::Mat4& viewProjection, const math::Mat4& view,
                                 const math::Mat4& projection) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_depthParams = {projection.m[2][2], projection.m[3][2], projection.m[2][3], projection.m[3][3]};
    m_viewProjection = viewProjection;
    // Zeilen der View-Rotation = Kamera-Achsen im Weltraum (m[Spalte][Zeile]).
    m_cameraRight = math::Vec3{view.m[0][0], view.m[1][0], view.m[2][0]}.Normalized();
    m_cameraUp    = math::Vec3{view.m[0][1], view.m[1][1], view.m[2][1]}.Normalized();
}

bool BuildParticleQuad(const ParticleBillboard& b, uint32_t textureWidth, uint32_t textureHeight,
    const math::Vec3& right, const math::Vec3& up, std::array<ParticleVertex, 6>& vertices, const ParticleFrame* rectangle)
{
    math::Vec2 size = b.size;
    math::Vec4 uv = b.uvRect, nextUv = b.nextUvRect;
    float blend = std::clamp(b.frameBlend, 0.f, 1.f);
    float rightFraction = 1.f, bottomFraction = 1.f;
    const ParticleFrame* next = nullptr;
    if (!rectangle && b.look && !b.look->frames.empty())
    {
        if (b.frame >= b.look->frames.size()) return false;
        rectangle = &b.look->frames[b.frame];
        if (blend > 0.f && b.nextFrame < b.look->frames.size())
            next = &b.look->frames[b.nextFrame];
    }
    if (rectangle)
    {
        const auto& frame = *rectangle;
        if (!frame.IsValid() || frame.x >= textureWidth || frame.y >= textureHeight) return false;
        const uint32_t clippedWidth = std::min(frame.width, textureWidth - frame.x);
        const uint32_t clippedHeight = std::min(frame.height, textureHeight - frame.y);
        rightFraction = float(clippedWidth) / float(frame.width);
        bottomFraction = float(clippedHeight) / float(frame.height);
        uv = {float(double(frame.x) / textureWidth), float(double(frame.y) / textureHeight),
            float((double(frame.x) + clippedWidth) / textureWidth),
            float((double(frame.y) + clippedHeight) / textureHeight)};
        // Only between whole rectangles; a clipped one switches as without blending.
        if (next && next->IsValid() && rightFraction == 1.f && bottomFraction == 1.f &&
            uint64_t(next->x) + next->width <= textureWidth && uint64_t(next->y) + next->height <= textureHeight)
            nextUv = {float(double(next->x) / textureWidth), float(double(next->y) / textureHeight),
                float((double(next->x) + next->width) / textureWidth),
                float((double(next->y) + next->height) / textureHeight)};
        else
            blend = 0.f;
    }
    else if (b.gridAspect && b.look && textureWidth > 0u && textureHeight > 0u)
        size.x *= float(double(textureWidth) * b.look->rows / (double(textureHeight) * b.look->columns));

    // Axes of the image in the camera plane: along the flight or turned.
    math::Vec3 axisRight = right, axisUp = up;
    const float flightX = math::Vec3::Dot(b.stretch, right);
    const float flightY = math::Vec3::Dot(b.stretch, up);
    const float flight = std::sqrt(flightX * flightX + flightY * flightY);
    if (std::isfinite(flight) && flight > 1e-6f)
    {
        axisUp = right * (flightX / flight) + up * (flightY / flight);
        axisRight = right * (flightY / flight) - up * (flightX / flight);
        size.y += flight;
    }
    else if (b.rotation != 0.f && b.stretch == math::Vec3{})
    {
        const float c = std::cos(b.rotation), s = std::sin(b.rotation);
        axisRight = right * c + up * s;
        axisUp = up * c - right * s;
    }

    const auto left = axisRight * (-b.pivot.x * size.x);
    const auto edgeRight = axisRight * ((rightFraction - b.pivot.x) * size.x);
    const auto top = axisUp * (b.pivot.y * size.y);
    const auto bottom = axisUp * ((b.pivot.y - bottomFraction) * size.y);
    const math::Vec3 towardsCamera = math::Vec3::Cross(right, up);
    const math::Vec4 data{b.age, b.random, b.softDistance, b.lit ? 1.f : 0.f};
    // x, y: 0..1 over the whole image from its top left corner.
    const auto corner = [&](const math::Vec3& offset, float u, float v, float x, float y) {
        ParticleVertex vertex{b.position + offset, u, v, b.color};
        vertex.normal = towardsCamera + axisRight * (x * 2.f - 1.f) + axisUp * (1.f - y * 2.f);
        vertex.particle = data;
        vertex.texU = x;
        vertex.texV = y;
        vertex.nextU = nextUv.x + (nextUv.z - nextUv.x) * x;
        vertex.nextV = nextUv.y + (nextUv.w - nextUv.y) * y;
        vertex.frameBlend = blend;
        return vertex;
    };
    const ParticleVertex v00 = corner(left + bottom, uv.x, uv.w, 0.f, bottomFraction);
    const ParticleVertex v10 = corner(edgeRight + bottom, uv.z, uv.w, rightFraction, bottomFraction);
    const ParticleVertex v11 = corner(edgeRight + top, uv.z, uv.y, rightFraction, 0.f);
    const ParticleVertex v01 = corner(left + top, uv.x, uv.y, 0.f, 0.f);
    vertices = {v00, v10, v11, v00, v11, v01};
    return true;
}

void ParticleRenderer::AppendQuads(std::span<const ParticleBillboard> billboards, bool additive)
{
    for (const ParticleBillboard& b : billboards)
    {
        // Neuer Batch, wenn Mischung oder Textur wechseln (Alpha bleibt sortiert).
        const std::string_view texture = b.texture ? std::string_view(*b.texture) : std::string_view{};
        uint32_t width = kDefaultTextureSize, height = kDefaultTextureSize;
        if (b.look && !texture.empty())
        {
            const auto [entry, inserted] = m_images.try_emplace(std::string(texture));
            auto& image = entry->second;
            if (inserted && (!m_loader || !m_loader(entry->first, image)))
            {
                image = {};
                Debug::LogWarning("Particles: cannot load texture '%s'", entry->first.c_str());
            }
            width = image.width;
            height = image.height;
        }
        if (b.look && !b.look->frames.empty())
        {
            if (b.frame >= b.look->frames.size()) continue;
            const auto& frame = b.look->frames[b.frame];
            if ((uint64_t(frame.x) + frame.width > width || uint64_t(frame.y) + frame.height > height) &&
                std::none_of(m_warnedLooks.begin(), m_warnedLooks.end(), [&](const auto& weak) { return weak.lock() == b.look; }))
            {
                Debug::LogWarning("Particles: atlas rectangle exceeds texture '%s'; clipping its geometry", std::string(texture).c_str());
                m_warnedLooks.push_back(b.look);
            }
        }
        std::array<ParticleVertex, 6> quad;
        if (!BuildParticleQuad(b, width, height, m_cameraRight, m_cameraUp, quad))
            continue;
        const bool requiresTexture = b.look && !b.look->frames.empty() && !texture.empty();
        const ParticleBlendMode blend = additive ? ParticleBlendMode::Additive
            : b.blendMode == ParticleBlendMode::Additive ? ParticleBlendMode::Alpha : b.blendMode;
        const bool scene = b.lit || b.softDistance > 0.f;
        const std::string_view material = b.material ? std::string_view(*b.material) : std::string_view{};
        if (m_batches.empty() || m_batches.back().blend != blend || m_batches.back().texture != texture ||
            m_batches.back().requiresTexture != requiresTexture || m_batches.back().scene != scene ||
            m_batches.back().material != material)
        {
            ParticleDrawBatch batch{};
            batch.blend = blend;
            batch.scene = scene;
            batch.material = std::string(material);
            batch.requiresTexture = requiresTexture;
            batch.texture = std::string(texture);
            batch.firstVertex = static_cast<uint32_t>(m_vertices.size());
            m_batches.push_back(std::move(batch));
        }

        m_vertices.insert(m_vertices.end(), quad.begin(), quad.end());
        m_batches.back().vertexCount += 6u;
    }
}

void ParticleRenderer::Submit(std::span<const ParticleBillboard> alpha,
                              std::span<const ParticleBillboard> additive)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_vertices.clear();
    m_batches.clear();
    m_vertices.reserve((alpha.size() + additive.size()) * 6u);
    std::erase_if(m_warnedLooks, [](const auto& look) { return look.expired(); });
    AppendQuads(alpha, false);
    AppendQuads(additive, true);
}

void ParticleRenderer::Clear() noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_vertices.clear();
    m_batches.clear();
}

uint32_t ParticleRenderer::PendingParticleCount() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return static_cast<uint32_t>(m_vertices.size() / 6u);
}

std::vector<ParticleDrawBatch> ParticleRenderer::PendingBatches() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_batches;
}

renderer::FramePipelinePassCallback ParticleRenderer::MakeFrameCallback()
{
    return [this](const renderer::RGExecContext& execCtx) {
        Flush(execCtx);
    };
}

bool ParticleRenderer::EnsureDefaultTexture(renderer::IDevice& device)
{
    if (!m_gpu.defaultTexture.IsValid())
        m_gpu.defaultTexture = CreateParticleTexture(device, MakeSoftDiscImage(kDefaultTextureSize), "ParticleSoftDisc");
    if (!m_gpu.premultipliedDisc.IsValid())
    {
        ParticleImage disc = MakeSoftDiscImage(kDefaultTextureSize);
        for (size_t i = 0u; i + 3u < disc.rgba.size(); i += 4u)
            disc.rgba[i] = disc.rgba[i + 1u] = disc.rgba[i + 2u] = disc.rgba[i + 3u];
        m_gpu.premultipliedDisc = CreateParticleTexture(device, disc, "ParticleSoftDiscPremultiplied");
    }
    if (!m_gpu.whiteTexture.IsValid())
    {
        ParticleImage white{};
        white.width = white.height = 1u;
        white.srgb = false;
        white.rgba.assign(4u, 255u);
        m_gpu.whiteTexture = CreateParticleTexture(device, white, "ParticleWhite");
    }
    return m_gpu.defaultTexture.IsValid() && m_gpu.premultipliedDisc.IsValid() && m_gpu.whiteTexture.IsValid();
}

void ParticleRenderer::Prepare(renderer::IDevice& device)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_device != nullptr && m_device != &device)
        DestroyGpuResources(*m_device);
    m_device = &device;
    if (m_batches.empty())
        return;

    EnsureDefaultTexture(device);
    std::vector<const std::string*> prepared;
    for (const ParticleDrawBatch& batch : m_batches)
    {
        if (!batch.texture.empty() && m_textures.count(batch.texture) == 0u)
        {
            auto& image = m_images[batch.texture];
            TextureHandle texture = TextureHandle::Invalid();
            if (!image.rgba.empty() || (m_loader && m_loader(batch.texture, image)))
                texture = CreateParticleTexture(device, image, "ParticleTexture");
            image.rgba.clear();
            image.rgba.shrink_to_fit();
            if (!texture.IsValid())
                Debug::LogWarning("Particles: Textur '%s' nicht ladbar - weiche Scheibe als Ersatz", batch.texture.c_str());
            m_textures.emplace(batch.texture, texture);
        }
        if (!batch.material.empty() &&
            std::none_of(prepared.begin(), prepared.end(), [&](const std::string* path) { return *path == batch.material; }))
        {
            prepared.push_back(&batch.material);
            PrepareMaterial(device, batch.material, m_materials[batch.material]);
        }
    }
}

void ParticleRenderer::PrepareMaterial(renderer::IDevice& device, const std::string& path, Material& material)
{
    // Files are looked at now and then; values changed in the loaded asset show at once.
    const bool refresh = material.checkIn == 0u;
    material.checkIn = refresh ? kMaterialCheckFrames : material.checkIn - 1u;
    if (!material.loaded && !refresh)
        return;

    ParticleMaterialData data{};
    std::string error;
    material.loaded = m_materialSource && m_materialSource->Load(path, refresh, data, error);
    if (material.loaded)
    {
        material.graph = data.graph;
        material.ownImage = data.ownImage;
        const bool customTemplate = data.asset && data.asset->templateName == "custom";
        if (customTemplate && data.shader)
            UpdateCustomProgram(device, data, material);
        else
        {
            material.custom = false;
            if (customTemplate)
                error = "the material has no fragment shader";
        }
        if (material.custom)
        {
            material.constants = PackParticleMaterialConstants(*data.asset, material.layout);
            material.textures = CollectParticleMaterialTextures(*data.asset, material.bindings,
                [this](const std::string& file, assets::TextureLoadRole role) { return m_materialSource->Texture(file, role); });
        }
        else
        {
            const auto* bytes = reinterpret_cast<const uint8_t*>(&data.constants);
            material.constants.assign(bytes, bytes + sizeof(data.constants));
            material.textures = std::move(data.textures);
            if (customTemplate && error.empty())
                error = material.error;   // compile error, reported by UpdateCustomProgram
        }
    }
    if (error != material.error)
    {
        if (!error.empty())
            Debug::LogWarning("Particles: material '%s': %s", path.c_str(), error.c_str());
        material.error = std::move(error);
    }
}

void ParticleRenderer::UpdateCustomProgram(renderer::IDevice& device, const ParticleMaterialData& data, Material& material)
{
    const uint64_t key = HashText(HashText(14695981039346656037ull, data.shader->resolvedPath), data.shader->sourceCode) | 1u;
    if (material.shaderKey == key)
        return;
    material.shaderKey = key;
    DestroyProgram(device, material.program);
    material.custom = false;
    material.error.clear();
    material.layout = {};
    material.bindings.clear();

    assets::CompiledShaderArtifact compiled{};
    std::string error;
    material.program.fragmentShader = CreateParticleShader(device, *data.shader, compiled, error);
    if (!material.program.fragmentShader.IsValid())
    {
        material.error = error.empty() ? "the fragment shader does not compile" : error;
        Debug::LogError("Particles: shader '%s' of a material does not compile: %s",
                        data.shader->path.c_str(), material.error.c_str());
        return;
    }
    // A shader without parameters or textures has nothing to reflect.
    (void)renderer::ReflectConstantBuffer(compiled, "PerMaterial", renderer::CBSlots::PerMaterial, material.layout, nullptr);
    (void)renderer::ReflectTextureBindings(compiled, material.bindings, nullptr);
    material.custom = true;
}

TextureHandle ParticleRenderer::ResolveTexture(const ParticleDrawBatch& batch, const Material* material) const
{
    if (!batch.texture.empty())
    {
        if (const auto it = m_textures.find(batch.texture); it != m_textures.end() && it->second.IsValid())
            return it->second;
    }
    else if (material && material->ownImage)
        return m_gpu.whiteTexture;
    return batch.blend == ParticleBlendMode::Premultiplied ? m_gpu.premultipliedDisc : m_gpu.defaultTexture;
}

bool ParticleRenderer::EnsureBuffers(renderer::IDevice& device, uint32_t requiredVertices, uint32_t constantBytes)
{
    if (m_device != nullptr && m_device != &device)
        DestroyGpuResources(*m_device);
    m_device = &device;

    const uint32_t capacity = NextCapacity(requiredVertices);
    renderer::BufferDesc desc{};
    desc.byteSize = static_cast<uint64_t>(capacity) * sizeof(ParticleVertex);
    desc.stride = sizeof(ParticleVertex);
    desc.type = renderer::BufferType::Vertex;
    desc.usage = renderer::ResourceUsage::VertexBuffer;
    desc.access = renderer::MemoryAccess::CpuWrite;
    desc.initialState = renderer::ResourceState::VertexBuffer;
    desc.debugName = "ParticleVB";

    renderer::BufferDesc cb{};
    cb.byteSize = constantBytes;
    cb.stride = renderer::kConstantBufferAlignment;
    cb.type = renderer::BufferType::Constant;
    cb.usage = renderer::ResourceUsage::ConstantBuffer;
    cb.access = renderer::MemoryAccess::CpuWrite;
    cb.initialState = renderer::ResourceState::ConstantBuffer;
    cb.debugName = "ParticleFrameCB";

    // Runs once per Flush, right before the upload. A new copy every frame:
    // writing the copy of the previous frame would wait for it.
    m_gpu.vertexBuffer = m_gpu.vertexBuffers.Next(device, desc);
    m_gpu.constantsBuffer = m_gpu.constantsBuffers.Next(device, cb);
    return m_gpu.vertexBuffer.IsValid() && m_gpu.constantsBuffer.IsValid();
}

bool ParticleRenderer::EnsureVertexShader(renderer::IDevice& device)
{
    if (!m_gpu.vertexShader.IsValid() && !m_gpu.vertexShaderFailed)
    {
        assets::CompiledShaderArtifact compiled{};
        std::string error;
        m_gpu.vertexShader = CreateParticleShader(device, MakeVertexShader(), compiled, error);
        // Nicht jeden Frame neu versuchen (und neu loggen).
        m_gpu.vertexShaderFailed = !m_gpu.vertexShader.IsValid();
        if (m_gpu.vertexShaderFailed)
            Debug::LogError("Particles: failed to compile the vertex shader: %s", error.c_str());
    }
    return m_gpu.vertexShader.IsValid();
}

PipelineHandle ParticleRenderer::BuiltinPipeline(renderer::IDevice& device, size_t index, ParticleBlendMode blend)
{
    Program& program = m_gpu.programs[index];
    if (!program.fragmentShader.IsValid() && !program.failed)
    {
        assets::CompiledShaderArtifact compiled{};
        std::string error;
        program.fragmentShader = CreateParticleShader(device, MakeBuiltinFragmentShader(index), compiled, error);
        program.failed = !program.fragmentShader.IsValid();
        if (program.failed)
            Debug::LogError("Particles: failed to compile fragment shader variant %u: %s",
                            static_cast<uint32_t>(index), error.c_str());
    }
    return ProgramPipeline(device, program, blend);
}

PipelineHandle ParticleRenderer::ProgramPipeline(renderer::IDevice& device, Program& program, ParticleBlendMode blend)
{
    PipelineHandle& pipeline = program.pipelines[static_cast<size_t>(blend)];
    if (pipeline.IsValid())
        return pipeline;
    if (program.failed || !program.fragmentShader.IsValid() || !EnsureVertexShader(device))
        return PipelineHandle::Invalid();

    using renderer::BlendFactor;
    using renderer::VertexSemantic;
    using renderer::Format;
    renderer::PipelineDesc pso{};
    pso.shaderStages.push_back(renderer::ShaderStageDesc{m_gpu.vertexShader, renderer::ShaderStageMask::Vertex, "main"});
    pso.shaderStages.push_back(renderer::ShaderStageDesc{program.fragmentShader, renderer::ShaderStageMask::Fragment, "main"});
    pso.vertexLayout.bindings.push_back(renderer::VertexBinding{0u, sizeof(ParticleVertex), renderer::VertexInputRate::PerVertex});
    const auto attribute = [&](VertexSemantic semantic, Format format, size_t offset) {
        pso.vertexLayout.attributes.push_back(renderer::VertexAttribute{semantic, format, 0u, static_cast<uint32_t>(offset)});
    };
    attribute(VertexSemantic::Position, Format::RGB32_FLOAT, offsetof(ParticleVertex, position));
    attribute(VertexSemantic::Normal, Format::RGB32_FLOAT, offsetof(ParticleVertex, normal));
    attribute(VertexSemantic::Tangent, Format::RGBA32_FLOAT, offsetof(ParticleVertex, particle));
    attribute(VertexSemantic::Bitangent, Format::RGB32_FLOAT, offsetof(ParticleVertex, nextU));   // three free floats
    attribute(VertexSemantic::TexCoord0, Format::RG32_FLOAT, offsetof(ParticleVertex, u));
    attribute(VertexSemantic::TexCoord1, Format::RG32_FLOAT, offsetof(ParticleVertex, texU));
    attribute(VertexSemantic::Color0, Format::RGBA32_FLOAT, offsetof(ParticleVertex, color));
    pso.rasterizer.cullMode = renderer::CullMode::None;
    // Gegen die Tiefe von HDRSceneColor testen, nicht schreiben.
    pso.depthStencil.depthEnable = true;
    pso.depthStencil.depthWrite  = false;
    pso.depthStencil.depthFunc   = renderer::DepthFunc::LessEqual;
    pso.topology = renderer::PrimitiveTopology::TriangleList;
    pso.colorFormat = Format::RGBA16_FLOAT;
    pso.depthFormat = renderer::kSceneDepthFormat;

    renderer::BlendState& state = pso.blendStates[0];
    state.blendEnable = true;
    state.blendOp = renderer::BlendOp::Add;
    state.blendOpAlpha = renderer::BlendOp::Add;
    switch (blend)
    {
    case ParticleBlendMode::Additive:
        state.srcBlend = BlendFactor::SrcAlpha;
        state.dstBlend = BlendFactor::One;
        state.srcBlendAlpha = BlendFactor::Zero;
        state.dstBlendAlpha = BlendFactor::One;
        pso.debugName = "ParticleAdditivePipeline";
        break;
    case ParticleBlendMode::Premultiplied:
        state.srcBlend = BlendFactor::One;
        state.dstBlend = BlendFactor::InvSrcAlpha;
        state.srcBlendAlpha = BlendFactor::One;
        state.dstBlendAlpha = BlendFactor::InvSrcAlpha;
        pso.debugName = "ParticlePremultipliedPipeline";
        break;
    case ParticleBlendMode::Multiply:
        state.srcBlend = BlendFactor::DstColor;
        state.dstBlend = BlendFactor::Zero;
        state.srcBlendAlpha = BlendFactor::Zero;
        state.dstBlendAlpha = BlendFactor::One;
        pso.debugName = "ParticleMultiplyPipeline";
        break;
    default:
        state.srcBlend = BlendFactor::SrcAlpha;
        state.dstBlend = BlendFactor::InvSrcAlpha;
        state.srcBlendAlpha = BlendFactor::One;
        state.dstBlendAlpha = BlendFactor::InvSrcAlpha;
        pso.debugName = "ParticleAlphaPipeline";
        break;
    }
    pipeline = device.CreatePipeline(pso);
    if (!pipeline.IsValid())
        program.failed = true;
    return pipeline;
}

void ParticleRenderer::Flush(const renderer::RGExecContext& execCtx)
{
    if (!execCtx.device || !execCtx.cmd)
        return;

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_vertices.empty())
        return;
    std::vector<ParticleVertex> vertices;
    std::vector<ParticleDrawBatch> batches;
    vertices.swap(m_vertices);
    batches.swap(m_batches);

    const uint32_t vertexCount = static_cast<uint32_t>(vertices.size());
    renderer::IDevice& device = *execCtx.device;
    renderer::ICommandList& cmd = *execCtx.cmd;
    const rendergraph::RGSceneInputs& scene = execCtx.sceneInputs;

    // One pass block per blend mode, then the block of every material in use.
    uint32_t constantBytes = static_cast<uint32_t>(kBlendModes) * AlignConstants(sizeof(ParticlePassConstants));
    std::vector<Material*> used;
    for (const ParticleDrawBatch& batch : batches)
    {
        const auto it = batch.material.empty() ? m_materials.end() : m_materials.find(batch.material);
        if (it == m_materials.end() || !it->second.loaded || std::find(used.begin(), used.end(), &it->second) != used.end())
            continue;
        it->second.constantsOffset = constantBytes;
        constantBytes += AlignConstants(it->second.constants.size());
        used.push_back(&it->second);
    }
    // Ohne Prepare (oder ohne Standard-Textur) nichts zeichnen statt ungebunden.
    if (!EnsureBuffers(device, vertexCount, constantBytes) || !m_gpu.whiteTexture.IsValid() ||
        !m_gpu.defaultTexture.IsValid() || !m_gpu.premultipliedDisc.IsValid())
        return;

    std::vector<uint8_t> constants(constantBytes, 0u);
    ParticlePassConstants pass{};
    pass.viewProjection = m_viewProjection;
    pass.depthParams = m_depthParams;
    pass.sceneFlags = (scene.depth.IsValid() ? kSceneDepth : 0u) | (scene.frameConstants ? kSceneFrame : 0u) |
                      (scene.shadowMap ? kSceneShadow : 0u) | (scene.lightTiles ? kSceneTiles : 0u) |
                      (scene.environment ? kSceneSky : 0u);
    for (uint32_t blend = 0u; blend < kBlendModes; ++blend)
    {
        pass.blendMode = blend;
        std::memcpy(constants.data() + blend * AlignConstants(sizeof(pass)), &pass, sizeof(pass));
    }
    for (const Material* material : used)
        if (!material->constants.empty())
            std::memcpy(constants.data() + material->constantsOffset, material->constants.data(), material->constants.size());

    device.UploadBufferData(m_gpu.vertexBuffer, vertices.data(),
                            static_cast<size_t>(vertexCount) * sizeof(ParticleVertex));
    device.UploadBufferData(m_gpu.constantsBuffer, constants.data(), constants.size());

    constexpr auto kFragment = renderer::ShaderStageMask::Fragment;
    PipelineHandle bound = PipelineHandle::Invalid();
    ParticleBlendMode boundBlend = ParticleBlendMode::Alpha;
    const Material* boundMaterial = nullptr;
    for (const ParticleDrawBatch& batch : batches)
    {
        if (batch.requiresTexture)
        {
            const auto texture = m_textures.find(batch.texture);
            if (texture == m_textures.end() || !texture->second.IsValid()) continue;
        }
        const auto it = batch.material.empty() ? m_materials.end() : m_materials.find(batch.material);
        Material* material = it != m_materials.end() && it->second.loaded ? &it->second : nullptr;
        // Without the frame block of the scene there is no light and no time for graphs.
        if (material && !scene.frameConstants && (material->custom || material->graph))
            material = nullptr;
        PipelineHandle pipeline = PipelineHandle::Invalid();
        if (material && material->custom)
            pipeline = ProgramPipeline(device, material->program, batch.blend);
        else
            pipeline = BuiltinPipeline(device, BuiltinProgram(batch.scene && scene.frameConstants, material != nullptr,
                                                              material && material->graph), batch.blend);
        if (!pipeline.IsValid())
        {
            // The plain look needs the least and is the last resort.
            material = nullptr;
            pipeline = BuiltinPipeline(device, BuiltinProgram(false, false, false), batch.blend);
            if (!pipeline.IsValid())
                continue;
        }
        if (!bound.IsValid())
        {
            if (m_gpu.repeatSampler == UINT32_MAX)
            {
                renderer::SamplerDesc repeat{};
                repeat.addressU = repeat.addressV = repeat.addressW = renderer::WrapMode::Repeat;
                repeat.minFilter = repeat.magFilter = repeat.mipFilter = renderer::FilterMode::Linear;
                repeat.maxAniso = 8u;
                m_gpu.repeatSampler = device.CreateSampler(repeat);
            }
            cmd.SetSampler(renderer::SamplerSlots::LinearWrap, m_gpu.repeatSampler, kFragment);
            cmd.SetSampler(renderer::SamplerSlots::LinearClamp, renderer::SamplerSlots::LinearClamp, kFragment);
            if (scene.depth.IsValid())
                cmd.SetShaderResource(kSceneDepthSlot, scene.depth, kFragment);
        }
        if (pipeline != bound || batch.blend != boundBlend)
        {
            cmd.SetPipeline(pipeline);
            const renderer::BufferBinding passCb{m_gpu.constantsBuffer,
                static_cast<uint32_t>(batch.blend) * AlignConstants(sizeof(pass)), static_cast<uint32_t>(sizeof(pass))};
            cmd.SetConstantBufferRange(renderer::CBSlots::PerPass, passCb,
                                       renderer::ShaderStageMask::Vertex | renderer::ShaderStageMask::Fragment);
            cmd.SetVertexBuffer(0u, m_gpu.vertexBuffer, 0u);
            bound = pipeline;
            boundBlend = batch.blend;
        }
        if (material && material != boundMaterial)
        {
            if (!material->constants.empty())
                cmd.SetConstantBufferRange(renderer::CBSlots::PerMaterial,
                    renderer::BufferBinding{m_gpu.constantsBuffer, material->constantsOffset,
                                            AlignConstants(material->constants.size())}, kFragment);
            for (const ParticleMaterialTexture& texture : material->textures)
                cmd.SetShaderResource(texture.slot, texture.texture.IsValid() ? texture.texture : m_gpu.whiteTexture, kFragment);
            boundMaterial = material;
        }
        cmd.SetShaderResource(renderer::TexSlots::PassSRV0, ResolveTexture(batch, material), kFragment);
        cmd.Draw(batch.vertexCount, 1u, batch.firstVertex, 0u);
    }
    // The next pass writes this depth again.
    if (bound.IsValid() && scene.depth.IsValid())
        cmd.SetShaderResource(kSceneDepthSlot, m_gpu.whiteTexture, kFragment);
}

void ParticleRenderer::DestroyProgram(renderer::IDevice& device, Program& program) noexcept
{
    for (const PipelineHandle pipeline : program.pipelines)
        if (pipeline.IsValid())
            device.DestroyPipeline(pipeline);
    if (program.fragmentShader.IsValid())
        device.DestroyShader(program.fragmentShader);
    program = {};
}

void ParticleRenderer::DestroyGpuResources(renderer::IDevice& device) noexcept
{
    m_gpu.vertexBuffers.Release(&device);
    m_gpu.constantsBuffers.Release(&device);
    for (Program& program : m_gpu.programs)
        DestroyProgram(device, program);
    for (auto& [path, material] : m_materials)
        DestroyProgram(device, material.program);
    m_materials.clear();
    if (m_gpu.vertexShader.IsValid())
        device.DestroyShader(m_gpu.vertexShader);
    for (const TextureHandle texture : {m_gpu.defaultTexture, m_gpu.premultipliedDisc, m_gpu.whiteTexture})
        if (texture.IsValid())
            device.DestroyTexture(texture);
    for (const auto& [path, texture] : m_textures)
    {
        if (texture.IsValid())
            device.DestroyTexture(texture);
    }
    m_textures.clear();
    m_images.clear();
    m_gpu = {};
}

void ParticleRenderer::OnDeviceShutdown() noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_device)
    {
        DestroyGpuResources(*m_device);
        m_device = nullptr;
    }
}

} // namespace engine::particles
