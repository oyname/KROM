#include "addons/ui/UiRenderer.hpp"

#include "core/Debug.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"

#include <algorithm>
#include <cstddef>
#include <string>

namespace engine::addons::ui {
namespace {

constexpr const char* kVertexShader = R"(
#include "krom_platform.hlsl"

struct VSIn
{
    VK_LOC(0) float2 position : POSITION;   // clip space
    VK_LOC(4) float2 uv       : TEXCOORD0;  // atlas texels, pictures 0 to 1
    VK_LOC(6) float  shape    : COLOR0;
};

struct VSOut
{
    float4 position : SV_POSITION;
    float2 uv       : TEXCOORD0;
    nointerpolation float shape : TEXCOORD1;
};

VSOut main(VSIn input)
{
    VSOut output;
    output.position = float4(input.position, 0.0, 1.0);
    output.uv = input.uv;
    output.shape = input.shape;
    return output;
}
)";

// The gradient is mixed from all four corners per pixel: interpolated vertex colors
// would show the diagonal between the two triangles. It is mixed in sRGB, so the
// middle looks as in a color picker.
constexpr const char* kFragmentShader = R"(
#include "krom_platform.hlsl"

struct Shape
{
    float4 rect;
    float4 gradient;
    float4 topLeft;
    float4 topRight;
    float4 bottomLeft;
    float4 bottomRight;
    float4 borderColor;
    float4 params;   // corner radius, border width, source, -
};

KROM_BUFFER_SRV(StructuredBuffer<Shape>, uShapes, 10);
Texture2D    uAtlas   : register(t8);
Texture2D    uImage   : register(t9);
SamplerState uSampler : register(s1);

struct PSIn
{
    float4 position : SV_POSITION;
    float2 uv       : TEXCOORD0;
    nointerpolation float shape : TEXCOORD1;
};

float3 ToLinear(float3 c)
{
    return lerp(c / 12.92, pow(abs((c + 0.055) / 1.055), 2.4), step(0.04045, c));
}

float RoundedBox(float2 p, float2 halfSize, float radius)
{
    const float2 q = abs(p) - halfSize + radius;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
}

float4 main(PSIn input) : SV_TARGET
{
    const Shape shape = uShapes[(uint)(input.shape + 0.5)];
    const float2 pixel = input.position.xy;
    const float2 t = saturate((pixel - shape.gradient.xy) / max(shape.gradient.zw - shape.gradient.xy, 1e-4));
    float4 color = lerp(lerp(shape.topLeft, shape.topRight, t.x), lerp(shape.bottomLeft, shape.bottomRight, t.x), t.y);

    // Outside of any branch: the mip level comes from the neighbouring pixels.
    const float4 image = uImage.Sample(uSampler, input.uv);
    if (shape.params.z > 2.5)
        return float4(image.rgb, 1.0);   // the sampler has made it linear
    float coverage;
    if (shape.params.z > 0.5 && shape.params.z < 1.5)
    {
        float2 size;
        uAtlas.GetDimensions(size.x, size.y);
        coverage = uAtlas.SampleLevel(uSampler, input.uv / size, 0.0).r;
    }
    else
    {
        if (shape.params.z > 1.5)
            color *= float4(image.rgb / max(image.a, 1e-4), image.a);   // premultiplied
        const float2 halfSize = 0.5 * (shape.rect.zw - shape.rect.xy);
        const float edge = RoundedBox(pixel - 0.5 * (shape.rect.xy + shape.rect.zw), halfSize, shape.params.x);
        coverage = saturate(0.5 - edge);
        const float border = shape.params.y > 0.0 ? saturate(edge + shape.params.y + 0.5) : 0.0;
        // Mixed with alpha, so a transparent fill does not darken the border.
        const float alpha = lerp(color.a, shape.borderColor.a, border);
        color.rgb = lerp(color.rgb * color.a, shape.borderColor.rgb * shape.borderColor.a, border) / max(alpha, 1e-5);
        color.a = alpha;
    }

    // Noise of one 8 bit step against bands in wide gradients; flat colors stay exact.
    const bool flatColor = all(shape.topLeft == shape.topRight) && all(shape.topLeft == shape.bottomLeft)
                        && all(shape.topLeft == shape.bottomRight);
    if (!flatColor)
        color.rgb += (frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715)))) - 0.5) / 255.0;
    color.rgb = saturate(color.rgb);
