#include "HiZFeature.hpp"
#include "renderer/StandardFrameResources.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "core/Debug.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderFramePassInterfaces.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "renderer/RenderRuntimeFrameBindings.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "rendergraph/CompiledFrame.hpp"
#include <algorithm>
#include <string>

namespace engine::renderer::addons::hiz {

namespace {

constexpr std::string_view kExecBuild = "frame.hiz_build";
constexpr std::string_view kExecDebug = "frame.hiz_debug";
constexpr uint32_t kDebugPyramidSlot = 10u;   // KROM_BUFFER_SRV slot of gPyramid in kHiZDebugPsHlsl
constexpr uint64_t kReleaseAfterFrames = 240u;

rendergraph::RGResourceID FindResourceId(const std::vector<rendergraph::CompiledResourceSnapshot>& snaps,
                                         std::string_view name)
{
    for (const auto& s : snaps)
        if (s.debugName == name)
            return s.id;
    return rendergraph::RG_INVALID_RESOURCE;
}

bool Ready(const std::shared_ptr<HiZResources>& res) noexcept
{
    return res && res->gpu.ready;
}

class HiZBuildPass final : public IFramePass
{
public:
    explicit HiZBuildPass(std::shared_ptr<HiZResources> res) : m_res(std::move(res)) {}

    uint32_t  GetContributorId() const noexcept override { return 0x412Au; }
    PipelineCapabilities RequiredInputs() const noexcept override { return {.depthPrepass = true}; }
    PassPhase GetPhase() const noexcept override { return PassPhase::BeforeTransparent; }
    bool DeclaresResource(std::string_view name) const noexcept override
    {
        return Ready(m_res) && m_res->Wanted() && name == kResHiZ;
    }
    uint64_t GetStructureRevision() const noexcept override
    {
        return Ready(m_res) && m_res->Wanted() ? 1u : 0u;
    }

    void BuildPass(const PassBuildContext& ctx) const override
    {
        // The pyramid is made from OpaqueDepth, the depth prepass result: views
        // without a prepass get none (their consumers fall back).
        if (!Ready(m_res) || !m_res->Wanted() || !ctx.frame.enableDepthPrepass)
            return;
        const uint32_t w = ctx.frame.viewportWidth;
        const uint32_t h = ctx.frame.viewportHeight;
        if (w == 0u || h == 0u)
            return;
        const uint32_t samples = std::max(ctx.frame.msaaSamples, 1u);
        const uint64_t viewKey = ctx.frame.viewKey;

        FrameRecipeResourceDesc token{ std::string(kResHiZ), false, 1u, 1u, Format::R8_UNORM,
                                       RGResourceKind::ColorTexture };
        // The pyramid is also read by the next frame (occlusion culling, before
        // this pass): an external output, or the graph would drop the build when
        // no pass of this frame reads the token.
        token.externalOutput = true;
        ctx.recipe.resources.push_back(std::move(token));
        FrameRecipePassDesc pass{};
        pass.name = "HiZBuild";
        pass.executorName = std::string(kExecBuild);
        pass.accesses.push_back({ std::string(StandardFrameResources::OpaqueDepth),
                                  FrameRecipeAccessKind::ReadDepthStencil });
        pass.accesses.push_back({ std::string(kResHiZ), FrameRecipeAccessKind::WriteRenderTarget });
        pass.renderPass.enabled = false;   // compute only
        ctx.recipe.passes.push_back(std::move(pass));

        auto res = m_res;
        ctx.callbacks.Register(kExecBuild,
            [res, w, h, samples, viewKey](const rendergraph::RGExecContext& ec)
            {
                if (!ec.cmd || !ec.device || !ec.resources || !res)
                    return;
                const TextureHandle depth = ec.GetTexture(
                    FindResourceId(*ec.resources, StandardFrameResources::OpaqueDepth));
                if (!depth.IsValid())
                    return;
                const uint64_t frame = res->frame.fetch_add(1u, std::memory_order_relaxed) + 1u;
                std::shared_ptr<HiZPyramid> pyramid = res->PyramidFor(viewKey);
                if (RecordHiZBuild(*ec.device, *ec.cmd, res->gpu, *pyramid, depth, w, h, samples))
                    pyramid->lastBuildFrame = frame;
                ReleaseUnusedPyramids(*ec.device, *res, kReleaseAfterFrames);
            });
    }

private:
    std::shared_ptr<HiZResources> m_res;
};

PipelineHandle DebugPipeline(IDevice& device, HiZGpuResources& gpu, Format format)
{
    const uint32_t key = static_cast<uint32_t>(format);
    if (const auto it = gpu.debugPipelines.find(key); it != gpu.debugPipelines.end())
        return it->second;
    if (!gpu.vsFullscreen.IsValid() || !gpu.psDebug.IsValid())
        return PipelineHandle::Invalid();
    PipelineDesc desc{};
    desc.shaderStages.push_back({ gpu.vsFullscreen, ShaderStageMask::Vertex });
    desc.shaderStages.push_back({ gpu.psDebug, ShaderStageMask::Fragment });
    desc.topology = PrimitiveTopology::TriangleList;
    desc.colorFormat = format;
    desc.depthFormat = Format::Unknown;
    desc.sampleCount = 1u;
    desc.rasterizer.cullMode = CullMode::None;
    desc.depthStencil.depthEnable = false;
    desc.depthStencil.depthWrite = false;
    desc.debugName = "HiZDebug";
    const PipelineHandle pipeline = device.CreatePipeline(desc);
    gpu.debugPipelines.emplace(key, pipeline);
    return pipeline;
}

// Constants of the debug view: the layout and the mip/channel shown.
struct alignas(16) HiZDebugConstants
{
    HiZLayoutConstants layout{};
    uint32_t debug[4]{};
};

class HiZDebugPass final : public IFramePass
{
public:
    explicit HiZDebugPass(std::shared_ptr<HiZResources> res) : m_res(std::move(res)) {}

