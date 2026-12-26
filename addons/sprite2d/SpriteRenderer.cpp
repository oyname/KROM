// =============================================================================
// KROM Engine - addons/sprite2d/SpriteRenderer.cpp
// =============================================================================
#include "addons/sprite2d/SpriteRenderer.hpp"

#include "core/Debug.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace engine::sprite2d {
namespace {

constexpr const char* kVertexShader = R"(
#include "krom_platform.hlsl"

cbuffer SpritePass : register(b3)
{
    float4x4 spriteViewProjection;
    float4   spriteParams;   // x blend (0 alpha, 1 additive, 2 multiply), y lit, z normal map, w lights
    float4   spriteAmbient;
    float4   spriteLightPosition[16];   // xy position, z radius, w falloff
    float4   spriteLightColor[16];      // rgb colour * intensity, a height
    float4   spriteLightShadow[16];     // x first edge, y edge count, z strength
    float4   spriteShadowSegment[256];  // xy - zw: an edge facing its light
    float4   spriteShadowCaster[64];    // caster of edge i in [i / 4][i % 4]
};

struct VSIn
{
    VK_LOC(0) float3 position : POSITION;
    VK_LOC(1) float  caster   : NORMAL;
    VK_LOC(2) float4 axes     : TANGENT;
    VK_LOC(4) float2 uv       : TEXCOORD0;
    VK_LOC(5) float4 uvClamp  : TEXCOORD1;
    VK_LOC(6) float4 color    : COLOR0;
};

struct VSOut
{
    float4 position : SV_POSITION;
    float2 uv       : TEXCOORD0;
    float4 color    : COLOR0;
    float2 world    : TEXCOORD1;
    float4 axes     : TEXCOORD2;
    nointerpolation float4 uvClamp : TEXCOORD3;
    nointerpolation float  caster  : TEXCOORD4;
};

VSOut main(VSIn input)
{
    VSOut output;
    output.position = mul(spriteViewProjection, float4(input.position, 1.0));
    output.uv = input.uv;
    output.color = input.color;
    output.world = input.position.xy;
    output.axes = input.axes;
    output.uvClamp = input.uvClamp;
    output.caster = input.caster;
    return output;
}
)";

// 2D light: ambient (global lights) plus point lights, only for lit batches
// (a uniform branch, unlit sprites cost the same as before). t9 is the normal
// map (white = flat until a sheet names one).
constexpr const char* kFragmentShader = R"(
#include "krom_platform.hlsl"

cbuffer SpritePass : register(b3)
{
    float4x4 spriteViewProjection;
    float4   spriteParams;
    float4   spriteAmbient;
    float4   spriteLightPosition[16];
    float4   spriteLightColor[16];
    float4   spriteLightShadow[16];
    float4   spriteShadowSegment[256];
    float4   spriteShadowCaster[64];
};

Texture2D    spriteTexture : register(t8);
Texture2D    spriteNormal  : register(t9);
SamplerState spriteSampler : register(s1);

struct PSIn
{
    float4 position : SV_POSITION;
    float2 uv       : TEXCOORD0;
    float4 color    : COLOR0;
    float2 world    : TEXCOORD1;
    float4 axes     : TEXCOORD2;
    nointerpolation float4 uvClamp : TEXCOORD3;
    nointerpolation float  caster  : TEXCOORD4;
};

float Cross2(float2 a, float2 b) { return a.x * b.y - a.y * b.x; }

// 1 = lit, else 1 - strength: the line from the pixel to the light crosses an
// edge of another caster (own edges count only with self shadow, caster 0).
float ShadowFactor(int light, float2 world, float2 lightPosition, float caster)
{
    const float4 info = spriteLightShadow[light];
    const int first = (int)info.x;
    const int count = (int)info.y;
    const float2 r = lightPosition - world;
    [loop]
    for (int k = 0; k < count; ++k)
    {
        const int i = first + k;
        if (abs(spriteShadowCaster[i >> 2][i & 3] - caster) < 0.5)
            continue;
        const float4 e = spriteShadowSegment[i];
        const float2 s = e.zw - e.xy;
        const float denom = Cross2(r, s);
        if (abs(denom) < 1e-12)
            continue;
        const float2 q = e.xy - world;
        const float t = Cross2(q, s) / denom;
        const float u = Cross2(q, r) / denom;
        if (t > 1e-4 && t < 1.0 && u >= 0.0 && u <= 1.0)
            return 1.0 - info.z;
    }
    return 1.0;
}