#ifdef KROM_UI_SRGB_TARGET
    color.rgb = ToLinear(color.rgb);
#endif
    return float4(color.rgb, color.a * coverage);
}
)";

// Fills the frame and keeps the aspect ratio: what does not fit is cut off.
void AppendBackdrop(const UiFrame& frame, UiDrawList& list)
{
    const float width = static_cast<float>(frame.width), height = static_cast<float>(frame.height);
    const float ratio = width / height / std::max(frame.backdropAspect, 1e-3f);
    const float u = 0.5f * std::min(ratio, 1.f), v = 0.5f * std::min(1.f / ratio, 1.f);
    list.shapes.emplace_back().source = 3.f;
    const UiVertex corners[4]{{0.f, 0.f, 0.5f - u, 0.5f - v, 0.f}, {width, 0.f, 0.5f + u, 0.5f - v, 0.f},
                              {0.f, height, 0.5f - u, 0.5f + v, 0.f}, {width, height, 0.5f + u, 0.5f + v, 0.f}};
    for (const int i : {0, 1, 2, 2, 1, 3})
        list.vertices.push_back(corners[i]);
    list.batches.push_back({6u, nullptr});
}

[[nodiscard]] bool IsSrgb(renderer::Format format) noexcept
{
    return format == renderer::Format::RGBA8_UNORM_SRGB || format == renderer::Format::BGRA8_UNORM_SRGB;
}

ShaderHandle CreateShader(renderer::IDevice& device, assets::ShaderStage stage, const std::string& source, const char* name)
{
    const assets::ShaderTargetProfile target = renderer::ShaderCompiler::ResolveTargetProfile(device);
    const renderer::ShaderStageMask mask = stage == assets::ShaderStage::Vertex ? renderer::ShaderStageMask::Vertex
                                                                               : renderer::ShaderStageMask::Fragment;
    assets::ShaderAsset shader{};
    shader.debugName = name;
    shader.stage = stage;
    shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    shader.entryPoint = "main";
    shader.sourceCode = source;
    assets::CompiledShaderArtifact compiled{};
    std::string error;
    if (!renderer::ShaderCompiler::CompileForTarget(shader, target, compiled, &error))
    {
        Debug::LogError("UI: failed to compile shader '%s': %s", name, error.c_str());
        return ShaderHandle::Invalid();
    }
    if (!compiled.bytecode.empty())
        return device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(), mask, name);
    if (target == assets::ShaderTargetProfile::Vulkan_SPIRV)
    {
        Debug::LogError("UI: shader '%s' produced no SPIR-V bytecode", name);
        return ShaderHandle::Invalid();
    }
    return device.CreateShaderFromSource(compiled.sourceText.empty() ? source : compiled.sourceText, mask,
                                         compiled.entryPoint.empty() ? "main" : compiled.entryPoint, name);
}

bool Upload(renderer::IDevice& device, renderer::FrameRingBuffer& ring, const void* data, size_t count,
            uint32_t stride, bool vertices)
{
    size_t capacity = 256u;
    while (capacity < count)
        capacity *= 2u;
    renderer::BufferDesc desc{};
    desc.byteSize = static_cast<uint64_t>(capacity) * stride;
    desc.stride = stride;
    desc.type = vertices ? renderer::BufferType::Vertex : renderer::BufferType::Structured;
    desc.usage = vertices ? renderer::ResourceUsage::VertexBuffer : renderer::ResourceUsage::ShaderResource;
    desc.access = renderer::MemoryAccess::CpuWrite;
    desc.initialState = vertices ? renderer::ResourceState::VertexBuffer : renderer::ResourceState::ShaderRead;
    desc.debugName = vertices ? "UiVertices" : "UiShapes";
    const BufferHandle buffer = ring.Next(device, desc);
    if (!buffer.IsValid())
        return false;
    device.UploadBufferData(buffer, data, count * stride);
    return true;
}

} // namespace

