#include "DdgiFeature.hpp"
#include "addons/surface_cache/Bindings.hpp"
#include "addons/surface_cache/SurfaceCacheGather.hpp"
#include "addons/surface_cache/SurfaceCachePass.hpp"
#include "core/Debug.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "renderer/RenderRuntimeFrameBindings.hpp"
#include "renderer/StandardFrameResources.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <string>
#include <string_view>

namespace engine::renderer::addons::ddgi {
namespace {
namespace sc = surface_cache;
constexpr uint32_t ProbeCount(uint32_t density)
{
    return (16u * density) * (8u * density) * (16u * density);
}
constexpr uint32_t kProbeSlot = 6;
constexpr uint32_t kLobes = 6;
// Match ScreenSpacing in ddgi.hlsl. Bound the scratch area even for UHD views.
constexpr uint32_t kMaxColumns = 80, kMaxRows = 50;
constexpr uint32_t ScreenCount(uint32_t w, uint32_t h)
{
    const auto step = std::max({24u, (w + kMaxColumns - 1) / kMaxColumns,
                                (h + kMaxRows - 1) / kMaxRows});
    return ((w + step - 1) / step) * ((h + step - 1) / step);
}
static_assert(ProbeCount(2) + kMaxColumns * kMaxRows <= 65535u);
static_assert(ScreenCount(1244, 672) == 1456);
static_assert(ScreenCount(3840, 2160) <= kMaxColumns * kMaxRows);

struct View
{
    std::weak_ptr<sc::SurfaceCacheViewState> owner;
    BufferHandle buffers[2]{};
    uint32_t index = 0;
    uint32_t width = 0, height = 0;
    bool msaa = false;
    bool valid = false;
};

// One grid per output. A recycled view starts without history. The screen
// probes follow the grid data in the same ping-pong buffers.
struct State
{
    std::weak_ptr<sc::SurfaceCacheGpuResources> cache;
    IDevice* device = nullptr;
    ShaderHandle vs{}, cs[4]{}, ps[2]{};
    PipelineHandle trace[4]{}, output[2]{};
    std::array<View, 2> views{};
    uint32_t probeCount = ProbeCount(1);
    bool ready = false;
    bool failed = false;
    bool screenPrimary = false;
    bool hybrid = false;
    bool stableEdges = false;

    void Release()
    {
        ready = false;
        if (!device) return;
        for (auto& view : views)
        {
            for (auto b : view.buffers)
                if (b.IsValid()) device->DestroyBuffer(b);
            view = {};
        }
        const auto destroy = [this](auto& pipelines, auto& shaders) {
            for (auto& handle : pipelines)
            {
                if (handle.IsValid()) device->DestroyPipeline(handle);
                handle = {};
            }
            for (auto& handle : shaders)
            {
                if (handle.IsValid()) device->DestroyShader(handle);
                handle = {};
            }
        };
        destroy(trace, cs);
        destroy(output, ps);
        if (vs.IsValid()) device->DestroyShader(vs);
        vs = {};
    }