float4 main(PSIn input) : SV_TARGET
{
    // Inside the own frame of the sheet: no seams between tiles and 9-slice parts.
    const float2 uv = clamp(input.uv, input.uvClamp.xy, input.uvClamp.zw);
    float4 color = spriteTexture.Sample(spriteSampler, uv) * input.color;
    if (spriteParams.y > 0.5)
    {
        const bool useNormal = spriteParams.z > 0.5;
        float3 n = float3(0.0, 0.0, 1.0);
        if (useNormal)
        {
            const float3 t = spriteNormal.Sample(spriteSampler, uv).xyz * 2.0 - 1.0;
            n = normalize(float3(t.x * input.axes.xy + t.y * input.axes.zw, max(t.z, 0.0)));
        }
        float3 light = spriteAmbient.rgb;
        const int count = (int)spriteParams.w;
        [loop]
        for (int i = 0; i < 16; ++i)
        {
            if (i >= count)
                break;
            const float4 p = spriteLightPosition[i];
            const float4 c = spriteLightColor[i];
            const float2 d = p.xy - input.world;
            const float attenuation = pow(saturate(1.0 - length(d) / p.z), p.w);
            float facing = 1.0;
            if (useNormal)
                facing = saturate(dot(n, normalize(float3(d, c.a))));
            float shadow = 1.0;
            if (spriteLightShadow[i].y > 0.5 && attenuation > 0.0)
                shadow = ShadowFactor(i, input.world, p.xy, input.caster);
            light += c.rgb * attenuation * facing * shadow;
        }
        color.rgb *= light;
    }
    if (spriteParams.x > 1.5)                       // multiply: transparent = white
        color.rgb = lerp(float3(1.0, 1.0, 1.0), color.rgb, color.a);
    return color;
}
)";

struct SpritePassConstants
{
    math::Mat4 viewProjection;
    math::Vec4 params;
    math::Vec4 ambient;
    math::Vec4 lightPosition[kMaxSpriteLights];
    math::Vec4 lightColor[kMaxSpriteLights];
    math::Vec4 lightShadow[kMaxSpriteLights];
    math::Vec4 shadowSegment[kMaxShadowSegments];
    math::Vec4 shadowCaster[kMaxShadowSegments / 4u];
};
static_assert(kMaxSpriteLights == 16u, "the sprite shader holds 16 lights");
static_assert(kMaxShadowSegments == 256u, "the sprite shader holds 256 shadow edges");

// One constant block per state: blend x lit x normal map.
constexpr uint32_t kSpriteStateCount = kSpriteBlendCount * 4u;
uint32_t StateIndex(SpriteBlend blend, bool lit, bool normal) noexcept
{
    return static_cast<uint32_t>(blend) + kSpriteBlendCount * ((lit ? 1u : 0u) + (normal ? 2u : 0u));
}

assets::ShaderAsset MakeShader(assets::ShaderStage stage)
{
    assets::ShaderAsset shader{};
    shader.debugName = stage == assets::ShaderStage::Vertex ? "SpriteVS" : "SpritePS";
    shader.stage = stage;
    shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    shader.entryPoint = "main";
    shader.sourceCode = stage == assets::ShaderStage::Vertex ? kVertexShader : kFragmentShader;
    return shader;
}