bool UiRenderer::EnsurePipeline(renderer::IDevice& device, renderer::Format targetFormat)
{
    if (m_pipeline.IsValid() && m_pipelineFormat == targetFormat)
        return true;
    if (m_shadersFailed)
        return false;
    if (m_pipeline.IsValid())
        device.DestroyPipeline(m_pipeline);
    m_pipeline = PipelineHandle::Invalid();
    if (m_fragmentShader.IsValid() && IsSrgb(m_pipelineFormat) != IsSrgb(targetFormat))
    {
        device.DestroyShader(m_fragmentShader);
        m_fragmentShader = ShaderHandle::Invalid();
    }
    if (!m_vertexShader.IsValid())
        m_vertexShader = CreateShader(device, assets::ShaderStage::Vertex, kVertexShader, "UiVS");
    if (!m_fragmentShader.IsValid())
        m_fragmentShader = CreateShader(device, assets::ShaderStage::Fragment,
            (IsSrgb(targetFormat) ? std::string("#define KROM_UI_SRGB_TARGET 1\n") : std::string()) + kFragmentShader, "UiPS");
    if (!m_vertexShader.IsValid() || !m_fragmentShader.IsValid())
    {
        m_shadersFailed = true;
        return false;
    }

    renderer::PipelineDesc pso{};
    pso.shaderStages.push_back(renderer::ShaderStageDesc{m_vertexShader, renderer::ShaderStageMask::Vertex, "main"});
    pso.shaderStages.push_back(renderer::ShaderStageDesc{m_fragmentShader, renderer::ShaderStageMask::Fragment, "main"});
    pso.vertexLayout.bindings.push_back(renderer::VertexBinding{0u, sizeof(UiVertex), renderer::VertexInputRate::PerVertex});
    pso.vertexLayout.attributes.push_back(renderer::VertexAttribute{renderer::VertexSemantic::Position, renderer::Format::RG32_FLOAT, 0u, 0u});
    pso.vertexLayout.attributes.push_back(renderer::VertexAttribute{renderer::VertexSemantic::TexCoord0, renderer::Format::RG32_FLOAT, 0u, static_cast<uint32_t>(offsetof(UiVertex, u))});
    pso.vertexLayout.attributes.push_back(renderer::VertexAttribute{renderer::VertexSemantic::Color0, renderer::Format::R32_FLOAT, 0u, static_cast<uint32_t>(offsetof(UiVertex, shape))});
    pso.rasterizer.cullMode = renderer::CullMode::None;
    pso.depthStencil.depthEnable = false;
    pso.depthStencil.depthWrite = false;
    pso.topology = renderer::PrimitiveTopology::TriangleList;
    pso.colorFormat = targetFormat;
    pso.depthFormat = renderer::Format::Unknown;
    pso.blendStates[0].blendEnable   = true;
    pso.blendStates[0].srcBlend      = renderer::BlendFactor::SrcAlpha;
    pso.blendStates[0].dstBlend      = renderer::BlendFactor::InvSrcAlpha;
    pso.blendStates[0].blendOp       = renderer::BlendOp::Add;
    pso.blendStates[0].srcBlendAlpha = renderer::BlendFactor::One;
    pso.blendStates[0].dstBlendAlpha = renderer::BlendFactor::InvSrcAlpha;
    pso.blendStates[0].blendOpAlpha  = renderer::BlendOp::Add;
    pso.debugName = "GameUiPipeline";
    m_pipeline = device.CreatePipeline(pso);
    m_pipelineFormat = targetFormat;
    return m_pipeline.IsValid();
}