    bool Create()
    {
        using Stage = assets::ShaderStage;
        vs = sc::CompileSurfaceCacheShader(*device, Stage::Vertex, sc::kFullscreenVsHlsl, "ddgi.vs");
        if (!vs.IsValid()) return false;
        const auto enabled = [](const char* key) {
            const char* value = std::getenv(key);
            return value && std::string_view(value) == "1";
        };
        hybrid = !screenPrimary && enabled("KROM_DDGI_HYBRID");
        const bool forwardGrid = screenPrimary || hybrid || enabled("KROM_DDGI_FORWARD_GRID");
        std::string prefix = forwardGrid ? "#define DDGI_FORWARD_GRID 1\n" : "";
        const char* value = std::getenv("KROM_DDGI_DENSITY");
        const uint32_t density = value && std::string_view(value) == "2" ? 2u : 1u;
        probeCount = ProbeCount(density);
        prefix += "#define DDGI_DENSITY " + std::to_string(density) + "\n";
        if (screenPrimary) prefix += "#define DDGI_SCREEN_CACHE 1\n";
        if (hybrid) prefix += "#define DDGI_HYBRID 1\n";
        if (hybrid && enabled("KROM_DDGI_THROTTLE_OFFSCREEN"))
        {
            prefix += "#define DDGI_THROTTLE_OFFSCREEN 1\n";
            Debug::Log("DDGI: offscreen probe throttling enabled");
        }
        stableEdges = hybrid && enabled("KROM_DDGI_STABLE_EDGES");
        if (stableEdges)
        {
            prefix += "#define DDGI_STABLE_EDGES 1\n";
            Debug::Log("DDGI: stable edge experiment enabled");
        }
        if (forwardGrid) Debug::Log("DDGI: experimental forward grid enabled");
        static constexpr const char* names[] = {
            "ddgi_init.cs", "ddgi_update.cs", "ddgi_init_ms.cs", "ddgi_update_ms.cs"};
        for (unsigned i = 0; i < (hybrid ? 4u : 2u); ++i)
        {
            const auto source = prefix + "#define DDGI_TRACE 1\n" +
                ((i & 1u) ? "#define DDGI_HISTORY 1\n" : "") +
                ((i & 2u) ? "#define SC_APPLY_MSAA 1\n" : "") + "#include \"ddgi.hlsl\"\n";
            cs[i] = sc::CompileSurfaceCacheShader(*device, Stage::Compute, source.c_str(), names[i]);
            if (!cs[i].IsValid()) return false;
            trace[i] = sc::CreateSurfaceCacheCompute(*device, cs[i], names[i]);
            if (!trace[i].IsValid()) return false;
        }
        for (unsigned i = 0; i < 2; ++i)
        {
            const char* fragment = screenPrimary ? (i ? "ddgi_screen_ms.ps" : "ddgi_screen.ps") :
                i ? "ddgi_ms.ps" : "ddgi.ps";
            const auto source = prefix + (i ? "#define SC_APPLY_MSAA 1\n" : "") +
                (screenPrimary ? "#include \"ddgi_screen.hlsl\"\n" : "#include \"ddgi.hlsl\"\n");
            ps[i] = sc::CompileSurfaceCacheShader(*device, Stage::Fragment, source.c_str(), fragment);
            if (!ps[i].IsValid()) return false;
            output[i] = sc::CreateSurfaceCacheFullscreen(*device, vs, ps[i], fragment,
                screenPrimary ? Format::RGBA16_FLOAT : Format::RGBA32_FLOAT);
            if (!output[i].IsValid()) return false;
        }
        BufferDesc desc{};
        desc.stride = 16;
        const uint32_t screenWords = hybrid ? 2 * kMaxColumns * kMaxRows : 0;
        desc.byteSize = (probeCount * (2 * kLobes + 1) + screenWords) * desc.stride;
        desc.type = BufferType::Structured;
        desc.usage = ResourceUsage::ShaderResource | ResourceUsage::UnorderedAccess;
        desc.access = MemoryAccess::GpuOnly;
        desc.initialState = ResourceState::ShaderRead;
        desc.debugName = "DDGI_Field";
        for (auto& view : views)
            for (auto& b : view.buffers)
            {
                b = device->CreateBuffer(desc);
                if (!b.IsValid()) return false;
            }
        if (screenPrimary) Debug::Log("DDGI: screen probes with world-space hit cache enabled");
        if (hybrid) Debug::Log("DDGI: hybrid screen probes enabled");
        Debug::Log("DDGI: ready, %u probes, 32 rays per probe", probeCount);
        return true;
    }

    View& ForView(const std::shared_ptr<sc::SurfaceCacheViewState>& owner)
    {
        for (auto& view : views)
            if (view.owner.lock() == owner) return view;
        auto& view = views[0].owner.expired() ? views[0] : views[1];
        view.owner = owner;
        view.valid = false;
        return view;
    }