ShaderHandle CreateShader(renderer::IDevice& device, assets::ShaderStage stage)
{
    const assets::ShaderTargetProfile target = renderer::ShaderCompiler::ResolveTargetProfile(device);
    const renderer::ShaderStageMask mask = stage == assets::ShaderStage::Vertex ? renderer::ShaderStageMask::Vertex
                                                                               : renderer::ShaderStageMask::Fragment;
    const assets::ShaderAsset shader = MakeShader(stage);
    assets::CompiledShaderArtifact compiled{};
    std::string error;
    if (!renderer::ShaderCompiler::CompileForTarget(shader, target, compiled, &error))
    {
        Debug::LogError("Sprite2D: failed to compile shader '%s': %s", shader.debugName.c_str(), error.c_str());
        return ShaderHandle::Invalid();
    }
    if (!compiled.bytecode.empty())
        return device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(), mask,
                                               shader.debugName.c_str());
    if (target == assets::ShaderTargetProfile::Vulkan_SPIRV)
    {
        Debug::LogError("Sprite2D: shader '%s' produced no SPIR-V bytecode", shader.debugName.c_str());
        return ShaderHandle::Invalid();
    }
    return device.CreateShaderFromSource(compiled.sourceText.empty() ? shader.sourceCode : compiled.sourceText, mask,
                                         compiled.entryPoint.empty() ? "main" : compiled.entryPoint,
                                         shader.debugName.c_str());
}

TextureHandle CreateTexture(renderer::IDevice& device, const SpriteImage& image, const char* name)
{
    if (image.width == 0u || image.height == 0u ||
        image.rgba.size() < static_cast<size_t>(image.width) * image.height * 4u)
        return TextureHandle::Invalid();
    renderer::TextureDesc desc{};
    desc.width = image.width;
    desc.height = image.height;
    // sRGB pictures: the sampler returns linear values for the HDR scene.
    desc.format = image.srgb ? renderer::Format::RGBA8_UNORM_SRGB : renderer::Format::RGBA8_UNORM;
    desc.usage = renderer::ResourceUsage::ShaderResource | renderer::ResourceUsage::CopyDest;
    desc.initialState = renderer::ResourceState::ShaderRead;
    desc.debugName = name;
    const TextureHandle texture = device.CreateTexture(desc);
    if (texture.IsValid())
        device.UploadTextureData(texture, image.rgba.data(), static_cast<size_t>(image.width) * image.height * 4u, 0u, 0u);
    return texture;
}

uint32_t NextCapacity(size_t count)
{
    uint32_t capacity = 256u;
    while (capacity < count)
        capacity *= 2u;
    return capacity;
}

} // namespace

void ApplySpriteColorKey(SpriteImage& image, const uint8_t key[3]) noexcept
{
    const size_t pixels = std::min(image.rgba.size() / 4u, static_cast<size_t>(image.width) * image.height);
    for (size_t i = 0; i < pixels; ++i)
    {
        uint8_t* p = image.rgba.data() + i * 4u;
        if (p[0] == key[0] && p[1] == key[1] && p[2] == key[2])
            p[0] = p[1] = p[2] = p[3] = 0u;   // black too: no coloured fringe with linear filtering
    }
}

bool CompileSpriteShaders(assets::ShaderTargetProfile target, std::string* error)
{
    for (const auto stage : {assets::ShaderStage::Vertex, assets::ShaderStage::Fragment})
    {
        assets::CompiledShaderArtifact compiled{};
        if (!renderer::ShaderCompiler::CompileForTarget(MakeShader(stage), target, compiled, error))
            return false;
    }
    return true;
}

void SpriteRenderer::SetColorKey(const std::string& path, bool use, const uint8_t key[3])
{
    ColorKey& entry = m_colorKeys[path];
    const bool changed = entry.use != use || (use && std::memcmp(entry.rgb, key, 3u) != 0);
    entry.use = use;
    if (use)
        std::memcpy(entry.rgb, key, 3u);
    if (!changed)
        return;
    // The texture holds the old key: make it again.
    if (const auto it = m_textures.find(path); it != m_textures.end())
    {
        if (m_device && it->second.IsValid())
            m_device->DestroyTexture(it->second);
        m_textures.erase(it);
    }
}

