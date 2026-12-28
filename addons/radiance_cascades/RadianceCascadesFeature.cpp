#include "addons/surface_cache/Bindings.hpp"
#include "RadianceCascadesFeature.hpp"

#include "renderer/StandardFrameResources.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "addons/surface_cache/SurfaceCacheGather.hpp"
#include "addons/surface_cache/SurfaceCachePass.hpp"
#include "core/Debug.hpp"
#include "platform/VisualClock.hpp"
#include "core/PathUtf8.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/IndependentDispatches.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "renderer/RenderRuntimeFrameBindings.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

namespace engine::renderer::addons::radiance_cascades {

namespace sc = surface_cache;
using Res = RadianceCascadesResources;

// Real branches in the ray traversal on DX11 (ShaderCompilerD3D.cpp).
#define RC_FLOW "#define KROM_FXC_PREFER_FLOW_CONTROL 1\n"
#define RC_KERNEL(define) "#define " define " 1\n#include \"radiance_cascades.hlsl\"\n"
#define RC_KERNEL_MS(define) "#define " define " 1\n#define SC_APPLY_MSAA 1\n#include \"radiance_cascades.hlsl\"\n"
const char* const kRadianceCascadesKernelHlsl[Res::kKernelCount] = {
    RC_KERNEL("RC_CLEAR"), RC_KERNEL("RC_MARK"), RC_KERNEL_MS("RC_MARK"), RC_KERNEL("RC_COUNT"), RC_KERNEL_MS("RC_COUNT"),
    RC_KERNEL("RC_GATHER"), RC_KERNEL("RC_CHAIN"), RC_KERNEL("RC_CLEAR_BINS"), RC_FLOW RC_KERNEL("RC_TRACE"), RC_FLOW RC_KERNEL_MS("RC_TRACE"),
    RC_KERNEL("RC_ACCUMULATE"), RC_KERNEL("RC_MERGE"), RC_KERNEL("RC_IRRADIANCE"), RC_KERNEL("RC_EMITTERS"),
    RC_KERNEL("RC_EMISSIVE"), RC_KERNEL("RC_REDUCE"), RC_KERNEL("RC_EMITTER_POWER"), RC_KERNEL("RC_EMITTER_SELECT"),
    RC_KERNEL("RC_EMITTER_SORT"),
    RC_FLOW "#define KROM_SCENE_BVH_NO_ALPHA_TEST 1\n" RC_KERNEL("RC_TRACE"),
    RC_FLOW "#define KROM_SCENE_BVH_NO_ALPHA_TEST 1\n" RC_KERNEL_MS("RC_TRACE"),
    RC_KERNEL("RC_ARGS"),
    "#define RC_BUILD_LIST 1\n" RC_KERNEL("RC_TRACE"),
    "#define RC_BUILD_LIST 1\n" RC_KERNEL_MS("RC_TRACE"),
    RC_FLOW "#define RC_SPARSE_ONLY 1\n" RC_KERNEL("RC_TRACE"),
    RC_FLOW "#define RC_SPARSE_ONLY 1\n" RC_KERNEL_MS("RC_TRACE"),
    RC_FLOW "#define RC_SPARSE_ONLY 1\n#define KROM_SCENE_BVH_NO_ALPHA_TEST 1\n" RC_KERNEL("RC_TRACE"),
    RC_FLOW "#define RC_SPARSE_ONLY 1\n#define KROM_SCENE_BVH_NO_ALPHA_TEST 1\n" RC_KERNEL_MS("RC_TRACE"),
};
const char* const kRadianceCascadesKernelNames[Res::kKernelCount] = {
    "radiance_cascades_clear.cs", "radiance_cascades_mark.cs", "radiance_cascades_mark_ms.cs",
    "radiance_cascades_count.cs", "radiance_cascades_count_ms.cs", "radiance_cascades_gather.cs", "radiance_cascades_chain.cs",
    "radiance_cascades_clear_bins.cs", "radiance_cascades_trace.cs", "radiance_cascades_trace_ms.cs",
    "radiance_cascades_accumulate.cs", "radiance_cascades_merge.cs", "radiance_cascades_irradiance.cs",
    "radiance_cascades_emitters.cs", "radiance_cascades_emissive.cs", "radiance_cascades_reduce.cs",
    "radiance_cascades_emitter_power.cs", "radiance_cascades_emitter_select.cs",
    "radiance_cascades_emitter_sort.cs",
    "radiance_cascades_trace_opaque.cs", "radiance_cascades_trace_opaque_ms.cs", "radiance_cascades_args.cs",
    "rc_build_list.cs", "rc_build_list_ms.cs", "rc_sparse_trace.cs", "rc_sparse_trace_ms.cs",
    "rc_sparse_opaque.cs", "rc_sparse_opaque_ms.cs",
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
constexpr uint32_t kUavCount = 3u;          // state, work, bins
constexpr uint32_t kArgsUav = 3u;           // RC_ARGS
// + RC_EMITTER_COUNT, _LIST, _HISTOGRAM, _CUT, _PARTIAL, _REMAIN, _KEY_FINE, _KEY_INDEX, _KEY_LIMIT, _KEY_HISTOGRAM
constexpr uint32_t kWorkWords = 16u + 4u * Res::kSlots + 1u + 64u * 17u + 256u + 6u + 5u * 256u +
                                (4u + 64u) * Res::kPool[0];   // RC_GUIDE_COUNTS and RC_LIGHT_CDF
constexpr uint64_t kStateWords = uint64_t(Res::kTableWords) + Res::kSlots + 2ull * Res::kBins + Res::kDepthBins +   // + RC_DEPTHS
                                 (2ull * 64u + 4u + Res::kRayGuideWords + 2u) * Res::kPool[0];   // + RC_NEE, RC_GUIDE, RC_RAY_GUIDE, RC_RECEIVER
constexpr uint64_t kIrradianceWords = 2ull * 64u * Res::kPool[0];
// Merge and reduction alias the frame sums after accumulation.
constexpr uint64_t kMergedOffset = 0u;
constexpr uint64_t kReducedOffset = Res::kBins;
static_assert(kReducedOffset + 2ull * (uint64_t(Res::kBins) - 4096u * 128u) / 4u <= 4ull * Res::kBins);

uint32_t Groups(uint32_t threads) { return (threads + kGroup - 1u) / kGroup; }
uint32_t Bins(uint32_t cascade) { return Res::kPool[cascade] * Res::Directions(cascade); }
static_assert(Res::kBins == 4096u * 128u + 2048u * 512u + 512u * 2048u + 128u * 8192u);
static_assert(Res::kDepthBins == Res::kBins - 128u * 8192u);
constexpr uint64_t kIrradianceOffset = 4ull * Res::kBins + 2ull * Res::kDepthBins + 8ull * Res::kSlots +   // + RC_FRAME_DEPTH, RC_PROBE_SUMS
                               3ull * 128u * Res::kPool[0];                           // + RC_NEE_LIST
constexpr uint64_t kBinWords = kIrradianceOffset + kIrradianceWords;

BufferHandle CreateStorage(IDevice& device, uint64_t count, const char* name)
{
    BufferDesc desc{};
    desc.byteSize = count * sizeof(uint32_t);
    desc.stride = sizeof(uint32_t);
    desc.type = BufferType::Structured;
    // CopySource: the diagnosis copy (rc_probe_debug) reads them.
    desc.usage = ResourceUsage::ShaderResource | ResourceUsage::UnorderedAccess | ResourceUsage::CopySource;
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
    for (BufferHandle* h : { &res.args, &res.work, &res.bins })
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
    for (BufferHandle& h : res.debugCopy.readback) buffer(h);
    res.debugCopy = {};
}

// The copies the diagnosis reads (rc_probe_debug): state, work, merged, irradiance.
constexpr uint64_t kDebugCopyWords[4] = { kStateWords, kWorkWords, Res::kBins, kIrradianceWords };
constexpr uint64_t kDebugCopyOffsets[4] = { 0u, 0u, kMergedOffset, kIrradianceOffset };

// Copies this frame's probes for the diagnosis. After TraceProbes, outside a pass.
void CopyForDebug(ICommandList& cmd, Res& res, const Res::View& view, const RadianceCascadesConstants& c)
{
    auto& d = res.debugCopy;
    const BufferHandle sources[4] = { view.states[view.current], res.work, res.bins, res.bins };
    for (uint32_t i = 0u; i < 4u; ++i)
    {
        if (!d.readback[i].IsValid())
            return;
        cmd.TransitionResource(sources[i], ResourceState::ShaderRead, ResourceState::CopySource);
        cmd.CopyBuffer(d.readback[i], 0u, sources[i], kDebugCopyOffsets[i] * sizeof(uint32_t),
                       kDebugCopyWords[i] * sizeof(uint32_t));
        cmd.TransitionResource(sources[i], ResourceState::CopySource, ResourceState::ShaderRead);
    }
    std::copy_n(c.camera, 3u, d.camera);
    d.spacing = c.spacing;
    d.size[0] = c.size[0];
    d.size[1] = c.size[1];
    d.state = Res::DebugCopy::State::Copied;
    d.wait = 3u;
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

// Both experiments are process-wide so the argument writer, the consumers
// and the CPU dispatch schedule always agree, including split-frame updates.
bool BatchBins()
{
    static const bool enabled = [] {
        const char* value = std::getenv("KROM_OPT_RC_BATCH");
        return value && std::string_view(value) == "1";
    }();
    return enabled;
}

// Shader variants and direct dispatches must agree for the entire process.
// Only known shapes can enter the generated HLSL.
struct ThreadGroups
{
    struct Tile
    {
        uint32_t x, y;
        std::string Defines() const
        {
            if (x == 8 && y == 8) return {};
            return "#define RC_TILE_X " + std::to_string(x) + "\n#define RC_TILE_Y " + std::to_string(y) + "\n";
        }
    };
    Tile probes{8, 8}, trace{8, 8};
    uint32_t bins = 64;
    bool select = false, compact = false, sparse = false, lowStorage = false;
    bool sharedGuide = false, waves = false, asyncClear = false;

    ThreadGroups()
    {
        const auto option = [](const char* key) {
            const char* value = std::getenv(key);
            return std::string_view(value ? value : "");
        };
        const auto p = option("KROM_RC_PROBE_THREADS");
        const auto t = option("KROM_RC_TRACE_THREADS");
        const auto b = option("KROM_RC_BIN_THREADS");
        if (p == "8x4") probes = {8, 4};
        if (p == "16x8") probes = {16, 8};
        if (t == "8x4") trace = {8, 4};
        if (t == "8x16") trace = {8, 16};
        if (b == "32") bins = 32;
        if (b == "128") bins = 128;
        if (b == "256") bins = 256;
        select = option("KROM_RC_SELECT_THREADS") == "64";
        compact = option("KROM_RC_COMPACT") == "1";
        sparse = option("KROM_RC_SPARSE") == "1";
        lowStorage = option("KROM_RC_LOW_STORAGE") == "1";
        sharedGuide = option("KROM_RC_SHARED_GUIDE") == "1";
        waves = option("KROM_RC_WAVES") == "1";
        asyncClear = option("KROM_RC_ASYNC_CLEAR") == "1";
    }

    std::string Defines(uint32_t kernel) const
    {
        switch (kernel)
        {
        case Res::kClearBins: case Res::kAccumulate: case Res::kArgs:
            return bins == 64 ? "" : "#define RC_BIN_THREADS " + std::to_string(bins) + "\n";
        case Res::kEmitterSelect:
            return select ? "#define RC_PARALLEL_SELECT 1\n" : "";
        case Res::kMark: case Res::kMarkMs: case Res::kCount: case Res::kCountMs:
            return probes.Defines();
        case Res::kTrace: case Res::kTraceMs: case Res::kTraceOpaque: case Res::kTraceOpaqueMs:
        case Res::kSparseTrace: case Res::kSparseTraceMs: case Res::kSparseOpaque: case Res::kSparseOpaqueMs:
            return trace.Defines() + (lowStorage ? "#define RC_LOW_STORAGE 1\n" : "");
        case Res::kBuildList: case Res::kBuildListMs:
            return trace.Defines();
        case Res::kIrradiance:
            return sharedGuide ? "#define RC_SHARED_GUIDE 1\n" : "";
        default: return {};
        }
    }
};

const ThreadGroups& Threads()
{
    static const ThreadGroups threads;
    return threads;
}

bool Create(Res& res)
{
    IDevice& device = *res.device;
    bool ok = true;
    for (uint32_t k = 0u; k < Res::kKernelCount; ++k)
    {
        const auto& opts = Threads();
        if (k >= Res::kBuildList && !opts.compact && !(opts.sparse && k >= Res::kSparseTrace))
            continue;
        const char* name = kRadianceCascadesKernelNames[k];
        std::string source = Threads().Defines(k) + kRadianceCascadesKernelHlsl[k];
        if (k == Res::kArgs && opts.compact)
            source.insert(0, "#define RC_INIT_LIST 1\n");
        if (k >= Res::kSparseTrace && opts.compact)
            source.insert(0, "#define RC_USE_LIST 1\n");
        const auto* caps = dynamic_cast<const ComputeWaveSupport*>(&device);
        if (k == Res::kEmitterSelect && opts.select && opts.waves && caps && caps->HasWaveArithmetic())
            source.insert(0, "#define KROM_SPIRV_WAVES 1\n#define RC_WAVES 1\n");
        if (BatchBins() && (k == Res::kClearBins || k == Res::kAccumulate || k == Res::kArgs))
            source.insert(0, "#define RC_BATCH_BINS 1\n");
        res.shaders[k] = sc::CompileSurfaceCacheShader(device, assets::ShaderStage::Compute, source.c_str(), name);
        res.pipelines[k] = sc::CreateSurfaceCacheCompute(device, res.shaders[k], name);
        if (k < Res::kTraceOpaque)
            ok = ok && res.pipelines[k].IsValid();
    }
    res.vsFullscreen = sc::CompileSurfaceCacheShader(device, assets::ShaderStage::Vertex, sc::kFullscreenVsHlsl,
                                                     "radiance_cascades_fullscreen.vs");
    const char* edges = std::getenv("KROM_RC_EDGE_ROWS");
    const bool edgeRows = edges && std::string_view(edges) == "1";
    for (uint32_t i = 0u; i < Res::kOutputCount; ++i)
    {
        const char* name = kRadianceCascadesOutputNames[i];
        std::string source = kRadianceCascadesOutputHlsl[i];
        if ((i == Res::kUpsample || i == Res::kUpsampleMs) && edgeRows)
            source.insert(0, "#define RC_EDGE_ROWS 1\n");
        res.psOutput[i] = sc::CompileSurfaceCacheShader(device, assets::ShaderStage::Fragment, source.c_str(), name);
        res.outputPipelines[i] = sc::CreateSurfaceCacheFullscreen(device, res.vsFullscreen, res.psOutput[i], name, Format::RGBA32_FLOAT);
        ok = ok && res.outputPipelines[i].IsValid();
    }
    res.work = CreateStorage(device, kWorkWords, "RadianceCascades_Work");
    res.bins = CreateStorage(device, kBinWords, "RadianceCascades_Bins");
    for (BufferHandle h : { res.work, res.bins })
        ok = ok && h.IsValid();
    ok = ok && CreateView(device, res.views[0]);
    if (device.SupportsDispatchIndirect() && res.pipelines[Res::kArgs].IsValid())
    {
        BufferDesc desc{};
        desc.byteSize = (Res::kArgsCount + (Threads().compact ? 1u : 0u)) * sizeof(DispatchIndirectArgs);
        desc.type = BufferType::Raw;
        desc.usage = ResourceUsage::UnorderedAccess | ResourceUsage::IndirectArgs;
        desc.access = MemoryAccess::GpuOnly;
        desc.initialState = ResourceState::IndirectArg;
        desc.debugName = "RadianceCascades_Args";
        res.args = device.CreateBuffer(desc);
    }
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
    const auto now = engine::platform::VisualClock::Now();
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

// Of two views with buffers, the one unused for kViewIdle gives them back (its states,
// 85 MiB, and its image); the place in use stays views[0]. Coming back, it starts
// anew (UseView, TickRadianceCascades): its light settles within a few frames, as
// after any pause. Between frames.
constexpr auto kViewIdle = std::chrono::seconds(5);
void ReleaseIdleView(Res& res)
{
    if (!res.views[1].states[0].IsValid())
        return;
    const auto now = engine::platform::VisualClock::Now();
    const uint32_t idle = res.views[1].time < res.views[0].time ? 1u : 0u;
    if (now - res.views[idle].time < kViewIdle)
        return;
    if (idle == 0u)
    {
        std::swap(res.views[0], res.views[1]);
        if (res.traced)
            res.traced = res.traced == &res.views[0] ? &res.views[1] : &res.views[0];
    }
    Res::View& view = res.views[1];
    if (res.traced == &view)
        res.traced = nullptr;
    for (BufferHandle& h : view.states)
        if (h.IsValid())
            res.device->DestroyBuffer(h);
    ReleaseImage(*res.device, view.image);
    view = {};
    res.viewsWanted = 1u;
    Debug::Log("RadianceCascadesFeature.cpp: second view unused, its GPU data released");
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

// Everything the light of the probes depends on but the camera, for RadianceCascadesCalm.
uint64_t LitScene(const sc::SurfaceCacheGpuResources& cache, const FrameGraphRuntimeBindings& bindings, const scene_bvh::SceneBvhWorld& scene)
{
    uint64_t hash = 0u;
    const auto mix = [&hash](uint64_t v) { hash = (hash ^ v) * 0x9e3779b97f4a7c15ull; hash ^= hash >> 32u; };
    mix(scene.gpu.uploadedGeometryVersion);
    mix(cache.materials.revision);
    if (const auto* fc = bindings.scene.perFrameConstantsData)
    {
        mix(std::hash<std::string_view>{}({ reinterpret_cast<const char*>(fc->featurePayload), sizeof(fc->featurePayload) }));
        mix(fc->featureCount0);
    }
    if (bindings.material.shaderRuntime)
    {
        const auto& env = bindings.material.shaderRuntime->GetEnvironmentState();
        mix(env.active ? env.irradiance.value : 0u);
        mix(env.active ? std::bit_cast<uint32_t>(env.intensity) : 0u);
    }
    return hash;
}

// Fills the probes of the view from one ray per half-resolution texel. The surface
// cache is bound.
void TraceProbes(const rendergraph::RGExecContext& ec, Res& res, Res::View& view, const scene_bvh::SceneBvhGpu& scene, Res::Phase phase, const sc::SurfaceCacheViewState::View& from,
                 uint32_t rayCap, uint64_t litScene, uint32_t w, uint32_t h, bool msaa)
{
    constexpr ShaderStageMask stage = ShaderStageMask::Compute;
    ICommandList& cmd = *ec.cmd;
    const TextureHandle depth = sc::SurfaceCacheFrameTexture(ec, StandardFrameResources::OpaqueDepth);
    if (!depth.IsValid())
        return;
    const auto now = engine::platform::VisualClock::Now();
    RadianceCascadesConstants c = MakeConstants(res, from.camera, w, h);
    c.rayCap = rayCap;
    // After Finish (fast mode) that is one frame for the two of an update: the probes
    // keep the weight of as many rays as at full rate and follow a change half as fast.
    const float elapsed = std::chrono::duration<float>(now - view.traced).count();
    const bool rays = phase == Res::Phase::Full || phase == Res::Phase::Rays;
    if (!view.known || res.settings.smoothing <= 0.0f || elapsed >= 0.5f)
        view.calm = {};
    else if (rays)
        c.decay = view.calm.Decay(litScene, elapsed, res.settings.smoothing, res.settings.calmSmoothing);
    // A/B switch for the test branch. A view keeps its own guide in the same
    // double-buffered state and with the same invalidation as its irradiance.
    static const uint32_t sampling = []() -> uint32_t
    {
#ifdef _MSC_VER
        char value[16]{};
        size_t size = 0;
        if (getenv_s(&size, value, sizeof(value), "KROM_RC_ADAPTIVE") != 0 || !size)
            return 2u;
#else
        const char* value = std::getenv("KROM_RC_ADAPTIVE");
        if (!value)
            return 2u;
#endif
        return std::strcmp(value, "0") == 0 ? 0u : (std::strcmp(value, "measure") == 0 ? 1u : 2u);
    }();
    c.emitterSampling = sampling;
    c.frame = view.frame + 1u;
    using Constants = RadianceCascadesConstants;
    c.flags = res.debugCopy.state == Res::DebugCopy::State::Requested ? Constants::kStats : 0u;
    if (res.settings.adaptiveHemisphere && Res::RecordsFit(c.size[0], c.size[1]))
        c.flags |= Constants::kGuideLearn | (view.known && view.guided ? Constants::kGuideRays : 0u) |
                   (std::clamp(res.settings.rayDivisor, 1u, 4u) << Constants::kRayDivisorShift);
    const bool accumulate = phase == Res::Phase::Full || phase == Res::Phase::Accumulate || phase == Res::Phase::Finish;
    const bool publish = phase == Res::Phase::Full || phase == Res::Phase::Merge || phase == Res::Phase::Finish;
    if (!rays)
        c = res.pending;   // same camera, sequence number and decay as the rays
    else
    {
        std::copy_n(from.camera, 3u, view.raysCamera);
        std::copy_n(from.forward, 3u, view.raysForward);
    }
    view.traced = now;
    const uint32_t next = view.current ^ 1u;
    const BufferHandle uavs[kUavCount] = { view.states[next], res.work, res.bins };
    auto* early = rays && Threads().asyncClear ? dynamic_cast<EarlyCompute*>(&cmd) : nullptr;
    if (early && !early->CanInitialize(uavs[0], uavs[1])) early = nullptr;
    for (uint32_t i = 0u; i < kUavCount; ++i)
    {
        cmd.TransitionResource(uavs[i], ResourceState::ShaderRead, ResourceState::UnorderedAccess);
        cmd.SetUnorderedAccess(i, uavs[i], stage);
    }
    cmd.SetShaderResource(kStateSlot, view.states[view.current], stage);
    const uint32_t tlasNodeCount = scene.tlasNodeCount;
    // Of the whole instance table: the TLAS can leave out the moving instances.
    const uint32_t indexLevels = RadianceCascadesEmitterIndexLevels(tlasNodeCount, scene.instanceCount);
    c.flags = (c.flags & ~(15u << RadianceCascadesConstants::kIndexLevelsShift)) | (indexLevels << RadianceCascadesConstants::kIndexLevelsShift);
    // Only the cascade word changes between dispatches. Reuse the same
    // immutable upload for every pass with that index within this invocation.
    std::array<BufferHandle, Res::kCascades> params{};
    const auto prepare = [&](uint32_t kernel, uint32_t cascade)
    {
        const bool withDepth = kernel == Res::kMark || kernel == Res::kCount || kernel == Res::kTrace ||
                               kernel == Res::kBuildList || kernel == Res::kSparseTrace || kernel == Res::kSparseOpaque;
        c.cascade = cascade;
        const uint32_t variant = withDepth && msaa ? 1u : 0u;
        if (kernel == Res::kTrace && scene.opaqueOnly && res.pipelines[Res::kTraceOpaque + variant].IsValid())
            kernel = Res::kTraceOpaque;
        cmd.SetPipeline(res.pipelines[kernel + variant]);
        if (withDepth)
            cmd.SetShaderResource(TexSlots::PassSRV0, depth, stage);
        BufferHandle cb = cascade < params.size() ? params[cascade] : BufferHandle::Invalid();
        if (!cb.IsValid())
        {
            cb = UploadConstants(res, c);
            if (cascade < params.size())
                params[cascade] = cb;
        }
        cmd.SetShaderResource(kParamsSlot, cb, stage);
        return kernel + variant;
    };
    // Detailed timestamps replace the coarse groups so their times never
    // overlap in the profiler. Keep normal rendering free of extra queries.
    static const bool detail = [] {
        const char* value = std::getenv("KROM_RC_PROFILE");
        return value && std::string_view(value) == "1";
    }();
    const auto finish = [&](uint32_t kernel, uint32_t cascade, uint32_t start)
    {
        if (!detail) return;
        static constexpr const char* labels[] = {
            "Clear", "Mark", "MarkMS", "Count", "CountMS", "Gather", "Chain", "ClearBins",
            "Trace", "TraceMS", "Accumulate", "Merge", "Irradiance", "Emitters", "Emissive",
            "Reduce", "EmitterPower", "EmitterSelect", "EmitterSort", "TraceOpaque", "TraceOpaqueMS", "Args",
            "BuildList", "BuildListMS", "SparseTrace", "SparseTraceMS", "SparseOpaque", "SparseOpaqueMS"
        };
        static_assert(std::size(labels) == Res::kKernelCount);
        char name[48];
        std::snprintf(name, sizeof(name), "%s.%u", labels[kernel], cascade);
        ec.EndGpuPart(name, start);
    };
    // The backends put a UAV barrier after every dispatch.
    const auto run = [&](uint32_t kernel, uint32_t cascade, uint32_t x, uint32_t y = 1u)
    {
        const auto start = detail ? ec.BeginGpuPart() : 0u;
        const auto actual = prepare(kernel, cascade);
        // Clear reads no SRVs or constants. Exclude its queue time from
        // graphics-only timestamps and use frame time for this experiment.
        if (kernel != Res::kClear || !early || !early->TryInitialize(x))
            cmd.Dispatch(x, y, 1u);
        finish(actual, cascade, start);
    };
    // For the probes there are (record of RC_ARGS); without it for the whole pool, where
    // the threads beyond the last probe return at once. The same result either way.
    const auto runProbes = [&](uint32_t kernel, uint32_t cascade, uint32_t record, uint32_t wholePool, uint32_t rows = 1u)
    {
        const auto start = detail ? ec.BeginGpuPart() : 0u;
        const auto actual = prepare(kernel, cascade);
        if (res.args.IsValid())
            cmd.DispatchIndirect(res.args, record * sizeof(DispatchIndirectArgs));
        else
            cmd.Dispatch(wholePool, rows, 1u);
        finish(actual, cascade, start);
    };
    const auto timed = [&](const char* name, auto&& body)
    {
        if (detail) { body(); return; }
        const uint32_t part = ec.BeginGpuPart();
        body();
        ec.EndGpuPart(name, part);
    };
    const auto& threads = Threads();
    const auto tiles = [](uint32_t n, uint32_t size) { return (n + size - 1u) / size; };
    const uint32_t gx = tiles(c.size[0], threads.probes.x), gy = tiles(c.size[1], threads.probes.y);
    static const bool overlap = [] {
        const char* value = std::getenv("KROM_OPT_RC_OVERLAP");
        return value && std::string_view(value) == "1";
    }();
    auto* groups = overlap ? dynamic_cast<IndependentDispatches*>(&cmd) : nullptr;
    const auto runBins = [&](uint32_t kernel)
    {
        // Split 32-wide groups across two rows to respect the 65535 limit in X.
        const uint32_t width = std::max(64u, threads.bins);
        const uint32_t rows = threads.bins == 32u ? 2u : 1u;
        if (BatchBins())
        {
            static_assert(Res::kBins % 64u == 0 && Res::kBins / 64u <= 65535u);
            runProbes(kernel, 0u, Res::kArgsBins64, tiles(Res::kBins, width), rows);
            return;
        }
        // Per-cascade bin ranges and history writes are disjoint. Statistics
        // use atomics. Publish all four ranges together before trace or merge.
        IndependentDispatches::Scope batch(groups);
        for (uint32_t i = 0u; i < Res::kCascades; ++i)
            runProbes(kernel, i, Res::kArgsBins64 + i, tiles(Bins(i), width), rows);
    };
    if (rays)
    {
        const uint32_t leafGroups = std::max(Groups(tlasNodeCount * 4u), 1u);
        // Power and selection form a serial chain, one pair for the classes
        // and one per key byte. They only touch the emitter region of gWork.
        const uint32_t steps = 2u * (2u + indexLevels);
        uint32_t step = 0u;
        const auto nextEmitterStep = [&]
        {
            if (step >= steps) return;
            const bool select = (step & 1u) != 0u;
            run(select ? Res::kEmitterSelect : Res::kEmitterPower, step / 2u, select ? 1u : leafGroups);
            ++step;
        };
        const auto probeStep = [&](uint32_t kernel, uint32_t cascade, uint32_t x, uint32_t y)
        {
            IndependentDispatches::Scope pair(groups);
            run(kernel, cascade, x, y);
            if (groups) nextEmitterStep();
        };
        timed(groups ? "ProbesAndEmitters" : "Probes", [&]
        {
            run(Res::kClear, 0u, Groups(Res::kTableWords));
            probeStep(Res::kMark, 0u, gx, gy);
            probeStep(Res::kCount, 0u, gx, gy);
            for (uint32_t i = 1u; i < Res::kCascades; ++i)
                probeStep(Res::kGather, i, Groups(Res::kPool[i]), 1u);
            if (res.args.IsValid())
            {
                cmd.TransitionResource(res.args, ResourceState::IndirectArg, ResourceState::UnorderedAccess);
                cmd.SetUnorderedAccess(kArgsUav, res.args, stage);
                run(Res::kArgs, 0u, 1u);
                cmd.SetUnorderedAccess(kArgsUav, BufferHandle::Invalid(), stage);
                cmd.TransitionResource(res.args, ResourceState::UnorderedAccess, ResourceState::IndirectArg);
            }
            runBins(Res::kClearBins);
        });
        timed("Rays", [&]
        {
            while (step < steps) nextEmitterStep();
            run(Res::kEmitters, 0u, leafGroups);
            run(Res::kEmitterSort, 0u, 1u);
            // Flatten the ray ranges and prepare light selection from this frame's sorted list.
            run(Res::kChain, 0u, Groups(Res::kPool[0]));
            const auto x = tiles(c.size[0], threads.trace.x), y = tiles(c.size[1], threads.trace.y);
            const uint32_t variant = msaa ? 1u : 0u;
            const auto sparseKernel = scene.opaqueOnly ? Res::kSparseOpaque : Res::kSparseTrace;
            const bool available = res.pipelines[sparseKernel + variant].IsValid();
            if (threads.compact && available && res.args.IsValid() && res.pipelines[Res::kBuildList + variant].IsValid()
                && Res::ListFits(c.size[0], c.size[1]))
            {
                static_assert(Res::kArgsList == 9u);
                cmd.TransitionResource(res.args, ResourceState::IndirectArg, ResourceState::UnorderedAccess);
                cmd.SetUnorderedAccess(kArgsUav, res.args, stage);
                run(Res::kBuildList, 0u, x, y);
                cmd.SetUnorderedAccess(kArgsUav, BufferHandle::Invalid(), stage);
                cmd.TransitionResource(res.args, ResourceState::UnorderedAccess, ResourceState::IndirectArg);
                runProbes(sparseKernel, 0u, Res::kArgsList, 0u);
            }
            else if (!threads.compact && threads.sparse && available && Res::RecordsFit(c.size[0], c.size[1]))
                run(sparseKernel, 0u, x, y);
            else
                run(Res::kTrace, 0u, x, y);
        });
        timed("Emissive", [&] { runProbes(Res::kEmissive, 0u, Res::kArgsProbes, Res::kPool[0]); });
    }
    if (accumulate)
    {
        timed("Accumulate", [&] { runBins(Res::kAccumulate); });
    }
    if (publish)
    {
        timed("Merge", [&]
        {
            for (uint32_t i = Res::kCascades; i-- > 0u;)
            {
                // The outermost level has no parent. Reduce its stored
                // radiance directly, except when dumping all merged bins.
                if (i + 1u < Res::kCascades || (c.flags & RadianceCascadesConstants::kStats) != 0u)
                    runProbes(Res::kMerge, i, Res::kArgsBins128 + i, Bins(i) / 128u);
                if (i + 1u == Res::kCascades)
                    runProbes(Res::kReduce, i, Res::kArgsBins128 + i, Bins(i) / 4u / 32u);   // for the merge of cascade i - 1
            }
        });
        timed("Irradiance", [&] { runProbes(Res::kIrradiance, 0u, Res::kArgsProbes, Res::kPool[0]); });
    }
    for (uint32_t i = 0u; i < kUavCount; ++i)
    {
        cmd.SetUnorderedAccess(i, BufferHandle::Invalid(), stage);
        cmd.TransitionResource(uavs[i], ResourceState::UnorderedAccess, ResourceState::ShaderRead);
    }
    cmd.SetShaderResource(kStateSlot, BufferHandle::Invalid(), stage);
    cmd.SetShaderResource(kParamsSlot, BufferHandle::Invalid(), stage);
    cmd.SetShaderResource(TexSlots::PassSRV0, TextureHandle::Invalid(), stage);
    if (!publish)
    {
        res.pending = c;
        res.nextPhase = rays ? Res::Phase::Accumulate : Res::Phase::Merge;
        return;
    }
    view.current = next;
    view.frame = c.frame;
    view.known = true;
    view.guided = (c.flags & Constants::kGuideLearn) != 0u;
    res.traced = &view;
    if (res.debugCopy.state == Res::DebugCopy::State::Requested)
        CopyForDebug(cmd, res, view, c);
}

void ExecuteTrace(const rendergraph::RGExecContext& ec, Res& res, sc::SurfaceCacheGpuResources& cache,
                  const FrameGraphRuntimeBindings& bindings, const sc::SurfaceCacheFrameData& frame, uint32_t w, uint32_t h, bool msaa)
{
    constexpr ShaderStageMask stage = ShaderStageMask::Compute;
    auto* view = UseView(res, frame);
    // A view change, interrupted sequence or changed input discards the
    // partial state. Never publish bins belonging to another view.
    const auto& plan = frame.world->reuse;
    const auto& now = frame.view->current;
    const bool fast = cache.settings.fast;
    const bool usable = view && res.traced == view && view->known && view->image.valid;
    const bool spread = fast && usable && res.debugCopy.state != Res::DebugCopy::State::Requested &&
                        RadianceCascadesSeesProbes(now.camera, now.forward, view->raysCamera, view->raysForward, view->spacing);
    const auto phase = Res::NextPhase(usable, plan.Staggered(), plan.updateProbes, spread, res.nextPhase);
    if (phase == Res::Phase::Skip)
    {
        // No new rays, so keep the weight of the previous samples.
        view->traced = view->time;
        return;
    }
    res.nextPhase = Res::Phase::Full;
    if (phase == Res::Phase::Full)
        res.traced = nullptr;
    if (!view || !sc::BindSurfaceCacheForTracing(ec, cache, bindings, *frame.world, stage, w, h, true))
        return;
    TraceProbes(ec, res, *view, frame.world->scene->GiGpu(), phase, now, fast ? Res::kFastRayCap : 0u,
                LitScene(cache, bindings, *frame.world->scene), w, h, msaa);
    sc::UnbindSurfaceCacheForTracing(ec, stage, true);
}

void ExecuteOutput(const rendergraph::RGExecContext& ec, Res& res, sc::SurfaceCacheGpuResources& cache,
                   const FrameGraphRuntimeBindings& bindings, const sc::SurfaceCacheFrameData& frame, uint32_t w, uint32_t h, bool msaa)
{
    ICommandList& cmd = *ec.cmd;
    constexpr ShaderStageMask stage = ShaderStageMask::Fragment;
    const TextureHandle depth = sc::SurfaceCacheFrameTexture(ec, StandardFrameResources::OpaqueDepth);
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
    cmd.SetShaderResource(kIrradianceSlot, res.bins, stage);   // RC_IRR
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
    const auto now = engine::platform::VisualClock::Now();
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
    const TextureHandle depth = withDepth ? sc::SurfaceCacheFrameTexture(ec, StandardFrameResources::OpaqueDepth)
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
    float ProbeReach() const noexcept override { return kLastLodReach * SpacingOf(*m_resources); }

    float ReuseRadius() const noexcept override { return 0.5f * SpacingOf(*m_resources); }
    float ReuseSmoothing() const noexcept override
    {
        return m_resources->debugCopy.state == Res::DebugCopy::State::Requested ? 0.f : m_resources->settings.smoothing;
    }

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
            pass.accesses.push_back({ StandardFrameResources::OpaqueDepth, FrameRecipeAccessKind::ReadDepthStencil });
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
        ctx.recipe.opaqueInputs.push_back({ target, engine::renderer::bindings::surface_cache::kIrradianceTexture });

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
        m_gather = std::make_shared<RadianceCascadesGather>(m_resources);
    }

    std::string_view GetName() const noexcept override { return "krom-radiance-cascades"; }
    FeatureID GetID() const noexcept override { return FeatureID::FromString("krom-radiance-cascades"); }
    std::vector<FeatureID> GetDependencies() const noexcept override
    {
        return { FeatureID::FromString("krom-surface-cache") };
    }
    // Nothing of its own in the frame: the surface cache calls the gather.
    void Register(FeatureRegistrationContext&) override {}

    bool Initialize(const FeatureInitializationContext& context) override
    {
        const auto cache = m_resources->surfaceCache.lock();
        if (!cache || !cache->RegisterGather("cascades", m_gather, /*asDefault=*/true))
            return false;
        m_resources->device = &context.device;
        return true;
    }

    void Shutdown(const FeatureShutdownContext&) override
    {
        Release(*m_resources);
        m_resources->device = nullptr;
        if (const auto cache = m_resources->surfaceCache.lock())
            (void)cache->UnregisterGather("cascades", *m_gather);
    }

    [[nodiscard]] std::shared_ptr<Res> GetResources() const noexcept { return m_resources; }

private:
    std::shared_ptr<Res> m_resources;
    std::shared_ptr<RadianceCascadesGather> m_gather;
};

} // namespace

bool RadianceCascadesSeesProbes(const float camera[3], const float forward[3],
                                const float raysCamera[3], const float raysForward[3], float spacing)
{
    // As ScProbeDistance: height counts twice. 2.8: a tenth of RC_REACH.
    const float moved = std::max({ std::abs(camera[0] - raysCamera[0]), std::abs(camera[2] - raysCamera[2]),
                                   2.0f * std::abs(camera[1] - raysCamera[1]) });
    const float turned = forward[0] * raysForward[0] + forward[1] * raysForward[1] + forward[2] * raysForward[2];
    return moved <= 2.8f * spacing && turned >= 0.99f;   // 8 degrees
}

uint64_t RadianceCascadesMemory(uint32_t views)
{
    const uint64_t shared = kWorkWords + kBinWords;   // RC_MERGED, RC_IRR inside the bins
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
                        cache->SelectedGatherId() == "cascades" &&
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
        {
            res.ready = CreateView(*res.device, res.views[1]);
            res.views[1].time = engine::platform::VisualClock::Now();   // not idle before its first frame
        }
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
        return;
    }
    ReleaseIdleView(res);

    // Diagnosis copy: map it a few frames after the copy, then free the GPU copies.
    auto& d = res.debugCopy;
    if (d.state == Res::DebugCopy::State::Copied)
    {
        if (d.wait > 0u)
            --d.wait;
        if (d.wait == 0u)
        {
            std::vector<uint32_t>* targets[4] = { &d.stateWords, &d.work, &d.merged, &d.irradiance };
            bool ok = true;
            for (uint32_t i = 0u; i < 4u; ++i)
            {
                const void* mapped = res.device->MapBuffer(d.readback[i]);
                if (!mapped)
                {
                    ok = false;
                    continue;
                }
                targets[i]->resize(kDebugCopyWords[i]);
                std::memcpy(targets[i]->data(), mapped, kDebugCopyWords[i] * sizeof(uint32_t));
                res.device->UnmapBuffer(d.readback[i]);
            }
            for (BufferHandle& h : d.readback)
                if (h.IsValid())
                    res.device->DestroyBuffer(h);
            d.readback = {};
            d.state = ok ? Res::DebugCopy::State::Ready : Res::DebugCopy::State::Idle;
            if (!ok)
                Debug::LogError("RadianceCascadesFeature.cpp: diagnosis copy could not be mapped");
        }
    }
}

bool RequestRadianceCascadesDebugCopy(Res& res)
{
    if (!res.ready || !res.device)
        return false;
    auto& d = res.debugCopy;
    for (BufferHandle& h : d.readback)
        if (h.IsValid())
            res.device->DestroyBuffer(h);
    d = {};
    for (uint32_t i = 0u; i < 4u; ++i)
    {
        BufferDesc desc{};
        desc.byteSize = kDebugCopyWords[i] * sizeof(uint32_t);
        desc.stride = sizeof(uint32_t);
        desc.type = BufferType::Structured;
        desc.usage = ResourceUsage::CopyDest;
        desc.access = MemoryAccess::CpuRead;
        desc.initialState = ResourceState::CopyDest;
        desc.debugName = "RadianceCascades_DebugCopy";
        d.readback[i] = res.device->CreateBuffer(desc);
        if (!d.readback[i].IsValid())
        {
            for (BufferHandle& h : d.readback)
                if (h.IsValid())
                    res.device->DestroyBuffer(h);
            d = {};
            return false;
        }
    }
    d.state = Res::DebugCopy::State::Requested;
    return true;
}

bool RadianceCascadesDebugCopyReady(const Res& res)
{
    return res.debugCopy.state == Res::DebugCopy::State::Ready;
}

namespace {

// The constants and helpers of shaders/radiance_cascades.hlsl, on the CPU.
constexpr uint32_t kRcTableLod = 131072u + 16384u + 2048u + 256u;
constexpr uint32_t kRcTable = kRcTableLod * 4u;
constexpr uint32_t kRcPoolBase[4] = { 0u, 4096u, 6144u, 6656u };
constexpr uint32_t kRcSums = kRcTable + Res::kSlots;
constexpr uint32_t kRcBinBase[4] = { 0u, 524288u, 1572864u, 2621440u };
constexpr uint32_t kRcNone = 0xFFFFFFFFu;
constexpr float kRcShift[3] = { 0.137f, 0.211f, 0.173f };
constexpr float kPi = 3.14159265f;

struct I3 { int x, y, z; };
int FloorShift(int v, uint32_t s) { return v >= 0 ? (v >> s) : -(((-v) + (1 << s) - 1) >> s); }
I3 Shr(I3 g, uint32_t s) { return { FloorShift(g.x, s), FloorShift(g.y, s), FloorShift(g.z, s) }; }

uint32_t TableIndex(I3 g, uint32_t c, uint32_t lod)
{
    const uint32_t dx = 64u >> c, dy = 32u >> c, dz = 64u >> c;
    const uint32_t tx = static_cast<uint32_t>(g.x + 4096) & (dx - 1u);
    const uint32_t ty = static_cast<uint32_t>(g.y + 4096) & (dy - 1u);
    const uint32_t tz = static_cast<uint32_t>(g.z + 4096) & (dz - 1u);
    const uint32_t base = c == 0u ? 0u : (c == 1u ? 131072u : (c == 2u ? 147456u : 149504u));
    return lod * kRcTableLod + base + tx + dx * (ty + dy * tz);
}
uint32_t Info(uint32_t c, uint32_t slot) { return 16u + (kRcPoolBase[c] + slot) * 4u; }

float Unpack9e5Channel(uint32_t v, uint32_t shift)
{
    const float scale = std::exp2(static_cast<float>(v >> 27u) - 24.0f);
    return static_cast<float>((v >> shift) & 511u) * scale;
}
void Unpack9e5(uint32_t v, float out[3])
{
    out[0] = Unpack9e5Channel(v, 0u);
    out[1] = Unpack9e5Channel(v, 9u);
    out[2] = Unpack9e5Channel(v, 18u);
}
float Half(uint32_t h)
{
    const uint32_t e = (h >> 10u) & 31u, m = h & 1023u;
    const float s = (h & 0x8000u) ? -1.0f : 1.0f;
    if (e == 0u) return s * std::ldexp(static_cast<float>(m), -24);
    if (e == 31u) return s * 65504.0f;
    return s * std::ldexp(1.0f + static_cast<float>(m) / 1024.0f, static_cast<int>(e) - 15);
}
float Lum(const float c[3]) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }

uint32_t OctTexel(int tx, int ty)
{
    if (tx < 0 || tx > 7) { tx = std::clamp(tx, 0, 7); ty = 7 - ty; }
    if (ty < 0 || ty > 7) { ty = std::clamp(ty, 0, 7); tx = 7 - tx; }
    return static_cast<uint32_t>(ty * 8 + tx);
}

void Direction(uint32_t i, float d[3], uint32_t cascade = 0u)
{
    const uint32_t sx = 16u << cascade, sy = 8u << cascade;
    const float ux = (static_cast<float>(i % sx) + 0.5f) / static_cast<float>(sx);
    const float uy = (static_cast<float>(i / sx) + 0.5f) / static_cast<float>(sy);
    const float y = 2.0f * uy - 1.0f;
    const float r = std::sqrt(std::max(1.0f - y * y, 0.0f));
    d[0] = r * std::cos(ux * 2.0f * kPi);
    d[1] = y;
    d[2] = r * std::sin(ux * 2.0f * kPi);
}

std::string F(float v)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.4g", static_cast<double>(v));
    return buf;
}
std::string F3(const float v[3]) { return "[" + F(v[0]) + "," + F(v[1]) + "," + F(v[2]) + "]"; }

// The world box of the cells g .. g + count - 1 of a level of detail (where the rays of
// a probe start).
std::string Box(I3 g, int count, float spacing)
{
    const float lo[3] = { (g.x + kRcShift[0]) * spacing, (g.y + kRcShift[1]) * spacing, (g.z + kRcShift[2]) * spacing };
    const float hi[3] = { lo[0] + count * spacing, lo[1] + count * spacing, lo[2] + count * spacing };
    return "{\"min\":" + F3(lo) + ",\"max\":" + F3(hi) + "}";
}

} // namespace

