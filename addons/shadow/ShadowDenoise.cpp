#include "addons/shadow/ShadowDenoise.hpp"

#include "core/Debug.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"

#include <cstring>
#include <string>

namespace engine::addons::shadow {

using namespace renderer;

namespace {

constexpr uint32_t kConstantCopies = 8u;   // two uses per view and frame
constexpr uint64_t kViewIdleFrames = 600u;

ShaderHandle CompilePs(IDevice& device, const char* source, const char* debugName)
{
    assets::ShaderAsset asset{};
    asset.debugName = debugName;
    asset.stage = assets::ShaderStage::Fragment;
    asset.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    asset.entryPoint = "main";
    asset.sourceCode = source;
    assets::CompiledShaderArtifact compiled{};
    std::string error;
    if (!ShaderCompiler::CompileForTarget(asset, ShaderCompiler::ResolveTargetProfile(device), compiled, &error))
    {
        Debug::LogError("ShadowDenoise.cpp: shader '%s' failed to compile: %s", debugName, error.c_str());
        return ShaderHandle::Invalid();
    }
    if (!compiled.bytecode.empty())
        return device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(),
                                               ShaderStageMask::Fragment, debugName);
    return device.CreateShaderFromSource(compiled.sourceText.empty() ? source : compiled.sourceText,
                                         ShaderStageMask::Fragment,
                                         compiled.entryPoint.empty() ? "main" : compiled.entryPoint.c_str(), debugName);
}

PipelineHandle MakePipeline(IDevice& device, ShaderHandle vs, ShaderHandle ps, Format format, Format extra,
                            const char* debugName)
{
    if (!vs.IsValid() || !ps.IsValid())
        return PipelineHandle::Invalid();
    PipelineDesc desc{};
    desc.shaderStages.push_back({ vs, ShaderStageMask::Vertex });
    desc.shaderStages.push_back({ ps, ShaderStageMask::Fragment });
    desc.topology = PrimitiveTopology::TriangleList;
    desc.colorFormat = format;
    desc.extraColorFormats[0] = extra;
    desc.extraColorCount = 1u;
    desc.depthFormat = Format::Unknown;
    desc.sampleCount = 1u;
    desc.rasterizer.cullMode = CullMode::None;
    desc.depthStencil.depthEnable = false;
    desc.depthStencil.depthWrite = false;
    desc.debugName = debugName;
    return device.CreatePipeline(desc);
}

void ReleaseView(IDevice& device, ShadowDenoiseView& view)
{
    for (RenderTargetHandle& target : view.history)
    {
        if (target.IsValid())
            device.DestroyRenderTarget(target);
        target = {};
    }
    view.width = view.height = 0u;
    view.valid = false;
}

bool EnsureView(IDevice& device, ShadowDenoiseView& view, uint32_t width, uint32_t height)
{
    if (view.width == width && view.height == height && view.history[0].IsValid() && view.history[1].IsValid())
        return true;
    ReleaseView(device, view);
    for (uint32_t i = 0u; i < 2u; ++i)
    {
        RenderTargetDesc desc{};
        desc.width = width;
        desc.height = height;
        desc.colorFormat = Format::RGBA16_FLOAT;   // 8 bits would stop a tenth of a step short of the target
        desc.hasDepth = false;
        desc.hasColor = true;
        desc.debugName = i == 0u ? "ShadowDenoise_History0" : "ShadowDenoise_History1";
        view.history[i] = device.CreateRenderTarget(desc);
    }
    if (!view.history[0].IsValid() || !view.history[1].IsValid())
    {
        Debug::LogError("ShadowDenoise.cpp: history targets (%u x %u) could not be created", width, height);
        ReleaseView(device, view);
        return false;
    }
    view.width = width;
    view.height = height;
    return true;
}

BufferHandle NextConstants(IDevice& device, ShadowDenoiseGpu& gpu, const ShadowDenoiseInputs& in,
                           const ShadowDenoiseView* view)
{
    ShadowDenoiseConstants data{};
    if (view && view->valid && in.frame - view->lastFrame <= kShadowHistoryMaxAge)
    {
        std::memcpy(data.previousViewProj, view->previousViewProj, sizeof(data.previousViewProj));
        data.historyValid = 1.0f;
    }
    data.frame = static_cast<float>(in.frame % kShadowDenoiseFrames);

    if (gpu.constants.empty())
        gpu.constants.resize(kConstantCopies);
    gpu.constantIndex = (gpu.constantIndex + 1u) % kConstantCopies;
    BufferHandle& cb = gpu.constants[gpu.constantIndex];
    if (!cb.IsValid())
    {
        BufferDesc desc{};
        desc.byteSize = kConstantBufferAlignment;
        desc.type = BufferType::Constant;
        desc.usage = ResourceUsage::ConstantBuffer | ResourceUsage::CopyDest;
        desc.access = MemoryAccess::CpuWrite;
        desc.initialState = ResourceState::ConstantBuffer;
        desc.debugName = "ShadowDenoise_PerPassCB";
        cb = device.CreateBuffer(desc);
    }
    if (cb.IsValid())
        device.UploadBufferData(cb, &data, sizeof(data));
    return cb;
}

void BindInputs(ICommandList& cmd, const ShadowDenoiseInputs& in, TextureHandle history)
{
    constexpr auto fs = ShaderStageMask::Fragment;
    cmd.SetShaderResource(TexSlots::PassSRV0, in.mask, fs);
    cmd.SetShaderResource(TexSlots::PassSRV1, in.radius, fs);
    cmd.SetShaderResource(TexSlots::PassSRV2, in.surface, fs);
    if (history.IsValid())
        cmd.SetShaderResource(TexSlots::ShadowMask, history, fs);
}

void UnbindInputs(ICommandList& cmd)
{
    for (uint32_t slot : { TexSlots::PassSRV0, TexSlots::PassSRV1, TexSlots::PassSRV2, TexSlots::ShadowMask })
        cmd.SetShaderResource(slot, TextureHandle::Invalid(), ShaderStageMask::Fragment);
}

} // namespace