TextureHandle SpriteRenderer::Texture(const std::string& path) const
{
    const auto it = m_textures.find(path);
    return it != m_textures.end() ? it->second : TextureHandle::Invalid();
}

TextureHandle SpriteRenderer::EnsureTexture(renderer::IDevice& device, const std::string& path, bool normalMap)
{
    auto& textures = normalMap ? m_normalTextures : m_textures;
    if (const auto it = textures.find(path); it != textures.end())
        return it->second;
    TextureHandle& slot = textures[path];
    SpriteImage image;
    if (!m_loader || !m_loader(path, image))
    {
        Debug::LogWarning("Sprite2D: %s '%s' cannot be loaded", normalMap ? "normal map" : "picture", path.c_str());
        return slot;
    }
    if (normalMap)
        image.srgb = false;   // directions, not colours
    else if (const auto key = m_colorKeys.find(path); key != m_colorKeys.end() && key->second.use)
        ApplySpriteColorKey(image, key->second.rgb);
    slot = CreateTexture(device, image, normalMap ? "SpriteNormalMap" : "SpriteTexture");
    return slot;
}

bool SpriteRenderer::EnsurePipelines(renderer::IDevice& device)
{
    if (m_pipelines[0].IsValid())
        return true;
    if (m_shadersFailed)
        return false;
    if (!m_vertexShader.IsValid())
        m_vertexShader = CreateShader(device, assets::ShaderStage::Vertex);
    if (!m_fragmentShader.IsValid())
        m_fragmentShader = CreateShader(device, assets::ShaderStage::Fragment);
    if (!m_vertexShader.IsValid() || !m_fragmentShader.IsValid())
    {
        m_shadersFailed = true;
        return false;
    }
    using renderer::BlendFactor;
    for (uint32_t blend = 0u; blend < kSpriteBlendCount; ++blend)
    {
        renderer::PipelineDesc pso{};
        pso.shaderStages.push_back(renderer::ShaderStageDesc{m_vertexShader, renderer::ShaderStageMask::Vertex, "main"});
        pso.shaderStages.push_back(renderer::ShaderStageDesc{m_fragmentShader, renderer::ShaderStageMask::Fragment, "main"});
        pso.vertexLayout.bindings.push_back(renderer::VertexBinding{0u, sizeof(SpriteVertex), renderer::VertexInputRate::PerVertex});
        pso.vertexLayout.attributes.push_back(renderer::VertexAttribute{renderer::VertexSemantic::Position, renderer::Format::RGB32_FLOAT, 0u,
                                                                        static_cast<uint32_t>(offsetof(SpriteVertex, position))});
        pso.vertexLayout.attributes.push_back(renderer::VertexAttribute{renderer::VertexSemantic::TexCoord0, renderer::Format::RG32_FLOAT, 0u,
                                                                        static_cast<uint32_t>(offsetof(SpriteVertex, u))});
        pso.vertexLayout.attributes.push_back(renderer::VertexAttribute{renderer::VertexSemantic::Color0, renderer::Format::RGBA32_FLOAT, 0u,
                                                                        static_cast<uint32_t>(offsetof(SpriteVertex, color))});
        pso.vertexLayout.attributes.push_back(renderer::VertexAttribute{renderer::VertexSemantic::Tangent, renderer::Format::RGBA32_FLOAT, 0u,
                                                                        static_cast<uint32_t>(offsetof(SpriteVertex, axes))});
        pso.vertexLayout.attributes.push_back(renderer::VertexAttribute{renderer::VertexSemantic::TexCoord1, renderer::Format::RGBA32_FLOAT, 0u,
                                                                        static_cast<uint32_t>(offsetof(SpriteVertex, uvClamp))});
        pso.vertexLayout.attributes.push_back(renderer::VertexAttribute{renderer::VertexSemantic::Normal, renderer::Format::R32_FLOAT, 0u,
                                                                        static_cast<uint32_t>(offsetof(SpriteVertex, caster))});
        pso.rasterizer.cullMode = renderer::CullMode::None;   // flipped sprites face away
        // Against the depth of the 3D scene, never written (as particles).
        pso.depthStencil.depthEnable = true;
        pso.depthStencil.depthWrite = false;
        pso.depthStencil.depthFunc = renderer::DepthFunc::LessEqual;
        pso.topology = renderer::PrimitiveTopology::TriangleList;
        pso.colorFormat = renderer::Format::RGBA16_FLOAT;
        pso.depthFormat = renderer::kSceneDepthFormat;
        renderer::BlendState& state = pso.blendStates[0];
        state.blendEnable = true;
        state.blendOp = renderer::BlendOp::Add;
        state.blendOpAlpha = renderer::BlendOp::Add;
        switch (static_cast<SpriteBlend>(blend))
        {
        case SpriteBlend::Additive:
            state.srcBlend = BlendFactor::SrcAlpha;
            state.dstBlend = BlendFactor::One;
            state.srcBlendAlpha = BlendFactor::Zero;
            state.dstBlendAlpha = BlendFactor::One;
            pso.debugName = "SpriteAdditivePipeline";
            break;
        case SpriteBlend::Multiply:
            state.srcBlend = BlendFactor::DstColor;
            state.dstBlend = BlendFactor::Zero;
            state.srcBlendAlpha = BlendFactor::Zero;
            state.dstBlendAlpha = BlendFactor::One;
            pso.debugName = "SpriteMultiplyPipeline";
            break;
        default:
            state.srcBlend = BlendFactor::SrcAlpha;
            state.dstBlend = BlendFactor::InvSrcAlpha;
            state.srcBlendAlpha = BlendFactor::One;
            state.dstBlendAlpha = BlendFactor::InvSrcAlpha;
            pso.debugName = "SpriteAlphaPipeline";
            break;
        }
        m_pipelines[blend] = device.CreatePipeline(pso);
        if (!m_pipelines[blend].IsValid())
        {
            m_shadersFailed = true;
            return false;
        }
    }
    return true;
}

