#include "addons/particles/ParticleRenderer.hpp"

#include "assets/AssetPipeline.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "platform/AssetFile.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"
#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <utility>

namespace engine::particles {
namespace {

// The outputs up to texCoord match the inputs of fragment shaders written for
// meshes (quad_unlit.ps.hlsl), the rest is KromParticleInput (krom_particle.hlsl).
constexpr const char* kParticleVsCommon = R"(
cbuffer ParticlePass : register(b3)
{
    float4x4 particleViewProjection;
    float4   particleDepthParams;
    uint     particleBlendMode;
    uint     particleSceneFlags;
    uint     particleFirstInstance;
    float    _particlePad;
};

#include "krom_platform.hlsl"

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
    float3 positionOS : TEXCOORD6;
};
)";

constexpr const char* kParticleVsHlsl = R"(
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
    output.positionOS = float3(input.texCoord.x - 0.5, 0.5 - input.texCoord.y, 0.0);
    return output;
}
)";

// Spheres and models: one mesh, an entry of particleInstances per particle.
constexpr const char* kParticleMeshVsHlsl = R"(
struct ParticleInstance
{
    float4 axisX, axisY, axisZ;
    float4 color;
    float4 particle;
    float4 uvRect;
    float4 nextUvRect;
    float4 blend;
};
KROM_BUFFER_SRV(StructuredBuffer<ParticleInstance>, particleInstances, 9);

struct VSIn
{
    VK_LOC(0) float3 position : POSITION;
    VK_LOC(1) float3 normal   : NORMAL;
    VK_LOC(4) float2 texCoord : TEXCOORD0;
    uint instance : SV_InstanceID;
};

VSOut main(VSIn input)
{
    const ParticleInstance it = particleInstances[particleFirstInstance + input.instance];
    const float3 p = input.position, n = input.normal;
    VSOut output;
    output.positionWS = it.axisX.xyz * p.x + it.axisY.xyz * p.y + it.axisZ.xyz * p.z +
                        float3(it.axisX.w, it.axisY.w, it.axisZ.w);
    output.positionCS = mul(particleViewProjection, float4(output.positionWS, 1.0));
    // The axes are scaled: dividing by the squared length keeps normals upright.
    output.normalWS = it.axisX.xyz * (n.x / max(dot(it.axisX.xyz, it.axisX.xyz), 1e-12)) +
                      it.axisY.xyz * (n.y / max(dot(it.axisY.xyz, it.axisY.xyz), 1e-12)) +
                      it.axisZ.xyz * (n.z / max(dot(it.axisZ.xyz, it.axisZ.xyz), 1e-12));
    const float length2 = dot(output.normalWS, output.normalWS);
    output.normalWS = length2 > 0.0 ? output.normalWS * rsqrt(length2) : float3(0.0, 1.0, 0.0);
    output.texCoord = input.texCoord;
    output.imageUV = lerp(it.uvRect.xy, it.uvRect.zw, input.texCoord);
    output.color = it.color;
    output.particle = it.particle;
    output.nextImage = float3(lerp(it.nextUvRect.xy, it.nextUvRect.zw, input.texCoord), it.blend.x);
    output.positionOS = p;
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
    uint32_t   firstInstance = 0u;   // in the instance buffer, spheres and models only
    float      pad = 0.f;
};
static_assert(sizeof(ParticlePassConstants) == 96u);

// KROM_PARTICLE_SCENE_* in shaders/krom_particle.hlsl.
constexpr uint32_t kSceneDepth = 1u;
constexpr uint32_t kSceneFrame = 2u;
constexpr uint32_t kSceneShadow = 4u;
constexpr uint32_t kSceneTiles = 8u;
constexpr uint32_t kSceneSky = 16u;
constexpr uint32_t kSceneSpecular = 32u;
// tParticleSceneDepth; the slot belongs to surfaces (far shadow), not to particles.
constexpr uint32_t kSceneDepthSlot = renderer::TexSlots::Feature2DBase + 2u;

// Built-in variants of shaders/particle.ps.hlsl: scene + 2 * (material + graph),
// 6 and 7: scene and lit material, without and with graph.
constexpr size_t BuiltinProgram(bool scene, bool material, bool graph, bool surface = false) noexcept
{
    if (scene && material && surface)
        return graph ? 7u : 6u;
    return (scene ? 1u : 0u) + 2u * (material ? (graph ? 2u : 1u) : 0u);
}

[[nodiscard]] assets::ShaderAsset MakeBuiltinFragmentShader(size_t program)
{
    assets::ShaderAsset shader{};
    shader.debugName = "ParticlePS" + std::to_string(program);
    shader.stage = assets::ShaderStage::Fragment;
    shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    shader.entryPoint = "main";
    const bool surface = program >= 6u;
    if (program % 2u != 0u || surface)
        shader.sourceCode += "#define KROM_PARTICLE_SCENE 1\n";
    if (program >= 2u)
        shader.sourceCode += "#define KROM_PARTICLE_MATERIAL 1\n";
    if (program == 4u || program == 5u || program == 7u)
        shader.sourceCode += "#define KROM_MATERIAL_GRAPH 1\n";
    if (surface)
        shader.sourceCode += "#define KROM_PARTICLE_SURFACE 1\n";
    shader.sourceCode += "#include \"particle.ps.hlsl\"\n";
    return shader;
}