bool EnsureShadowDenoise(IDevice& device, ShadowDenoiseGpu& gpu, ShaderHandle fullscreenVs)
{
    if (gpu.Ready() || gpu.failed)
        return gpu.Ready();
    gpu.blurShader = CompilePs(device, kShadowDenoiseBlurPs, "shadow_denoise_blur.ps");
    gpu.resolveShader = CompilePs(device, kShadowDenoiseResolvePs, "shadow_denoise_resolve.ps");
    gpu.blur = MakePipeline(device, fullscreenVs, gpu.blurShader, Format::RGBA8_UNORM, kShadowPenumbraFormat, "ShadowDenoiseBlur");
    gpu.resolve = MakePipeline(device, fullscreenVs, gpu.resolveShader, Format::RGBA16_FLOAT, Format::RGBA8_UNORM, "ShadowDenoiseResolve");
    if (!gpu.Ready())
    {
        ReleaseShadowDenoise(device, gpu);
        gpu.failed = true;
        Debug::LogError("ShadowDenoise.cpp: pipelines failed, soft ray-traced shadows take several rays per pixel instead");
    }
    return gpu.Ready();
}

void TrimShadowDenoiseViews(IDevice& device, ShadowDenoiseGpu& gpu, uint64_t frame)
{
    for (auto it = gpu.views.begin(); it != gpu.views.end();)
    {
        if (it->second.lastFrame + kViewIdleFrames < frame)
        {
            ReleaseView(device, it->second);
            it = gpu.views.erase(it);
        }
        else
            ++it;
    }
}

