#include "RadianceCascadesFeature.hpp"

#include "addons/forward/StandardFramePipeline.hpp"
#include "addons/surface_cache/SurfaceCacheGather.hpp"
#include "addons/surface_cache/SurfaceCachePass.hpp"
#include "core/Debug.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "renderer/RenderRuntimeFrameBindings.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

namespace engine::renderer::addons::radiance_cascades {

namespace sc = surface_cache;
using Res = RadianceCascadesResources;

#define RC_KERNEL(define) "#define " define " 1\n#include \"radiance_cascades.hlsl\"\n"
#define RC_KERNEL_MS(define) "#define " define " 1\n#define SC_APPLY_MSAA 1\n#include \"radiance_cascades.hlsl\"\n"
const char* const kRadianceCascadesKernelHlsl[Res::kKernelCount] = {
    RC_KERNEL("RC_CLEAR"), RC_KERNEL("RC_MARK"), RC_KERNEL_MS("RC_MARK"), RC_KERNEL("RC_COUNT"), RC_KERNEL_MS("RC_COUNT"),
    RC_KERNEL("RC_GATHER"), RC_KERNEL("RC_CHAIN"), RC_KERNEL("RC_CLEAR_BINS"), RC_KERNEL("RC_TRACE"), RC_KERNEL_MS("RC_TRACE"),
    RC_KERNEL("RC_ACCUMULATE"), RC_KERNEL("RC_MERGE"), RC_KERNEL("RC_IRRADIANCE"), RC_KERNEL("RC_EMITTERS"),
    RC_KERNEL("RC_EMISSIVE"),
};
const char* const kRadianceCascadesKernelNames[Res::kKernelCount] = {
    "radiance_cascades_clear.cs", "radiance_cascades_mark.cs", "radiance_cascades_mark_ms.cs",
    "radiance_cascades_count.cs", "radiance_cascades_count_ms.cs", "radiance_cascades_gather.cs", "radiance_cascades_chain.cs",
    "radiance_cascades_clear_bins.cs", "radiance_cascades_trace.cs", "radiance_cascades_trace_ms.cs",
    "radiance_cascades_accumulate.cs", "radiance_cascades_merge.cs", "radiance_cascades_irradiance.cs",
    "radiance_cascades_emitters.cs", "radiance_cascades_emissive.cs",
};
const char* const kRadianceCascadesOutputHlsl[Res::kOutputCount] = {
    RC_KERNEL("RC_OUTPUT"), RC_KERNEL_MS("RC_OUTPUT"), RC_KERNEL("RC_BLUR_X"), RC_KERNEL("RC_BLUR_Y"),
    RC_KERNEL("RC_UPSAMPLE"), RC_KERNEL_MS("RC_UPSAMPLE"), RC_KERNEL("RC_TEMPORAL"),
};
const char* const kRadianceCascadesOutputNames[Res::kOutputCount] = {
    "radiance_cascades_output.ps", "radiance_cascades_output_ms.ps",
    "radiance_cascades_blur_x.ps", "radiance_cascades_blur_y.ps",
    "radiance_cascades_upsample.ps", "radiance_cascades_upsample_ms.ps", "radiance_cascades_temporal.ps",
};
#undef RC_KERNEL
#undef RC_KERNEL_MS

namespace {

constexpr const char* kTraceExecutor  = "frame.radiance_cascades.trace";
constexpr const char* kOutputExecutor = "frame.radiance_cascades.output";
constexpr const char* kTemporalExecutor = "frame.radiance_cascades.temporal";
constexpr const char* kFilterExecutors[3] = { "frame.radiance_cascades.blur_x", "frame.radiance_cascades.blur_y",
                                              "frame.radiance_cascades.upsample" };
constexpr const char* kHalfResources[3] = { "RadianceCascadesHalf", "RadianceCascadesBlurX", "RadianceCascadesBlurY" };
constexpr uint32_t kGroup = 64u;
constexpr uint32_t kIrradianceSlot = 5u;    // the output pass
constexpr uint32_t kStateSlot = 6u;         // the output pass: this frame's state; the others: the last one
constexpr uint32_t kMoversSlot = 5u;        // the temporal pass
constexpr uint32_t kLastViewSlot = 6u;      // the temporal pass
constexpr uint32_t kLastViewVectors = 10u;
constexpr uint32_t kParamsSlot = 7u;        // every pass
constexpr uint32_t kUavCount = 5u;          // state, work, bins, merged, irradiance
constexpr uint32_t kWorkWords = 16u + 4u * Res::kSlots + 1u + 64u * 17u;   // + RC_EMITTER_COUNT, RC_EMITTER_LIST
constexpr uint64_t kStateWords = uint64_t(Res::kTableWords) + Res::kSlots + 2ull * Res::kBins + Res::kDepthBins +   // + RC_DEPTHS
                                 2ull * 64u * Res::kPool[0];                                                    // + RC_NEE
constexpr uint64_t kIrradianceWords = 2ull * 64u * Res::kPool[0];

uint32_t Groups(uint32_t threads) { return (threads + kGroup - 1u) / kGroup; }
uint32_t Bins(uint32_t cascade) { return Res::kPool[cascade] * Res::Directions(cascade); }
static_assert(Res::kBins == 4096u * 128u + 2048u * 512u + 512u * 2048u + 128u * 8192u);
static_assert(Res::kDepthBins == Res::kBins - 128u * 8192u);
constexpr uint64_t kBinWords = 4ull * Res::kBins + Res::kDepthBins + 8ull * Res::kSlots +   // + RC_FRAME_DEPTH, RC_PROBE_SUMS
                               3ull * 128u * Res::kPool[0];                           // + RC_NEE_LIST

BufferHandle CreateStorage(IDevice& device, uint64_t count, const char* name)
{
    BufferDesc desc{};
    desc.byteSize = count * sizeof(uint32_t);
    desc.stride = sizeof(uint32_t);
    desc.type = BufferType::Structured;
    desc.usage = ResourceUsage::ShaderResource | ResourceUsage::UnorderedAccess;
    desc.access = MemoryAccess::GpuOnly;
    desc.initialState = ResourceState::ShaderRead;
    desc.debugName = name;
    return device.CreateBuffer(desc);
}

void ReleaseImage(IDevice& device, Res::View::Image& image)
{
    for (RenderTargetHandle& h : image.targets)
        if (h.IsValid())
            device.DestroyRenderTarget(h);
    image = {};
}

void Release(Res& res)
{
    res.ready = false;
    if (!res.device)
        return;
    IDevice& device = *res.device;
    const auto buffer = [&](BufferHandle& h) { if (h.IsValid()) device.DestroyBuffer(h); h = {}; };
    const auto shader = [&](ShaderHandle& h) { if (h.IsValid()) device.DestroyShader(h); h = {}; };
    const auto pipeline = [&](PipelineHandle& h) { if (h.IsValid()) device.DestroyPipeline(h); h = {}; };
    for (PipelineHandle& h : res.pipelines) pipeline(h);
    for (PipelineHandle& h : res.outputPipelines) pipeline(h);
    for (ShaderHandle& h : res.shaders) shader(h);
    for (ShaderHandle& h : res.psOutput) shader(h);
    shader(res.vsFullscreen);
    for (BufferHandle* h : { &res.work, &res.bins, &res.merged, &res.irradiance })
        buffer(*h);
    for (auto& view : res.views)
    {
        for (BufferHandle& h : view.states) buffer(h);
        ReleaseImage(device, view.image);
        view = {};
    }
    res.viewsWanted = 1u;
    res.traced = nullptr;
    // The final gather goes on; what it kept is old by now.
    if (const auto cache = res.surfaceCache.lock())
        for (auto& [key, view] : cache->views)
            if (view)
                view->historyValid = false;
    for (BufferHandle& h : res.constants) buffer(h);
    for (BufferHandle& h : res.lastViews) buffer(h);
}

bool CreateView(IDevice& device, Res::View& view)
{
    bool ok = true;
    for (BufferHandle& h : view.states)
    {
        h = CreateStorage(device, kStateWords, "RadianceCascades_State");
        ok = ok && h.IsValid();
    }
    return ok;
}

// The targets of an image in the size its passes last asked for.
bool CreateImage(IDevice& device, Res::View::Image& image)
{
    const uint32_t width = image.wantedWidth, height = image.wantedHeight;
    ReleaseImage(device, image);
    bool ok = true;
    for (RenderTargetHandle& h : image.targets)
    {
        RenderTargetDesc desc{};
        desc.width = width;
        desc.height = height;
        desc.colorFormat = Format::RGBA32_FLOAT;
        desc.hasDepth = false;
        desc.hasColor = true;
        desc.debugName = "RadianceCascades_Image";
        h = device.CreateRenderTarget(desc);
        ok = ok && h.IsValid();
    }
    image.width = image.wantedWidth = width;
    image.height = image.wantedHeight = height;
    return ok;
}

bool Create(Res& res)
{
    IDevice& device = *res.device;
    bool ok = true;
    for (uint32_t k = 0u; k < Res::kKernelCount; ++k)
    {
        const char* name = kRadianceCascadesKernelNames[k];
        res.shaders[k] = sc::CompileSurfaceCacheShader(device, assets::ShaderStage::Compute, kRadianceCascadesKernelHlsl[k], name);
        res.pipelines[k] = sc::CreateSurfaceCacheCompute(device, res.shaders[k], name);
        ok = ok && res.pipelines[k].IsValid();
    }
    res.vsFullscreen = sc::CompileSurfaceCacheShader(device, assets::ShaderStage::Vertex, sc::kFullscreenVsHlsl,
                                                     "radiance_cascades_fullscreen.vs");
    for (uint32_t i = 0u; i < Res::kOutputCount; ++i)
    {
        const char* name = kRadianceCascadesOutputNames[i];
        res.psOutput[i] = sc::CompileSurfaceCacheShader(device, assets::ShaderStage::Fragment, kRadianceCascadesOutputHlsl[i], name);
        res.outputPipelines[i] = sc::CreateSurfaceCacheFullscreen(device, res.vsFullscreen, res.psOutput[i], name, Format::RGBA32_FLOAT);
        ok = ok && res.outputPipelines[i].IsValid();
    }
    res.work = CreateStorage(device, kWorkWords, "RadianceCascades_Work");
    res.bins = CreateStorage(device, kBinWords, "RadianceCascades_Bins");
    res.merged = CreateStorage(device, Res::kBins, "RadianceCascades_Merged");
    res.irradiance = CreateStorage(device, kIrradianceWords, "RadianceCascades_Irradiance");
    for (BufferHandle h : { res.work, res.bins, res.merged, res.irradiance })
        ok = ok && h.IsValid();
    ok = ok && CreateView(device, res.views[0]);
    const auto createParams = [&](BufferHandle& cb, uint32_t stride, uint32_t count, const char* name)
    {
        BufferDesc desc{};
        desc.byteSize     = static_cast<uint64_t>(stride) * count;
        desc.stride       = stride;
        desc.type         = BufferType::Structured;
        desc.usage        = ResourceUsage::ShaderResource;
        desc.access       = MemoryAccess::CpuWrite;
        desc.initialState = ResourceState::ShaderRead;
        desc.debugName    = name;
        cb = device.CreateBuffer(desc);
        ok = ok && cb.IsValid();
    };
    for (BufferHandle& cb : res.constants)
        createParams(cb, sizeof(RadianceCascadesConstants), 1u, "RadianceCascades_Params");
    for (BufferHandle& cb : res.lastViews)
        createParams(cb, 4u * sizeof(float), kLastViewVectors, "RadianceCascades_LastView");
    if (ok)
        Debug::Log("RadianceCascadesFeature.cpp: ready, %.0f MB", static_cast<double>(RadianceCascadesMemory(1u)) / 1048576.0);
    return ok;
}

BufferHandle UploadConstants(Res& res, const RadianceCascadesConstants& c)
{
    res.constantIndex = (res.constantIndex + 1u) % static_cast<uint32_t>(res.constants.size());
    const BufferHandle cb = res.constants[res.constantIndex];
    res.device->UploadBufferData(cb, &c, sizeof(c));
    return cb;
}

// The surface cache of this view, once its radiance cache and camera are known.
const sc::SurfaceCacheFrameData* FrameOf(const rendergraph::RGExecContext& ec, const Res& res,
                                         const FrameGraphRuntimeBindings* bindings)
{
    if (!ec.cmd || !ec.device || !res.ready || !bindings || !bindings->resources.perFrameCB.IsValid())
        return nullptr;
    const auto* frame = bindings->scene.frameData.GetFrameData<sc::SurfaceCacheFrameData>();
    return frame && frame->world && frame->world->grid.ready && frame->view && frame->view->currentKnown ? frame : nullptr;
}

// Probe distances the last level of detail reaches from the camera: RC_REACH, doubled
// per level (RC_LODS).
constexpr float kLastLodReach = 28.0f * 8.0f;

// The probe spacing the passes use.
float SpacingOf(const Res& res) { return std::clamp(res.settings.spacing, 0.1f, 4.0f); }

// The data of this view, or null while it has none.
Res::View* FindView(Res& res, const sc::SurfaceCacheFrameData& frame)
{
    for (auto& view : res.views)
        if (view.states[0].IsValid() && view.view.lock() == frame.view)
            return &view;
    return nullptr;
}

// The data of this view. A new view takes an unused place or, without one, that
// of the view gone for longest; null while the place still needs its buffers.
Res::View* UseView(Res& res, const sc::SurfaceCacheFrameData& frame)
{
    const auto now = std::chrono::steady_clock::now();
    const auto old = [&](const Res::View& v)
    { return v.view.expired() || now - v.time > std::chrono::milliseconds(500); };
    auto* view = FindView(res, frame);
    if (!view)
    {
        view = &res.views[0];
        if (!old(*view))
        {
            view = &res.views[1];
            if (!view->states[0].IsValid())
            {
                res.viewsWanted = 2u;   // TickRadianceCascades
                return nullptr;
            }
            if (!old(*view) && res.views[0].time < view->time)
                view = &res.views[0];
        }
    }
    // Start anew for another view or world, after a pause, and when the light was
    // dropped (RequestSurfaceCacheReset clears historyValid; nobody else uses it
    // while the final gather rests), and for another probe spacing: the same key
    // then names another place, and the light kept would come from there.
    // Also after a camera jump beyond the reach of the last level of detail: the keys
    // repeat every 2048 / 256 probes (RcKey), so a probe far away could take the light
    // of an old one with the same key. Below that reach (224 probe distances in the
    // measure of RcMeasure, height counted twice) two probes with one key are at
    // least 256 - 112 - 2 * 14 - 1 probes apart on every level: they never meet.
    const float spacing = SpacingOf(res);
    const float* camera = frame.view->current.camera;
    const float jump = std::max({ std::abs(camera[0] - view->camera[0]), std::abs(camera[2] - view->camera[2]),
                                  2.0f * std::abs(camera[1] - view->camera[1]) });
    if (view->view.lock() != frame.view || view->world.lock() != frame.world || old(*view) || !frame.view->historyValid ||
        view->spacing != spacing || jump >= kLastLodReach * spacing)
    {
        view->known = false;
        view->image.valid = false;
        frame.view->historyValid = true;
    }
    view->spacing = spacing;
    std::copy_n(camera, 3u, view->camera);
    view->view = frame.view;
    view->world = frame.world;
    view->time = now;
    return view;
}

RadianceCascadesConstants MakeConstants(const Res& res, const float camera[3], uint32_t w, uint32_t h)
{
    RadianceCascadesConstants c{};
    std::copy_n(camera, 3u, c.camera);
    c.spacing = SpacingOf(res);
    c.size[0] = (w + 1u) / 2u;
    c.size[1] = (h + 1u) / 2u;
    return c;
}

// Fills the probes of the view from one ray per half-resolution texel. The surface
// cache is bound.
void TraceProbes(const rendergraph::RGExecContext& ec, Res& res, Res::View& view, const float camera[3],
                 uint32_t w, uint32_t h, bool msaa)
{
    constexpr ShaderStageMask stage = ShaderStageMask::Compute;
    ICommandList& cmd = *ec.cmd;
    const TextureHandle depth = sc::SurfaceCacheFrameTexture(ec, StandardFrameRecipeBuilder::kOpaqueDepthResource);
    if (!depth.IsValid())
        return;
    const auto now = std::chrono::steady_clock::now();
    RadianceCascadesConstants c = MakeConstants(res, camera, w, h);
    const float elapsed = std::chrono::duration<float>(now - view.traced).count();
    c.decay = view.known && res.settings.smoothing > 0.0f && elapsed < 0.5f ? std::exp(-elapsed / res.settings.smoothing) : 0.0f;
    c.frame = ++view.frame;
    view.current ^= 1u;
    view.traced = now;
    view.known = true;
    res.traced = &view;

    const BufferHandle uavs[kUavCount] = { view.states[view.current], res.work, res.bins, res.merged, res.irradiance };
    for (uint32_t i = 0u; i < kUavCount; ++i)
    {
        cmd.TransitionResource(uavs[i], ResourceState::ShaderRead, ResourceState::UnorderedAccess);
        cmd.SetUnorderedAccess(i, uavs[i], stage);
    }
    cmd.SetShaderResource(kStateSlot, view.states[view.current ^ 1u], stage);
    const auto run = [&](uint32_t kernel, uint32_t cascade, uint32_t x, uint32_t y = 1u)
    {
        const bool withDepth = kernel == Res::kMark || kernel == Res::kCount || kernel == Res::kTrace;
        c.cascade = cascade;
        cmd.SetPipeline(res.pipelines[kernel + (withDepth && msaa ? 1u : 0u)]);
        if (withDepth)
            cmd.SetShaderResource(TexSlots::PassSRV0, depth, stage);
        cmd.SetShaderResource(kParamsSlot, UploadConstants(res, c), stage);
        cmd.Dispatch(x, y, 1u);   // the backends put a UAV barrier after every dispatch
    };
    const auto timed = [&](const char* name, auto&& body)
    {
        const uint32_t part = ec.BeginGpuPart();
        body();
        ec.EndGpuPart(name, part);
    };
    const uint32_t gx = (c.size[0] + 7u) / 8u, gy = (c.size[1] + 7u) / 8u;
    timed("Probes", [&]
    {
        run(Res::kClear, 0u, Groups(Res::kTableWords));
        run(Res::kMark, 0u, gx, gy);
        run(Res::kCount, 0u, gx, gy);
        for (uint32_t i = 1u; i < Res::kCascades; ++i)
            run(Res::kGather, i, Groups(Res::kPool[i]));
        for (uint32_t i = 0u; i + 1u < Res::kCascades; ++i)
            run(Res::kChain, i, Groups(Res::kPool[i]));
        for (uint32_t i = 0u; i < Res::kCascades; ++i)
            run(Res::kClearBins, i, Groups(Bins(i)));
    });
    timed("Rays", [&]
    {
        run(Res::kEmitters, 0u, 1u);
        run(Res::kTrace, 0u, gx, gy);
    });
    timed("Emissive", [&] { run(Res::kEmissive, 0u, Res::kPool[0]); });
    timed("Merge", [&]
    {
        for (uint32_t i = 0u; i < Res::kCascades; ++i)
            run(Res::kAccumulate, i, Groups(Bins(i)));
        for (uint32_t i = Res::kCascades; i-- > 0u;)
            run(Res::kMerge, i, Bins(i) / 32u);
        run(Res::kIrradiance, 0u, Res::kPool[0]);
    });
    for (uint32_t i = 0u; i < kUavCount; ++i)
    {
        cmd.SetUnorderedAccess(i, BufferHandle::Invalid(), stage);
        cmd.TransitionResource(uavs[i], ResourceState::UnorderedAccess, ResourceState::ShaderRead);
    }
    cmd.SetShaderResource(kStateSlot, BufferHandle::Invalid(), stage);
    cmd.SetShaderResource(kParamsSlot, BufferHandle::Invalid(), stage);
    cmd.SetShaderResource(TexSlots::PassSRV0, TextureHandle::Invalid(), stage);
}

void ExecuteTrace(const rendergraph::RGExecContext& ec, Res& res, sc::SurfaceCacheGpuResources& cache,
                  const FrameGraphRuntimeBindings& bindings, const sc::SurfaceCacheFrameData& frame, uint32_t w, uint32_t h, bool msaa)
{
    constexpr ShaderStageMask stage = ShaderStageMask::Compute;
    res.traced = nullptr;
    auto* view = UseView(res, frame);
    if (!view || !sc::BindSurfaceCacheForTracing(ec, cache, bindings, *frame.world, stage, w, h, true))
        return;
    TraceProbes(ec, res, *view, frame.view->current.camera, w, h, msaa);
    sc::UnbindSurfaceCacheForTracing(ec, stage, true);
}

void ExecuteOutput(const rendergraph::RGExecContext& ec, Res& res, sc::SurfaceCacheGpuResources& cache,
                   const FrameGraphRuntimeBindings& bindings, const sc::SurfaceCacheFrameData& frame, uint32_t w, uint32_t h, bool msaa)
{
    ICommandList& cmd = *ec.cmd;
    constexpr ShaderStageMask stage = ShaderStageMask::Fragment;
    const TextureHandle depth = sc::SurfaceCacheFrameTexture(ec, StandardFrameRecipeBuilder::kOpaqueDepthResource);
    if (!depth.IsValid())
        return;
    cmd.SetPipeline(res.outputPipelines[Res::kOutput + (msaa ? 1u : 0u)]);
    if (!sc::BindSurfaceCacheForTracing(ec, cache, bindings, *frame.world, stage, w, h, false))
        return;
    // The probes this view just traced; a view without them reads the cells only.
    const auto* view = FindView(res, frame);
    const bool probes = view && res.traced == view;
    RadianceCascadesConstants c = MakeConstants(res, frame.view->current.camera, w, h);
    if (!probes)
        c.spacing = 0.0f;
    cmd.SetShaderResource(kParamsSlot, UploadConstants(res, c), stage);
    cmd.SetShaderResource(TexSlots::PassSRV0, depth, stage);
    cmd.SetShaderResource(kStateSlot, probes ? view->states[view->current] : res.bins, stage);
    cmd.SetShaderResource(kIrradianceSlot, res.irradiance, stage);
    const uint32_t part = ec.BeginGpuPart();
    cmd.Draw(3u, 1u, 0u, 0u);
    ec.EndGpuPart("Output", part);
    cmd.SetShaderResource(kIrradianceSlot, BufferHandle::Invalid(), stage);
    cmd.SetShaderResource(kStateSlot, BufferHandle::Invalid(), stage);
    cmd.SetShaderResource(TexSlots::PassSRV0, TextureHandle::Invalid(), stage);
    cmd.SetShaderResource(kParamsSlot, BufferHandle::Invalid(), stage);
    sc::UnbindSurfaceCacheForTracing(ec, stage, false);
}

// Blends the blurred light with that of the last frame, into the view's own image.
void ExecuteTemporal(const rendergraph::RGExecContext& ec, Res& res,
                     const FrameGraphRuntimeBindings& bindings, const sc::SurfaceCacheFrameData& frame, uint32_t w, uint32_t h)
{
    auto* view = FindView(res, frame);
    if (!view)
        return;
    auto& image = view->image;
    image.wantedWidth = w;
    image.wantedHeight = h;
    const TextureHandle light = sc::SurfaceCacheFrameTexture(ec, kHalfResources[2]);
    if (image.width != w || image.height != h || !light.IsValid())
    {
        image.valid = false;   // TickRadianceCascades makes the targets; the light as it is until then
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const float elapsed = std::chrono::duration<float>(now - image.time).count();
    const bool blend = image.valid && res.settings.smoothing > 0.0f;
    std::array<float, 4u * kLastViewVectors> last{};
    const auto& from = image.valid ? image.lastView : frame.view->current;
    std::copy_n(from.viewProj, 16u, last.data());
    std::copy_n(from.invViewProj, 16u, last.data() + 16u);
    std::copy_n(from.camera, 3u, last.data() + 32u);
    last[35] = blend ? 1.0f - std::exp(-elapsed / res.settings.smoothing) : 1.0f;
    std::copy_n(from.forward, 3u, last.data() + 36u);
    const BufferHandle movers = frame.world->grid.frameDirtyBoxes;
    last[39] = movers.IsValid() ? static_cast<float>(frame.world->grid.frameDirtyBoxCount) : 0.0f;
    res.lastViewIndex = (res.lastViewIndex + 1u) % static_cast<uint32_t>(res.lastViews.size());
    const BufferHandle lastView = res.lastViews[res.lastViewIndex];
    res.device->UploadBufferData(lastView, last.data(), sizeof(last));

    ICommandList& cmd = *ec.cmd;
    constexpr ShaderStageMask stage = ShaderStageMask::Fragment;
    const TextureHandle lastImage = ec.device->GetRenderTargetColorTexture(image.targets[image.current]);
    const uint32_t next = image.current ^ 1u;
    // Before the pass opens (Vulkan brings them into a layout to sample there) and
    // inside it (DX11 unbinds every texture when a pass opens).
    const auto bind = [&]
    {
        cmd.SetShaderResource(TexSlots::PassSRV1, light, stage);
        cmd.SetShaderResource(TexSlots::PassSRV2, lastImage, stage);
    };
    bind();
    const uint32_t part = ec.BeginGpuPart();
    ICommandList::RenderPassBeginInfo rp{};
    rp.renderTarget = image.targets[next];
    rp.clearColor = true;
    rp.clearDepth = false;
    cmd.BeginRenderPass(rp);
    cmd.SetViewport(0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f);
    cmd.SetScissor(0, 0, w, h);
    cmd.SetPipeline(res.outputPipelines[Res::kTemporal]);
    cmd.SetConstantBuffer(CBSlots::PerFrame, bindings.resources.perFrameCB, stage);
    bind();
    cmd.SetShaderResource(kLastViewSlot, lastView, stage);
    cmd.SetShaderResource(kMoversSlot, movers.IsValid() ? movers : lastView, stage);
    cmd.Draw(3u, 1u, 0u, 0u);
    cmd.EndRenderPass();
    ec.EndGpuPart("Temporal", part);
    cmd.SetShaderResource(kLastViewSlot, BufferHandle::Invalid(), stage);
    cmd.SetShaderResource(kMoversSlot, BufferHandle::Invalid(), stage);
    for (uint32_t slot : { TexSlots::PassSRV1, TexSlots::PassSRV2 })
        cmd.SetShaderResource(slot, TextureHandle::Invalid(), stage);
    // For the pass that follows, see bind.
    cmd.SetShaderResource(TexSlots::PassSRV1, ec.device->GetRenderTargetColorTexture(image.targets[next]), stage);

    image.current = next;
    image.valid = true;
    image.lastView = frame.view->current;
    image.time = now;
}

// Blur and upsampling: one texture along the surfaces into the next.
void ExecuteFilter(const rendergraph::RGExecContext& ec, const Res& res,
                   const FrameGraphRuntimeBindings& bindings, uint32_t output, TextureHandle light)
{
    ICommandList& cmd = *ec.cmd;
    constexpr ShaderStageMask stage = ShaderStageMask::Fragment;
    const bool withDepth = output >= Res::kUpsample;
    const TextureHandle depth = withDepth ? sc::SurfaceCacheFrameTexture(ec, StandardFrameRecipeBuilder::kOpaqueDepthResource)
                                          : TextureHandle::Invalid();
    if ((withDepth && !depth.IsValid()) || !light.IsValid())
        return;
    cmd.SetPipeline(res.outputPipelines[output]);
    cmd.SetConstantBuffer(CBSlots::PerFrame, bindings.resources.perFrameCB, stage);
    if (withDepth)
        cmd.SetShaderResource(TexSlots::PassSRV0, depth, stage);
    cmd.SetShaderResource(TexSlots::PassSRV1, light, stage);
    cmd.Draw(3u, 1u, 0u, 0u);
    if (withDepth)
        cmd.SetShaderResource(TexSlots::PassSRV0, TextureHandle::Invalid(), stage);
    cmd.SetShaderResource(TexSlots::PassSRV1, TextureHandle::Invalid(), stage);
}

class RadianceCascadesGather final : public sc::ISurfaceCacheGather
{
public:
    explicit RadianceCascadesGather(std::shared_ptr<Res> resources) : m_resources(std::move(resources)) {}

    bool IsActive() const noexcept override { return m_resources->ready; }

    void BuildGather(const PassBuildContext& ctx, const std::string& resolveToken) const override
    {
        const uint32_t w = std::max(ctx.frame.viewportWidth, 1u);
        const uint32_t h = std::max(ctx.frame.viewportHeight, 1u);
        // Half resolution first, blurred along the surfaces, then to full.
        const uint32_t halfW = (w + 1u) / 2u;
        const uint32_t halfH = (h + 1u) / 2u;
        const bool msaa = ctx.frame.msaaSamples > 1u;
        const std::string target(sc::kSurfaceCacheGiResource);
        const auto addPass = [&](const char* name, const char* executor, const std::string& output, uint32_t width, uint32_t height)
        {
            ctx.recipe.resources.push_back(FrameRecipeResourceDesc{ output, false, width, height, Format::RGBA32_FLOAT,
                                                                    RGResourceKind::ColorTexture });
            FrameRecipePassDesc pass{};
            pass.name = name;
            pass.executorName = executor;
            pass.accesses.push_back({ resolveToken, FrameRecipeAccessKind::ReadTexture });
            pass.accesses.push_back({ StandardFrameRecipeBuilder::kOpaqueDepthResource, FrameRecipeAccessKind::ReadDepthStencil });
            pass.accesses.push_back({ output, FrameRecipeAccessKind::WriteRenderTarget });
            pass.renderPass.enabled = true;
            pass.renderPass.targetResourceName = output;
            pass.renderPass.viewportWidth = width;
            pass.renderPass.viewportHeight = height;
            pass.renderPass.clearColor = true;   // 0 = GI not applied
            ctx.recipe.passes.push_back(std::move(pass));
        };
        addPass("RadianceCascades", kOutputExecutor, kHalfResources[0], halfW, halfH);
        ctx.recipe.passes.back().preRenderPassExecutorName = kTraceExecutor;
        constexpr const char* kFilterPasses[3] = { "RadianceCascadesBlurX", "RadianceCascadesBlurY", "RadianceCascadesUpsample" };
        for (uint32_t i = 0u; i < 3u; ++i)
        {
            addPass(kFilterPasses[i], kFilterExecutors[i], i < 2u ? std::string(kHalfResources[i + 1u]) : target,
                    i < 2u ? halfW : w, i < 2u ? halfH : h);
            ctx.recipe.passes.back().accesses.push_back({ kHalfResources[i], FrameRecipeAccessKind::ReadTexture });
        }
        ctx.recipe.passes.back().preRenderPassExecutorName = kTemporalExecutor;
        ctx.recipe.opaqueInputs.push_back({ target, TexSlots::GlobalIllumination });

        auto res = m_resources;
        auto bindings = ctx.frame.runtimeBindings;
        ctx.callbacks.Register(kTraceExecutor, [res, bindings, w, h, msaa](const rendergraph::RGExecContext& ec)
        {
            const auto cache = res->surfaceCache.lock();
            if (const auto* frame = FrameOf(ec, *res, bindings.get()); frame && cache)
                ExecuteTrace(ec, *res, *cache, *bindings, *frame, w, h, msaa);
        });
        ctx.callbacks.Register(kOutputExecutor, [res, bindings, w, h, msaa](const rendergraph::RGExecContext& ec)
        {
            const auto cache = res->surfaceCache.lock();
            if (const auto* frame = FrameOf(ec, *res, bindings.get()); frame && cache)
                ExecuteOutput(ec, *res, *cache, *bindings, *frame, w, h, msaa);
        });
        ctx.callbacks.Register(kTemporalExecutor, [res, bindings, halfW, halfH](const rendergraph::RGExecContext& ec)
        {
            if (const auto* frame = FrameOf(ec, *res, bindings.get()))
                ExecuteTemporal(ec, *res, *bindings, *frame, halfW, halfH);
        });
        for (uint32_t i = 0u; i < 3u; ++i)
        {
            const uint32_t output = i < 2u ? Res::kBlurX + i : Res::kUpsample + (msaa ? 1u : 0u);
            ctx.callbacks.Register(kFilterExecutors[i], [res, bindings, output, i](const rendergraph::RGExecContext& ec)
            {
                const auto* frame = FrameOf(ec, *res, bindings.get());
                if (!frame)
                    return;
                TextureHandle light = sc::SurfaceCacheFrameTexture(ec, kHalfResources[i]);
                if (const auto* view = i == 2u ? FindView(*res, *frame) : nullptr; view && view->image.valid)
                    light = ec.device->GetRenderTargetColorTexture(view->image.targets[view->image.current]);
                ExecuteFilter(ec, *res, *bindings, output, light);
            });
        }
    }

private:
    std::shared_ptr<Res> m_resources;
};

class RadianceCascadesFeature final : public IEngineFeature
{
public:
    explicit RadianceCascadesFeature(std::shared_ptr<sc::SurfaceCacheGpuResources> surfaceCache)
        : m_resources(std::make_shared<Res>())
    {
        m_resources->surfaceCache = surfaceCache;
        if (surfaceCache)
            surfaceCache->externalGather = std::make_shared<RadianceCascadesGather>(m_resources);
    }

    std::string_view GetName() const noexcept override { return "krom-radiance-cascades"; }
    FeatureID GetID() const noexcept override { return FeatureID::FromString("krom-radiance-cascades"); }
    // Nothing of its own in the frame: the surface cache calls the gather.
    void Register(FeatureRegistrationContext&) override {}

    bool Initialize(const FeatureInitializationContext& context) override
    {
        m_resources->device = &context.device;
        return true;
    }

    void Shutdown(const FeatureShutdownContext&) override
    {
        Release(*m_resources);
        m_resources->device = nullptr;
        if (const auto cache = m_resources->surfaceCache.lock())
            cache->externalGather.reset();
    }

    [[nodiscard]] std::shared_ptr<Res> GetResources() const noexcept { return m_resources; }

private:
    std::shared_ptr<Res> m_resources;
};

} // namespace

uint64_t RadianceCascadesMemory(uint32_t views)
{
    const uint64_t shared = kWorkWords + kBinWords + Res::kBins + kIrradianceWords;
    return (shared + 2ull * kStateWords * views) * sizeof(uint32_t);
}

std::unique_ptr<IEngineFeature> CreateRadianceCascadesFeature(std::shared_ptr<sc::SurfaceCacheGpuResources> surfaceCache,
                                                              std::shared_ptr<Res>* outResources)
{
    auto feature = std::make_unique<RadianceCascadesFeature>(std::move(surfaceCache));
    if (outResources)
        *outResources = feature->GetResources();
    return feature;
}

void TickRadianceCascades(Res& res)
{
    const auto cache = res.surfaceCache.lock();
    const bool wanted = res.device && cache && cache->supported && res.settings.enabled &&
                        cache->settings.enabled && cache->settings.apply;
    if (!wanted)
    {
        if (res.ready)
        {
            Release(res);
            Debug::Log("RadianceCascadesFeature.cpp: off, GPU data released");
        }
        res.failed = false;
        return;
    }
    if (res.failed)
        return;
    if (res.ready)
    {
        if (res.viewsWanted >= 2u && !res.views[1].states[0].IsValid())
            res.ready = CreateView(*res.device, res.views[1]);
        for (auto& view : res.views)
            if (view.image.width != view.image.wantedWidth || view.image.height != view.image.wantedHeight)
                res.ready = CreateImage(*res.device, view.image) && res.ready;
    }
    else
        res.ready = Create(res);
    if (!res.ready)
    {
        Debug::LogError("RadianceCascadesFeature.cpp: could not be created, the final gather stays on");
        Release(res);
        res.failed = true;
    }
}

} // namespace engine::renderer::addons::radiance_cascades