[[nodiscard]] assets::ShaderAsset MakeVertexShader(bool mesh)
{
    assets::ShaderAsset shader{};
    shader.debugName = mesh ? "ParticleMeshVS" : "ParticleVS";
    shader.stage = assets::ShaderStage::Vertex;
    shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    shader.entryPoint = "main";
    shader.sourceCode = std::string(kParticleVsCommon) + (mesh ? kParticleMeshVsHlsl : kParticleVsHlsl);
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
    for (const bool mesh : {false, true})
        if (!renderer::ShaderCompiler::CompileForTarget(MakeVertexShader(mesh), target, compiled, error))
            return false;
    for (size_t program = 0u; program < 8u; ++program)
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
        out.textures.push_back({renderer::TexSlots::Normal, Texture(asset->PbrNormalPath(), Role::NormalMap)});
        out.textures.push_back({renderer::TexSlots::ORM, Texture(asset->PbrOrmPath(), Role::LinearData)});
        out.textures.push_back({renderer::TexSlots::BRDFLUT, Texture(asset->occlusionTexture.path, Role::LinearData)});   // tOcclusion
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

    const assets::MeshAsset* Model(const std::string& path) override
    {
        if (!m_pipeline || path.empty())
            return nullptr;
        const size_t hash = path.rfind('#');
        const std::string file = m_pipeline->ToAssetRelative(PathFromUtf8(path.substr(0u, hash)));
        if (hash == std::string::npos && !m_pipeline->HasMeshImporterFor(file))
        {
            const auto [entry, inserted] = m_meshes.try_emplace(file, MeshHandle::Invalid());
            if (inserted)
                entry->second = m_pipeline->LoadMesh(file);
            const assets::MeshAsset* mesh = m_registry.meshes.Get(entry->second);
            return mesh && mesh->state == assets::AssetState::Loaded ? mesh : nullptr;
        }
        // The same key as in scenes, so a model used there is not read again and
        // a changed file shows here too.
        const std::string key = file + (hash == std::string::npos ? std::string("#mesh/0") : path.substr(hash));
        if (const assets::MeshAsset* mesh = m_registry.meshes.Get(m_registry.FindMeshByPath(key)))
            return mesh;
        const auto [entry, inserted] = m_models.try_emplace(key);
        if (inserted)
        {
            constexpr std::string_view prefix = "#mesh/";
            const std::string_view fragment = std::string_view(key).substr(file.size());
            size_t index = 0u;
            const char* end = fragment.data() + fragment.size();
            if (fragment.starts_with(prefix))
                if (const auto parsed = std::from_chars(fragment.data() + prefix.size(), end, index);
                    parsed.ec == std::errc{} && parsed.ptr == end)
                    if (assets::ImportedAssetBundle bundle = m_pipeline->ImportBundle(file); bundle.Ok() && index < bundle.meshes.size())
                        entry->second = std::make_unique<assets::MeshAsset>(std::move(bundle.meshes[index]));
        }
        return entry->second.get();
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
            const auto written = platform::AssetTime(PathFromUtf8(shader->resolvedPath), failed);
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
    std::unordered_map<std::string, MeshHandle> m_meshes;                          // .kmesh and .mesh
    std::unordered_map<std::string, std::unique_ptr<assets::MeshAsset>> m_models;   // read here, null = failed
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

std::optional<float> ParticleRenderer::TextureAspect(const std::string& path) const
{
    if (path.empty())
        return 1.f;
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_images.find(path);
    if (it == m_images.end())
        return std::nullopt;
    // Without an image the renderer leaves the size alone; the grid may widen it here.
    const ParticleImage& image = it->second;
    return image.width > 0u && image.height > 0u ? float(image.width) / float(image.height) : 1.f;
}

std::optional<float> ParticleRenderer::ModelRadius(const std::string& path) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_models.find(path);
    return it != m_models.end() ? std::optional<float>(it->second.radius) : std::nullopt;
}

std::string ParticleRenderer::MaterialError(const std::string& path) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_materials.find(path);
    if (it != m_materials.end())
        return it->second.error;
    const auto model = m_models.find(path);
    return model != m_models.end() && model->second.indexCount == 0u ? "cannot load the model" : std::string{};
}

std::optional<bool> ParticleRenderer::MaterialLit(const std::string& path) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_materials.find(path);
    if (it == m_materials.end() || !it->second.loaded || !it->second.error.empty())
        return std::nullopt;
    return it->second.lit;
}

std::vector<ParticleMaterialValue> ParticleRenderer::MaterialValues(const std::string& path) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_materials.find(path);
    return it != m_materials.end() && it->second.loaded && it->second.custom ? it->second.values
                                                                             : std::vector<ParticleMaterialValue>{};
}