    uint32_t  GetContributorId() const noexcept override { return 0x412Bu; }
    PipelineCapabilities RequiredInputs() const noexcept override { return {.depthPrepass = true}; }
    PassPhase GetPhase() const noexcept override { return PassPhase::AfterPostProcess; }
    uint64_t GetStructureRevision() const noexcept override
    {
        return Ready(m_res) && m_res->settings.debugView ? 1u : 0u;
    }

    void BuildPass(const PassBuildContext& ctx) const override
    {
        if (!Ready(m_res) || !m_res->settings.debugView)
            return;
        const uint32_t w = std::max(ctx.frame.viewportWidth, 1u);
        const uint32_t h = std::max(ctx.frame.viewportHeight, 1u);
        const std::string target = ctx.frame.hasSceneOutput ? "EditorSceneView" : "Backbuffer";
        const Format format = ctx.frame.outputColorFormat;
        const uint64_t viewKey = ctx.frame.viewKey;

        FrameRecipePassDesc pass{};
        pass.name = "HiZDebug";
        pass.executorName = std::string(kExecDebug);
        pass.accesses.push_back({ std::string(kResHiZ), FrameRecipeAccessKind::ReadTexture });
        pass.accesses.push_back({ target, FrameRecipeAccessKind::WriteRenderTarget });
        pass.renderPass.enabled = true;
        pass.renderPass.targetResourceName = target;
        pass.renderPass.viewportWidth = w;
        pass.renderPass.viewportHeight = h;
        pass.renderPass.clearColor = false;
        pass.renderPass.clearDepth = false;
        ctx.recipe.passes.push_back(std::move(pass));

        auto res = m_res;
        auto bindings = ctx.frame.runtimeBindings;
        ctx.callbacks.Register(kExecDebug,
            [res, bindings, format, viewKey](const rendergraph::RGExecContext& ec)
            {
                if (!ec.cmd || !ec.device || !res || !res->settings.debugView || !bindings ||
                    !bindings->resources.perFrameCB.IsValid())
                    return;
                const std::shared_ptr<HiZPyramid> pyramid = res->FindPyramid(viewKey);
                if (!pyramid)
                    return;
                const PipelineHandle pipeline = DebugPipeline(*ec.device, res->gpu, format);
                if (!pipeline.IsValid())
                    return;
                HiZDebugConstants constants{};
                constants.layout = MakeHiZLayoutConstants(pyramid->layout);
                constants.debug[0] = std::min(res->settings.debugMip, pyramid->layout.mipCount - 1u);
                constants.debug[1] = static_cast<uint32_t>(res->settings.debugChannel);
                BufferDesc desc{};
                desc.byteSize = (sizeof(constants) + kConstantBufferAlignment - 1u) / kConstantBufferAlignment *
                                kConstantBufferAlignment;
                desc.type = BufferType::Constant;
                desc.usage = ResourceUsage::ConstantBuffer | ResourceUsage::CopyDest;
                desc.access = MemoryAccess::CpuWrite;
                desc.initialState = ResourceState::ConstantBuffer;
                desc.debugName = "HiZ_DebugCB";
                const BufferHandle cb = res->gpu.debugConstants.Next(*ec.device, desc);
                if (!cb.IsValid())
                    return;
                ec.device->UploadBufferData(cb, &constants, sizeof(constants));
                ec.cmd->SetPipeline(pipeline);
                ec.cmd->SetConstantBuffer(CBSlots::PerFrame, bindings->resources.perFrameCB, ShaderStageMask::Fragment);
                ec.cmd->SetConstantBuffer(CBSlots::PerPass, cb, ShaderStageMask::Fragment);
                ec.cmd->SetShaderResource(kDebugPyramidSlot, pyramid->buffer, ShaderStageMask::Fragment);
                ec.cmd->Draw(3u, 1u, 0u, 0u);
                ec.cmd->SetShaderResource(kDebugPyramidSlot, BufferHandle::Invalid(), ShaderStageMask::Fragment);
            });
    }

private:
    std::shared_ptr<HiZResources> m_res;
};

class HiZFeature final : public IEngineFeature
{
public:
    explicit HiZFeature(std::shared_ptr<HiZResources> res)
        : m_res(res ? std::move(res) : std::make_shared<HiZResources>())
        , m_build(std::make_shared<HiZBuildPass>(m_res))
        , m_debug(std::make_shared<HiZDebugPass>(m_res))
    {}

