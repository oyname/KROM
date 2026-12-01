#include "addons/shadow/ShadowFeature.hpp"

#include "addons/lighting/LightingFrameData.hpp"
#include "addons/shadow/ShadowAtlasCache.hpp"
#include "addons/shadow/ShadowCasterCulling.hpp"
#include "addons/shadow/ShadowExtraction.hpp"
#include "addons/shadow/ShadowFrameData.hpp"
#include "renderer/FeatureID.hpp"
#include "renderer/FrameRingBuffer.hpp"
#include "renderer/RenderExtractionContext.hpp"
#include "renderer/RenderFramePassInterfaces.hpp"
#include "renderer/RenderPassRegistry.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "renderer/GpuResourceRuntime.hpp"
#include "renderer/RenderRuntimeFrameBindings.hpp"
#include "renderer/ShaderRuntime.hpp"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>

namespace {

[[nodiscard]] uint32_t NextShadowCapacity(uint32_t required) noexcept
{
    uint32_t capacity = 1u;
    while (capacity < required)
        capacity <<= 1u;
    return capacity;
}

void FillMatrixRowMajor(const engine::math::Mat4& m, float out[16]) noexcept
{
    std::memcpy(out, m.Data(), sizeof(float) * 16u);
}

void FillFloat4(const float x, const float y, const float z, const float w, float out[4]) noexcept
{
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

struct ShadowHardwareDepthBias
{
    float constantFactor = 0.0f;
    float slopeFactor = 0.0f;
};

struct alignas(16) GpuShadowLightData
{
    float meta[4];
    float extra[4];
    float params[4];   // x = ShadowFilter, y = lightSize (per light; Forward+)
};
static_assert(sizeof(GpuShadowLightData) == 48u, "GpuShadowLightData must match shaders/pbr_forward_plus.ps.hlsl");
static_assert(static_cast<uint32_t>(engine::kShadowFilterMax) < 16u, "filterModes packs 4 bits per light");

struct alignas(16) GpuShadowViewData
{
    float rect[4];
    float viewProj[16];
};

[[nodiscard]] ShadowHardwareDepthBias GetShadowHardwareDepthBias(const engine::renderer::IDevice& device) noexcept
{
    // slopeFactor wird auf allen Backends konsistent als Max-Depth-Slope-Multiplikator
    // interpretiert (DX11: SlopeScaledDepthBias, GL: glPolygonOffset factor,
    // Vulkan: depthBiasSlopeFactor). Er kompensiert den Tiefenfehler an Polygon-
    // Kanten automatisch proportional zum Einfallswinkel und beseitigt damit
    // Shadow Acne ohne fixen Bias-Wert pro Material.
    //
    // constantFactor bleibt 0: auf DX11+D32_FLOAT ist DepthBias ein INT und
    // hat bei Float-Tiefenpuffern keine Wirkung; Vulkan/GL wuerden abweichende
    // Einheiten benoetigen.
    // One slope unit covers rasterization error. Three units pushed wall
    // surfaces several texels away and exposed joints in distant cascades.
    return { .constantFactor = 0.0f, .slopeFactor = 1.0f };
}

// Tile edge of a request in the atlas: the size ShadowAtlasLayout gave it.
[[nodiscard]] uint32_t ShadowTileSize(const engine::addons::shadow::ShadowRequest& request) noexcept
{
    return std::max(1u, request.effectiveResolution != 0u ? request.effectiveResolution
                                                          : request.settings.resolution);
}

[[nodiscard]] float AdjustShadowReceiverBias(const engine::renderer::IDevice* device,
                                             float bias) noexcept
{
    (void)device;
    return bias;
}

} // namespace

namespace engine::addons::shadow {
namespace {

class ShadowExtractionStep final : public renderer::ISceneExtractionStep
{
public:
    explicit ShadowExtractionStep(ShadowExtractionConfig config)
        : m_config(config)
    {
    }

    std::string_view GetName() const noexcept override { return "shadow.extract"; }