void ParticleRenderer::SetCamera(const math::Mat4& viewProjection, const math::Mat4& view,
                                 const math::Mat4& projection) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_depthParams = {projection.m[2][2], projection.m[3][2], projection.m[2][3], projection.m[3][3]};
    m_viewProjection = viewProjection;
    // Zeilen der View-Rotation = Kamera-Achsen im Weltraum (m[Spalte][Zeile]).
    m_camera.right = math::Vec3{view.m[0][0], view.m[1][0], view.m[2][0]}.Normalized();
    m_camera.up    = math::Vec3{view.m[0][1], view.m[1][1], view.m[2][1]}.Normalized();
    const math::Vec3 back = math::Vec3::Cross(m_camera.right, m_camera.up);
    m_camera.eye = m_camera.right * -view.m[3][0] - m_camera.up * view.m[3][1] - back * view.m[3][2];
    m_camera.perspective = projection.m[2][3] != 0.f;
}

namespace {

// Part of the texture a particle shows, clipped to the texture.
struct ImageRect
{
    math::Vec4 uv, nextUv;
    float blend = 0.f;
    float rightFraction = 1.f, bottomFraction = 1.f;   // what is left of the frame
    bool custom = false;                               // from a pixel rectangle
};

math::Vec4 ParticleData(const ParticleBillboard& b) noexcept
{
    return {b.age, b.random, b.softDistance, b.lit ? 1.f : b.material ? 2.f : 0.f};
}

bool ResolveImageRect(const ParticleBillboard& b, uint32_t textureWidth, uint32_t textureHeight,
                      const ParticleFrame* rectangle, ImageRect& out)
{
    out.uv = b.uvRect;
    out.nextUv = b.nextUvRect;
    out.blend = std::clamp(b.frameBlend, 0.f, 1.f);
    const ParticleFrame* next = nullptr;
    if (!rectangle && b.look && !b.look->frames.empty())
    {
        if (b.frame >= b.look->frames.size()) return false;
        rectangle = &b.look->frames[b.frame];
        if (out.blend > 0.f && b.nextFrame < b.look->frames.size())
            next = &b.look->frames[b.nextFrame];
    }
    if (rectangle)
    {
        out.custom = true;
        const auto& frame = *rectangle;
        if (!frame.IsValid() || frame.x >= textureWidth || frame.y >= textureHeight) return false;
        const uint32_t clippedWidth = std::min(frame.width, textureWidth - frame.x);
        const uint32_t clippedHeight = std::min(frame.height, textureHeight - frame.y);
        out.rightFraction = float(clippedWidth) / float(frame.width);
        out.bottomFraction = float(clippedHeight) / float(frame.height);
        out.uv = {float(double(frame.x) / textureWidth), float(double(frame.y) / textureHeight),
            float((double(frame.x) + clippedWidth) / textureWidth),
            float((double(frame.y) + clippedHeight) / textureHeight)};
        // Only between whole rectangles; a clipped one switches as without blending.
        if (next && next->IsValid() && out.rightFraction == 1.f && out.bottomFraction == 1.f &&
            uint64_t(next->x) + next->width <= textureWidth && uint64_t(next->y) + next->height <= textureHeight)
            out.nextUv = {float(double(next->x) / textureWidth), float(double(next->y) / textureHeight),
                float((double(next->x) + next->width) / textureWidth),
                float((double(next->y) + next->height) / textureHeight)};
        else
            out.blend = 0.f;
    }
    return true;
}

} // namespace

void ParticleImageAxes(const ParticleBillboard& b, const ParticleCamera& camera, math::Vec3& right, math::Vec3& up)
{
    right = camera.right;
    up = camera.up;
    if (b.alignment == ParticleAlignment::Flat)
    {
        right = {1.f, 0.f, 0.f};
        up = {0.f, 0.f, -1.f};
        return;
    }
    if (b.alignment == ParticleAlignment::Upright)
    {
        math::Vec3 side{camera.right.x, 0.f, camera.right.z};
        if (side.Length() < 1e-3f)   // camera lies on its side
            side = math::Vec3::Cross({0.f, 1.f, 0.f}, math::Vec3::Cross(camera.right, camera.up));
        if (side.Length() < 1e-3f)
            return;
        right = side.Normalized();
        up = {0.f, 1.f, 0.f};
        return;
    }
    // Along the flight as the eye sees it at this place. The camera plane would be
    // the same for all particles and turn those beside the middle of the picture.
    const math::Vec3 flight = b.alignment == ParticleAlignment::Flight ? b.flight : b.stretch;
    if (flight == math::Vec3{})
        return;
    math::Vec3 back = math::Vec3::Cross(camera.right, camera.up);
    if (camera.perspective)
        if (const math::Vec3 toEye = camera.eye - b.position; toEye.Length() > 1e-4f)
            back = toEye.Normalized();
    const math::Vec3 across = flight - back * math::Vec3::Dot(flight, back);
    const float length = across.Length();
    if (!std::isfinite(length) || length <= 1e-6f)
        return;
    up = across * (1.f / length);
    right = math::Vec3::Cross(up, back).Normalized();
}