    std::string_view GetName() const noexcept override { return "krom-hiz"; }
    FeatureID GetID() const noexcept override { return FeatureID::FromString("krom-hiz"); }

    void Register(FeatureRegistrationContext& context) override
    {
        context.RegisterPassContributor(m_build);
        context.RegisterPassContributor(m_debug);
    }

    bool Initialize(const FeatureInitializationContext& context) override
    {
        m_device = &context.device;
        // Without compute the feature stays in place and builds nothing.
        (void)EnsureHiZGpuResources(context.device, m_res->gpu);
        return true;
    }

    void Shutdown(const FeatureShutdownContext&) override
    {
        if (m_device && m_res)
            DestroyHiZGpuResources(*m_device, *m_res);
        m_device = nullptr;
    }

    std::shared_ptr<HiZResources> Resources() const noexcept { return m_res; }

private:
    IDevice* m_device = nullptr;
    std::shared_ptr<HiZResources> m_res;
    std::shared_ptr<HiZBuildPass> m_build;
    std::shared_ptr<HiZDebugPass> m_debug;
};

} // namespace

std::unique_ptr<IEngineFeature> CreateHiZFeature(std::shared_ptr<HiZResources>* outResources)
{
    auto feature = std::make_unique<HiZFeature>(outResources ? *outResources : nullptr);
    if (outResources)
        *outResources = feature->Resources();
    return feature;
}

} // namespace engine::renderer::addons::hiz