    void Extract(const renderer::SceneExtractionContext& ctx) const override
    {
        ExtractShadow(ctx, m_config, &m_temporalState);
    }

private:
    ShadowExtractionConfig m_config{};
    mutable ShadowExtractionTemporalState m_temporalState{};
};

class ShadowFrameConstantsContributor final : public renderer::IFrameConstantsContributor
{
public:
    explicit ShadowFrameConstantsContributor(std::shared_ptr<ShadowAtlasCache> atlasCache)
        : m_atlasCache(std::move(atlasCache))
    {
    }

    ~ShadowFrameConstantsContributor() override
    {
        // GPU resources must be released explicitly while the device is still alive.
        m_device = nullptr;
        m_shadowLightBuffers.Release(nullptr);
        m_shadowViewBuffers.Release(nullptr);
    }

    std::string_view GetName() const noexcept override { return "shadow.frame_constants"; }

    void OnDeviceShutdown() noexcept override
    {
        ReleaseBuffers();
        if (m_atlasCache)
            m_atlasCache->Release();
        m_device = nullptr;
    }

    void Contribute(const renderer::FrameConstantsContributionContext& context,
                    renderer::FrameConstants& fc) const override
    {
        m_device = context.device;
        const ShadowFrameData* shadow = context.GetFrameData<ShadowFrameData>();
        ShadowFrameData* mutableShadow = const_cast<ShadowFrameData*>(shadow);
        const ShadowRequest* request = shadow ? shadow->GetCurrentRenderPathPrimaryRequest() : nullptr;
        const ShadowView* selectedView = shadow ? shadow->GetCurrentRenderPathPrimaryView() : nullptr;
        std::vector<GpuShadowLightData> gpuLights;
        std::vector<GpuShadowViewData> gpuViews;
        // Filter and light size per shadow light: each light keeps its own filter.
        ShadowFilterFrameParams filterParams{};

        fc.shadowLightCount = 0u;
        fc.shadowViewCount = 0u;
        fc.shadowBufferLightCount = 0u;
        fc.shadowBufferViewCount = 0u;
        for (uint32_t i = 0u; i < renderer::kMaxShadowLightsPerFrame; ++i)
        {
            std::memset(fc.shadowLightMeta[i], 0, sizeof(fc.shadowLightMeta[i]));
            std::memset(fc.shadowLightExtra[i], 0, sizeof(fc.shadowLightExtra[i]));
        }
        for (uint32_t i = 0u; i < renderer::kMaxShadowViewsPerFrame; ++i)
        {
            std::memset(fc.shadowViewRect[i], 0, sizeof(fc.shadowViewRect[i]));
            std::memset(fc.shadowViewProj[i], 0, sizeof(fc.shadowViewProj[i]));
        }

        if (shadow && shadow->HasCurrentRenderPathRequests())
        {
            const uint32_t shadowCount = static_cast<uint32_t>(
                std::min<size_t>(shadow->currentRenderPath.requestIndices.size(), UINT32_MAX));
            uint32_t shadowViewCount = 0u;
            for (uint32_t i = 0u; i < shadowCount; ++i)
            {
                const size_t requestIndex = shadow->currentRenderPath.requestIndices[i];
                if (requestIndex >= shadow->requests.size())
                    continue;
                shadowViewCount += static_cast<uint32_t>(
                    std::min<size_t>(shadow->requests[requestIndex].views.size(),
                                     static_cast<size_t>(UINT32_MAX - shadowViewCount)));
            }
            const uint32_t activeShadowResolution = context.GetActiveShadowResolution();
            const float invAtlasSize = 1.0f / static_cast<float>(std::max(1u, activeShadowResolution));
            const float atlasTexelSize = shadowViewCount > 0u && activeShadowResolution > 0u
                ? (1.0f / static_cast<float>(activeShadowResolution))
                : 0.0f;

            fc.shadowLightCount = std::min(shadowCount, renderer::kMaxShadowLightsPerFrame);
            fc.shadowViewCount = std::min(shadowViewCount, renderer::kMaxShadowViewsPerFrame);
            fc.shadowBufferLightCount = shadowCount;
            fc.shadowBufferViewCount = shadowViewCount;
            gpuLights.reserve(shadowCount);
            gpuViews.reserve(shadowViewCount);
            uint32_t atlasViewIndex = 0u;
            for (uint32_t i = 0u; i < shadowCount; ++i)
            {
                const size_t requestIndex = shadow->currentRenderPath.requestIndices[i];
                if (requestIndex >= shadow->requests.size())
                    continue;

                const ShadowRequest& atlasRequest = shadow->requests[requestIndex];
                if (atlasRequest.views.empty())
                    continue;

                float lightMeta[4]{};
                float lightExtra[4]{};
                const float receiverBias = AdjustShadowReceiverBias(context.device,
                                                                     atlasRequest.settings.bias);
                FillFloat4(static_cast<float>(atlasRequest.visibleLightIndex),
                           receiverBias,
                           atlasRequest.settings.normalBias,
                           atlasRequest.settings.strength,
                           lightMeta);
                const uint32_t firstViewIndex = atlasViewIndex;
                const uint32_t requestViewCount = static_cast<uint32_t>(atlasRequest.views.size());
                FillFloat4(static_cast<float>(firstViewIndex),
                           static_cast<float>(requestViewCount),
                           atlasRequest.settings.maxDistance,
                           atlasRequest.settings.cascadeLambda,
                           lightExtra);
                const uint32_t filterMode = std::min(static_cast<uint32_t>(atlasRequest.settings.filter),
                                                     static_cast<uint32_t>(kShadowFilterMax));
                if (i < renderer::kMaxShadowLightsPerFrame)
                {
                    std::memcpy(fc.shadowLightMeta[i], lightMeta, sizeof(fc.shadowLightMeta[i]));
                    std::memcpy(fc.shadowLightExtra[i], lightExtra, sizeof(fc.shadowLightExtra[i]));
                    filterParams.lightSizes[i] = atlasRequest.settings.lightSize;
                    filterParams.filterModes |= filterMode << (4u * i);
                }
                GpuShadowLightData gpuLight{};
                std::memcpy(gpuLight.meta, lightMeta, sizeof(gpuLight.meta));
                std::memcpy(gpuLight.extra, lightExtra, sizeof(gpuLight.extra));
                FillFloat4(static_cast<float>(filterMode), atlasRequest.settings.lightSize, 0.0f, 0.0f,
                           gpuLight.params);
                gpuLights.push_back(gpuLight);

                for (uint32_t viewIndex = 0u; viewIndex < requestViewCount; ++viewIndex, ++atlasViewIndex)
                {
                    const ShadowView& atlasView = atlasRequest.views[viewIndex];
                    const float tileScale = static_cast<float>(ShadowTileSize(atlasRequest)) * invAtlasSize;
                    const math::Mat4 adjustedShadowVP =
                        context.shadowClipSpaceAdjustment * atlasRequest.views[viewIndex].viewProj;
                    float viewRect[4]{};
                    float viewProj[16]{};
                    // Tile placed by ShadowAtlasLayout (texels -> atlas UV).
                    FillFloat4(static_cast<float>(atlasView.atlasX) * invAtlasSize,
                               static_cast<float>(atlasView.atlasY) * invAtlasSize,
                               tileScale,
                               tileScale,
                               viewRect);
                    FillMatrixRowMajor(adjustedShadowVP, viewProj);
                    if (atlasViewIndex < renderer::kMaxShadowViewsPerFrame)
                    {
                        std::memcpy(fc.shadowViewRect[atlasViewIndex], viewRect, sizeof(fc.shadowViewRect[atlasViewIndex]));
                        std::memcpy(fc.shadowViewProj[atlasViewIndex], viewProj, sizeof(fc.shadowViewProj[atlasViewIndex]));
                    }
                    GpuShadowViewData gpuView{};
                    std::memcpy(gpuView.rect, viewRect, sizeof(gpuView.rect));
                    std::memcpy(gpuView.viewProj, viewProj, sizeof(gpuView.viewProj));
                    gpuViews.push_back(gpuView);
                }
                fc.shadowTexelSize = atlasTexelSize;
            }
        }

        if (mutableShadow)
            UpdateGpuBuffers(*mutableShadow, gpuLights, gpuViews);

        if (!request || !selectedView)
        {
            renderer::WriteFrameParameterBlock(fc, kShadowFilterFrameParameterBlock, filterParams);
            fc.shadowCascadeCount = 0u;
            fc.shadowFilterMode   = 0u;
            fc.shadowBias         = 0.f;
            fc.shadowNormalBias   = 0.f;
            fc.shadowStrength     = 1.f;
            fc.shadowTexelSize    = 0.f;
            return;
        }

        fc.shadowCascadeCount = 1u;
        // Global filter of the first light: legacy lit still uses it.
        fc.shadowFilterMode   = static_cast<uint32_t>(request->settings.filter);
        filterParams.lightSize = request->settings.lightSize;
        renderer::WriteFrameParameterBlock(fc, kShadowFilterFrameParameterBlock, filterParams);
        fc.shadowBias         = AdjustShadowReceiverBias(context.device, request->settings.bias);
        fc.shadowNormalBias   = request->settings.normalBias;
        fc.shadowStrength     = request->settings.strength;
        if (fc.shadowLightCount == 0u)
            fc.shadowTexelSize = 1.f / static_cast<float>(std::max(1u, request->settings.resolution));
    }

private:
    void UpdateGpuBuffers(ShadowFrameData& shadow,
                          const std::vector<GpuShadowLightData>& gpuLights,
                          const std::vector<GpuShadowViewData>& gpuViews) const
    {
        shadow.gpu.lightCount = static_cast<uint32_t>(gpuLights.size());
        shadow.gpu.viewCount = static_cast<uint32_t>(gpuViews.size());
        if (!m_device)
            return;

        // A new copy every frame: writing the copy of the previous frame would wait for it.
        if (!gpuLights.empty())
        {
            const BufferHandle buffer = m_shadowLightBuffers.Next(
                *m_device,
                MakeStructuredDesc(static_cast<uint32_t>(gpuLights.size()), sizeof(GpuShadowLightData), "Shadow_LightBuffer"));
            if (buffer.IsValid())
            {
                m_device->UploadBufferData(buffer, gpuLights.data(), gpuLights.size() * sizeof(GpuShadowLightData));
                shadow.gpu.lightBuffer = buffer;
                shadow.gpu.lightCapacity = static_cast<uint32_t>(m_shadowLightBuffers.CurrentByteSize() / sizeof(GpuShadowLightData));
            }
        }

        if (!gpuViews.empty())
        {
            const BufferHandle buffer = m_shadowViewBuffers.Next(
                *m_device,
                MakeStructuredDesc(static_cast<uint32_t>(gpuViews.size()), sizeof(GpuShadowViewData), "Shadow_ViewBuffer"));
            if (buffer.IsValid())
            {
                m_device->UploadBufferData(buffer, gpuViews.data(), gpuViews.size() * sizeof(GpuShadowViewData));
                shadow.gpu.viewBuffer = buffer;
                shadow.gpu.viewCapacity = static_cast<uint32_t>(m_shadowViewBuffers.CurrentByteSize() / sizeof(GpuShadowViewData));
            }
        }
    }