bool BuildParticleQuad(const ParticleBillboard& b, uint32_t textureWidth, uint32_t textureHeight,
    const math::Vec3& right, const math::Vec3& up, std::array<ParticleVertex, 6>& vertices, const ParticleFrame* rectangle)
{
    ImageRect image;
    if (!ResolveImageRect(b, textureWidth, textureHeight, rectangle, image))
        return false;
    math::Vec2 size = b.size;
    const math::Vec4 uv = image.uv, nextUv = image.nextUv;
    const float blend = image.blend, rightFraction = image.rightFraction, bottomFraction = image.bottomFraction;
    if (!image.custom && b.gridAspect && b.look && textureWidth > 0u && textureHeight > 0u)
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
    const math::Vec4 data = ParticleData(b);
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

bool BuildParticleInstance(const ParticleBillboard& b, uint32_t textureWidth, uint32_t textureHeight,
                           ParticleInstance& instance)
{
    ImageRect image;
    if (!ResolveImageRect(b, textureWidth, textureHeight, nullptr, image))
        return false;
    const float stretch = b.stretch.Length();
    const auto axis = [&](const math::Vec3& direction, float scale, float position) {
        const math::Vec3 v = b.orientation.Rotate(direction) * scale;
        return math::Vec4{v.x, v.y, v.z, position};
    };
    instance.axisX = axis({1.f, 0.f, 0.f}, b.size.x, b.position.x);
    instance.axisY = axis({0.f, 1.f, 0.f}, b.size.y, b.position.y);
    instance.axisZ = axis({0.f, 0.f, 1.f}, b.size.x + (std::isfinite(stretch) ? stretch : 0.f), b.position.z);
    instance.color = b.color;
    instance.particle = ParticleData(b);
    instance.uvRect = image.uv;
    instance.nextUvRect = image.nextUv;
    instance.blend = {image.blend, 0.f, 0.f, 0.f};
    return true;
}

ParticleMeshData MakeParticleSphere()
{
    constexpr uint32_t kSlices = 48u, kStacks = 32u;
    ParticleMeshData mesh;
    for (uint32_t y = 0u; y <= kStacks; ++y)
        for (uint32_t x = 0u; x <= kSlices; ++x)
        {
            const float u = float(x) / float(kSlices), v = float(y) / float(kStacks);
            const float around = u * math::TWO_PI, down = v * math::PI;
            // Seen from outside the image runs left to right, its middle faces -Z.
            const math::Vec3 n{std::sin(down) * std::sin(around), std::cos(down), std::sin(down) * std::cos(around)};
            mesh.vertices.push_back({n * 0.5f, n, u, v});
        }
    for (uint32_t y = 0u; y < kStacks; ++y)
        for (uint32_t x = 0u; x < kSlices; ++x)
        {
            const uint32_t a = y * (kSlices + 1u) + x, c = a + kSlices + 1u;
            if (y > 0u)
                mesh.indices.insert(mesh.indices.end(), {a, c, a + 1u});
            if (y + 1u < kStacks)
                mesh.indices.insert(mesh.indices.end(), {a + 1u, c, c + 1u});
        }
    return mesh;
}

ParticleMeshData MakeParticleMesh(const assets::MeshAsset& source)
{
    ParticleMeshData mesh;
    for (const assets::SubMeshData& sub : source.submeshes)
    {
        const size_t count = sub.positions.size() / 3u;
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        if (count == 0u || std::any_of(sub.indices.begin(), sub.indices.end(), [&](uint32_t i) { return i >= count; }))
            continue;
        for (size_t i = 0u; i < count; ++i)
        {
            ParticleMeshVertex vertex{{sub.positions[i * 3u], sub.positions[i * 3u + 1u], sub.positions[i * 3u + 2u]}};
            if (sub.normals.size() >= (i + 1u) * 3u)
                vertex.normal = {sub.normals[i * 3u], sub.normals[i * 3u + 1u], sub.normals[i * 3u + 2u]};
            if (sub.uvs.size() >= (i + 1u) * 2u)
            {
                vertex.u = sub.uvs[i * 2u];
                vertex.v = sub.uvs[i * 2u + 1u];
            }
            mesh.vertices.push_back(vertex);
        }
        for (size_t i = 0u; i + 2u < sub.indices.size(); i += 3u)
            for (size_t k = 0u; k < 3u; ++k)
                mesh.indices.push_back(base + sub.indices[i + k]);
    }
    if (mesh.indices.empty())
        mesh.vertices.clear();
    return mesh;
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
        const bool geometry = b.mode != ParticleRenderMode::Image;
        const std::string_view model = b.mode == ParticleRenderMode::Model && b.model ? std::string_view(*b.model) : std::string_view{};
        if (b.mode == ParticleRenderMode::Model && model.empty())
            continue;   // nothing chosen yet
        std::array<ParticleVertex, 6> quad;
        ParticleInstance instance;
        math::Vec3 right, up;
        if (!geometry)
            ParticleImageAxes(b, m_camera, right, up);
        if (geometry ? !BuildParticleInstance(b, width, height, instance)
                     : !BuildParticleQuad(b, width, height, right, up, quad))
            continue;
        // Seen from below a lying image is lit from below.
        if (!geometry && b.alignment == ParticleAlignment::Flat && m_camera.perspective && m_camera.eye.y < b.position.y)
            for (ParticleVertex& vertex : quad)
                vertex.normal.y = -vertex.normal.y;
        const bool requiresTexture = b.look && !b.look->frames.empty() && !texture.empty();
        const ParticleBlendMode blend = additive ? ParticleBlendMode::Additive
            : b.blendMode == ParticleBlendMode::Additive ? ParticleBlendMode::Alpha : b.blendMode;
        const bool scene = b.lit || b.softDistance > 0.f;
        const std::string_view material = b.material ? std::string_view(*b.material) : std::string_view{};
        const bool sameValues = !m_batches.empty() && (b.materialValues ? m_batches.back().materialValues == *b.materialValues
                                                                        : m_batches.back().materialValues.empty());
        if (!sameValues || m_batches.back().blend != blend || m_batches.back().texture != texture ||
            m_batches.back().requiresTexture != requiresTexture || m_batches.back().scene != scene ||
            m_batches.back().material != material ||
            m_batches.back().mode != b.mode || m_batches.back().model != model)
        {
            ParticleDrawBatch batch{};
            batch.blend = blend;
            batch.scene = scene;
            batch.material = std::string(material);
            if (b.materialValues)
                batch.materialValues = *b.materialValues;
            batch.requiresTexture = requiresTexture;
            batch.texture = std::string(texture);
            batch.firstVertex = static_cast<uint32_t>(m_vertices.size());
            batch.mode = b.mode;
            batch.model = std::string(model);
            batch.firstInstance = static_cast<uint32_t>(m_instances.size());
            m_batches.push_back(std::move(batch));
        }

        if (geometry)
        {
            m_instances.push_back(instance);
            ++m_batches.back().instanceCount;
            continue;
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
    m_instances.clear();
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
    m_instances.clear();
    m_batches.clear();
}

uint32_t ParticleRenderer::PendingParticleCount() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return static_cast<uint32_t>(m_vertices.size() / 6u + m_instances.size());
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
        if (batch.mode == ParticleRenderMode::Model)
            PrepareModel(device, batch.model);
    }
}