bool UiRenderer::UploadAtlas(renderer::IDevice& device)
{
    if (m_atlasTexture.IsValid() && m_atlasRevision == m_atlas.Revision())
        return true;
    // A new texture each time: frames in flight may still read the old one, which
    // the backend frees once they are done.
    if (m_atlasTexture.IsValid())
        device.DestroyTexture(m_atlasTexture);
    // Without any text the shader still needs a texture.
    static constexpr uint8_t kEmpty[16] = {};
    const bool empty = m_atlas.Size() == 0u;
    renderer::TextureDesc desc{};
    desc.width = desc.height = empty ? 4u : m_atlas.Size();
    desc.format = renderer::Format::R8_UNORM;
    desc.usage = renderer::ResourceUsage::ShaderResource | renderer::ResourceUsage::CopyDest;
    desc.initialState = renderer::ResourceState::ShaderRead;
    desc.debugName = "UiGlyphAtlas";
    m_atlasTexture = device.CreateTexture(desc);
    if (!m_atlasTexture.IsValid())
        return false;
    if (empty)
        device.UploadTextureData(m_atlasTexture, kEmpty, sizeof(kEmpty), 0u, 0u);
    else
        device.UploadTextureData(m_atlasTexture, m_atlas.Pixels().data(), m_atlas.Pixels().size(), 0u, 0u);
    m_atlasRevision = m_atlas.Revision();
    return true;
}

bool UiRenderer::UploadImages(renderer::IDevice& device, TextureHandle backdrop)
{
    const auto create = [&](uint32_t width, uint32_t height, const std::vector<std::vector<uint8_t>>& mips) {
        renderer::TextureDesc desc{};
        desc.width = width;
        desc.height = height;
        desc.mipLevels = static_cast<uint32_t>(mips.size());
        desc.format = renderer::Format::RGBA8_UNORM;   // sRGB values as they are, like all colors here
        desc.usage = renderer::ResourceUsage::ShaderResource | renderer::ResourceUsage::CopyDest;
        desc.initialState = renderer::ResourceState::ShaderRead;
        desc.debugName = "UiImage";
        const TextureHandle texture = device.CreateTexture(desc);
        if (texture.IsValid())
            for (uint32_t mip = 0u; mip < desc.mipLevels; ++mip)
                device.UploadTextureData(texture, mips[mip].data(), mips[mip].size(), mip, 0u);
        return texture;
    };
    if (!m_white.IsValid())
        m_white = create(1u, 1u, {std::vector<uint8_t>(4u, 255u)});
    if (!m_white.IsValid())
        return false;

    std::unordered_map<uint64_t, TextureHandle> used;
    m_batches.clear();
    if (backdrop.IsValid())
        m_batches.push_back({0u, 6u, backdrop});
    for (size_t i = 0; i < m_list.batches.size(); ++i)
    {
        const UiBatch& batch = m_list.batches[i];
        const uint32_t end = i + 1u < m_list.batches.size() ? m_list.batches[i + 1u].firstVertex : static_cast<uint32_t>(m_list.vertices.size());
        if (end <= batch.firstVertex)
            continue;
        TextureHandle texture = m_white;
        if (batch.image)
        {
            TextureHandle& slot = used[batch.image->version];
            if (const auto known = m_images.find(batch.image->version); known != m_images.end())
            {
                slot = known->second;
                m_images.erase(known);
            }
            if (!slot.IsValid())
                slot = create(batch.image->width, batch.image->height, batch.image->mips);
            if (slot.IsValid())
                texture = slot;
        }
        m_batches.push_back({batch.firstVertex, end - batch.firstVertex, texture});
    }
    // What is left is no longer shown. The backend frees it once the GPU is done with it.
    for (const auto& [version, texture] : m_images)
        if (texture.IsValid())
            device.DestroyTexture(texture);
    m_images = std::move(used);
    return true;
}