    [[nodiscard]] static renderer::BufferDesc MakeStructuredDesc(uint32_t requiredElements,
                                                                 uint32_t stride,
                                                                 const char* debugName)
    {
        renderer::BufferDesc desc{};
        desc.byteSize = static_cast<uint64_t>(NextShadowCapacity(requiredElements)) * stride;
        desc.stride = stride;
        desc.type = renderer::BufferType::Structured;
        desc.usage = renderer::ResourceUsage::ShaderResource;
        desc.access = renderer::MemoryAccess::CpuWrite;
        desc.initialState = renderer::ResourceState::ShaderRead;
        desc.debugName = debugName;
        return desc;
    }

    void ReleaseBuffers() const
    {
        if (!m_device)
            return;
        m_shadowLightBuffers.Release(m_device);
        m_shadowViewBuffers.Release(m_device);
    }

    std::shared_ptr<ShadowAtlasCache> m_atlasCache;
    mutable renderer::IDevice* m_device = nullptr;
    mutable renderer::FrameRingBuffer m_shadowLightBuffers;
    mutable renderer::FrameRingBuffer m_shadowViewBuffers;
};

// ShadowPassContributor – deklariert Shadow-Atlas-Ressource und -Pass im Recipe
// und registriert den Executor (Atlas-Layout, Per-View-Upload, Draw).
// Die Pipeline besitzt danach nur noch den Lese-Zugriff auf den Shadow-Atlas.
class ShadowPassContributor final : public renderer::IPassContributor
{
public:
    // FNV-32-Konstante für "krom-shadow-pass" – stabil über alle Builds.
    static constexpr uint32_t kId = 0xD4B5A3C1u;