void ParticleRenderer::PrepareModel(renderer::IDevice& device, const std::string& path)
{
    if (path == kParticleSphereModel)
    {
        if (const auto [ball, added] = m_models.try_emplace(path); added)
            UploadMesh(device, MakeParticleSphere(), "ParticleSphere", ball->second);
        return;
    }
    const assets::MeshAsset* source = m_materialSource ? m_materialSource->Model(path) : nullptr;
    const auto [entry, inserted] = m_models.try_emplace(path);
    Mesh& mesh = entry->second;
    const uint64_t revision = source ? source->geometryRevision : 0u;
    if (!inserted && mesh.source == source && mesh.revision == revision)
        return;
    DestroyMesh(device, mesh);
    if (source)
        UploadMesh(device, MakeParticleMesh(*source), "ParticleModel", mesh);
    mesh.source = source;
    mesh.revision = revision;
    if (mesh.indexCount == 0u)
        Debug::LogWarning("Particles: cannot load model '%s'", path.c_str());
}

void ParticleRenderer::UploadMesh(renderer::IDevice& device, const ParticleMeshData& data, const char* name, Mesh& mesh)
{
    if (data.indices.empty())
        return;
    renderer::BufferDesc desc{};
    desc.byteSize = data.vertices.size() * sizeof(ParticleMeshVertex);
    desc.stride = sizeof(ParticleMeshVertex);
    desc.type = renderer::BufferType::Vertex;
    desc.usage = renderer::ResourceUsage::VertexBuffer | renderer::ResourceUsage::CopyDest;
    desc.access = renderer::MemoryAccess::GpuOnly;
    desc.initialState = renderer::ResourceState::VertexBuffer;
    desc.debugName = name;
    mesh.vertices = device.CreateBuffer(desc);
    desc.byteSize = data.indices.size() * sizeof(uint32_t);
    desc.stride = sizeof(uint32_t);
    desc.type = renderer::BufferType::Index;
    desc.usage = renderer::ResourceUsage::IndexBuffer | renderer::ResourceUsage::CopyDest;
    desc.initialState = renderer::ResourceState::IndexBuffer;
    mesh.indices = device.CreateBuffer(desc);
    if (!mesh.vertices.IsValid() || !mesh.indices.IsValid() ||
        !device.UploadBufferData(mesh.vertices, data.vertices.data(), data.vertices.size() * sizeof(ParticleMeshVertex)) ||
        !device.UploadBufferData(mesh.indices, data.indices.data(), data.indices.size() * sizeof(uint32_t)))
    {
        DestroyMesh(device, mesh);
        return;
    }
    mesh.indexCount = static_cast<uint32_t>(data.indices.size());
    float farthest = 0.f;
    for (const ParticleMeshVertex& vertex : data.vertices)
        farthest = std::max(farthest, vertex.position.LengthSq());
    mesh.radius = std::sqrt(farthest);
}