bool SpriteRenderer::Prepare(renderer::IDevice& device, const math::Mat4& viewProjection, const SpriteDrawList& list)
{
    if (m_device != &device)
    {
        OnDeviceShutdown();
        m_device = &device;
        // Sampler slots are shader registers. The device assigns the handles,
        // and may already have allocated samplers for its command lists.
        renderer::SamplerDesc clamp{};
        clamp.addressU = clamp.addressV = clamp.addressW = renderer::WrapMode::Clamp;
        m_linearSampler = device.CreateSampler(clamp);
        clamp.minFilter = clamp.magFilter = clamp.mipFilter = renderer::FilterMode::Nearest;
        m_pointSampler = device.CreateSampler(clamp);
    }
    m_ready = false;
    m_batches.clear();
    if (list.vertices.empty() || !EnsurePipelines(device))
        return false;
    if (!m_white.IsValid())
    {
        SpriteImage white;
        white.width = white.height = 1u;
        white.rgba.assign(4u, 255u);
        m_white = CreateTexture(device, white, "SpriteWhite");
    }

    for (const SpriteBatch& batch : list.batches)
    {
        const TextureHandle texture = EnsureTexture(device, batch.texture, false);
        if (!texture.IsValid() || batch.vertexCount == 0u)
            continue;
        TextureHandle normal = TextureHandle::Invalid();
        if (batch.lit && !batch.normalMap.empty())
            normal = EnsureTexture(device, batch.normalMap, true);
        m_batches.push_back({texture, normal, batch.filter, batch.blend, batch.lit, batch.firstVertex, batch.vertexCount});
    }
    if (m_batches.empty())
        return false;

    renderer::BufferDesc vb{};
    vb.byteSize = static_cast<uint64_t>(NextCapacity(list.vertices.size())) * sizeof(SpriteVertex);
    vb.stride = sizeof(SpriteVertex);
    vb.type = renderer::BufferType::Vertex;
    vb.usage = renderer::ResourceUsage::VertexBuffer;
    vb.access = renderer::MemoryAccess::CpuWrite;
    vb.initialState = renderer::ResourceState::VertexBuffer;
    vb.debugName = "SpriteVB";
    const BufferHandle vertices = m_vertexBuffers.Next(device, vb);

    // One block per blend mode: the shader needs to know which one it draws.
    const uint32_t stride = static_cast<uint32_t>(
        (sizeof(SpritePassConstants) + renderer::kConstantBufferAlignment - 1u) / renderer::kConstantBufferAlignment *
        renderer::kConstantBufferAlignment);
    renderer::BufferDesc cb{};
    cb.byteSize = static_cast<uint64_t>(stride) * kSpriteStateCount;
    cb.stride = renderer::kConstantBufferAlignment;
    cb.type = renderer::BufferType::Constant;
    cb.usage = renderer::ResourceUsage::ConstantBuffer;
    cb.access = renderer::MemoryAccess::CpuWrite;
    cb.initialState = renderer::ResourceState::ConstantBuffer;
    cb.debugName = "SpritePassCB";
    const BufferHandle constants = m_constantBuffers.Next(device, cb);
    if (!vertices.IsValid() || !constants.IsValid())
        return false;

    device.UploadBufferData(vertices, list.vertices.data(), list.vertices.size() * sizeof(SpriteVertex));
    std::vector<uint8_t> blocks(static_cast<size_t>(stride) * kSpriteStateCount, 0u);
    SpritePassConstants pass{};
    pass.viewProjection = viewProjection;
    pass.ambient = {list.ambient.x, list.ambient.y, list.ambient.z, 1.f};
    const uint32_t lightCount = static_cast<uint32_t>(std::min<size_t>(list.lights.size(), kMaxSpriteLights));
    for (uint32_t i = 0; i < lightCount; ++i)
    {
        const SpriteLight& light = list.lights[i];
        pass.lightPosition[i] = {light.position.x, light.position.y, std::max(light.radius, 1e-4f), light.falloff};
        pass.lightColor[i] = {light.color.x, light.color.y, light.color.z, light.height};
        const bool shadows = light.shadows && light.shadowCount > 0u &&
                             light.shadowFirst + light.shadowCount <= list.shadowSegments.size() &&
                             light.shadowFirst + light.shadowCount <= kMaxShadowSegments;
        pass.lightShadow[i] = {static_cast<float>(light.shadowFirst), shadows ? static_cast<float>(light.shadowCount) : 0.f,
                               light.shadowStrength, 0.f};
    }
    const size_t segments = std::min<size_t>(list.shadowSegments.size(), kMaxShadowSegments);
    for (size_t i = 0; i < segments; ++i)
    {
        const SpriteShadowSegment& e = list.shadowSegments[i];
        pass.shadowSegment[i] = {e.a.x, e.a.y, e.b.x, e.b.y};
        math::Vec4& caster = pass.shadowCaster[i / 4u];
        const float id = static_cast<float>(e.caster);
        switch (i % 4u)
        {
        case 0u: caster.x = id; break;
        case 1u: caster.y = id; break;
        case 2u: caster.z = id; break;
        default: caster.w = id; break;
        }
    }
    for (uint32_t state = 0u; state < kSpriteStateCount; ++state)
    {
        const uint32_t blend = state % kSpriteBlendCount;
        const uint32_t flags = state / kSpriteBlendCount;
        pass.params = {static_cast<float>(blend), (flags & 1u) ? 1.f : 0.f, (flags & 2u) ? 1.f : 0.f,
                       static_cast<float>(lightCount)};
        std::memcpy(blocks.data() + static_cast<size_t>(state) * stride, &pass, sizeof(pass));
    }
    device.UploadBufferData(constants, blocks.data(), blocks.size());
    m_ready = true;
    return true;
}