    explicit ShadowPassContributor(std::shared_ptr<ShadowAtlasCache> atlasCache)
        : m_atlasCache(std::move(atlasCache))
    {
    }

    uint32_t  GetContributorId() const noexcept override { return kId; }
    renderer::PassPhase GetPhase() const noexcept override { return renderer::PassPhase::BeforeOpaque; }

    bool DeclaresResource(std::string_view name) const noexcept override
    {
        return name == "ShadowMap";
    }

    void BuildPass(const renderer::PassBuildContext& ctx) const override
    {
        const uint32_t atlasSize = ctx.frame.ActiveShadowResolution();
        if (atlasSize == 0u)
            return;

        auto runtime = ctx.frame.runtimeBindings;

        // Cached shadow maps: the atlas outlives the frame, so unchanged tiles
        // keep their depth. Without a device or clear pipeline: transient atlas,
        // cleared and drawn completely every frame.
        renderer::IDevice* device = runtime && runtime->resources.gpuRuntime
            ? runtime->resources.gpuRuntime->GetDevice()
            : nullptr;
        ShadowAtlasCache::Atlas* atlas = nullptr;
        if (device && m_atlasCache && m_atlasCache->IsEnabled() &&
            m_atlasCache->EnsureClearPipeline(*device))
        {
            atlas = m_atlasCache->Acquire(*device, atlasSize);
        }

        // Shadow atlas resource (D32, atlasSize x atlasSize).
        renderer::FrameRecipeResourceDesc atlasResource{
            "ShadowMap",
            false,
            atlasSize,
            atlasSize,
            renderer::Format::D32_FLOAT,
            rendergraph::RGResourceKind::ShadowMap
        };
        if (atlas)
        {
            atlasResource.importedRenderTarget = atlas->renderTarget;
            atlasResource.importedTexture      = atlas->depthTexture;
        }
        ctx.recipe.resources.push_back(std::move(atlasResource));

        // Shadow-Pass: schreibt in den Atlas, Executor = "frame.shadow".
        renderer::FrameRecipePassDesc shadowPass{};
        shadowPass.name         = "ShadowPass";
        shadowPass.executorName = "frame.shadow";
        shadowPass.accesses.push_back({"ShadowMap", renderer::FrameRecipeAccessKind::WriteDepthStencil});
        shadowPass.renderPass.enabled             = true;
        shadowPass.renderPass.targetResourceName  = "ShadowMap";
        shadowPass.renderPass.viewportWidth       = atlasSize;
        shadowPass.renderPass.viewportHeight      = atlasSize;
        // The cached atlas keeps its content; each redrawn tile is cleared alone.
        shadowPass.renderPass.clearDepth          = atlas == nullptr;
        ctx.recipe.passes.push_back(std::move(shadowPass));

        // Executor – Atlas-Layout, Per-View VP-Matrix, Draw.
        // drawObjects kapselt die per-Objekt Material-Bind+Draw-Logik der Pipeline.
        auto drawObjects = ctx.drawObjects;
        auto atlasCache  = atlas ? m_atlasCache : nullptr;
        // Reused per view so culling does not allocate every frame.
        auto viewCasters = std::make_shared<renderer::DrawList>();
        ctx.callbacks.Register("frame.shadow",
            [runtime, drawObjects, viewCasters, atlasCache, atlas](const rendergraph::RGExecContext& execCtx)
            {
                if (!runtime || !runtime->scene.renderQueue)
                    return;
                const renderer::DrawList* list =
                    runtime->scene.renderQueue->FindList(renderer::StandardRenderPasses::Shadow());
                if (!list || !runtime->scene.perFrameConstantsData || !runtime->resources.perFrameCB.IsValid())
                    return;

                const auto* shadowData =
                    runtime->scene.frameData.GetFrameData<ShadowFrameData>();
                if (!shadowData || !shadowData->HasCurrentRenderPathRequests())
                {
                    // Draws over the whole atlas: no cached tile survives.
                    if (atlas)
                        atlas->tiles.clear();
                    if (drawObjects && list) drawObjects(*list, execCtx);
                    return;
                }

                const uint32_t shadowCount = static_cast<uint32_t>(
                    std::min<size_t>(shadowData->currentRenderPath.requestIndices.size(), UINT32_MAX));

                uint32_t shadowViewCount = 0u;
                for (uint32_t i = 0u; i < shadowCount; ++i)
                {
                    const size_t requestIndex = shadowData->currentRenderPath.requestIndices[i];
                    if (requestIndex >= shadowData->requests.size())
                        continue;
                    shadowViewCount += static_cast<uint32_t>(
                        std::min<size_t>(shadowData->requests[requestIndex].views.size(),
                                         static_cast<size_t>(UINT32_MAX - shadowViewCount)));
                }

                const renderer::BufferBinding previousBinding = runtime->resources.perFrameBinding;
                const auto arena =
                    runtime->resources.gpuRuntime
                        ? runtime->resources.gpuRuntime->AllocateConstantArena(
                              sizeof(renderer::FrameConstants), shadowViewCount, "ShadowPerFrameArena")
                        : renderer::GpuResourceRuntime::ConstantArenaResult{};

                uint32_t atlasViewIndex = 0u;
                for (uint32_t shadowIndex = 0u; shadowIndex < shadowCount; ++shadowIndex)
                {
                    const size_t requestIndex =
                        shadowData->currentRenderPath.requestIndices[shadowIndex];
                    if (requestIndex >= shadowData->requests.size())
                        continue;
                    const auto& request = shadowData->requests[requestIndex];
                    if (request.views.empty())
                        continue;

                    const uint32_t requestViewCount = static_cast<uint32_t>(request.views.size());

                    for (uint32_t vi = 0u; vi < requestViewCount; ++vi, ++atlasViewIndex)
                    {
                        const auto& view = request.views[vi];
                        const uint32_t tileSize = ShadowTileSize(request);
                        const math::Mat4 adjustedVP =
                            execCtx.device->GetShadowClipSpaceAdjustment() * view.viewProj;
                        auto& shadowStats = runtime->shadowPass;
                        ++shadowStats.views;

                        // Only casters that intersect this shadow view can write
                        // depth into its tile (near plane excluded: depth is clamped).
                        const size_t culled = FilterShadowCastersForView(*list, view.viewProj, *viewCasters);
                        const renderer::DrawList& casters = culled == 0u ? *list : *viewCasters;
                        shadowStats.culled += static_cast<uint32_t>(culled);

                        // Cached tile: same light view and the same casters as
                        // when it was drawn, so its depth is still right.
                        ShadowTileSignature signature{};
                        if (atlas)
                        {
                            const auto* shaderRuntime = runtime->material.shaderRuntime;
                            signature = ComputeShadowTileSignature(
                                adjustedVP, view.atlasX, view.atlasY, tileSize, casters,
                                *runtime->scene.renderQueue, runtime->material.materials,
                                shaderRuntime && shaderRuntime->HasPendingShaderCompiles());
                            if (signature.cacheable &&
                                atlas->IsTileValid(view.atlasX, view.atlasY, tileSize, signature.value))
                            {
                                ++shadowStats.cachedViews;
                                continue;
                            }
                        }
                        shadowStats.drawn += static_cast<uint32_t>(casters.items.size());

                        renderer::FrameConstants shadowFrame = *runtime->scene.perFrameConstantsData;
                        // Im Shadow-Pass ist das Licht die Kamera: die Shadow-VSs
                        // transformieren mit viewProjMatrix dieser Pro-View-Konstanten.
                        std::memcpy(shadowFrame.viewProjMatrix,
                                    adjustedVP.Data(),
                                    sizeof(shadowFrame.viewProjMatrix));

                        if (arena.buffer.IsValid() && arena.alignedStride > 0u)
                        {
                            const uint32_t offset = atlasViewIndex * arena.alignedStride;
                            runtime->resources.gpuRuntime->UploadBuffer(arena.buffer,
                                                                        &shadowFrame,
                                                                        sizeof(renderer::FrameConstants),
                                                                        offset);
                            runtime->resources.perFrameBinding = renderer::BufferBinding{
                                arena.buffer,
                                offset,
                                static_cast<uint32_t>(sizeof(renderer::FrameConstants))
                            };
                        }
                        else
                        {
                            runtime->resources.perFrameBinding = {};
                            execCtx.device->UploadBufferData(runtime->resources.perFrameCB,
                                                             &shadowFrame,
                                                             sizeof(renderer::FrameConstants));
                        }

                        // Tile placed by ShadowAtlasLayout.
                        execCtx.cmd->SetViewport(static_cast<float>(view.atlasX),
                                                 static_cast<float>(view.atlasY),
                                                 static_cast<float>(tileSize),
                                                 static_cast<float>(tileSize),
                                                 0.f, 1.f);
                        execCtx.cmd->SetScissor(static_cast<int32_t>(view.atlasX),
                                                static_cast<int32_t>(view.atlasY),
                                                tileSize, tileSize);
                        if (atlas)
                        {
                            atlasCache->ClearViewport(*execCtx.cmd);
                            atlas->StoreTile(view.atlasX, view.atlasY, tileSize,
                                             signature.value, signature.cacheable && drawObjects);
                        }
                        if (drawObjects && !casters.items.empty())
                            drawObjects(casters, execCtx);
                    }
                }

                runtime->resources.perFrameBinding = previousBinding;
                if (!arena.buffer.IsValid())
                {
                    execCtx.device->UploadBufferData(runtime->resources.perFrameCB,
                                                     runtime->scene.perFrameConstantsData,
                                                     sizeof(renderer::FrameConstants));
                }
            });
    }

private:
    std::shared_ptr<ShadowAtlasCache> m_atlasCache;
};

class ShadowFeature final : public renderer::IEngineFeature
{
public:
    explicit ShadowFeature(ShadowFeatureConfig config)
        : m_extractionStep(std::make_shared<ShadowExtractionStep>(
              ShadowExtractionConfig{
                  .maxShadowLights = config.maxShadowLights,
                  .maxShadowViews = config.maxShadowViews,
                  .maxShadowAtlasResolution = config.maxShadowAtlasResolution,
                  .quality = config.quality
              }))
        , m_atlasCache(std::make_shared<ShadowAtlasCache>())
        , m_frameContributor(std::make_shared<ShadowFrameConstantsContributor>(m_atlasCache))
        , m_passContributor(std::make_shared<ShadowPassContributor>(m_atlasCache))
    {
    }