void ParticleRenderer::DestroyMesh(renderer::IDevice& device, Mesh& mesh) noexcept
{
    if (mesh.vertices.IsValid())
        device.DestroyBuffer(mesh.vertices);
    if (mesh.indices.IsValid())
        device.DestroyBuffer(mesh.indices);
    mesh = {};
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
        material.lit = data.lit;
        material.doubleSided = data.doubleSided;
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
            material.lit = material.bindings.contains("tIBLIrradiance");   // only there if the shader uses the light
            material.constants = PackParticleMaterialConstants(*data.asset, material.layout);
            material.values = CollectParticleMaterialValues(*data.asset, material.layout);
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
    else if (batch.mode != ParticleRenderMode::Image || (material && material->ownImage))   // no soft disc on a surface
        return m_gpu.whiteTexture;
    return batch.blend == ParticleBlendMode::Premultiplied ? m_gpu.premultipliedDisc : m_gpu.defaultTexture;
}

bool ParticleRenderer::EnsureBuffers(renderer::IDevice& device, uint32_t requiredVertices, uint32_t requiredInstances,
                                     uint32_t constantBytes)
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
    if (requiredInstances > 0u)
    {
        renderer::BufferDesc instances{};
        instances.byteSize = static_cast<uint64_t>(std::bit_ceil(std::max(requiredInstances, 64u))) * sizeof(ParticleInstance);
        instances.stride = sizeof(ParticleInstance);
        instances.type = renderer::BufferType::Structured;
        instances.usage = renderer::ResourceUsage::ShaderResource;
        instances.access = renderer::MemoryAccess::CpuWrite;
        instances.initialState = renderer::ResourceState::ShaderRead;
        instances.debugName = "ParticleInstances";
        m_gpu.instanceBuffer = m_gpu.instanceBuffers.Next(device, instances);
    }
    return m_gpu.vertexBuffer.IsValid() && m_gpu.constantsBuffer.IsValid() &&
           (requiredInstances == 0u || m_gpu.instanceBuffer.IsValid());
}

bool ParticleRenderer::EnsureVertexShader(renderer::IDevice& device, bool mesh)
{
    ShaderHandle& shader = mesh ? m_gpu.meshVertexShader : m_gpu.vertexShader;
    bool& failed = mesh ? m_gpu.meshVertexShaderFailed : m_gpu.vertexShaderFailed;
    if (!shader.IsValid() && !failed)
    {
        assets::CompiledShaderArtifact compiled{};
        std::string error;
        shader = CreateParticleShader(device, MakeVertexShader(mesh), compiled, error);
        // Nicht jeden Frame neu versuchen (und neu loggen).
        failed = !shader.IsValid();
        if (failed)
            Debug::LogError("Particles: failed to compile the vertex shader: %s", error.c_str());
    }
    return shader.IsValid();
}

PipelineHandle ParticleRenderer::BuiltinPipeline(renderer::IDevice& device, size_t index, ParticleBlendMode blend,
                                                 Geometry geometry)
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
    return ProgramPipeline(device, program, blend, geometry);
}