bool UiRenderer::Prepare(renderer::IDevice& device, const UiFrame& frame, UiSystem& system, renderer::Format targetFormat)
{
    text::FontLibrary& fonts = system.Fonts();
    if (m_device != &device)
    {
        OnDeviceShutdown();
        m_device = &device;
    }
    if (frame.layouts.empty() || frame.width == 0u || frame.height == 0u || !EnsurePipeline(device, targetFormat))
    {
        m_ready = false;
        return false;
    }
    if (m_revision == frame.revision && !m_atlas.Overflowed() && (m_ready || m_list.vertices.empty()))
        return m_ready;

    m_ready = false;
    m_atlas.BeginFrame(fonts.Generation());
    m_list.Clear();
    if (frame.backdrop.IsValid())
        AppendBackdrop(frame, m_list);
    for (const UiSolved* layout : frame.layouts)
        AppendUiLayout(*layout, fonts, m_atlas, m_list, &system.Images());
    m_revision = frame.revision;
    if (m_list.vertices.empty())
        return false;
    // Pixels from the top left to clip space (y up on every backend).
    for (UiVertex& v : m_list.vertices)
    {
        v.x = v.x / static_cast<float>(frame.width) * 2.f - 1.f;
        v.y = 1.f - v.y / static_cast<float>(frame.height) * 2.f;
    }
    static_assert(sizeof(UiShape) == 8u * 16u, "must match Shape in the shader");
    m_ready = UploadAtlas(device) && UploadImages(device, frame.backdrop)
        && Upload(device, m_vertexBuffers, m_list.vertices.data(), m_list.vertices.size(), sizeof(UiVertex), true)
        && Upload(device, m_shapeBuffers, m_list.shapes.data(), m_list.shapes.size(), sizeof(UiShape), false);
    return m_ready;
}

void UiRenderer::Draw(const renderer::RGExecContext& execCtx)
{
    if (!m_ready || !execCtx.cmd || execCtx.device != m_device)
        return;
    renderer::ICommandList& cmd = *execCtx.cmd;
    cmd.SetPipeline(m_pipeline);
    cmd.SetShaderResource(renderer::TexSlots::PassSRV0, m_atlasTexture, renderer::ShaderStageMask::Fragment);
    cmd.SetShaderResource(renderer::BufSRVSlots::LightBuffer, m_shapeBuffers.Current(), renderer::ShaderStageMask::Fragment);
    cmd.SetSampler(renderer::SamplerSlots::LinearClamp, renderer::SamplerSlots::LinearClamp, renderer::ShaderStageMask::Fragment);
    cmd.SetVertexBuffer(0u, m_vertexBuffers.Current(), 0u);
    for (const Batch& batch : m_batches)
    {
        cmd.SetShaderResource(renderer::TexSlots::PassSRV1, batch.image, renderer::ShaderStageMask::Fragment);
        cmd.Draw(batch.count, 1u, batch.first, 0u);
    }
}

void UiRenderer::OnDeviceShutdown() noexcept
{
    m_vertexBuffers.Release(m_device);
    m_shapeBuffers.Release(m_device);
    if (m_device)
    {
        if (m_atlasTexture.IsValid()) m_device->DestroyTexture(m_atlasTexture);
        if (m_white.IsValid()) m_device->DestroyTexture(m_white);
        for (const auto& [version, texture] : m_images)
            if (texture.IsValid()) m_device->DestroyTexture(texture);
        if (m_pipeline.IsValid()) m_device->DestroyPipeline(m_pipeline);
        if (m_fragmentShader.IsValid()) m_device->DestroyShader(m_fragmentShader);
        if (m_vertexShader.IsValid()) m_device->DestroyShader(m_vertexShader);
    }
    m_atlasTexture = TextureHandle::Invalid();
    m_white = TextureHandle::Invalid();
    m_images.clear();
    m_batches.clear();
    m_pipeline = PipelineHandle::Invalid();
    m_fragmentShader = ShaderHandle::Invalid();
    m_vertexShader = ShaderHandle::Invalid();
    m_pipelineFormat = renderer::Format::Unknown;
    m_shadersFailed = false;
    m_atlasRevision = 0u;
    m_revision = 0u;
    m_ready = false;
    m_device = nullptr;
}

} // namespace engine::addons::ui