    std::string_view GetName() const noexcept override { return "krom-shadow"; }

    renderer::FeatureID GetID() const noexcept override
    {
        return renderer::FeatureID::FromString("krom-shadow");
    }

    std::vector<renderer::FeatureID> GetDependencies() const noexcept override
    {
        return { renderer::FeatureID::FromString("krom-lighting") };
    }

    void Register(renderer::FeatureRegistrationContext& context) override
    {
        context.RegisterSceneExtractionStep(m_extractionStep);
        context.RegisterFrameParameterBlock(kShadowFilterFrameParameterBlock);
        context.RegisterFrameConstantsContributor(m_frameContributor);
        context.RegisterPassContributor(m_passContributor);
    }

    bool Initialize(const renderer::FeatureInitializationContext& context) override
    {
        const ShadowHardwareDepthBias bias = GetShadowHardwareDepthBias(context.device);
        context.shaderRuntime.SetShadowDepthBias(bias.constantFactor, bias.slopeFactor);
        return true;
    }

    void Shutdown(const renderer::FeatureShutdownContext& context) override
    {
        (void)context;
        m_passContributor.reset();
        m_frameContributor.reset();
        m_extractionStep.reset();
    }

private:
    renderer::SceneExtractionStepPtr       m_extractionStep;
    std::shared_ptr<ShadowAtlasCache>      m_atlasCache;
    renderer::FrameConstantsContributorPtr m_frameContributor;
    renderer::PassContributorPtr           m_passContributor;
};

} // namespace

std::unique_ptr<renderer::IEngineFeature> CreateShadowFeature(ShadowFeatureConfig config)
{
    return std::make_unique<ShadowFeature>(config);
}

} // namespace engine::addons::shadow