void ReleaseShadowDenoiseViews(IDevice& device, ShadowDenoiseGpu& gpu)
{
    for (auto& [key, view] : gpu.views)
        ReleaseView(device, view);
    gpu.views.clear();
}

void ReleaseShadowDenoise(IDevice& device, ShadowDenoiseGpu& gpu)
{
    ReleaseShadowDenoiseViews(device, gpu);
    for (const BufferHandle cb : gpu.constants)
        if (cb.IsValid())
            device.DestroyBuffer(cb);
    for (const PipelineHandle pipeline : { gpu.blur, gpu.resolve })
        if (pipeline.IsValid())
            device.DestroyPipeline(pipeline);
    for (const ShaderHandle shader : { gpu.blurShader, gpu.resolveShader })
        if (shader.IsValid())
            device.DestroyShader(shader);
    gpu = {};
}

void DrawShadowDenoiseBlur(IDevice& device, ICommandList& cmd, ShadowDenoiseGpu& gpu, const ShadowDenoiseInputs& in)
{
    const BufferHandle cb = NextConstants(device, gpu, in, nullptr);
    if (!gpu.Ready() || !cb.IsValid())
        return;
    cmd.SetPipeline(gpu.blur);
    cmd.SetConstantBuffer(CBSlots::PerFrame, in.perFrame, ShaderStageMask::Vertex | ShaderStageMask::Fragment);
    cmd.SetConstantBuffer(CBSlots::PerPass, cb, ShaderStageMask::Fragment);
    BindInputs(cmd, in, {});
    cmd.Draw(3u, 1u, 0u, 0u);
    UnbindInputs(cmd);
}

void DrawShadowDenoiseResolve(IDevice& device, ICommandList& cmd, ShadowDenoiseGpu& gpu,
                              const ShadowDenoiseInputs& in, RenderTargetHandle mask)
{
    ShadowDenoiseView& view = gpu.views[in.viewKey];
    if (!gpu.Ready() || !mask.IsValid() || !in.viewProj || !EnsureView(device, view, in.width, in.height))
        return;
    const BufferHandle cb = NextConstants(device, gpu, in, &view);
    if (!cb.IsValid())
        return;

    const uint32_t next = view.parity ^ 1u;
    const TextureHandle lastTex = device.GetRenderTargetColorTexture(view.history[view.parity]);
    // Barriers before the render pass, textures bound inside it (as in ForwardTaa.cpp).
    cmd.TransitionResource(lastTex, ResourceState::Unknown, ResourceState::ShaderRead);
    BindInputs(cmd, in, lastTex);
    ICommandList::RenderPassBeginInfo rp{};
    rp.renderTarget = view.history[next];
    rp.extraColorTargets[0] = mask;
    rp.extraColorTargetCount = 1u;
    rp.clearColor = false;   // every pixel is written
    rp.clearDepth = false;
    cmd.BeginRenderPass(rp);
    cmd.SetViewport(0.f, 0.f, static_cast<float>(in.width), static_cast<float>(in.height), 0.f, 1.f);
    cmd.SetScissor(0, 0, in.width, in.height);
    cmd.SetPipeline(gpu.resolve);
    cmd.SetConstantBuffer(CBSlots::PerFrame, in.perFrame, ShaderStageMask::Vertex | ShaderStageMask::Fragment);
    cmd.SetConstantBuffer(CBSlots::PerPass, cb, ShaderStageMask::Fragment);
    BindInputs(cmd, in, lastTex);
    cmd.SetSampler(SamplerSlots::LinearClamp, SamplerSlots::LinearClamp, ShaderStageMask::Fragment);
    cmd.Draw(3u, 1u, 0u, 0u);
    UnbindInputs(cmd);
    cmd.EndRenderPass();

    view.parity = next;
    view.valid = true;
    view.lastFrame = in.frame;
    std::memcpy(view.previousViewProj, in.viewProj, sizeof(view.previousViewProj));
}

} // namespace engine::addons::shadow