PipelineHandle ParticleRenderer::ProgramPipeline(renderer::IDevice& device, Program& program, ParticleBlendMode blend,
                                                 Geometry geometry)
{
    const bool mesh = geometry != Geometry::Quads;
    PipelineHandle& pipeline = program.pipelines[static_cast<size_t>(blend) + kBlendModes * static_cast<size_t>(geometry)];
    if (pipeline.IsValid())
        return pipeline;
    if (program.failed || !program.fragmentShader.IsValid() || !EnsureVertexShader(device, mesh))
        return PipelineHandle::Invalid();

    using renderer::BlendFactor;
    using renderer::VertexSemantic;
    using renderer::Format;
    renderer::PipelineDesc pso{};
    pso.shaderStages.push_back(renderer::ShaderStageDesc{mesh ? m_gpu.meshVertexShader : m_gpu.vertexShader, renderer::ShaderStageMask::Vertex, "main"});
    pso.shaderStages.push_back(renderer::ShaderStageDesc{program.fragmentShader, renderer::ShaderStageMask::Fragment, "main"});
    pso.vertexLayout.bindings.push_back(renderer::VertexBinding{0u, static_cast<uint32_t>(mesh ? sizeof(ParticleMeshVertex) : sizeof(ParticleVertex)), renderer::VertexInputRate::PerVertex});
    const auto attribute = [&](VertexSemantic semantic, Format format, size_t offset) {
        pso.vertexLayout.attributes.push_back(renderer::VertexAttribute{semantic, format, 0u, static_cast<uint32_t>(offset)});
    };
    if (mesh)
    {
        attribute(VertexSemantic::Position, Format::RGB32_FLOAT, offsetof(ParticleMeshVertex, position));
        attribute(VertexSemantic::Normal, Format::RGB32_FLOAT, offsetof(ParticleMeshVertex, normal));
        attribute(VertexSemantic::TexCoord0, Format::RG32_FLOAT, offsetof(ParticleMeshVertex, u));
    }
    else
    {
        attribute(VertexSemantic::Position, Format::RGB32_FLOAT, offsetof(ParticleVertex, position));
        attribute(VertexSemantic::Normal, Format::RGB32_FLOAT, offsetof(ParticleVertex, normal));
        attribute(VertexSemantic::Tangent, Format::RGBA32_FLOAT, offsetof(ParticleVertex, particle));
        attribute(VertexSemantic::Bitangent, Format::RGB32_FLOAT, offsetof(ParticleVertex, nextU));   // three free floats
        attribute(VertexSemantic::TexCoord0, Format::RG32_FLOAT, offsetof(ParticleVertex, u));
        attribute(VertexSemantic::TexCoord1, Format::RG32_FLOAT, offsetof(ParticleVertex, texU));
        attribute(VertexSemantic::Color0, Format::RGBA32_FLOAT, offsetof(ParticleVertex, color));
    }
    pso.rasterizer.cullMode = geometry == Geometry::Outside ? renderer::CullMode::Back
                            : geometry == Geometry::Inside ? renderer::CullMode::Front : renderer::CullMode::None;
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
    if (m_batches.empty())
        return;
    std::vector<ParticleVertex> vertices;
    std::vector<ParticleInstance> instances;
    instances.swap(m_instances);
    std::vector<ParticleDrawBatch> batches;
    vertices.swap(m_vertices);
    batches.swap(m_batches);

    const uint32_t vertexCount = static_cast<uint32_t>(vertices.size());
    renderer::IDevice& device = *execCtx.device;
    renderer::ICommandList& cmd = *execCtx.cmd;
    const rendergraph::RGSceneInputs& scene = execCtx.sceneInputs;

    // One pass block per blend mode, then the block of every material in use, one
    // per set of numbers the emitters give it.
    uint32_t constantBytes = static_cast<uint32_t>(kBlendModes) * AlignConstants(sizeof(ParticlePassConstants));
    struct MaterialBlock
    {
        const Material* material;
        const std::vector<ParticleMaterialValue>* values;
        uint32_t offset;
    };
    std::vector<MaterialBlock> blocks;
    std::vector<size_t> blockOfBatch(batches.size(), SIZE_MAX);
    for (size_t i = 0u; i < batches.size(); ++i)
    {
        const ParticleDrawBatch& batch = batches[i];
        const auto it = batch.material.empty() ? m_materials.end() : m_materials.find(batch.material);
        if (it == m_materials.end() || !it->second.loaded)
            continue;
        const auto block = std::find_if(blocks.begin(), blocks.end(), [&](const MaterialBlock& known) {
            return known.material == &it->second && *known.values == batch.materialValues;
        });
        blockOfBatch[i] = static_cast<size_t>(block - blocks.begin());
        if (block != blocks.end())
            continue;
        blocks.push_back({&it->second, &batch.materialValues, constantBytes});
        constantBytes += AlignConstants(it->second.constants.size());
    }
    // What the batches draw. Meshes carry their place in the instance buffer in a pass
    // block of their own: the first instance of a draw call counts differently on
    // DirectX and Vulkan.
    struct DrawItem
    {
        const ParticleDrawBatch* batch;
        const Mesh* mesh;
        Geometry geometry;
        uint32_t firstInstance, instanceCount, passOffset;
    };
    std::vector<DrawItem> draws;
    for (const ParticleDrawBatch& batch : batches)
    {
        if (batch.mode == ParticleRenderMode::Image)
        {
            draws.push_back({&batch, nullptr, Geometry::Quads, 0u, 1u,
                             static_cast<uint32_t>(batch.blend) * AlignConstants(sizeof(ParticlePassConstants))});
            continue;
        }
        const auto model = m_models.find(batch.model);
        const Mesh* mesh = model != m_models.end() ? &model->second : nullptr;
        if (!mesh || mesh->indexCount == 0u)
            continue;
        const auto it = batch.material.empty() ? m_materials.end() : m_materials.find(batch.material);
        const bool bothSides = it != m_materials.end() && it->second.loaded && it->second.doubleSided;
        const auto add = [&](Geometry geometry, uint32_t first, uint32_t count) {
            draws.push_back({&batch, mesh, geometry, batch.firstInstance + first, count, constantBytes});
            constantBytes += AlignConstants(sizeof(ParticlePassConstants));
        };
        if (!bothSides)
            add(Geometry::Outside, 0u, batch.instanceCount);
        else if (!IsParticleBlendSorted(batch.blend))
            add(Geometry::BothSides, 0u, batch.instanceCount);
        else   // from back to front: particle by particle, its inside first
            for (uint32_t i = 0u; i < batch.instanceCount; ++i)
            {
                add(Geometry::Inside, i, 1u);
                add(Geometry::Outside, i, 1u);
            }
    }
    if (draws.empty())
        return;
    // Ohne Prepare (oder ohne Standard-Textur) nichts zeichnen statt ungebunden.
    if (!EnsureBuffers(device, vertexCount, static_cast<uint32_t>(instances.size()), constantBytes) || !m_gpu.whiteTexture.IsValid() ||
        !m_gpu.defaultTexture.IsValid() || !m_gpu.premultipliedDisc.IsValid())
        return;

    std::vector<uint8_t> constants(constantBytes, 0u);
    ParticlePassConstants pass{};
    pass.viewProjection = m_viewProjection;
    pass.depthParams = m_depthParams;
    pass.sceneFlags = (scene.depth.IsValid() ? kSceneDepth : 0u) | (scene.frameConstants ? kSceneFrame : 0u) |
                      (scene.shadowMap ? kSceneShadow : 0u) | (scene.lightTiles ? kSceneTiles : 0u) |
                      (scene.environment ? kSceneSky : 0u) | (scene.environmentSpecular.IsValid() ? kSceneSpecular : 0u);
    for (uint32_t blend = 0u; blend < kBlendModes; ++blend)
    {
        pass.blendMode = blend;
        std::memcpy(constants.data() + blend * AlignConstants(sizeof(pass)), &pass, sizeof(pass));
    }
    for (const DrawItem& draw : draws)
        if (draw.mesh)
        {
            pass.blendMode = static_cast<uint32_t>(draw.batch->blend);
            pass.firstInstance = draw.firstInstance;
            std::memcpy(constants.data() + draw.passOffset, &pass, sizeof(pass));
        }
    for (const MaterialBlock& block : blocks)
        if (const auto& source = block.material->constants; !source.empty())
        {
            const std::span target(constants.data() + block.offset, source.size());
            std::memcpy(target.data(), source.data(), source.size());
            if (block.material->custom)
                SetParticleMaterialValues(target, block.material->layout, *block.values);
        }

    if (vertexCount > 0u)
        device.UploadBufferData(m_gpu.vertexBuffer, vertices.data(),
                                static_cast<size_t>(vertexCount) * sizeof(ParticleVertex));
    if (!instances.empty())
        device.UploadBufferData(m_gpu.instanceBuffer, instances.data(), instances.size() * sizeof(ParticleInstance));
    device.UploadBufferData(m_gpu.constantsBuffer, constants.data(), constants.size());

    constexpr auto kFragment = renderer::ShaderStageMask::Fragment;
    PipelineHandle bound = PipelineHandle::Invalid();
    uint32_t boundPass = UINT32_MAX;
    const Mesh* boundMesh = nullptr;
    size_t boundBlock = SIZE_MAX;
    for (const DrawItem& draw : draws)
    {
        const ParticleDrawBatch& batch = *draw.batch;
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
            pipeline = ProgramPipeline(device, material->program, batch.blend, draw.geometry);
        else
        {
            const bool lit = material && material->lit;
            pipeline = BuiltinPipeline(device, BuiltinProgram((batch.scene || lit) && scene.frameConstants, material != nullptr,
                                                              material && material->graph, lit),
                                       batch.blend, draw.geometry);
        }
        if (!pipeline.IsValid())
        {
            // The plain look needs the least and is the last resort.
            material = nullptr;
            pipeline = BuiltinPipeline(device, BuiltinProgram(false, false, false), batch.blend, draw.geometry);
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
        if (pipeline != bound || draw.passOffset != boundPass || draw.mesh != boundMesh)
        {
            cmd.SetPipeline(pipeline);
            const renderer::BufferBinding passCb{m_gpu.constantsBuffer, draw.passOffset, static_cast<uint32_t>(sizeof(pass))};
            cmd.SetConstantBufferRange(renderer::CBSlots::PerPass, passCb,
                                       renderer::ShaderStageMask::Vertex | renderer::ShaderStageMask::Fragment);
            cmd.SetVertexBuffer(0u, draw.mesh ? draw.mesh->vertices : m_gpu.vertexBuffer, 0u);
            if (draw.mesh)
            {
                cmd.SetIndexBuffer(draw.mesh->indices, true, 0u);
                cmd.SetShaderResource(renderer::BufSRVSlots::ObjectConstants, m_gpu.instanceBuffer, renderer::ShaderStageMask::Vertex);
            }
            bound = pipeline;
            boundPass = draw.passOffset;
            boundMesh = draw.mesh;
        }
        const size_t block = blockOfBatch[static_cast<size_t>(draw.batch - batches.data())];
        if (material && block != boundBlock)
        {
            if (!material->constants.empty())
                cmd.SetConstantBufferRange(renderer::CBSlots::PerMaterial,
                    renderer::BufferBinding{m_gpu.constantsBuffer, blocks[block].offset,
                                            AlignConstants(material->constants.size())}, kFragment);
            // For KROM_PARTICLE_SURFACE; a custom shader may have its own texture there.
            if (scene.environmentSpecular.IsValid())
                cmd.SetShaderResource(renderer::TexSlots::IBLPrefiltered, scene.environmentSpecular, kFragment);
            for (const ParticleMaterialTexture& texture : material->textures)
                cmd.SetShaderResource(texture.slot, texture.texture.IsValid() ? texture.texture : m_gpu.whiteTexture, kFragment);
            boundBlock = block;
        }
        cmd.SetShaderResource(renderer::TexSlots::PassSRV0, ResolveTexture(batch, material), kFragment);
        if (draw.mesh)
            cmd.DrawIndexed(draw.mesh->indexCount, draw.instanceCount, 0u, 0, 0u);
        else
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
    m_gpu.instanceBuffers.Release(&device);
    for (auto& [path, mesh] : m_models)
        DestroyMesh(device, mesh);
    m_models.clear();
    for (Program& program : m_gpu.programs)
        DestroyProgram(device, program);
    for (auto& [path, material] : m_materials)
        DestroyProgram(device, material.program);
    m_materials.clear();
    if (m_gpu.vertexShader.IsValid())
        device.DestroyShader(m_gpu.vertexShader);
    if (m_gpu.meshVertexShader.IsValid())
        device.DestroyShader(m_gpu.meshVertexShader);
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
