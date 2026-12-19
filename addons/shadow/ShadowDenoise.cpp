#include "addons/shadow/Bindings.hpp"
#include "addons/shadow/ShadowDenoise.hpp"

#include "core/Debug.hpp"
#include "renderer/ShaderBindingModel.hpp"

#include <algorithm>
#include <cstring>

namespace engine::addons::shadow {

using namespace renderer;

namespace {

constexpr uint32_t kConstantCopies = 8u;   // one per view and frame
constexpr uint64_t kViewIdleFrames = 600u;

PipelineHandle MakePipeline(IDevice& device, ShaderHandle vs, ShaderHandle ps, Format format,
                            std::initializer_list<Format> extra, const char* debugName)
{
    if (!vs.IsValid() || !ps.IsValid())
        return PipelineHandle::Invalid();
    PipelineDesc desc{};
    desc.shaderStages.push_back({ vs, ShaderStageMask::Vertex });
    desc.shaderStages.push_back({ ps, ShaderStageMask::Fragment });
    desc.topology = PrimitiveTopology::TriangleList;
    desc.colorFormat = format;
    for (const Format f : extra)
        desc.extraColorFormats[desc.extraColorCount++] = f;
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
    for (auto* pair : { &view.history, &view.surface })
        for (RenderTargetHandle& target : *pair)
        {
            if (target.IsValid())
                device.DestroyRenderTarget(target);
            target = {};
        }
    view.width = view.height = 0u;
    view.valid = false;
    view.failed = false;
}

[[nodiscard]] RenderTargetHandle MakeHistoryTarget(IDevice& device, uint32_t width, uint32_t height, Format format,
                                                   const char* debugName)
{
    RenderTargetDesc desc{};
    desc.width = width;
    desc.height = height;
    desc.colorFormat = format;
    desc.hasDepth = false;
    desc.hasColor = true;
    desc.debugName = debugName;
    const RenderTargetHandle target = device.CreateRenderTarget(desc);
    // A target without its texture is as good as none.
    if (target.IsValid() && !device.GetRenderTargetColorTexture(target).IsValid())
    {
        device.DestroyRenderTarget(target);
        return {};
    }
    return target;
}

bool EnsureView(IDevice& device, ShadowDenoiseView& view, uint32_t width, uint32_t height)
{
    if (width == 0u || height == 0u)
        return false;
    if (view.width == width && view.height == height)
        return !view.failed;
    ReleaseView(device, view);
    view.width = width;
    view.height = height;
    bool ok = true;
    for (uint32_t i = 0u; i < 2u && ok; ++i)
    {
        view.history[i] = MakeHistoryTarget(device, width, height, kShadowHistoryFormat,
                                            i == 0u ? "ShadowDenoise_History0" : "ShadowDenoise_History1");
        view.surface[i] = MakeHistoryTarget(device, width, height, kShadowHistorySurfaceFormat,
                                            i == 0u ? "ShadowDenoise_Surface0" : "ShadowDenoise_Surface1");
        ok = view.history[i].IsValid() && view.surface[i].IsValid();
    }
    if (!ok)
    {
        Debug::LogError("ShadowDenoise.cpp: history targets (%u x %u) could not be created, soft ray-traced shadows "
                        "take several rays per pixel instead", width, height);
        ReleaseView(device, view);
        view.width = width;
        view.height = height;
        view.failed = true;
    }
    return ok;
}

BufferHandle NextConstants(IDevice& device, ShadowDenoiseGpu& gpu, const ShadowDenoiseConstants& data)
{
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
    // Old constants in the buffer would be as wrong as none.
    if (!cb.IsValid() || !device.UploadBufferData(cb, &data, sizeof(data)))
        return {};
    return cb;
}

void BindInputs(ICommandList& cmd, const ShadowDenoiseInputs& in, TextureHandle history, TextureHandle historySurface)
{
    constexpr auto fs = ShaderStageMask::Fragment;
    cmd.SetShaderResource(TexSlots::PassSRV0, in.mask, fs);
    cmd.SetShaderResource(TexSlots::PassSRV1, in.radius, fs);
    cmd.SetShaderResource(TexSlots::PassSRV2, in.surface, fs);
    if (history.IsValid())
    {
        cmd.SetShaderResource(TexSlots::HistoryBuffer, historySurface, fs);
        cmd.SetShaderResource(engine::renderer::bindings::shadow::kMaskTexture, history, fs);
    }
}

void UnbindInputs(ICommandList& cmd)
{
    for (uint32_t slot : { TexSlots::PassSRV0, TexSlots::PassSRV1, TexSlots::PassSRV2, TexSlots::HistoryBuffer,
                           engine::renderer::bindings::shadow::kMaskTexture })
        cmd.SetShaderResource(slot, TextureHandle::Invalid(), ShaderStageMask::Fragment);
}

} // namespace

ShadowRaySampling SelectShadowRaySampling(float lightSize, bool denoised, uint64_t frame) noexcept
{
    ShadowRaySampling s{};
    if (lightSize <= 0.0f)
        return s;
    s.directRays = static_cast<float>(kShadowRaysWithoutDenoiser);
    s.maskRays = denoised ? 1.0f : s.directRays;
    s.noiseFrame = denoised ? static_cast<float>(frame % kShadowDenoiseFrames) : 0.0f;
    return s;
}

std::array<float, 2> ShadowMaskSampleOffset(uint32_t samples) noexcept
{
    switch (samples)
    {
    case 2u:  return { 0.25f, 0.25f };
    case 4u:  return { -0.125f, -0.375f };
    case 8u:  return { 0.0625f, -0.1875f };
    case 16u: return { 0.0625f, 0.0625f };
    default:  return { 0.0f, 0.0f };
    }
}

std::array<float, kShadowMaskChannelCount> NextShadowChannelAges(
    const std::array<float, kShadowMaskChannelCount>& ages, const ShadowMaskChannelKeys& previousKeys,
    const ShadowMaskChannelKeys& keys, bool valid, uint64_t lastFrame, uint64_t frame) noexcept
{
    std::array<float, kShadowMaskChannelCount> next{};
    if (!valid || frame < lastFrame || frame - lastFrame > kShadowHistoryMaxAge)
        return next;
    for (uint32_t c = 0u; c < kShadowMaskChannelCount; ++c)
        if (keys[c] != 0u && keys[c] == previousKeys[c])
            next[c] = std::min(ages[c] + 1.0f, 64.0f);
    return next;
}

ShaderVariantSetStatus EnsureShadowDenoise(IDevice& device, ShadowDenoiseGpu& gpu, ShaderHandle fullscreenVs,
                                           jobs::JobSystem* pool)
{
    using Status = ShaderVariantSetStatus;
    if (gpu.Ready())
        return Status::Ready;
    if (gpu.failed)
        return Status::Failed;
    if (!gpu.blurCompile)
        gpu.blurCompile = StartFragmentCompile(device, kShadowDenoiseBlurPs, "shadow_denoise_blur.ps", pool);
    if (!gpu.resolveCompile)
        gpu.resolveCompile = StartFragmentCompile(device, kShadowDenoiseResolvePs, "shadow_denoise_resolve.ps", pool);
    if (!gpu.blurCompile->Done() || !gpu.resolveCompile->Done())
        return Status::Pending;
    if (gpu.blurCompile->ok && gpu.resolveCompile->ok)
    {
        gpu.blurShader = CreateShadowMaskShader(device, gpu.blurCompile->asset, gpu.blurCompile->artifact);
        gpu.resolveShader = CreateShadowMaskShader(device, gpu.resolveCompile->asset, gpu.resolveCompile->artifact);
        gpu.blur = MakePipeline(device, fullscreenVs, gpu.blurShader, Format::RGBA8_UNORM, { kShadowPenumbraFormat },
                                "ShadowDenoiseBlur");
        gpu.resolve = MakePipeline(device, fullscreenVs, gpu.resolveShader, kShadowHistoryFormat,
                                   { Format::RGBA8_UNORM, kShadowHistorySurfaceFormat }, "ShadowDenoiseResolve");
    }
    if (!gpu.Ready())
    {
        Debug::LogError("ShadowDenoise.cpp: denoiser unavailable, soft ray-traced shadows take several rays per pixel "
                        "instead: %s%s", gpu.blurCompile->error.c_str(), gpu.resolveCompile->error.c_str());
        ReleaseShadowDenoise(device, gpu);
        gpu.failed = true;
        return Status::Failed;
    }
    gpu.blurCompile.reset();
    gpu.resolveCompile.reset();
    return Status::Ready;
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

bool PrepareShadowDenoise(IDevice& device, ShadowDenoiseGpu& gpu, const ShadowDenoiseInputs& in)
{
    gpu.viewConstants = {};
    if (!gpu.Ready() || !in.perFrame.IsValid() || !in.viewProj || !in.invViewProj)
        return false;
    ShadowDenoiseView& view = gpu.views[in.viewKey];
    view.lastFrame = in.frame;
    if (!EnsureView(device, view, in.width, in.height))
        return false;

    view.channelAges = NextShadowChannelAges(view.channelAges, view.channelKeys, in.channelKeys, view.valid,
                                             view.historyFrame, in.frame);
    view.channelKeys = in.channelKeys;
    // Set again once this frame's history is written.
    view.valid = false;
    ShadowDenoiseConstants data{};
    std::memcpy(data.previousViewProj, view.previousViewProj, sizeof(data.previousViewProj));
    std::memcpy(data.previousInvViewProj, view.previousInvViewProj, sizeof(data.previousInvViewProj));
    std::copy(view.channelAges.begin(), view.channelAges.end(), data.channelAge);
    data.frame = static_cast<float>(in.frame % kShadowDenoiseFrames);
    const std::array<float, 2> offset = ShadowMaskSampleOffset(in.samples);
    std::copy(offset.begin(), offset.end(), data.sampleOffset);
    std::copy(view.previousSampleOffset.begin(), view.previousSampleOffset.end(), data.previousSampleOffset);
    gpu.viewConstants = NextConstants(device, gpu, data);
    return gpu.viewConstants.IsValid();
}

bool DrawShadowDenoiseBlur(IDevice&, ICommandList& cmd, ShadowDenoiseGpu& gpu, const ShadowDenoiseInputs& in)
{
    if (!gpu.Ready() || !gpu.viewConstants.IsValid() || !in.mask.IsValid() || !in.radius.IsValid() || !in.surface.IsValid())
        return false;
    cmd.SetPipeline(gpu.blur);
    cmd.SetConstantBuffer(CBSlots::PerFrame, in.perFrame, ShaderStageMask::Vertex | ShaderStageMask::Fragment);
    cmd.SetConstantBuffer(CBSlots::PerPass, gpu.viewConstants, ShaderStageMask::Fragment);
    BindInputs(cmd, in, {}, {});
    cmd.Draw(3u, 1u, 0u, 0u);
    UnbindInputs(cmd);
    return true;
}

bool DrawShadowDenoiseResolve(IDevice& device, ICommandList& cmd, ShadowDenoiseGpu& gpu,
                              const ShadowDenoiseInputs& in, RenderTargetHandle mask)
{
    const auto found = gpu.views.find(in.viewKey);
    if (!gpu.Ready() || !gpu.viewConstants.IsValid() || found == gpu.views.end() || !in.viewProj || !in.invViewProj ||
        !in.mask.IsValid() || !in.radius.IsValid() || !in.surface.IsValid() || !mask.IsValid() ||
        !device.GetRenderTargetColorTexture(mask).IsValid())
        return false;
    ShadowDenoiseView& view = found->second;
    const uint32_t next = view.parity ^ 1u;
    const TextureHandle lastTex = device.GetRenderTargetColorTexture(view.history[view.parity]);
    const TextureHandle lastSurface = device.GetRenderTargetColorTexture(view.surface[view.parity]);
    if (!lastTex.IsValid() || !lastSurface.IsValid())
        return false;
    // Barriers before the render pass, textures bound inside it (as in ForwardTaa.cpp).
    cmd.TransitionResource(lastTex, ResourceState::Unknown, ResourceState::ShaderRead);
    cmd.TransitionResource(lastSurface, ResourceState::Unknown, ResourceState::ShaderRead);
    BindInputs(cmd, in, lastTex, lastSurface);
    ICommandList::RenderPassBeginInfo rp{};
    rp.renderTarget = view.history[next];
    rp.extraColorTargets[0] = mask;
    rp.extraColorTargets[1] = view.surface[next];
    rp.extraColorTargetCount = 2u;
    rp.clearColor = false;   // every pixel is written
    rp.clearExtraColors = false;
    rp.clearDepth = false;
    cmd.BeginRenderPass(rp);
    cmd.SetViewport(0.f, 0.f, static_cast<float>(in.width), static_cast<float>(in.height), 0.f, 1.f);
    cmd.SetScissor(0, 0, in.width, in.height);
    cmd.SetPipeline(gpu.resolve);
    cmd.SetConstantBuffer(CBSlots::PerFrame, in.perFrame, ShaderStageMask::Vertex | ShaderStageMask::Fragment);
    cmd.SetConstantBuffer(CBSlots::PerPass, gpu.viewConstants, ShaderStageMask::Fragment);
    BindInputs(cmd, in, lastTex, lastSurface);
    cmd.Draw(3u, 1u, 0u, 0u);
    UnbindInputs(cmd);
    cmd.EndRenderPass();

    view.parity = next;
    view.valid = true;
    view.historyFrame = in.frame;
    view.previousSampleOffset = ShadowMaskSampleOffset(in.samples);
    std::memcpy(view.previousViewProj, in.viewProj, sizeof(view.previousViewProj));
    std::memcpy(view.previousInvViewProj, in.invViewProj, sizeof(view.previousInvViewProj));
    return true;
}

} // namespace engine::addons::shadow