void SpriteRenderer::Draw(const renderer::RGExecContext& execCtx)
{
    if (!m_ready || !execCtx.cmd || execCtx.device != m_device)
        return;
    renderer::ICommandList& cmd = *execCtx.cmd;
    constexpr auto kFragment = renderer::ShaderStageMask::Fragment;
    const uint32_t stride = static_cast<uint32_t>(
        (sizeof(SpritePassConstants) + renderer::kConstantBufferAlignment - 1u) / renderer::kConstantBufferAlignment *
        renderer::kConstantBufferAlignment);
    cmd.SetVertexBuffer(0u, m_vertexBuffers.Current(), 0u);
    cmd.SetShaderResource(renderer::TexSlots::PassSRV1, m_white, kFragment);
    cmd.SetShaderResource(renderer::TexSlots::PassSRV2, m_white, kFragment);
    SpriteBlend boundBlend = static_cast<SpriteBlend>(0xFF);
    uint32_t boundState = UINT32_MAX;
    SpriteFilter boundFilter = static_cast<SpriteFilter>(0xFF);
    TextureHandle boundNormal = m_white;
    for (const Batch& batch : m_batches)
    {
        if (batch.blend != boundBlend)
        {
            cmd.SetPipeline(m_pipelines[static_cast<uint32_t>(batch.blend)]);
            boundBlend = batch.blend;
        }
        const uint32_t state = StateIndex(batch.blend, batch.lit, batch.normal.IsValid());
        if (state != boundState)
        {
            cmd.SetConstantBufferRange(renderer::CBSlots::PerPass,
                renderer::BufferBinding{m_constantBuffers.Current(), state * stride,
                                        static_cast<uint32_t>(sizeof(SpritePassConstants))},
                renderer::ShaderStageMask::Vertex | kFragment);
            boundState = state;
        }
        const TextureHandle normal = batch.normal.IsValid() ? batch.normal : m_white;
        if (normal != boundNormal)
        {
            cmd.SetShaderResource(renderer::TexSlots::PassSRV1, normal, kFragment);
            boundNormal = normal;
        }
        if (batch.filter != boundFilter)
        {
            cmd.SetSampler(renderer::SamplerSlots::LinearClamp,
                           batch.filter == SpriteFilter::Linear ? m_linearSampler : m_pointSampler,
                           kFragment);
            boundFilter = batch.filter;
        }
        cmd.SetShaderResource(renderer::TexSlots::PassSRV0, batch.texture, kFragment);
        cmd.Draw(batch.count, 1u, batch.first, 0u);
    }
}