bool RadianceCascadesDumpDebugCopy(const Res& res, const std::string& folderUtf8)
{
    const auto& d = res.debugCopy;
    if (d.state != Res::DebugCopy::State::Ready)
        return false;
    const std::filesystem::path folder = engine::PathFromUtf8(folderUtf8);
    const std::pair<const char*, const std::vector<uint32_t>*> files[4] = {
        { "state.bin", &d.stateWords }, { "work.bin", &d.work }, { "merged.bin", &d.merged },
        { "irradiance.bin", &d.irradiance } };
    for (const auto& [name, words] : files)
    {
        std::ofstream out(folder / name, std::ios::binary);
        out.write(reinterpret_cast<const char*>(words->data()), static_cast<std::streamsize>(words->size() * sizeof(uint32_t)));
        if (!out)
            return false;
    }
    std::ofstream meta(folder / "meta.json");
    meta << "{\"camera\":" << F3(d.camera) << ",\"spacing\":" << F(d.spacing) << ",\"size\":[" << d.size[0] << ","
         << d.size[1] << "]}";
    return static_cast<bool>(meta);
}

std::string RadianceCascadesProbeReport(const Res& res, const float P[3], const float nIn[3])
{
    const auto& d = res.debugCopy;
    if (d.state != Res::DebugCopy::State::Ready || d.stateWords.empty())
        return "{\"error\":\"no copy\"}";
    const auto& st = d.stateWords;
    const auto& work = d.work;
    float n[3] = { nIn[0], nIn[1], nIn[2] };
    const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    for (float& v : n) v /= std::max(len, 1e-6f);

    // RcLod
    const float measure = std::max({ std::abs(P[0] - d.camera[0]), std::abs(P[2] - d.camera[2]),
                                     2.0f * std::abs(P[1] - d.camera[1]) }) / (d.spacing * 28.0f);
    float m = measure;
    uint32_t lod = 0u;
    for (uint32_t i = 0u; i < 3u; ++i)
        if (m >= 1.0f) { m *= 0.5f; ++lod; }
    std::ostringstream out;
    out << "{\"camera\":" << F3(d.camera) << ",\"spacing\":" << F(d.spacing) << ",\"P\":" << F3(P) << ",\"n\":" << F3(n)
        << ",\"measure\":" << F(measure);
    // The fullest bins of the frame (RC_STAT_* of RC_TRACE/RC_ACCUMULATE): most rays per
    // cascade, the largest sum of light (its 32-bit fixed point runs over at 65536),
    // the most depths and how often a sum ran over.
    out << ",\"binStats\":{\"maxRays\":[" << work[4] << "," << work[5] << "," << work[6] << "," << work[7]
        << "],\"maxLightSum\":" << F(static_cast<float>(work[8]) / 65536.0f) << ",\"maxDepthRays\":" << work[9]
        << ",\"lightOverflows\":" << work[10] << ",\"depthOverflows\":" << work[11] << "}";
    if (m >= 1.0f)
    {
        out << ",\"lod\":null,\"note\":\"beyond the last level: the cells only\"}";
        return out.str();
    }
    const float next = lod + 1u < 4u ? std::clamp((m - 0.9f) * 10.0f, 0.0f, 1.0f) : 0.0f;
    out << ",\"lod\":" << lod << ",\"next\":" << F(next) << ",\"probesCascade0\":" << std::min(work[0], 4096u);

    // The octahedral texels of n (RcIrradiance).
    out << ",\"emitterStats\":{\"hemisphereRays\":" << work[12] << ",\"aimedRays\":" << work[13]
        << ",\"hits\":" << work[14] << ",\"guidedRays\":" << work[15] << "}";
    const float an = std::abs(n[0]) + std::abs(n[1]) + std::abs(n[2]);
    const float mx = n[0] / an, my = n[1] / an, mz = n[2] / an;
    float ox = mx, oy = my;
    if (mz < 0.0f)
    {
        ox = (1.0f - std::abs(my)) * (mx >= 0.0f ? 1.0f : -1.0f);
        oy = (1.0f - std::abs(mx)) * (my >= 0.0f ? 1.0f : -1.0f);
    }
    const float atx = (ox * 0.5f + 0.5f) * 8.0f - 0.5f, aty = (oy * 0.5f + 0.5f) * 8.0f - 0.5f;
    const int otx = static_cast<int>(std::floor(atx)), oty = static_cast<int>(std::floor(aty));
    const float fx = atx - otx, fy = aty - oty;
    const uint32_t texels[4] = { OctTexel(otx, oty), OctTexel(otx + 1, oty), OctTexel(otx, oty + 1), OctTexel(otx + 1, oty + 1) };
    const float tw[4] = { (1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy };

    float level[2][4] = {};   // per level: rgb sum and weight sum
    out << ",\"levels\":[";
    for (uint32_t li = 0u; li < (next > 0.0f ? 2u : 1u); ++li)
    {
        const uint32_t l = lod + li;
        const float s = d.spacing * static_cast<float>(1u << l);
        const float c[3] = { P[0] / s - kRcShift[0] - 0.5f, P[1] / s - kRcShift[1] - 0.5f, P[2] / s - kRcShift[2] - 0.5f };
        const I3 base{ static_cast<int>(std::floor(c[0])), static_cast<int>(std::floor(c[1])), static_cast<int>(std::floor(c[2])) };
        const float f[3] = { c[0] - base.x, c[1] - base.y, c[2] - base.z };
        if (li) out << ",";
        out << "{\"lod\":" << l << ",\"probeSpacing\":" << F(s) << ",\"corners\":[";
        float sum[4] = {};
        std::ostringstream corners;
        for (uint32_t i = 0u; i < 8u; ++i)
        {
            const uint32_t cx = i & 1u, cy = (i >> 1u) & 1u, cz = (i >> 2u) & 1u;
            const I3 g{ base.x + static_cast<int>(cx), base.y + static_cast<int>(cy), base.z + static_cast<int>(cz) };
            const float w = (cx ? f[0] : 1 - f[0]) * (cy ? f[1] : 1 - f[1]) * (cz ? f[2] : 1 - f[2]);
            const uint32_t slot = st[TableIndex(g, 0u, l)];
            if (i) corners << ",";
            const float centre[3] = { (g.x + kRcShift[0] + 0.5f) * s, (g.y + kRcShift[1] + 0.5f) * s, (g.z + kRcShift[2] + 0.5f) * s };
            corners << "{\"centre\":" << F3(centre) << ",\"trilinear\":" << F(w) << ",\"rayCell\":" << Box(g, 1, s);
            if (slot == 0u || slot == kRcNone)
            {
                corners << ",\"probe\":false}";
                continue;
            }
            const uint32_t p = slot - 1u;
            // Irradiance and known share at n, as RcIrradiance reads them.
            float irr[3] = {}, known = 0.0f, wsum = 0.0f;
            for (uint32_t k = 0u; k < 4u; ++k)
            {
                const uint32_t word = (p * 64u + texels[k]) * 2u;
                float e[3];
                Unpack9e5(d.irradiance[word], e);
                float kn;
                std::memcpy(&kn, &d.irradiance[word + 1u], sizeof(float));
                const float ww = w * tw[k] * kn * kn;
                for (int ch = 0; ch < 3; ++ch) { sum[ch] += e[ch] * ww; irr[ch] += e[ch] * tw[k]; }
                sum[3] += ww;
                wsum += ww;
                known += kn * tw[k];
            }
            // The 128 directions of the probe in the hemisphere of n: rays, own light
            // (rays that ended in cascade 0) and merged light (with the coarser cascades).
            float cAll = 0, cKnown = 0, rays = 0, passed = 0;
            float own[3] = {}, merged[3] = {};
            uint32_t dirsKnown = 0u, dirsHemi = 0u;
            for (uint32_t b = 0u; b < 128u; ++b)
            {
                float dir[3];
                Direction(b, dir);
                const float cs = std::max(0.0f, dir[0] * n[0] + dir[1] * n[1] + dir[2] * n[2]);
                if (cs <= 0.0f) continue;
                ++dirsHemi;
                cAll += cs;
                const uint32_t bin = kRcBinBase[0] + p * 128u + b;
                const uint32_t counts = st[kRcSums + bin * 2u + 1u];
                const float r = Half(counts >> 16u);
                rays += r;
                passed += Half(counts & 0xFFFFu) * r;
                const uint32_t v = d.merged[bin];
                if (v == kRcNone) continue;
                ++dirsKnown;
                cKnown += cs;
                float lm[3], lo[3];
                Unpack9e5(v, lm);
                Unpack9e5(st[kRcSums + bin * 2u], lo);
                for (int ch = 0; ch < 3; ++ch) { merged[ch] += lm[ch] * cs; own[ch] += lo[ch] * cs; }
            }
            for (int ch = 0; ch < 3; ++ch)
            {
                merged[ch] *= kPi / std::max(cKnown, 1e-4f);
                own[ch] *= kPi / std::max(cKnown, 1e-4f);
            }
            const float fromCoarser[3] = { merged[0] - own[0], merged[1] - own[1], merged[2] - own[2] };
            const uint32_t key = st[kRcTable + kRcPoolBase[0] + p];
            corners << ",\"probe\":true,\"slot\":" << p << ",\"keyLod\":" << (key & 3u)
                    << ",\"raysThisFrame\":" << work[Info(0u, p)]
                    << ",\"irradiance\":" << F3(irr) << ",\"irradianceLum\":" << F(Lum(irr))
                    << ",\"known\":" << F(known) << ",\"weight\":" << F(wsum)
                    << ",\"hemisphere\":{\"directions\":" << dirsHemi << ",\"directionsKnown\":" << dirsKnown
                    << ",\"knownCosShare\":" << F(cKnown / std::max(cAll, 1e-4f))
                    << ",\"raysKept\":" << F(rays) << ",\"passedShare\":" << F(passed / std::max(rays, 1e-4f))
                    << ",\"Eown\":" << F3(own) << ",\"EfromCoarser\":" << F3(fromCoarser)
                    << ",\"EownLum\":" << F(Lum(own)) << ",\"EfromCoarserLum\":" << F(Lum(fromCoarser)) << "}";
            // The probes of the coarser cascades above this one (its own chain) with their
            // rays and where those start, and the 8 of cascade 1 the merge reads.
            corners << ",\"chain\":[";
            for (uint32_t cc = 1u; cc < 4u; ++cc)
            {
                const I3 up = Shr(g, cc);
                const uint32_t us = st[TableIndex(up, cc, l)];
                if (cc > 1u) corners << ",";
                const int scale = 1 << cc;
                corners << "{\"cascade\":" << cc << ",\"rayCells\":" << Box({ up.x * scale, up.y * scale, up.z * scale }, scale, s);
                if (us == 0u || us == kRcNone)
                {
                    corners << ",\"probe\":false}";
                    continue;
                }
                // The light of this cascade's own rays (those that ended in its interval)
                // and its merged light, over the hemisphere of n.
                const uint32_t dirs = 128u << (2u * cc);
                float ca = 0, ck = 0, ckm = 0, cr = 0, cp = 0;
                float eo[3] = {}, em[3] = {};
                for (uint32_t b = 0u; b < dirs; ++b)
                {
                    float dir[3];
                    Direction(b, dir, cc);
                    const float cs = std::max(0.0f, dir[0] * n[0] + dir[1] * n[1] + dir[2] * n[2]);
                    if (cs <= 0.0f) continue;
                    ca += cs;
                    const uint32_t bin = kRcBinBase[cc] + (us - 1u) * dirs + b;
                    const uint32_t counts = st[kRcSums + bin * 2u + 1u];
                    const float r = Half(counts >> 16u);
                    if (r < 1e-3f) continue;
                    cr += r;
                    cp += Half(counts & 0xFFFFu) * r;
                    ck += cs;
                    float lo[3];
                    Unpack9e5(st[kRcSums + bin * 2u], lo);
                    for (int ch = 0; ch < 3; ++ch) eo[ch] += lo[ch] * cs;
                    const uint32_t v = d.merged[bin];
                    if (v != kRcNone)
                    {
                        float lm[3];
                        Unpack9e5(v, lm);
                        for (int ch = 0; ch < 3; ++ch) em[ch] += lm[ch] * cs;
                        ckm += cs;
                    }
                }
                for (int ch = 0; ch < 3; ++ch)
                {
                    eo[ch] *= kPi / std::max(ck, 1e-4f);
                    em[ch] *= kPi / std::max(ckm, 1e-4f);
                }
                corners << ",\"rays\":" << work[Info(cc, us - 1u)] << ",\"raysKept\":" << F(cr)
                        << ",\"knownCosShare\":" << F(ck / std::max(ca, 1e-4f))
                        << ",\"passedShare\":" << F(cp / std::max(cr, 1e-4f))
                        << ",\"EownLum\":" << F(Lum(eo)) << ",\"EmergedLum\":" << F(Lum(em)) << "}";
            }
            corners << "],\"mergeParents\":[";
            const I3 pb = Shr({ g.x - 1, g.y - 1, g.z - 1 }, 1u);
            const float pf[3] = { (g.x - pb.x * 2) * 0.5f - 0.25f, (g.y - pb.y * 2) * 0.5f - 0.25f, (g.z - pb.z * 2) * 0.5f - 0.25f };
            bool firstParent = true;
            for (uint32_t j = 0u; j < 8u; ++j)
            {
                const uint32_t jx = j & 1u, jy = (j >> 1u) & 1u, jz = (j >> 2u) & 1u;
                const I3 up{ pb.x + static_cast<int>(jx), pb.y + static_cast<int>(jy), pb.z + static_cast<int>(jz) };
                const float pw = (jx ? pf[0] : 1 - pf[0]) * (jy ? pf[1] : 1 - pf[1]) * (jz ? pf[2] : 1 - pf[2]);
                const uint32_t us = st[TableIndex(up, 1u, l)];
                if (us == 0u || us == kRcNone || pw <= 0.0f)
                    continue;
                if (!firstParent) corners << ",";
                firstParent = false;
                corners << "{\"weight\":" << F(pw) << ",\"rays\":" << work[Info(1u, us - 1u)]
                        << ",\"rayCells\":" << Box({ up.x * 2, up.y * 2, up.z * 2 }, 2, s) << "}";
            }
            corners << "]}";
        }
        out << corners.str() << "],\"sum\":" << F3(sum) << ",\"weightSum\":" << F(sum[3]) << "}";
        for (int ch = 0; ch < 4; ++ch) level[li][ch] = sum[ch];
    }
    out << "]";
    // RC_OUTPUT: the light of the pixel.
    float a[4] = { level[0][0], level[0][1], level[0][2], level[0][3] };
    if (next > 0.0f && level[1][3] > 1e-6f)
    {
        if (a[3] > 1e-6f)
            for (int ch = 0; ch < 3; ++ch)
                a[ch] = (1 - next) * level[0][ch] / level[0][3] + next * level[1][ch] / level[1][3];
        else
            for (int ch = 0; ch < 3; ++ch) a[ch] = level[1][ch] / level[1][3];
        a[3] = 1.0f;
    }
    else if (a[3] > 1e-6f)
    {
        for (int ch = 0; ch < 3; ++ch) a[ch] /= a[3];
        a[3] = 1.0f;
    }
    if (a[3] > 0.0f)
    {
        const float light[3] = { a[0], a[1], a[2] };
        out << ",\"pixelIrradiance\":" << F3(light) << ",\"pixelIrradianceLum\":" << F(Lum(light));
    }
    else
        out << ",\"pixelIrradiance\":null,\"note\":\"no probe around P: the cells\"";
    out << "}";
    return out.str();
}

} // namespace engine::renderer::addons::radiance_cascades
