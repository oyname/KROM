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
#include <cstdlib>
#include <string>

namespace engine::renderer::addons::radiance_cascades {

namespace sc = surface_cache;

const char* const kRadianceCascadesKernelHlsl[RadianceCascadesResources::kKernelCount] = {
    "#define RC_LINKS 1\n#include \"radiance_cascades.hlsl\"\n",
    "#define RC_TRACE 1\n#include \"radiance_cascades.hlsl\"\n",
    "#define RC_INTEGRATE 1\n#include \"radiance_cascades.hlsl\"\n",
};
const char* const kRadianceCascadesKernelNames[RadianceCascadesResources::kKernelCount] = {
    "radiance_cascades_links.cs", "radiance_cascades_trace.cs", "radiance_cascades_integrate.cs" };
const char* const kRadianceCascadesOutputHlsl[RadianceCascadesResources::kOutputCount] = {
    "#define RC_OUTPUT 1\n#include \"radiance_cascades.hlsl\"\n",
    "#define RC_OUTPUT 1\n#define SC_APPLY_MSAA 1\n#include \"radiance_cascades.hlsl\"\n",
    "#define RC_BLUR_X 1\n#include \"radiance_cascades.hlsl\"\n",
    "#define RC_BLUR_Y 1\n#include \"radiance_cascades.hlsl\"\n",
    "#define RC_UPSAMPLE 1\n#include \"radiance_cascades.hlsl\"\n",
    "#define RC_UPSAMPLE 1\n#define SC_APPLY_MSAA 1\n#include \"radiance_cascades.hlsl\"\n",
    "#define RC_TEMPORAL 1\n#include \"radiance_cascades.hlsl\"\n",
};
const char* const kRadianceCascadesOutputNames[RadianceCascadesResources::kOutputCount] = {
    "radiance_cascades_output.ps", "radiance_cascades_output_ms.ps",
    "radiance_cascades_blur_x.ps", "radiance_cascades_blur_y.ps",
    "radiance_cascades_upsample.ps", "radiance_cascades_upsample_ms.ps", "radiance_cascades_temporal.ps" };

namespace {

constexpr const char* kTraceExecutor  = "frame.radiance_cascades.trace";
constexpr const char* kOutputExecutor = "frame.radiance_cascades.output";
constexpr const char* kTemporalExecutor = "frame.radiance_cascades.temporal";
constexpr const char* kFilterExecutors[3] = { "frame.radiance_cascades.blur_x", "frame.radiance_cascades.blur_y",
                                              "frame.radiance_cascades.upsample" };
constexpr const char* kHalfResources[3] = { "RadianceCascadesHalf", "RadianceCascadesBlurX", "RadianceCascadesBlurY" };
// psOutput, outputPipelines: each [+ 1] for an MSAA depth buffer where one is read.
enum Output : uint32_t { kOutputPixel = 0u, kOutputBlurX = 2u, kOutputBlurY = 3u, kOutputUpsample = 4u, kOutputTemporal = 6u };
constexpr uint32_t kGroup = 64u;
constexpr uint32_t kConstantCopies = 128u;  // up to 15 per view and frame
constexpr uint32_t kLightSlot = 6u;         // BufSRV slot of the output pass
constexpr uint32_t kHistorySlot = 6u;       // the integrate pass
constexpr uint32_t kMoversSlot = 5u;        // the temporal pass
constexpr uint32_t kLastViewSlot = 6u;      // the temporal pass
constexpr uint32_t kLastViewVectors = 10u;
constexpr uint32_t kParamsSlot = 7u;        // every pass
constexpr uint32_t kProbeWords = 17u;       // RC_PROBE_WORDS
constexpr uint32_t kHistoryWords = 25u;     // RC_HISTORY_WORDS
// Steps of computing a level, one per frame for the outer levels. In the finest level
// each traces the cascade kCascades - 1 - step. In the others the first traces cascade
// kOuterFar, each of the rest a third of cascade 0. The last one integrates.
enum Step : uint32_t { kStepFirst = 1u, kStepLast = 8u, kStepAll = 15u };
static_assert(RadianceCascadesResources::kJobSteps == RadianceCascadesResources::kCascades);
constexpr uint32_t kOuterFar = 2u;          // RC_OUTER_FAR
constexpr uint32_t kOuterParts = RadianceCascadesResources::kJobSteps - 1u;
static_assert(RadianceCascadesResources::kDim[2] % kOuterParts == 0u);

uint32_t ProbeCount(uint32_t cascade)
{
    const auto& d = RadianceCascadesResources::kDim;
    return (d[0] >> cascade) * (d[1] >> cascade) * (d[2] >> cascade);
}
uint32_t RayCount(uint32_t cascade) { return ProbeCount(cascade) * (16u << (2u * cascade)); }
uint32_t Groups(uint32_t threads) { return (threads + kGroup - 1u) / kGroup; }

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

void ReleaseImage(IDevice& device, RadianceCascadesResources::View::Image& image)
{
    for (RenderTargetHandle& h : image.targets)
        if (h.IsValid())
            device.DestroyRenderTarget(h);
    image = {};
}

void Release(RadianceCascadesResources& res)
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
    buffer(res.frameWork.links);
    buffer(res.frameWork.radiance);
    for (auto& view : res.views)
    {
        buffer(view.light);
        for (BufferHandle& h : view.histories) buffer(h);
        buffer(view.work.links);
        buffer(view.work.radiance);
        ReleaseImage(device, view.image);
        view = {};
    }
    res.viewsWanted = 1u;
    // The final gather goes on; what it kept is old by now.
    if (const auto cache = res.surfaceCache.lock())
        for (auto& [key, view] : cache->views)
            if (view)
                view->historyValid = false;
    for (BufferHandle& h : res.constants) buffer(h);
    res.constants.clear();
    for (BufferHandle& cb : res.lastViews) buffer(cb);
}

bool CreateWork(IDevice& device, RadianceCascadesResources::Work& work)
{
    uint64_t probes = 0u, rays = 0u;
    for (uint32_t i = 0u; i < RadianceCascadesResources::kCascades; ++i)
    {
        probes += ProbeCount(i);
        rays += RayCount(i);
    }
    work.links = CreateStorage(device, probes, "RadianceCascades_Links");
    work.radiance = CreateStorage(device, rays, "RadianceCascades_Radiance");
    return work.links.IsValid() && work.radiance.IsValid();
}

bool CreateView(IDevice& device, RadianceCascadesResources::View& view)
{
    constexpr uint64_t kLevels = RadianceCascadesResources::kLevels;
    view.light = CreateStorage(device, kLevels * kProbeWords * ProbeCount(0u), "RadianceCascades_Light");
    bool ok = view.light.IsValid() && CreateWork(device, view.work);
    for (BufferHandle& h : view.histories)
    {
        h = CreateStorage(device, kLevels * kHistoryWords * ProbeCount(0u), "RadianceCascades_History");
        ok = ok && h.IsValid();
    }
    return ok;
}

// The targets of an image in the size its passes last asked for.
bool CreateImage(IDevice& device, RadianceCascadesResources::View::Image& image)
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

bool SplitWanted();   // SPLIT-TRIAL
void CreateSplit(RadianceCascadesResources& res);   // SPLIT-TRIAL

bool Create(RadianceCascadesResources& res)
{
    IDevice& device = *res.device;
    bool ok = true;
    for (uint32_t k = 0u; k < RadianceCascadesResources::kKernelCount; ++k)
    {
        const char* name = kRadianceCascadesKernelNames[k];
        res.shaders[k] = sc::CompileSurfaceCacheShader(device, assets::ShaderStage::Compute, kRadianceCascadesKernelHlsl[k], name);
        res.pipelines[k] = sc::CreateSurfaceCacheCompute(device, res.shaders[k], name);
        ok = ok && res.pipelines[k].IsValid();
    }
    res.vsFullscreen = sc::CompileSurfaceCacheShader(device, assets::ShaderStage::Vertex, sc::kFullscreenVsHlsl,
                                                     "radiance_cascades_fullscreen.vs");
    for (uint32_t i = 0u; i < RadianceCascadesResources::kOutputCount; ++i)
    {
        const char* name = kRadianceCascadesOutputNames[i];
        res.psOutput[i] = sc::CompileSurfaceCacheShader(device, assets::ShaderStage::Fragment, kRadianceCascadesOutputHlsl[i], name);
        res.outputPipelines[i] = sc::CreateSurfaceCacheFullscreen(device, res.vsFullscreen, res.psOutput[i], name, Format::RGBA32_FLOAT);
        ok = ok && res.outputPipelines[i].IsValid();
    }
    ok = ok && CreateWork(device, res.frameWork) && CreateView(device, res.views[0]);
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
    res.constants.resize(kConstantCopies);
    for (BufferHandle& cb : res.constants)
        createParams(cb, sizeof(RadianceCascadesConstants), RadianceCascadesResources::kLevels, "RadianceCascades_Params");
    for (BufferHandle& cb : res.lastViews)
        createParams(cb, 4u * sizeof(float), kLastViewVectors, "RadianceCascades_LastView");
    if (ok && SplitWanted())
        CreateSplit(res);
    if (ok)
        Debug::Log("RadianceCascadesFeature.cpp: ready, %u levels, %u probes each in the finest cascade",
                   res.settings.levels, ProbeCount(0u));
    return ok;
}

// SPLIT-TRIAL begin: only with the environment variable KROM_RC_SPLIT.
struct SplitTrial
{
    enum K : uint32_t { Clear, Mark, Count, Chain, ClearBins, Trace, Accumulate, Merge, Irradiance, Output, KCount };
    std::array<std::array<ShaderHandle, 2>, KCount> shaders{};
    std::array<std::array<PipelineHandle, 2>, KCount> pipelines{};
    std::array<BufferHandle, 2> states{};
    BufferHandle work, bins, merged, irradiance;
    uint32_t current = 0u, frame = 0u;
    bool ready = false, known = false;
    std::chrono::steady_clock::time_point time{};
};
SplitTrial g_split;
bool SplitWanted() { static const bool on = std::getenv("KROM_RC_SPLIT") != nullptr; return on; }
constexpr uint32_t kSplitPool[4] = { 16384u, 8192u, 2048u, 512u };
constexpr uint32_t kSplitTable = 4u * (131072u + 16384u + 2048u + 256u);
constexpr uint32_t kSplitSlots = 27136u;
constexpr uint32_t kSplitBins = 3670016u;

void CreateSplit(RadianceCascadesResources& res)
{
    IDevice& device = *res.device;
    auto& t = g_split;
    static const char* const kDefines[SplitTrial::KCount] = { "SP_CLEAR", "SP_MARK", "SP_COUNT", "SP_CHAIN", "SP_CLEARBINS",
        "SP_TRACE", "SP_ACCUMULATE", "SP_MERGE", "SP_IRRADIANCE", "SP_OUTPUT" };
    bool ok = true;
    for (uint32_t k = 0u; k < SplitTrial::KCount; ++k)
        for (uint32_t ms = 0u; ms < 2u; ++ms)
        {
            const bool depth = k == SplitTrial::Mark || k == SplitTrial::Count || k == SplitTrial::Trace || k == SplitTrial::Output;
            if (ms != 0u && !depth)
                continue;
            const std::string source = std::string("#define ") + kDefines[k] + " 1\n" + (ms ? "#define SC_APPLY_MSAA 1\n" : "") +
                                       "#include \"radiance_cascades_split.hlsl\"\n";
            const std::string name = std::string("split_") + kDefines[k] + (ms ? "_ms" : "");
            const bool pixel = k == SplitTrial::Output;
            t.shaders[k][ms] = sc::CompileSurfaceCacheShader(device, pixel ? assets::ShaderStage::Fragment : assets::ShaderStage::Compute,
                                                             source.c_str(), name.c_str());
            t.pipelines[k][ms] = pixel
                ? sc::CreateSurfaceCacheFullscreen(device, res.vsFullscreen, t.shaders[k][ms], name.c_str(), Format::RGBA32_FLOAT)
                : sc::CreateSurfaceCacheCompute(device, t.shaders[k][ms], name.c_str());
            ok = ok && t.pipelines[k][ms].IsValid();
        }
    if (!t.work.IsValid())
    {
        for (BufferHandle& h : t.states)
            h = CreateStorage(device, kSplitTable + kSplitSlots + 3ull * kSplitBins, "Split_State");
        t.work = CreateStorage(device, 16u + 4u * kSplitSlots, "Split_Work");
        t.bins = CreateStorage(device, 4ull * kSplitBins, "Split_Bins");
        t.merged = CreateStorage(device, kSplitBins, "Split_Merged");
        t.irradiance = CreateStorage(device, 128ull * kSplitPool[0], "Split_Irradiance");
    }
    t.ready = ok;
    t.known = false;
    Debug::Log("RadianceCascadesFeature.cpp: split trial %s", ok ? "on" : "failed");
}

BufferHandle UploadConstants(RadianceCascadesResources& res, const RadianceCascadesConstants* c, uint32_t count)
{
    res.constantIndex = (res.constantIndex + 1u) % kConstantCopies;
    const BufferHandle cb = res.constants[res.constantIndex];
    res.device->UploadBufferData(cb, c, sizeof(*c) * count);
    return cb;
}

// The surface cache of this view, once its radiance cache and camera are known.
const sc::SurfaceCacheFrameData* FrameOf(const rendergraph::RGExecContext& ec, const RadianceCascadesResources& res,
                                         const FrameGraphRuntimeBindings* bindings)
{
    if (!ec.cmd || !ec.device || !res.ready || !bindings || !bindings->resources.perFrameCB.IsValid())
        return nullptr;
    const auto* frame = bindings->scene.frameData.GetFrameData<sc::SurfaceCacheFrameData>();
    return frame && frame->world && frame->world->grid.ready && frame->view && frame->view->currentKnown ? frame : nullptr;
}

uint32_t LevelCount(const RadianceCascadesResources& res)
{
    return std::clamp(res.settings.levels, 1u, RadianceCascadesResources::kLevels);
}

// The data of this view, or null while it has none.
RadianceCascadesResources::View* FindView(RadianceCascadesResources& res, const sc::SurfaceCacheFrameData& frame)
{
    for (auto& view : res.views)
        if (view.light.IsValid() && view.view.lock() == frame.view)
            return &view;
    return nullptr;
}

// The data of this view. A new view takes an unused place or, without one, that
// of the view gone for longest; null while the place still needs its buffers.
RadianceCascadesResources::View* UseView(RadianceCascadesResources& res, const sc::SurfaceCacheFrameData& frame)
{
    const auto now = std::chrono::steady_clock::now();
    const auto old = [&](const RadianceCascadesResources::View& v)
    { return v.view.expired() || now - v.time > std::chrono::milliseconds(500); };
    auto* view = FindView(res, frame);
    if (!view)
    {
        view = &res.views[0];
        if (!old(*view))
        {
            view = &res.views[1];
            if (!view->light.IsValid())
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
    // while the final gather rests).
    if (view->view.lock() != frame.view || view->world.lock() != frame.world || old(*view) || !frame.view->historyValid)
    {
        view->levels = {};
        view->jobStep = 0u;
        view->image.valid = false;
        frame.view->historyValid = true;
    }
    view->view = frame.view;
    view->world = frame.world;
    view->time = now;
    return view;
}

// Whether what level holds can be read and blended with for the volume c.
bool LevelUsable(const RadianceCascadesResources::View::Level& level, const RadianceCascadesConstants& c)
{
    if (level.spacing != c.spacing)
        return false;
    for (uint32_t k = 0u; k < 3u; ++k)
        if (std::abs(c.origin[k] - level.origin[k]) >= 0.5f * static_cast<float>(c.dim[k]) * c.spacing)
            return false;
    return true;
}

// The last step of c is about to run: c gets the blend weight and the shift of the
// volume since the level's last result, the level the place of the new one.
void PublishLevel(const RadianceCascadesSettings& settings, RadianceCascadesResources::View::Level& level,
                  RadianceCascadesConstants& c)
{
    const auto now = std::chrono::steady_clock::now();
    const float smoothing = c.level == 0u ? settings.smoothing : settings.outerSmoothing;
    const bool usable = LevelUsable(level, c) && smoothing > 0.0f;
    c.blend = usable ? 1.0f - std::exp(-std::chrono::duration<float>(now - level.time).count() / smoothing) : 1.0f;
    for (uint32_t k = 0u; k < 3u; ++k)
    {
        c.historyShift[k] = usable ? static_cast<int32_t>(std::lround((c.origin[k] - level.origin[k]) / c.spacing)) : 0;
        level.origin[k] = c.origin[k];
    }
    level.spacing = c.spacing;
    level.time = now;
    level.current ^= 1u;
}

// Runs the given steps for the level and volume in c.
void ComputeLevel(const rendergraph::RGExecContext& ec, RadianceCascadesResources& res, RadianceCascadesResources::View& view,
                  const RadianceCascadesResources::Work& work, RadianceCascadesConstants c, uint32_t steps)
{
    constexpr uint32_t kCascades = RadianceCascadesResources::kCascades;
    constexpr ShaderStageMask stage = ShaderStageMask::Compute;
    ICommandList& cmd = *ec.cmd;
    auto& level = view.levels[c.level];
    if (steps & kStepLast)
        PublishLevel(res.settings, level, c);
    const BufferHandle uavs[4] = { work.links, work.radiance, view.light, view.histories[level.current] };
    const uint32_t uavCount = (steps & kStepLast) ? 4u : 2u;
    for (uint32_t i = 0u; i < uavCount; ++i)
    {
        cmd.TransitionResource(uavs[i], ResourceState::ShaderRead, ResourceState::UnorderedAccess);
        cmd.SetUnorderedAccess(i, uavs[i], stage);
    }
    const auto dispatch = [&](uint32_t kernel, uint32_t cascade, uint32_t threads, uint32_t firstRay = 0u)
    {
        c.cascade = cascade;
        c.firstRay = firstRay;
        cmd.SetPipeline(res.pipelines[kernel]);
        cmd.SetShaderResource(kParamsSlot, UploadConstants(res, &c, 1u), stage);
        cmd.Dispatch(Groups(threads), 1u, 1u);   // the backends put a UAV barrier after every dispatch
    };
    // The finest level in detail, the outer ones as one part.
    const bool detail = c.level == 0u;
    const uint32_t whole = detail ? 0u : ec.BeginGpuPart();
    const auto timed = [&](const char* name, auto&& run)
    {
        const uint32_t part = detail ? ec.BeginGpuPart() : 0u;
        run();
        if (detail)
            ec.EndGpuPart(name, part);
    };
    static const char* const kPartNames[kCascades] = { "Cascade0", "Cascade1", "Cascade2", "Cascade3" };
    for (uint32_t step = 0u; step < kCascades; ++step)
    {
        if (!(steps & (1u << step)))
            continue;
        if ((1u << step) == kStepFirst)
            timed("Links", [&]
            {
                for (uint32_t l = 0u; l < (detail ? kCascades - 1u : 1u); ++l)
                    dispatch(RadianceCascadesResources::kLinks, l, ProbeCount(l));
            });
        if (!detail)
        {
            const uint32_t rays = RayCount(0u) / kOuterParts;
            if (step == 0u)
                dispatch(RadianceCascadesResources::kTrace, kOuterFar, RayCount(kOuterFar));
            else
                dispatch(RadianceCascadesResources::kTrace, 0u, rays, (step - 1u) * rays);
            continue;
        }
        const uint32_t i = kCascades - 1u - step;
        timed(kPartNames[i], [&] { dispatch(RadianceCascadesResources::kTrace, i, RayCount(i)); });
    }
    if (steps & kStepLast)
        timed("Integrate", [&]
        {
            cmd.SetShaderResource(kHistorySlot, view.histories[level.current ^ 1u], stage);
            dispatch(RadianceCascadesResources::kIntegrate, 0u, ProbeCount(0u));
            cmd.SetShaderResource(kHistorySlot, BufferHandle::Invalid(), stage);
        });
    if (!detail)
        ec.EndGpuPart("OuterLevel", whole);
    for (uint32_t i = 0u; i < uavCount; ++i)
    {
        cmd.SetUnorderedAccess(i, BufferHandle::Invalid(), stage);
        cmd.TransitionResource(uavs[i], ResourceState::UnorderedAccess, ResourceState::ShaderRead);
    }
    cmd.SetShaderResource(kParamsSlot, BufferHandle::Invalid(), stage);
}

// One frame's share of the outer levels.
void ComputeOuterLevels(const rendergraph::RGExecContext& ec, RadianceCascadesResources& res,
                        RadianceCascadesResources::View& view, const float camera[3])
{
    const uint32_t levels = LevelCount(res);
    // A level with nothing to show (the first frames, a jump of the camera) is
    // computed in one go, one per frame.
    for (uint32_t l = 1u; l < levels; ++l)
    {
        const RadianceCascadesConstants c = MakeRadianceCascadesConstants(res.settings, camera, l);
        if (LevelUsable(view.levels[l], c))
            continue;
        if (view.job.level == l)
            view.jobStep = 0u;
        ComputeLevel(ec, res, view, res.frameWork, c, kStepAll);
        return;
    }
    if (levels < 2u)
        return;
    if (view.job.level >= levels)
        view.jobStep = 0u;
    if (view.jobStep == 0u)
        view.job = MakeRadianceCascadesConstants(res.settings, camera, view.job.level + 1u < levels ? view.job.level + 1u : 1u);
    ComputeLevel(ec, res, view, view.work, view.job, 1u << view.jobStep);
    view.jobStep = (view.jobStep + 1u) % RadianceCascadesResources::kJobSteps;
}

RadianceCascadesConstants SplitConstants(const RadianceCascadesResources& res, const float camera[3], uint32_t w, uint32_t h)
{
    RadianceCascadesConstants c{};
    std::copy_n(camera, 3u, c.origin);
    c.spacing = res.settings.spacing;
    c.level = g_split.frame;
    c.firstRay = (w + 1u) / 2u;
    c.pad[0] = (h + 1u) / 2u;
    return c;
}

// The surface cache is bound.
void ExecuteSplit(const rendergraph::RGExecContext& ec, RadianceCascadesResources& res, const float camera[3],
                  uint32_t w, uint32_t h, bool msaa)
{
    constexpr ShaderStageMask stage = ShaderStageMask::Compute;
    ICommandList& cmd = *ec.cmd;
    auto& t = g_split;
    const TextureHandle depth = sc::SurfaceCacheFrameTexture(ec, StandardFrameRecipeBuilder::kOpaqueDepthResource);
    if (!depth.IsValid())
        return;
    const auto now = std::chrono::steady_clock::now();
    t.current ^= 1u;
    ++t.frame;
    RadianceCascadesConstants c = SplitConstants(res, camera, w, h);
    const float elapsed = std::chrono::duration<float>(now - t.time).count();
    c.blend = t.known && res.settings.smoothing > 0.0f && elapsed < 0.5f ? std::exp(-elapsed / res.settings.smoothing) : 0.0f;
    t.time = now;
    t.known = true;
    const BufferHandle uavs[5] = { t.states[t.current], t.work, t.bins, t.merged, t.irradiance };
    for (uint32_t i = 0u; i < 5u; ++i)
    {
        cmd.TransitionResource(uavs[i], ResourceState::ShaderRead, ResourceState::UnorderedAccess);
        cmd.SetUnorderedAccess(i, uavs[i], stage);
    }
    cmd.SetShaderResource(kHistorySlot, t.states[t.current ^ 1u], stage);
    const auto run = [&](uint32_t k, uint32_t cascade, uint32_t x, uint32_t y = 1u)
    {
        const bool withDepth = k == SplitTrial::Mark || k == SplitTrial::Count || k == SplitTrial::Trace;
        c.cascade = cascade;
        cmd.SetPipeline(t.pipelines[k][withDepth && msaa ? 1u : 0u]);
        if (withDepth)
            cmd.SetShaderResource(TexSlots::PassSRV0, depth, stage);
        cmd.SetShaderResource(kParamsSlot, UploadConstants(res, &c, 1u), stage);
        cmd.Dispatch(x, y, 1u);
    };
    const auto timed = [&](const char* name, auto&& body)
    {
        const uint32_t part = ec.BeginGpuPart();
        body();
        ec.EndGpuPart(name, part);
    };
    const uint32_t gx = (c.firstRay + 7u) / 8u, gy = (c.pad[0] + 7u) / 8u;
    const auto bins = [&](uint32_t i) { return kSplitPool[i] * (32u << (2u * i)); };
    timed("Clear", [&] { run(SplitTrial::Clear, 0u, Groups(kSplitTable)); });
    timed("Mark", [&] { run(SplitTrial::Mark, 0u, gx, gy); });
    timed("Count", [&]
    {
        run(SplitTrial::Count, 0u, gx, gy);
        for (uint32_t i = 0u; i < 3u; ++i)
            run(SplitTrial::Chain, i, Groups(kSplitPool[i]));
    });
    timed("ClearBins", [&] { for (uint32_t i = 0u; i < 4u; ++i) run(SplitTrial::ClearBins, i, Groups(bins(i))); });
    timed("Rays", [&] { run(SplitTrial::Trace, 0u, gx, gy); });
    timed("Accumulate", [&] { for (uint32_t i = 0u; i < 4u; ++i) run(SplitTrial::Accumulate, i, Groups(bins(i))); });
    timed("Merge", [&] { for (uint32_t i = 4u; i-- > 0u;) run(SplitTrial::Merge, i, bins(i) / 32u); });
    timed("Irradiance", [&] { run(SplitTrial::Irradiance, 0u, kSplitPool[0]); });
    for (uint32_t i = 0u; i < 5u; ++i)
    {
        cmd.SetUnorderedAccess(i, BufferHandle::Invalid(), stage);
        cmd.TransitionResource(uavs[i], ResourceState::UnorderedAccess, ResourceState::ShaderRead);
    }
    cmd.SetShaderResource(kHistorySlot, BufferHandle::Invalid(), stage);
    cmd.SetShaderResource(kParamsSlot, BufferHandle::Invalid(), stage);
    cmd.SetShaderResource(TexSlots::PassSRV0, TextureHandle::Invalid(), stage);
}
// SPLIT-TRIAL end

void ExecuteTrace(const rendergraph::RGExecContext& ec, RadianceCascadesResources& res, sc::SurfaceCacheGpuResources& cache,
                  const FrameGraphRuntimeBindings& bindings, const sc::SurfaceCacheFrameData& frame, uint32_t w, uint32_t h, bool msaa)
{
    constexpr ShaderStageMask stage = ShaderStageMask::Compute;
    auto* view = UseView(res, frame);
    if (!view || !sc::BindSurfaceCacheForTracing(ec, cache, bindings, *frame.world, stage, w, h, true))
        return;
    const float* camera = frame.view->current.camera;
    if (g_split.ready)
    {
        ExecuteSplit(ec, res, camera, w, h, msaa);
        sc::UnbindSurfaceCacheForTracing(ec, stage, true);
        return;
    }
    // The finest level and a share of the outer ones in turn. At once only while the
    // finest has nothing to show.
    const RadianceCascadesConstants finest = MakeRadianceCascadesConstants(res.settings, camera);
    const bool single = LevelCount(res) < 2u;
    const bool missing = !LevelUsable(view->levels[0], finest);
    view->outerTurn = !view->outerTurn && !single;
    if (missing || !view->outerTurn)
        ComputeLevel(ec, res, *view, res.frameWork, finest, kStepAll);
    if (view->outerTurn)
        ComputeOuterLevels(ec, res, *view, camera);
    sc::UnbindSurfaceCacheForTracing(ec, stage, true);
}

void ExecuteOutput(const rendergraph::RGExecContext& ec, RadianceCascadesResources& res, sc::SurfaceCacheGpuResources& cache,
                   const FrameGraphRuntimeBindings& bindings, const sc::SurfaceCacheFrameData& frame, uint32_t w, uint32_t h, bool msaa)
{
    ICommandList& cmd = *ec.cmd;
    constexpr ShaderStageMask stage = ShaderStageMask::Fragment;
    const TextureHandle depth = sc::SurfaceCacheFrameTexture(ec, StandardFrameRecipeBuilder::kOpaqueDepthResource);
    if (!depth.IsValid())
        return;
    cmd.SetPipeline(g_split.ready ? g_split.pipelines[SplitTrial::Output][msaa ? 1u : 0u]
                                  : res.outputPipelines[kOutputPixel + (msaa ? 1u : 0u)]);
    if (!sc::BindSurfaceCacheForTracing(ec, cache, bindings, *frame.world, stage, w, h, false))
        return;
    // Every level at the place it was computed for. A view without data reads the
    // cells of the surface cache only.
    const auto* view = FindView(res, frame);
    std::array<RadianceCascadesConstants, RadianceCascadesResources::kLevels> params{};
    for (uint32_t l = 0u; l < RadianceCascadesResources::kLevels; ++l)
    {
        params[l] = MakeRadianceCascadesConstants(res.settings, frame.view->current.camera, l);
        if (!view || l >= LevelCount(res) || !LevelUsable(view->levels[l], params[l]))
            params[l].level = RadianceCascadesResources::kNoLevel;
        else
            std::copy_n(view->levels[l].origin, 3u, params[l].origin);
    }
    if (g_split.ready)
        params[0] = SplitConstants(res, frame.view->current.camera, w, h);
    cmd.SetShaderResource(kParamsSlot, UploadConstants(res, params.data(), static_cast<uint32_t>(params.size())), stage);
    cmd.SetShaderResource(TexSlots::PassSRV0, depth, stage);
    cmd.SetShaderResource(kLightSlot, g_split.ready ? g_split.states[g_split.current] : (view ? *view : res.views[0]).light, stage);
    if (g_split.ready)
        cmd.SetShaderResource(5u, g_split.irradiance, stage);
    const uint32_t part = ec.BeginGpuPart();
    cmd.Draw(3u, 1u, 0u, 0u);
    ec.EndGpuPart("Output", part);
    if (g_split.ready)
        cmd.SetShaderResource(5u, BufferHandle::Invalid(), stage);
    cmd.SetShaderResource(kLightSlot, BufferHandle::Invalid(), stage);
    cmd.SetShaderResource(TexSlots::PassSRV0, TextureHandle::Invalid(), stage);
    cmd.SetShaderResource(kParamsSlot, BufferHandle::Invalid(), stage);
    sc::UnbindSurfaceCacheForTracing(ec, stage, false);
}

// Blends the blurred light with that of the last frame, into the view's own image.
void ExecuteTemporal(const rendergraph::RGExecContext& ec, RadianceCascadesResources& res,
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
    cmd.SetPipeline(res.outputPipelines[kOutputTemporal]);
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
void ExecuteFilter(const rendergraph::RGExecContext& ec, const RadianceCascadesResources& res,
                   const FrameGraphRuntimeBindings& bindings, uint32_t output, TextureHandle light)
{
    ICommandList& cmd = *ec.cmd;
    constexpr ShaderStageMask stage = ShaderStageMask::Fragment;
    const bool withDepth = output >= kOutputUpsample;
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
    explicit RadianceCascadesGather(std::shared_ptr<RadianceCascadesResources> resources) : m_resources(std::move(resources)) {}

    bool IsActive() const noexcept override { return m_resources->ready; }

    void BuildGather(const PassBuildContext& ctx, const std::string& resolveToken) const override
    {
        const uint32_t w = std::max(ctx.frame.viewportWidth, 1u);
        const uint32_t h = std::max(ctx.frame.viewportHeight, 1u);
        // The rays of the pixels are the dear part and their light is smooth: half
        // resolution first, blurred along the surfaces, then to full.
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
            const uint32_t output = i < 2u ? kOutputBlurX + i : kOutputUpsample + (msaa ? 1u : 0u);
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
    std::shared_ptr<RadianceCascadesResources> m_resources;
};

class RadianceCascadesFeature final : public IEngineFeature
{
public:
    explicit RadianceCascadesFeature(std::shared_ptr<sc::SurfaceCacheGpuResources> surfaceCache)
        : m_resources(std::make_shared<RadianceCascadesResources>())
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

    [[nodiscard]] std::shared_ptr<RadianceCascadesResources> GetResources() const noexcept { return m_resources; }

private:
    std::shared_ptr<RadianceCascadesResources> m_resources;
};

} // namespace

RadianceCascadesConstants MakeRadianceCascadesConstants(const RadianceCascadesSettings& settings, const float camera[3],
                                                        uint32_t level)
{
    RadianceCascadesConstants c{};
    c.level = level;
    c.spacing = std::clamp(settings.spacing, 0.1f, 4.0f) * static_cast<float>(1u << level);
    c.interval = std::max(settings.interval, 1.0f) * c.spacing;
    c.overlap = std::max(settings.overlap, 0.0f);
    c.nearRange = std::clamp(settings.nearRange, 0.1f, 20.0f);
    const float step = c.spacing * static_cast<float>(1u << (RadianceCascadesResources::kCascades - 1u));
    for (uint32_t k = 0u; k < 3u; ++k)
    {
        c.dim[k] = RadianceCascadesResources::kDim[k];
        // The lower corner on a multiple of step.
        c.origin[k] = std::round((camera[k] - 0.5f * static_cast<float>(c.dim[k]) * c.spacing) / step) * step;
    }
    return c;
}

std::unique_ptr<IEngineFeature> CreateRadianceCascadesFeature(std::shared_ptr<sc::SurfaceCacheGpuResources> surfaceCache,
                                                              std::shared_ptr<RadianceCascadesResources>* outResources)
{
    auto feature = std::make_unique<RadianceCascadesFeature>(std::move(surfaceCache));
    if (outResources)
        *outResources = feature->GetResources();
    return feature;
}

void TickRadianceCascades(RadianceCascadesResources& res)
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
        if (res.viewsWanted >= 2u && !res.views[1].light.IsValid())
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