void SpriteRenderer::ClearTextures() noexcept
{
    m_batches.clear();
    m_ready = false;
    if (m_device)
    {
        for (const auto& [path, texture] : m_textures)
            if (texture.IsValid()) m_device->DestroyTexture(texture);
        for (const auto& [path, texture] : m_normalTextures)
            if (texture.IsValid()) m_device->DestroyTexture(texture);
    }
    m_textures.clear();
    m_normalTextures.clear();
}

void SpriteRenderer::OnDeviceShutdown() noexcept
{
    ClearTextures();
    m_vertexBuffers.Release(m_device);
    m_constantBuffers.Release(m_device);
    if (m_device)
    {
        if (m_white.IsValid()) m_device->DestroyTexture(m_white);
        for (const PipelineHandle pipeline : m_pipelines)
            if (pipeline.IsValid()) m_device->DestroyPipeline(pipeline);
        if (m_fragmentShader.IsValid()) m_device->DestroyShader(m_fragmentShader);
        if (m_vertexShader.IsValid()) m_device->DestroyShader(m_vertexShader);
    }
    m_white = TextureHandle::Invalid();
    m_pipelines = {};
    m_fragmentShader = ShaderHandle::Invalid();
    m_vertexShader = ShaderHandle::Invalid();
    m_shadersFailed = false;
    m_device = nullptr;
}

} // namespace engine::sprite2d