    void Execute(const rendergraph::RGExecContext& ec, const FrameGraphRuntimeBindings& bindings,
                 uint32_t w, uint32_t h, bool msaa, bool update)
    {
        auto res = cache.lock();
        const auto* frame = bindings.scene.frameData.GetFrameData<sc::SurfaceCacheFrameData>();
        if (!ready || !res || !ec.cmd || !ec.device || !bindings.resources.perFrameCB.IsValid() ||
            !frame || !frame->world || !frame->world->grid.ready || !frame->view || !frame->view->currentKnown)
            return;
        auto& view = ForView(frame->view);
        auto& cmd = *ec.cmd;
        const auto stage = update ? ShaderStageMask::Compute : ShaderStageMask::Fragment;
        const auto depth = sc::SurfaceCacheFrameTexture(ec, StandardFrameResources::OpaqueDepth);
        if (update)
        {
            const bool compatible = !hybrid || (view.width == w && view.height == h && view.msaa == msaa);
            const bool history = compatible && view.valid && frame->world->grid.frame > 1;
            view.valid = false;
            if (hybrid && !depth.IsValid()) return;
            view.width = w;
            view.height = h;
            view.msaa = msaa;
            cmd.SetPipeline(trace[(hybrid && msaa ? 2u : 0u) + unsigned(history)]);
            if (!sc::BindSurfaceCacheForTracing(ec, *res, bindings, *frame->world, stage, w, h, true)) return;
            const auto next = view.buffers[view.index ^ 1u];
            cmd.TransitionResource(next, ResourceState::ShaderRead, ResourceState::UnorderedAccess);
            cmd.SetUnorderedAccess(0, next, stage);
            if (history) cmd.SetShaderResource(kProbeSlot, view.buffers[view.index], stage);
            const auto part = ec.BeginGpuPart();
            if (hybrid) cmd.SetShaderResource(TexSlots::PassSRV0, depth, stage);
            cmd.Dispatch(probeCount + (hybrid ? ScreenCount(w, h) : 0u), 1, 1);
            if (hybrid) cmd.SetShaderResource(TexSlots::PassSRV0, TextureHandle::Invalid(), stage);
            ec.EndGpuPart("DDGI trace", part);
            cmd.SetUnorderedAccess(0, BufferHandle::Invalid(), stage);
            cmd.TransitionResource(next, ResourceState::UnorderedAccess, ResourceState::ShaderRead);
            view.index ^= 1u;
            view.valid = true;
        }
        else
        {
            if (!view.valid || !depth.IsValid()) return;
            cmd.SetPipeline(output[msaa]);
            if (!sc::BindSurfaceCacheForTracing(ec, *res, bindings, *frame->world, stage, w, h, stableEdges)) return;
            cmd.SetShaderResource(kProbeSlot, view.buffers[view.index], stage);
            cmd.SetShaderResource(TexSlots::PassSRV0, depth, stage);
            cmd.Draw(3, 1, 0, 0);
            cmd.SetShaderResource(TexSlots::PassSRV0, TextureHandle::Invalid(), stage);
        }
        cmd.SetShaderResource(kProbeSlot, BufferHandle::Invalid(), stage);
        sc::UnbindSurfaceCacheForTracing(ec, stage, update || stableEdges);
    }
};

class Gather final : public sc::ISurfaceCacheGather
{
public:
    std::shared_ptr<State> state = std::make_shared<State>();
    bool IsActive() const noexcept override { return state->ready; }
    float ProbeReach() const noexcept override { return state->screenPrimary ? 0.f : 6.f; }
    uint32_t AuxiliaryCacheRays() const noexcept override
    {
        // DDGI_SCREEN_CACHE updates one third of the settled cells each frame.
        return state->screenPrimary ? (state->probeCount * 32u + 2u) / 3u : 0u;
    }
    void ResetHistory() override { for (auto& v : state->views) v.valid = false; }
    void SetEnabled(bool enabled) override
    {
        if (!enabled)
        {
            if (state->ready) state->Release();
            state->failed = false;
        }
        else if (state->device && !state->failed && !state->ready)
        {
            state->ready = state->Create();
            if (!state->ready)
            {
                state->Release();
                state->failed = true;
                Debug::LogError("DDGI: initialization failed, using screen probes");
            }
        }
    }

    void BuildGather(const PassBuildContext& ctx, const std::string& token) const override
    {
        const auto w = std::max(ctx.frame.viewportWidth, 1u);
        const auto h = std::max(ctx.frame.viewportHeight, 1u);
        const bool msaa = ctx.frame.msaaSamples > 1;
        if (state->screenPrimary)
        {
            sc::BuildScreenProbeGather(ctx, token, state->cache.lock(),
                [s = state, b = ctx.frame.runtimeBindings, w, h, msaa](const rendergraph::RGExecContext& ec)
                    -> sc::ScreenProbeRayCache {
                    if (!b || !s->ready) return {};
                    const auto* frame = b->scene.frameData.GetFrameData<sc::SurfaceCacheFrameData>();
                    if (!frame || !frame->view) return {};
                    auto& view = s->ForView(frame->view);
                    if (!frame->view->historyValid) view.valid = false;
                    s->Execute(ec, *b, w, h, msaa, true);
                    if (!view.valid) return {};
                    return {s->output[msaa], view.buffers[view.index]};
                });
            return;
        }
        const std::string target(sc::kSurfaceCacheGiResource);
        ctx.recipe.resources.push_back({target, false, w, h, Format::RGBA32_FLOAT, RGResourceKind::ColorTexture});
        FrameRecipePassDesc pass{};
        pass.name = "DDGI";
        pass.executorName = "frame.ddgi.output";
        pass.preRenderPassExecutorName = "frame.ddgi.trace";
        pass.accesses.push_back({token, FrameRecipeAccessKind::ReadTexture});
        pass.accesses.push_back({StandardFrameResources::OpaqueDepth, FrameRecipeAccessKind::ReadDepthStencil});
        pass.accesses.push_back({target, FrameRecipeAccessKind::WriteRenderTarget});
        pass.renderPass.enabled = true;
        pass.renderPass.targetResourceName = target;
        pass.renderPass.viewportWidth = w;
        pass.renderPass.viewportHeight = h;
        pass.renderPass.clearColor = true;
        ctx.recipe.passes.push_back(std::move(pass));
        ctx.recipe.opaqueInputs.push_back({target, bindings::surface_cache::kIrradianceTexture});
        for (bool update : {true, false})
            ctx.callbacks.Register(update ? "frame.ddgi.trace" : "frame.ddgi.output",
                [s = state, b = ctx.frame.runtimeBindings, w, h, msaa, update](const rendergraph::RGExecContext& ec) {
                    if (b) s->Execute(ec, *b, w, h, msaa, update);
                });
    }
};

class Feature final : public IEngineFeature
{
    std::shared_ptr<Gather> gather = std::make_shared<Gather>();
    std::shared_ptr<Gather> screen = std::make_shared<Gather>();
public:
    explicit Feature(const std::shared_ptr<sc::SurfaceCacheGpuResources>& cache)
    {
        gather->state->cache = cache;
        screen->state->cache = cache;
        screen->state->screenPrimary = true;
    }
    std::string_view GetName() const noexcept override { return "krom-ddgi"; }
    FeatureID GetID() const noexcept override { return FeatureID::FromString("krom-ddgi"); }
    std::vector<FeatureID> GetDependencies() const noexcept override { return {FeatureID::FromString("krom-surface-cache")}; }
    void Register(FeatureRegistrationContext&) override {}
    bool Initialize(const FeatureInitializationContext& ctx) override
    {
        auto cache = gather->state->cache.lock();
        if (!cache || !cache->RegisterGather("ddgi", gather)) return false;
        if (!cache->RegisterGather("screen_probes_ddgi", screen))
        {
            (void)cache->UnregisterGather("ddgi", *gather);
            return false;
        }
        screen->state->device = &ctx.device;
        gather->state->device = &ctx.device;
        return true;
    }
    void Shutdown(const FeatureShutdownContext&) override
    {
        if (auto cache = gather->state->cache.lock())
        {
            (void)cache->UnregisterGather("screen_probes_ddgi", *screen);
            (void)cache->UnregisterGather("ddgi", *gather);
        }
        screen->SetEnabled(false);
        screen->state->device = nullptr;
        gather->SetEnabled(false);
        gather->state->device = nullptr;
    }
};
}

std::unique_ptr<IEngineFeature> CreateDdgiFeature(const std::shared_ptr<sc::SurfaceCacheGpuResources>& cache)
{
    return std::make_unique<Feature>(cache);
}
}
