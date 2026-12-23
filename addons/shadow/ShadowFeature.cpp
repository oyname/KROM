#include "renderer/SceneLightingBindings.hpp"
#include "addons/scene_bvh/Bindings.hpp"
#include "addons/shadow/Bindings.hpp"
#include "addons/shadow/ShadowShaderVariants.hpp"
#include "addons/shadow/ShadowDenoise.hpp"
#include "addons/shadow/ShadowFeature.hpp"

#include "addons/lighting/LightingFrameData.hpp"
#include "addons/shadow/ShadowAtlasCache.hpp"
#include "addons/shadow/ShadowCasterCulling.hpp"
#include "addons/shadow/ShadowExtraction.hpp"
#include "addons/shadow/ShadowFrameData.hpp"
#include "addons/scene_bvh/SceneBvhFeature.hpp"
#include "platform/IPlatformTiming.hpp"
#include "renderer/FeatureID.hpp"
#include "renderer/FrameRingBuffer.hpp"
#include "renderer/RenderExtractionContext.hpp"
#include "renderer/RenderFramePassInterfaces.hpp"
#include "renderer/RenderPassRegistry.hpp"
#include "renderer/RenderPipelineRecipe.hpp"
#include "renderer/GpuResourceRuntime.hpp"
#include "renderer/RenderRuntimeFrameBindings.hpp"
#include "renderer/ShaderRuntime.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "rendergraph/CompiledFrame.hpp"
#include "core/Debug.hpp"
#include "jobs/JobSystem.hpp"
#include <atomic>
#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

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
    // x = ShadowFilter (ray-traced: rays per pixel of the passes that shade directly; what
    // the mask pass takes is in extra.x, extra.z and extra.w), y = lightSize (per light; Forward+),
    // z = shadow mask channel (-1: none), w = TLAS node count of a ray-traced light
    float params[4];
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

struct ShadowMaskGpu
{
    renderer::IDevice*        device = nullptr;
    ShaderHandle    vs;
    ShaderHandle    ps[2];        // [0] depth, [1] MSAA depth (sample 0)
    PipelineHandle  pipeline[2];
    // KROM_SHADOW_RAY variants (ray-traced point/spot lights), made on first use.
    ShaderHandle    psRay[2];
    PipelineHandle  pipelineRay[2];
    PipelineHandle  pipelineRayDenoise[2];   // same shader, also writes the denoiser's inputs
    ShadowDenoiseGpu denoise;
    bool                      failed = false;
    bool                      rayFailed[2] = { false, false };   // per variant ([1] MSAA)
    std::shared_ptr<ShaderCompileJob> rayCompile[2];   // in the background
    // Sample layouts a mask pass was built for lately (frame graph builds).
    bool                      layoutUsed[2] = { false, false };
    // The view about to be rendered has ray-traced shadows but no shadow map:
    // its mask pass reads no atlas. Written by the frame constants step, read
    // by the frame graph build of the same view.
    bool                      rayOnlyView = false;
    // It has soft ray-traced lights in the mask: its graph gets the denoiser.
    bool                      denoiseView = false;
    // The mask pass of the view being drawn ran, so the denoiser has its inputs.
    bool                      maskDrawn = false;

    void Release() noexcept
    {
        if (device)
        {
            ReleaseShadowDenoise(*device, denoise);
            for (auto& p : pipelineRayDenoise) if (p.IsValid()) device->DestroyPipeline(p);
            for (auto& p : pipeline)    if (p.IsValid()) device->DestroyPipeline(p);
            for (auto& p : pipelineRay) if (p.IsValid()) device->DestroyPipeline(p);
            for (auto& sh : ps)         if (sh.IsValid()) device->DestroyShader(sh);
            for (auto& sh : psRay)      if (sh.IsValid()) device->DestroyShader(sh);
            if (vs.IsValid()) device->DestroyShader(vs);
        }
        pipeline[0] = pipeline[1] = PipelineHandle::Invalid();
        pipelineRay[0] = pipelineRay[1] = PipelineHandle::Invalid();
        pipelineRayDenoise[0] = pipelineRayDenoise[1] = PipelineHandle::Invalid();
        ps[0] = ps[1] = ShaderHandle::Invalid();
        psRay[0] = psRay[1] = ShaderHandle::Invalid();
        vs = ShaderHandle::Invalid();
        device = nullptr;
        failed = false;
        rayFailed[0] = rayFailed[1] = false;
        rayCompile[0].reset();
        rayCompile[1].reset();
        rayOnlyView = false;
        denoiseView = false;
        maskDrawn = false;
    }
};

// Mask pass pipelines, see the shadow mask section below.
[[nodiscard]] renderer::ShaderVariantSetStatus EnsureShadowMaskRayPipeline(renderer::IDevice& device,
                                                                           ShadowMaskGpu& gpu, bool msaa,
                                                                           jobs::JobSystem* pool);
[[nodiscard]] bool EnsureShadowMaskPipelines(renderer::IDevice& device, ShadowMaskGpu& gpu);
std::atomic<bool>& ShadowMaskEnabledFlag() noexcept;

// Last planned main view, for GetShadowMaskStats (any thread).
struct ShadowMaskStatsState
{
    std::mutex mutex;
    ShadowMaskStats stats;
};
ShadowMaskStatsState& MaskStatsState() noexcept
{
    static ShadowMaskStatsState state;
    return state;
}

// The mask planned for this view could not be drawn.
void NoteShadowMaskNotDrawn()
{
    ShadowMaskStatsState& state = MaskStatsState();
    const std::lock_guard lock(state.mutex);
    state.stats.active = state.stats.partial = state.stats.denoised = false;
}

class ShadowFrameConstantsContributor final : public renderer::IFrameConstantsContributor
{
public:
    explicit ShadowFrameConstantsContributor(std::shared_ptr<ShadowAtlasCache> atlasCache,
                                             std::shared_ptr<ShadowRayState> rayState,
                                             std::shared_ptr<ShadowShaderVariants> variants)
        : m_atlasCache(std::move(atlasCache))
        , m_rayState(std::move(rayState))
        , m_variants(std::move(variants))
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

    // Receives, per view, whether a shadow light uses PCSS (shader variant).
    void SetShaderRuntime(renderer::ShaderRuntime* shaderRuntime) const noexcept { m_shaderRuntime = shaderRuntime; }
    // Shadow mask pipelines, released with the other GPU objects.
    void SetShadowMaskGpu(std::shared_ptr<ShadowMaskGpu> gpu) const { m_shadowMaskGpu = std::move(gpu); }

    void OnDeviceShutdown() noexcept override
    {
        ReleaseBuffers();
        if (m_shadowMaskGpu)
            m_shadowMaskGpu->Release();
        if (m_atlasCache)
            m_atlasCache->Release();
        m_device = nullptr;
    }

    void Contribute(const renderer::FrameConstantsContributionContext& context,
                    renderer::FrameConstants& fc) const override
    {
        m_device = context.device;
        if (m_shaderRuntime)
        {
            auto& variants = *m_variants;
            variants.pcss = variants.ray = false;
            variants.SetMask(false);
        }
        // The scene BVH of this view's world, the one its extraction chose
        // RayTraced with (main views only).
        const renderer::addons::scene_bvh::SceneBvhWorld* rayWorld = nullptr;
        if (const auto* bvhFrame = context.GetFrameData<renderer::addons::scene_bvh::SceneBvhFrameData>())
            if (ShadowRayBvhUsable(bvhFrame->world.get()))
                rayWorld = bvhFrame->world.get();
        uint32_t rayLightCount = 0u;
        const ShadowFrameData* shadow = context.GetFrameData<ShadowFrameData>();
        ShadowFrameData* mutableShadow = const_cast<ShadowFrameData*>(shadow);
        // The global atlas constants (cascade count, texel size, legacy lit)
        // come from the first drawn light with shadow map views: a ray-traced
        // light has none, and taking it would switch the atlas off for all.
        const ShadowRequest* request = nullptr;
        const ShadowView* selectedView = nullptr;
        if (shadow)
            for (size_t requestIndex : shadow->currentRenderPath.requestIndices)
                if (requestIndex < shadow->requests.size() && !shadow->requests[requestIndex].views.empty())
                {
                    request = &shadow->requests[requestIndex];
                    selectedView = &request->views.front();
                    break;
                }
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

            fc.shadowViewCount = std::min(shadowViewCount, renderer::kMaxShadowViewsPerFrame);
            fc.shadowBufferLightCount = shadowCount;
            fc.shadowBufferViewCount = shadowViewCount;
            gpuLights.reserve(shadowCount);
            gpuViews.reserve(shadowViewCount);
            uint32_t atlasViewIndex = 0u;
            // Legacy constant arrays (lit shaders, the GI's shadow lookup) hold
            // only lights with views: a ray-traced entry there would read as
            // light 0 without views and switch that light's shadow off.
            uint32_t legacyLightIndex = 0u;
            for (uint32_t i = 0u; i < shadowCount; ++i)
            {
                const size_t requestIndex = shadow->currentRenderPath.requestIndices[i];
                if (requestIndex >= shadow->requests.size())
                    continue;

                const ShadowRequest& atlasRequest = shadow->requests[requestIndex];
                if (atlasRequest.technique == ShadowTechnique::RayTraced)
                {
                    // No views: params.w = TLAS node count tells the Forward+
                    // shader (KROM_SHADOW_RAY) to trace the scene BVH. A view
                    // without the BVH draws this light without shadow.
                    if (!rayWorld || !atlasRequest.rayTraceActive)
                        continue;
                    GpuShadowLightData gpuLight{};
                    FillFloat4(static_cast<float>(atlasRequest.visibleLightIndex),
                               atlasRequest.settings.bias, atlasRequest.settings.normalBias,
                               atlasRequest.settings.strength, gpuLight.meta);
                    // extra.y = 0 views; the mask channel as for map lights: the mask pass
                    // traces them. Rays per pixel and noise frame follow once the mask is planned.
                    FillFloat4(1.0f, 0.0f, static_cast<float>(atlasRequest.maskLightNumber), 0.0f, gpuLight.extra);
                    FillFloat4(1.0f, atlasRequest.settings.lightSize, static_cast<float>(atlasRequest.maskChannel),
                               static_cast<float>(rayWorld->gpu.tlasNodeCount), gpuLight.params);
                    filterParams.SetMaskChannel(atlasRequest.visibleLightIndex, atlasRequest.maskChannel);
                    gpuLights.push_back(gpuLight);
                    ++rayLightCount;
                    continue;
                }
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
                if (filterMode == static_cast<uint32_t>(ShadowFilter::PCSS) && m_shaderRuntime)
                    m_variants->pcss = true;
                if (legacyLightIndex < renderer::kMaxShadowLightsPerFrame)
                {
                    const uint32_t l = legacyLightIndex;
                    std::memcpy(fc.shadowLightMeta[l], lightMeta, sizeof(fc.shadowLightMeta[l]));
                    std::memcpy(fc.shadowLightExtra[l], lightExtra, sizeof(fc.shadowLightExtra[l]));
                    filterParams.lightSizes[l] = atlasRequest.settings.lightSize;
                    filterParams.filterModes |= filterMode << (4u * l);
                }
                ++legacyLightIndex;
                GpuShadowLightData gpuLight{};
                std::memcpy(gpuLight.meta, lightMeta, sizeof(gpuLight.meta));
                std::memcpy(gpuLight.extra, lightExtra, sizeof(gpuLight.extra));
                FillFloat4(static_cast<float>(filterMode), atlasRequest.settings.lightSize,
                           static_cast<float>(atlasRequest.maskChannel), 0.0f, gpuLight.params);
                filterParams.SetMaskChannel(atlasRequest.visibleLightIndex, atlasRequest.maskChannel);
                if (atlasRequest.lightType == LightType::Directional)
                    filterParams.AddSunShadowDistance(atlasRequest.settings.maxDistance);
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
            fc.shadowLightCount = std::min(legacyLightIndex, renderer::kMaxShadowLightsPerFrame);
        }

        // Entries actually written (requests without views have none): the
        // shaders must not read past them.
        fc.shadowBufferLightCount = static_cast<uint32_t>(gpuLights.size());
        fc.shadowBufferViewCount = static_cast<uint32_t>(gpuViews.size());
        if (rayLightCount > 0u && m_shaderRuntime)
            m_variants->ray = true;
        PlanShadowMask(context, mutableShadow, rayLightCount);
        if (mutableShadow)
        {
            // One ray per pixel where the denoiser follows, with new noise each
            // frame; elsewhere several, with noise that stands still. A pass that
            // shades directly never takes the single ray: whether the mask is
            // there is only known when it is drawn.
            for (GpuShadowLightData& light : gpuLights)
            {
                if (light.params[3] <= 0.0f || light.params[1] <= 0.0f)
                    continue;
                const bool denoised = mutableShadow->mask.denoise && light.params[2] >= 0.0f;
                const ShadowRaySampling sampling =
                    SelectShadowRaySampling(light.params[1], denoised, mutableShadow->mask.frame);
                light.params[0] = sampling.directRays;
                light.extra[0] = sampling.maskRays;
                light.extra[3] = sampling.noiseFrame;
            }
            // Without the buffers no shadow in this frame: the shaders must not
            // look lights up that are not there, and the mask pass does not draw.
            if (!UpdateGpuBuffers(*mutableShadow, gpuLights, gpuViews))
            {
                fc.shadowBufferLightCount = 0u;
                fc.shadowBufferViewCount = 0u;
            }
            mutableShadow->gpu.rayLightCount = rayLightCount;
            const renderer::addons::scene_bvh::SceneBvhGpu* bvhGpu = rayLightCount > 0u ? &rayWorld->gpu : nullptr;
            mutableShadow->gpu.sceneBvh[0] = bvhGpu ? bvhGpu->tlasNodes : BufferHandle::Invalid();
            mutableShadow->gpu.sceneBvh[1] = bvhGpu ? bvhGpu->blasNodes : BufferHandle::Invalid();
            mutableShadow->gpu.sceneBvh[2] = bvhGpu ? bvhGpu->blasTriangles : BufferHandle::Invalid();
            mutableShadow->gpu.sceneBvh[3] = bvhGpu ? bvhGpu->instances : BufferHandle::Invalid();
            mutableShadow->gpu.sceneBvhOpacity = bvhGpu ? bvhGpu->opacity : TextureHandle::Invalid();
            mutableShadow->gpu.sceneBvhAlphaUvs = bvhGpu ? bvhGpu->alphaUvs : BufferHandle::Invalid();
            if (const auto* scene = context.GetFrameData<renderer::SceneLightingBindings>())
            {
                namespace slots = renderer::bindings::scene_bvh;
                const auto& gpu = mutableShadow->gpu;
                for (uint32_t i = 0u; i < slots::kBufferCount; ++i)
                    scene->gpu.Set(slots::kFirstBuffer + i, gpu.sceneBvh[i]);
                scene->gpu.Set(slots::kAlphaBuffer, gpu.sceneBvhAlphaUvs);
                scene->gpu.Set(slots::kOpacityTexture, gpu.sceneBvhOpacity);
                if (gpu.lightBuffer.IsValid())
                    scene->gpu.Set(renderer::BufSRVSlots::ShadowLights, gpu.lightBuffer);
                if (gpu.viewBuffer.IsValid())
                    scene->gpu.Set(renderer::BufSRVSlots::ShadowViews, gpu.viewBuffer);
            }
        }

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

    // What the opaque pass still shades itself when the mask pass takes the
    // lights with a channel.
    static ShadowFrameData::MaskPlan MaskNeeds(const ShadowFrameData& shadow) noexcept
    {
        ShadowFrameData::MaskPlan plan{};
        for (size_t index : shadow.currentRenderPath.requestIndices)
        {
            if (index >= shadow.requests.size())
                continue;
            const ShadowRequest& request = shadow.requests[index];
            const bool ray = request.technique == ShadowTechnique::RayTraced;
            if (request.maskChannel >= 0)
            {
                plan.maskedRay = plan.maskedRay || ray;
                plan.maskedSoftRay = plan.maskedSoftRay || (ray && request.settings.lightSize > 0.0f);
                continue;
            }
            plan.partial = true;
            plan.unmaskedRay = plan.unmaskedRay || ray;
            plan.unmaskedPcss = plan.unmaskedPcss || (!ray && request.settings.filter == ShadowFilter::PCSS);
        }
        return plan;
    }

    [[nodiscard]] static renderer::ShaderVariantFlag MaskFlags(const ShadowFrameData::MaskPlan& plan) noexcept
    {
        using renderer::ShaderVariantFlag;
        return ShaderVariantFlag::ShadowMask |
               (plan.partial ? ShaderVariantFlag::ShadowMaskPartial : ShaderVariantFlag::None) |
               (plan.unmaskedRay ? ShaderVariantFlag::ShadowRay : ShaderVariantFlag::None) |
               (plan.unmaskedPcss ? ShaderVariantFlag::ShadowPcss : ShaderVariantFlag::None);
    }

    // Sample layouts in use; before the first frame graph the one without MSAA.
    [[nodiscard]] bool MaskLayoutUsed(uint32_t i) const noexcept
    {
        return m_shadowMaskGpu->layoutUsed[i] || (i == 0u && !m_shadowMaskGpu->layoutUsed[1]);
    }

    // The mask pass can write the denoiser's inputs (after MaskRayPipelineStatus gave Ready).
    [[nodiscard]] bool MaskDenoisePipelinesReady() const noexcept
    {
        for (uint32_t i = 0u; i < 2u; ++i)
            if (MaskLayoutUsed(i) && !m_shadowMaskGpu->pipelineRayDenoise[i].IsValid())
                return false;
        return true;
    }

    // The ray variant of the mask pass for the sample layouts in use.
    [[nodiscard]] renderer::ShaderVariantSetStatus MaskRayPipelineStatus(renderer::IDevice& device) const
    {
        using Status = renderer::ShaderVariantSetStatus;
        Status status = Status::Ready;
        for (uint32_t i = 0u; i < 2u; ++i)
        {
            if (!MaskLayoutUsed(i))
                continue;
            const Status one = EnsureShadowMaskRayPipeline(device, *m_shadowMaskGpu, i != 0u,
                                                           m_shaderRuntime->GetAsyncShaderCompileJobs());
            if (one == Status::Failed)
                return one;
            if (one == Status::Pending)
                status = one;
        }
        return status;
    }

    // Decides for this view whether the shadow mask is used and whether it is
    // partial, and reports to the extraction whether ray-traced lights can be
    // drawn. Both wait for their shader variants on the path used so far.
    void PlanShadowMask(const renderer::FrameConstantsContributionContext& context,
                        ShadowFrameData* shadow, uint32_t rayLightCount) const
    {
        using renderer::ShaderVariantFlag;
        using Status = renderer::ShaderVariantSetStatus;
        if (!m_shadowMaskGpu)
            return;
        const bool hasAtlas = context.GetActiveShadowResolution() > 0u;
        m_shadowMaskGpu->rayOnlyView = !hasAtlas && rayLightCount > 0u;
        m_shadowMaskGpu->denoiseView = false;
        if (m_shadowMaskGpu->device)
            TrimShadowDenoiseViews(*m_shadowMaskGpu->device, m_shadowMaskGpu->denoise, context.timing.GetFrameCount());
        if (!shadow)
            return;
        shadow->mask = {};
        const bool maskPossible = context.device && m_shaderRuntime && context.view.enableDepthPrepass &&
            ShadowMaskEnabledFlag().load(std::memory_order_relaxed) &&
            // The cascade view colours by the shadow view each light picked,
            // which only the opaque pass's own evaluation knows.
            (context.view.debugFlags & renderer::DBG_VIEW_SHADOW_CASCADE) == 0u &&
            shadow->HasCurrentRenderPathRequests() && EnsureShadowMaskPipelines(*context.device, *m_shadowMaskGpu);

        bool rayWanted = false;
        bool softRayWanted = false;
        bool pcssWithRay = false;   // PCSS lights next to the Ray lights, drawn in this view or not
        for (const ShadowRequest& request : shadow->requests)
        {
            rayWanted = rayWanted || request.rayRequested;
            softRayWanted = softRayWanted || (request.rayRequested && request.settings.lightSize > 0.0f);
            pcssWithRay = pcssWithRay || (!request.rayRequested && request.settings.filter == ShadowFilter::PCSS);
        }
        // Captures and previews have no scene BVH; their lights stay on maps.
        rayWanted = rayWanted && (context.view.enableDepthPrepass || rayLightCount > 0u);
        Status maskRay = Status::Ready;
        if (maskPossible && (rayWanted || rayLightCount > 0u))
            maskRay = MaskRayPipelineStatus(*context.device);
        // Asked for with the first Ray light, together with the mask variant;
        // until it is there (and if it fails) the mask takes several rays.
        Status denoiser = Status::Failed;
        if (maskPossible && softRayWanted && (rayWanted || rayLightCount > 0u) && context.device->SupportsFeature("mrt"))
            denoiser = EnsureShadowDenoise(*context.device, m_shadowMaskGpu->denoise, m_shadowMaskGpu->vs,
                                           m_shaderRuntime->GetAsyncShaderCompileJobs());

        // Ray lights need the variants that trace in the opaque pass, with or
        // without the mask: a view falls back to them whenever the mask is not
        // there (another light overlaps, MSAA was switched on, a mask variant
        // still compiles). With PCSS lights around both sets are needed, since a
        // PCSS light can leave the view and come back.
        if (rayWanted && m_shaderRuntime && m_rayState &&
            m_rayState->checkShaders.load(std::memory_order_relaxed) &&
            m_rayState->capable.load(std::memory_order_relaxed))
        {
            const ShaderVariantFlag rayOnly = ShaderVariantFlag::ShadowRay;
            Status status = m_shaderRuntime->RequestForwardVariants(rayOnly, rayOnly);
            if (pcssWithRay && status != Status::Failed)
            {
                const ShaderVariantFlag withPcss = rayOnly | ShaderVariantFlag::ShadowPcss;
                const Status both = m_shaderRuntime->RequestForwardVariants(withPcss, withPcss);
                if (both != Status::Ready)
                    status = both;
            }
            const uint64_t frameId = context.timing.GetFrameCount();
            if (status == Status::Ready)
                m_rayState->shadersReadyFrame.store(frameId, std::memory_order_relaxed);
            else if (status == Status::Pending)
                m_rayState->shadersPendingFrame.store(frameId, std::memory_order_relaxed);
            // Only while a material with such a shader is drawn.
            const bool failed = status == Status::Failed;
            if (m_rayState->shadersFailed.exchange(failed, std::memory_order_relaxed) != failed && failed)
                Debug::LogError("ShadowFeature.cpp: a shader for ray-traced shadows could not be built, "
                                "these lights use shadow maps while its material is in use");
        }

        if (maskPossible && (hasAtlas || rayLightCount > 0u) && (rayLightCount == 0u || maskRay == Status::Ready))
        {
            ShadowFrameData::MaskPlan plan = MaskNeeds(*shadow);
            // Until the partial variant is there the whole view takes the path
            // without the mask, so no light changes or loses its shadow.
            plan.active = plan.Worthwhile() &&
                (!plan.partial ||
                 m_shaderRuntime->RequestForwardVariants(MaskFlags(plan), ShaderVariantFlag::None) == Status::Ready);
            if (plan.active)
            {
                plan.denoise = plan.maskedSoftRay && denoiser == Status::Ready && MaskDenoisePipelinesReady();
                plan.frame = context.timing.GetFrameCount();
                shadow->mask = plan;
                m_shadowMaskGpu->denoiseView = plan.denoise;
            }
        }

        if (context.view.enableDepthPrepass)
        {
            ShadowMaskStats stats{};
            for (size_t index : shadow->currentRenderPath.requestIndices)
            {
                if (index >= shadow->requests.size())
                    continue;
                const ShadowRequest& request = shadow->requests[index];
                ++stats.lights;
                stats.rayLights += request.technique == ShadowTechnique::RayTraced ? 1u : 0u;
                stats.unmasked += request.maskChannel < 0 ? 1u : 0u;
            }
            stats.active = shadow->mask.active;
            stats.partial = shadow->mask.partial;
            stats.rayOnly = m_shadowMaskGpu->rayOnlyView;
            stats.denoised = shadow->mask.denoise;
            stats.compiling = maskRay == Status::Pending || denoiser == Status::Pending;
            ShadowMaskStatsState& state = MaskStatsState();
            const std::lock_guard lock(state.mutex);
            state.stats = stats;
        }
    }

    // False: the buffers do not hold this frame's lights and are not published.
    bool UpdateGpuBuffers(ShadowFrameData& shadow,
                          const std::vector<GpuShadowLightData>& gpuLights,
                          const std::vector<GpuShadowViewData>& gpuViews) const
    {
        shadow.gpu.lightCount = static_cast<uint32_t>(gpuLights.size());
        shadow.gpu.viewCount = static_cast<uint32_t>(gpuViews.size());
        shadow.gpu.lightBuffer = BufferHandle::Invalid();
        shadow.gpu.viewBuffer = BufferHandle::Invalid();
        if (!m_device || gpuLights.empty())
            return true;

        // Only ray-traced lights: one unused view, the shaders declare the buffer.
        static const std::vector<GpuShadowViewData> kNoViews(1u);
        const std::vector<GpuShadowViewData>& views = gpuViews.empty() ? kNoViews : gpuViews;
        // A new copy every frame: writing the copy of the previous frame would wait for it.
        const BufferHandle lightBuffer = m_shadowLightBuffers.Next(
            *m_device,
            MakeStructuredDesc(static_cast<uint32_t>(gpuLights.size()), sizeof(GpuShadowLightData), "Shadow_LightBuffer"));
        const BufferHandle viewBuffer = m_shadowViewBuffers.Next(
            *m_device,
            MakeStructuredDesc(static_cast<uint32_t>(views.size()), sizeof(GpuShadowViewData), "Shadow_ViewBuffer"));
        // Both or none: the lights index into the views.
        if (!lightBuffer.IsValid() || !viewBuffer.IsValid() ||
            !m_device->UploadBufferData(lightBuffer, gpuLights.data(), gpuLights.size() * sizeof(GpuShadowLightData)) ||
            !m_device->UploadBufferData(viewBuffer, views.data(), views.size() * sizeof(GpuShadowViewData)))
            return false;
        shadow.gpu.lightBuffer = lightBuffer;
        shadow.gpu.lightCapacity = static_cast<uint32_t>(m_shadowLightBuffers.CurrentByteSize() / sizeof(GpuShadowLightData));
        shadow.gpu.viewBuffer = viewBuffer;
        shadow.gpu.viewCapacity = static_cast<uint32_t>(m_shadowViewBuffers.CurrentByteSize() / sizeof(GpuShadowViewData));
        return true;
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
    std::shared_ptr<ShadowRayState> m_rayState;
    mutable renderer::IDevice* m_device = nullptr;
    std::shared_ptr<ShadowShaderVariants> m_variants;
    mutable renderer::ShaderRuntime* m_shaderRuntime = nullptr;
    mutable std::shared_ptr<ShadowMaskGpu> m_shadowMaskGpu;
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

        // Cached shadow maps (ShadowAtlasCache.hpp): this frame graph's own
        // persistent main and static atlases. Without a device, pipelines or a
        // free slot: transient atlas, cleared and drawn completely every frame.
        renderer::IDevice* device = runtime && runtime->resources.gpuRuntime
            ? runtime->resources.gpuRuntime->GetDevice()
            : nullptr;
        ShadowAtlasCache::Atlas* atlas = nullptr;
        if (device && runtime && m_atlasCache && m_atlasCache->IsEnabled() &&
            m_atlasCache->EnsurePipelines(*device))
        {
            atlas = m_atlasCache->Acquire(*device, atlasSize, std::static_pointer_cast<const void>(runtime),
                                          ctx.frame.viewKey);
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

        auto drawObjects = ctx.drawObjects;
        auto atlasCache  = atlas ? m_atlasCache : nullptr;
        // Reused per view so culling does not allocate every frame.
        auto viewCasters = std::make_shared<renderer::DrawList>();

        if (atlas)
        {
            // Static atlas: same tile layout, only static casters.
            renderer::FrameRecipeResourceDesc staticResource{
                std::string(kStaticAtlasResource),
                false,
                atlasSize,
                atlasSize,
                renderer::Format::D32_FLOAT,
                rendergraph::RGResourceKind::ShadowMap
            };
            staticResource.importedRenderTarget = atlas->staticRenderTarget;
            staticResource.importedTexture      = atlas->staticDepthTexture;
            ctx.recipe.resources.push_back(std::move(staticResource));

            renderer::FrameRecipePassDesc staticPass{};
            staticPass.name         = "ShadowStaticPass";
            staticPass.executorName = "frame.shadow.static";
            staticPass.accesses.push_back({std::string(kStaticAtlasResource),
                                           renderer::FrameRecipeAccessKind::WriteDepthStencil});
            staticPass.renderPass.enabled            = true;
            staticPass.renderPass.targetResourceName = std::string(kStaticAtlasResource);
            staticPass.renderPass.viewportWidth      = atlasSize;
            staticPass.renderPass.viewportHeight     = atlasSize;
            staticPass.renderPass.clearDepth         = false;
            staticPass.renderPass.reversedZ          = false; // shadow maps keep normal depth
            ctx.recipe.passes.push_back(std::move(staticPass));

            ctx.callbacks.Register("frame.shadow.static",
                [runtime, drawObjects, viewCasters, atlasCache, atlas](const rendergraph::RGExecContext& execCtx)
                {
                    ExecuteStaticPass(*runtime, drawObjects, *viewCasters, *atlasCache, *atlas, execCtx);
                });
        }

        // Shadow-Pass: schreibt in den Atlas, Executor = "frame.shadow".
        renderer::FrameRecipePassDesc shadowPass{};
        shadowPass.name         = "ShadowPass";
        shadowPass.executorName = "frame.shadow";
        shadowPass.accesses.push_back({"ShadowMap", renderer::FrameRecipeAccessKind::WriteDepthStencil});
        if (atlas)
            shadowPass.accesses.push_back({std::string(kStaticAtlasResource),
                                           renderer::FrameRecipeAccessKind::ReadDepthStencil});
        shadowPass.renderPass.enabled             = true;
        shadowPass.renderPass.targetResourceName  = "ShadowMap";
        shadowPass.renderPass.viewportWidth       = atlasSize;
        shadowPass.renderPass.viewportHeight      = atlasSize;
        // The cached atlas keeps its content; each redrawn tile is cleared alone.
        shadowPass.renderPass.clearDepth          = atlas == nullptr;
        shadowPass.renderPass.reversedZ           = false; // shadow maps keep normal depth
        ctx.recipe.passes.push_back(std::move(shadowPass));

        // Executor – Atlas-Layout, Per-View VP-Matrix, Draw.
        // drawObjects kapselt die per-Objekt Material-Bind+Draw-Logik der Pipeline.
        ctx.callbacks.Register("frame.shadow",
            [runtime, drawObjects, viewCasters, atlasCache, atlas](const rendergraph::RGExecContext& execCtx)
            {
                ExecuteMainPass(*runtime, drawObjects, *viewCasters, atlasCache.get(), atlas, execCtx);
            });
    }

private:
    static constexpr std::string_view kStaticAtlasResource = "ShadowStaticAtlas";

    using DrawObjectsFn = std::function<void(const renderer::DrawList&, const rendergraph::RGExecContext&)>;

    // Shadow views of this frame in atlas order.
    template <typename Fn>
    static uint32_t ForEachShadowView(const ShadowFrameData& shadowData, Fn&& fn)
    {
        uint32_t atlasViewIndex = 0u;
        for (const size_t requestIndex : shadowData.currentRenderPath.requestIndices)
        {
            if (requestIndex >= shadowData.requests.size())
                continue;
            const ShadowRequest& request = shadowData.requests[requestIndex];
            for (const ShadowView& view : request.views)
            {
                fn(request, view, atlasViewIndex);
                ++atlasViewIndex;
            }
        }
        return atlasViewIndex;
    }

    [[nodiscard]] static uint32_t CountShadowViews(const ShadowFrameData& shadowData)
    {
        return ForEachShadowView(shadowData, [](const ShadowRequest&, const ShadowView&, uint32_t) {});
    }

    // Per-frame constants with the light as camera, bound for the shadow VS. False:
    // they are not there, nothing may be drawn. The frame's own constant buffer is
    // never used instead, the passes after this one need the camera in it.
    [[nodiscard]] static bool BindShadowFrameConstants(renderer::FrameGraphRuntimeBindings& runtime,
                                                           const renderer::GpuResourceRuntime::ConstantArenaResult& arena,
                                                           uint32_t slot,
                                                           const math::Mat4& adjustedViewProj)
    {
        if (!arena.buffer.IsValid() || arena.alignedStride == 0u)
            return false;
        renderer::FrameConstants shadowFrame = *runtime.scene.perFrameConstantsData;
        // Im Shadow-Pass ist das Licht die Kamera: die Shadow-VSs
        // transformieren mit viewProjMatrix dieser Pro-View-Konstanten.
        std::memcpy(shadowFrame.viewProjMatrix, adjustedViewProj.Data(), sizeof(shadowFrame.viewProjMatrix));

        const uint32_t offset = slot * arena.alignedStride;
        if (!runtime.resources.gpuRuntime->UploadBuffer(arena.buffer, &shadowFrame,
                                                        sizeof(renderer::FrameConstants), offset))
            return false;
        runtime.resources.perFrameBinding = renderer::BufferBinding{
            arena.buffer, offset, static_cast<uint32_t>(sizeof(renderer::FrameConstants)) };
        return true;
    }

    static void SetTileViewport(const rendergraph::RGExecContext& execCtx,
                                uint32_t x, uint32_t y, uint32_t width, uint32_t height)
    {
        execCtx.cmd->SetViewport(static_cast<float>(x), static_cast<float>(y),
                                 static_cast<float>(width), static_cast<float>(height), 0.f, 1.f);
        execCtx.cmd->SetScissor(static_cast<int32_t>(x), static_cast<int32_t>(y), width, height);
    }

    // Static atlas: rebuilds a static tile when the static casters changed or
    // the view turned; sun cascades that only moved draw the exposed strips.
    static void ExecuteStaticPass(renderer::FrameGraphRuntimeBindings& runtime,
                                  const DrawObjectsFn& drawObjects,
                                  renderer::DrawList& scratch,
                                  ShadowAtlasCache& cache,
                                  ShadowAtlasCache::Atlas& atlas,
                                  const rendergraph::RGExecContext& execCtx)
    {
        atlas.plans.clear();
        cache.Touch(atlas);
        if (!runtime.scene.renderQueue || !runtime.scene.perFrameConstantsData ||
            !runtime.resources.perFrameCB.IsValid())
            return;
        const renderer::DrawList* list =
            runtime.scene.renderQueue->FindList(renderer::StandardRenderPasses::Shadow());
        const auto* shadowData = runtime.scene.frameData.GetFrameData<ShadowFrameData>();
        if (!list || !shadowData || !shadowData->HasCurrentRenderPathRequests())
            return;

        const auto* shaderRuntime = runtime.material.shaderRuntime;
        const bool staticCacheable = !(shaderRuntime && shaderRuntime->HasPendingShaderCompiles()) &&
                                     static_cast<bool>(drawObjects);
        ++atlas.frame;
        const uint64_t staticSignature = atlas.motion.Classify(
            *list, *runtime.scene.renderQueue, runtime.material.materials, atlas.frame,
            atlas.staticCasters, atlas.dynamicCasters);

        const uint32_t viewCount = CountShadowViews(*shadowData);
        if (viewCount == 0u)
            return;   // ray-traced lights only: nothing in the atlas
        atlas.plans.assign(viewCount, {});

        // A rebuild draws one tile, a move at most 8 wrapped strip pieces.
        const auto arena = runtime.resources.gpuRuntime
            ? runtime.resources.gpuRuntime->AllocateConstantArena(
                  sizeof(renderer::FrameConstants), viewCount * 8u, "ShadowStaticFrameArena")
            : renderer::GpuResourceRuntime::ConstantArenaResult{};
        const renderer::BufferBinding previousBinding = runtime.resources.perFrameBinding;
        const math::Mat4 adjust = execCtx.device->GetShadowClipSpaceAdjustment();
        const math::Mat4 adjustInverse = adjust.Inverse();
        auto& stats = runtime.shadowPass;
        uint32_t arenaSlot = 0u;
        bool complete = true;   // of the tile being drawn

        // Clears the viewport and draws the static casters that reach it.
        const auto drawStatic = [&](const math::Mat4& adjustedViewProj,
                                    uint32_t x, uint32_t y, uint32_t width, uint32_t height)
        {
            if (!BindShadowFrameConstants(runtime, arena, arenaSlot++, adjustedViewProj))
            {
                complete = false;
                return;
            }
            SetTileViewport(execCtx, x, y, width, height);
            cache.ClearViewport(*execCtx.cmd);
            const size_t culled = FilterShadowCastersForView(atlas.staticCasters,
                                                             adjustInverse * adjustedViewProj, scratch);
            const renderer::DrawList& casters = culled == 0u ? atlas.staticCasters : scratch;
            stats.staticDrawn += static_cast<uint32_t>(casters.items.size());
            if (drawObjects && !casters.items.empty())
                drawObjects(casters, execCtx);
        };

        std::vector<ShadowTileRect> strips;
        std::vector<ShadowWrappedPiece> pieces;
        ForEachShadowView(*shadowData, [&](const ShadowRequest& request, const ShadowView& view, uint32_t index)
        {
            const uint32_t tileSize = ShadowTileSize(request);
            const math::Mat4 viewProj = adjust * view.viewProj;
            ShadowAtlasCache::StaticTile& tile = atlas.FindOrAddStaticTile(view.atlasX, view.atlasY, tileSize);

            complete = true;
            bool rebuild = !tile.valid || tile.staticSignature != staticSignature;
            ShadowScroll scroll{};
            if (!rebuild)
            {
                scroll = ComputeShadowScroll(tile.referenceViewProj, viewProj, tileSize);
                rebuild = !scroll.compatible;
            }

            if (rebuild)
            {
                tile.referenceViewProj = viewProj;
                tile.depthRow = ComputeStaticDepthRow(viewProj, atlas.staticCasters);
                tile.wrapX = 0u;
                tile.wrapY = 0u;
                drawStatic(ReplaceDepthRow(viewProj, tile.depthRow), view.atlasX, view.atlasY, tileSize, tileSize);
                tile.version = ++atlas.staticVersionCounter;
                ++stats.staticRebuilds;
            }
            else if (scroll.dx != 0 || scroll.dy != 0)
            {
                const int32_t n = static_cast<int32_t>(tileSize);
                const auto wrapAdd = [n](uint32_t wrap, int32_t delta)
                {
                    return static_cast<uint32_t>(((static_cast<int32_t>(wrap) + delta) % n + n) % n);
                };
                tile.wrapX = wrapAdd(tile.wrapX, scroll.dx);
                tile.wrapY = wrapAdd(tile.wrapY, scroll.dy);

                tile.referenceViewProj = ScrollShadowReference(tile.referenceViewProj, scroll, tileSize);
                const math::Mat4 staticViewProj = ReplaceDepthRow(tile.referenceViewProj, tile.depthRow);
                ComputeExposedShadowStrips(scroll.dx, scroll.dy, tileSize, strips);
                for (const ShadowTileRect& strip : strips)
                {
                    SplitShadowRectAtWrap(strip, tile.wrapX, tile.wrapY, tileSize, pieces);
                    for (const ShadowWrappedPiece& piece : pieces)
                    {
                        drawStatic(MakeShadowCropMatrix(piece.window, tileSize) * staticViewProj,
                                   view.atlasX + piece.dstX, view.atlasY + piece.dstY,
                                   piece.window.x1 - piece.window.x0, piece.window.y1 - piece.window.y0);
                    }
                }
                tile.version = ++atlas.staticVersionCounter;
                ++stats.staticScrolls;
            }

            // The reference stays the view the texels were drawn with. Taking over
            // the current view every frame would add up moves below the scroll
            // tolerance, and the tile would never be drawn again.
            tile.staticSignature = staticSignature;
            // Incomplete (shaders compiling): rebuilt next frame.
            tile.valid = staticCacheable && complete;
            if (!complete)
                return;   // no plan: the main atlas draws all casters of this view

            ShadowAtlasCache::ViewPlan& plan = atlas.plans[index];
            plan.hasStatic = true;
            plan.cacheable = staticCacheable;
            plan.wrapX = tile.wrapX;
            plan.wrapY = tile.wrapY;
            plan.remap = ComputeShadowDepthRemap(tile.depthRow, GetDepthRow(viewProj));
            plan.staticVersion = tile.version;
        });

        runtime.resources.perFrameBinding = previousBinding;
    }

    // Main atlas: tiles whose light view, static tile and dynamic casters are
    // unchanged are kept; the others are filled from the static tile and the
    // dynamic casters drawn on top.
    static void ExecuteMainPass(renderer::FrameGraphRuntimeBindings& runtime,
                                const DrawObjectsFn& drawObjects,
                                renderer::DrawList& scratch,
                                ShadowAtlasCache* cache,
                                ShadowAtlasCache::Atlas* atlas,
                                const rendergraph::RGExecContext& execCtx)
    {
        if (!runtime.scene.renderQueue)
            return;
        const renderer::DrawList* list =
            runtime.scene.renderQueue->FindList(renderer::StandardRenderPasses::Shadow());
        if (!list || !runtime.scene.perFrameConstantsData || !runtime.resources.perFrameCB.IsValid())
            return;

        const auto* shadowData = runtime.scene.frameData.GetFrameData<ShadowFrameData>();
        if (!shadowData || !shadowData->HasCurrentRenderPathRequests())
        {
            // Draws over the whole atlas: no cached tile survives.
            if (atlas)
                atlas->tiles.clear();
            if (drawObjects)
                drawObjects(*list, execCtx);
            return;
        }

        const uint32_t viewCount = CountShadowViews(*shadowData);
        if (viewCount == 0u)
            return;   // ray-traced lights only: nothing in the atlas
        const renderer::BufferBinding previousBinding = runtime.resources.perFrameBinding;
        const auto arena = runtime.resources.gpuRuntime
            ? runtime.resources.gpuRuntime->AllocateConstantArena(
                  sizeof(renderer::FrameConstants), viewCount, "ShadowPerFrameArena")
            : renderer::GpuResourceRuntime::ConstantArenaResult{};
        const auto copyArena = atlas && runtime.resources.gpuRuntime
            ? runtime.resources.gpuRuntime->AllocateConstantArena(
                  sizeof(ShadowCopyConstants), viewCount, "ShadowCopyArena")
            : renderer::GpuResourceRuntime::ConstantArenaResult{};

        // Without copy constants the static atlas cannot be used: all casters.
        const bool canCopy = copyArena.buffer.IsValid() && copyArena.alignedStride > 0u;
        const auto* shaderRuntime = runtime.material.shaderRuntime;
        const bool shadersCompiling = shaderRuntime && shaderRuntime->HasPendingShaderCompiles();
        const math::Mat4 adjust = execCtx.device->GetShadowClipSpaceAdjustment();
        auto& stats = runtime.shadowPass;

        ForEachShadowView(*shadowData, [&](const ShadowRequest& request, const ShadowView& view, uint32_t index)
        {
            const uint32_t tileSize = ShadowTileSize(request);
            const math::Mat4 adjustedVP = adjust * view.viewProj;
            ++stats.views;

            // With the static atlas only the dynamic casters are drawn here.
            const ShadowAtlasCache::ViewPlan* plan =
                atlas && canCopy && index < atlas->plans.size() && atlas->plans[index].hasStatic
                    ? &atlas->plans[index]
                    : nullptr;
            const renderer::DrawList& source = plan ? atlas->dynamicCasters : *list;

            // Only casters that intersect this shadow view can write
            // depth into its tile (near plane excluded: depth is clamped).
            const size_t culled = FilterShadowCastersForView(source, view.viewProj, scratch);
            const renderer::DrawList& casters = culled == 0u ? source : scratch;
            stats.culled += static_cast<uint32_t>(culled);

            // Cached tile: same light view, static tile and dynamic casters as
            // when it was drawn, so its depth is still right.
            ShadowTileSignature signature{};
            if (atlas)
            {
                signature = ComputeShadowTileSignature(
                    adjustedVP, view.atlasX, view.atlasY, tileSize, casters,
                    *runtime.scene.renderQueue, runtime.material.materials, shadersCompiling,
                    plan ? plan->staticVersion : 0u);
                if (plan && !plan->cacheable)
                    signature.cacheable = false;
                if (signature.cacheable &&
                    atlas->IsTileValid(view.atlasX, view.atlasY, tileSize, signature.value))
                {
                    ++stats.cachedViews;
                    return;
                }
            }
            stats.drawn += static_cast<uint32_t>(casters.items.size());

            SetTileViewport(execCtx, view.atlasX, view.atlasY, tileSize, tileSize);
            if (!BindShadowFrameConstants(runtime, arena, index, adjustedVP))
            {
                // No shadow from this view in this frame, rather than the tile's old one.
                if (atlas && cache)
                {
                    cache->ClearViewport(*execCtx.cmd);
                    atlas->StoreTile(view.atlasX, view.atlasY, tileSize, signature.value, false);
                }
                return;
            }

            bool allCasters = false;
            if (atlas && cache)
            {
                if (plan)
                {
                    ShadowCopyConstants constants{};
                    constants.tile[0] = static_cast<float>(view.atlasX);
                    constants.tile[1] = static_cast<float>(view.atlasY);
                    constants.tile[2] = static_cast<float>(tileSize);
                    constants.wrap[0] = static_cast<float>(plan->wrapX);
                    constants.wrap[1] = static_cast<float>(plan->wrapY);
                    constants.depth[0] = plan->remap.scale;
                    constants.depth[1] = plan->remap.bias;
                    const uint32_t offset = index * copyArena.alignedStride;
                    if (runtime.resources.gpuRuntime->UploadBuffer(copyArena.buffer, &constants,
                                                                   sizeof(constants), offset))
                    {
                        execCtx.cmd->SetConstantBufferRange(
                            renderer::CBSlots::PerMaterial,
                            renderer::BufferBinding{ copyArena.buffer, offset, static_cast<uint32_t>(sizeof(constants)) },
                            renderer::ShaderStageMask::Fragment);
                        cache->CopyStaticIntoViewport(*execCtx.cmd, atlas->staticDepthTexture);
                    }
                    else
                    {
                        // The static tile cannot be copied: its casters are drawn here.
                        cache->ClearViewport(*execCtx.cmd);
                        allCasters = true;
                    }
                }
                else
                {
                    cache->ClearViewport(*execCtx.cmd);
                }
                atlas->StoreTile(view.atlasX, view.atlasY, tileSize,
                                 signature.value,
                                 signature.cacheable && !allCasters && static_cast<bool>(drawObjects));
            }
            const renderer::DrawList& drawn = allCasters ? *list : casters;
            if (drawObjects && !drawn.items.empty())
                drawObjects(drawn, execCtx);
        });

        runtime.resources.perFrameBinding = previousBinding;
    }

    std::shared_ptr<ShadowAtlasCache> m_atlasCache;
};

// ─── Shadow mask ────────────────────────────────────────────────
// Like Unreal's forward shadow projection (RenderForwardShadowProjections):
// after the depth prepass one fullscreen pass filters the shadow maps of the
// shadow lights and writes their visibility to an RGBA8 mask. Lights that do
// not reach the same place share a channel (ShadowMaskChannels.hpp, Unreal's
// shadow map channels). The opaque pass then reads the mask (KROM_SHADOW_MASK variant)
// and keeps the filter code, and the registers it needs, out of its shader.
// With more overlapping lights than channels the mask holds the ones that cost
// most and the opaque pass shades the rest (KROM_SHADOW_MASK_PARTIAL), where that pays
// off (ShadowFrameData::MaskPlan::Worthwhile).
// The pass compiles pbr_forward_plus.ps.hlsl with KROM_SHADOW_MASK_PASS, so
// both use the same shadow code. Off with the environment variable
// KROM_SHADOW_MASK=0.
[[nodiscard]] bool ShadowMaskEnabledByEnvironment() noexcept
{
    const char* value = std::getenv("KROM_SHADOW_MASK");
    return !(value && value[0] == '0');
}

std::atomic<bool>& ShadowMaskEnabledFlag() noexcept
{
    static std::atomic<bool> enabled{ ShadowMaskEnabledByEnvironment() };
    return enabled;
}

[[nodiscard]] ShaderHandle CompileShadowMaskShader(renderer::IDevice& device,
                                                             assets::ShaderTargetProfile target,
                                                             assets::ShaderStage stage,
                                                             const char* source, const char* debugName)
{
    const assets::ShaderAsset asset = MakeShadowMaskAsset(stage, source, debugName);
    assets::CompiledShaderArtifact compiled{};
    std::string error;
    if (!renderer::ShaderCompiler::CompileForTarget(asset, target, compiled, &error))
    {
        Debug::LogError("ShadowFeature.cpp: shader '%s' failed to compile: %s", debugName, error.c_str());
        return ShaderHandle::Invalid();
    }
    return CreateShadowMaskShader(device, asset, compiled);
}

[[nodiscard]] PipelineHandle CreateShadowMaskPipeline(renderer::IDevice& device, ShaderHandle vs, ShaderHandle ps,
                                                      const char* debugName, bool denoiseOutputs = false)
{
    if (!vs.IsValid() || !ps.IsValid())
        return PipelineHandle::Invalid();
    renderer::PipelineDesc desc{};
    desc.shaderStages.push_back({ vs, renderer::ShaderStageMask::Vertex });
    desc.shaderStages.push_back({ ps, renderer::ShaderStageMask::Fragment });
    desc.topology                 = renderer::PrimitiveTopology::TriangleList;
    desc.colorFormat              = renderer::Format::RGBA8_UNORM;
    if (denoiseOutputs)
    {
        desc.extraColorFormats[0] = kShadowPenumbraFormat;
        desc.extraColorFormats[1] = kShadowSurfaceFormat;
        desc.extraColorCount = 2u;
    }
    desc.depthFormat              = renderer::Format::Unknown;
    desc.sampleCount              = 1u;
    desc.rasterizer.cullMode      = renderer::CullMode::None;
    desc.depthStencil.depthEnable = false;
    desc.depthStencil.depthWrite  = false;
    desc.debugName                = debugName;
    return device.CreatePipeline(desc);
}

// The mask pass variant that also traces ray-traced point/spot lights, made
// when a view of that sample count first asks for them. It is large, so with a
// pool it compiles in the background: Pending until then, the lights keep their
// shadow maps meanwhile.
renderer::ShaderVariantSetStatus EnsureShadowMaskRayPipeline(renderer::IDevice& device, ShadowMaskGpu& gpu,
                                                             bool msaa, jobs::JobSystem* pool)
{
    using Status = renderer::ShaderVariantSetStatus;
    const uint32_t i = msaa ? 1u : 0u;
    if (gpu.device != &device || !gpu.vs.IsValid())
        return Status::Failed;
    if (gpu.pipelineRay[i].IsValid())
        return Status::Ready;
    if (gpu.rayFailed[i])
        return Status::Failed;
    static constexpr const char* kPs[2] = {
        "#define KROM_SHADOW_MASK_PASS 1\n#define KROM_SHADOW_PCSS 1\n#define KROM_SHADOW_RAY 1\n"
        "#include \"pbr_forward_plus.ps.hlsl\"\n",
        "#define KROM_SHADOW_MASK_PASS 1\n#define KROM_SHADOW_MASK_MSAA 1\n#define KROM_SHADOW_PCSS 1\n"
        "#define KROM_SHADOW_RAY 1\n#include \"pbr_forward_plus.ps.hlsl\"\n",
    };
    static constexpr const char* kNames[2] = { "shadow_mask_ray.ps", "shadow_mask_ray_ms.ps" };
    std::shared_ptr<ShaderCompileJob>& compile = gpu.rayCompile[i];
    if (!compile)
        compile = StartFragmentCompile(device, kPs[i], kNames[i], pool);
    if (!compile->Done())
        return Status::Pending;
    if (compile->ok)
    {
        gpu.psRay[i] = CreateShadowMaskShader(device, compile->asset, compile->artifact);
        gpu.pipelineRay[i] = CreateShadowMaskPipeline(device, gpu.vs, gpu.psRay[i], kNames[i]);
        if (device.SupportsFeature("mrt"))
        {
            gpu.pipelineRayDenoise[i] = CreateShadowMaskPipeline(device, gpu.vs, gpu.psRay[i], kNames[i], true);
            if (gpu.pipelineRay[i].IsValid() && !gpu.pipelineRayDenoise[i].IsValid())
                Debug::LogError("ShadowFeature.cpp: '%s' without its denoiser outputs, soft ray-traced shadows take "
                                "several rays per pixel instead", kNames[i]);
        }
    }
    const bool ok = gpu.pipelineRay[i].IsValid();
    if (!ok)
    {
        Debug::LogError("ShadowFeature.cpp: ray-traced shadow mask pipeline '%s' could not be created, "
                        "the opaque pass traces the ray-traced lights itself: %s", kNames[i], compile->error.c_str());
        gpu.rayFailed[i] = true;
    }
    compile.reset();
    return ok ? Status::Ready : Status::Failed;
}

bool EnsureShadowMaskPipelines(renderer::IDevice& device, ShadowMaskGpu& gpu)
{
    if (gpu.device == &device && gpu.pipeline[0].IsValid() && gpu.pipeline[1].IsValid())
        return true;
    if (gpu.failed && gpu.device == &device)
        return false;
    gpu.Release();
    gpu.device = &device;

    static constexpr const char* kVs = R"(
float4 main(uint id : SV_VertexID) : SV_POSITION
{
    if (id == 0u) return float4(-1.0f,  1.0f, 0.0f, 1.0f);
    if (id == 1u) return float4(-1.0f, -3.0f, 0.0f, 1.0f);
    return float4(3.0f, 1.0f, 0.0f, 1.0f);
}
)";
    static constexpr const char* kPs[2] = {
        "#define KROM_SHADOW_MASK_PASS 1\n#define KROM_SHADOW_PCSS 1\n#include \"pbr_forward_plus.ps.hlsl\"\n",
        "#define KROM_SHADOW_MASK_PASS 1\n#define KROM_SHADOW_MASK_MSAA 1\n#define KROM_SHADOW_PCSS 1\n"
        "#include \"pbr_forward_plus.ps.hlsl\"\n",
    };
    static constexpr const char* kNames[2] = { "shadow_mask.ps", "shadow_mask_ms.ps" };

    const assets::ShaderTargetProfile target = renderer::ShaderCompiler::ResolveTargetProfile(device);
    gpu.vs = CompileShadowMaskShader(device, target, assets::ShaderStage::Vertex, kVs, "shadow_mask.vs");
    for (uint32_t i = 0u; i < 2u; ++i)
    {
        gpu.ps[i] = CompileShadowMaskShader(device, target, assets::ShaderStage::Fragment, kPs[i], kNames[i]);
        gpu.pipeline[i] = CreateShadowMaskPipeline(device, gpu.vs, gpu.ps[i], kNames[i]);
    }
    if (!gpu.pipeline[0].IsValid() || !gpu.pipeline[1].IsValid())
    {
        Debug::LogError("ShadowFeature.cpp: shadow mask pipelines could not be created, the opaque pass filters itself");
        gpu.failed = true;
        return false;
    }
    return true;
}

[[nodiscard]] rendergraph::RGResourceID FindShadowMaskResource(const rendergraph::RGExecContext& ec,
                                                               std::string_view name)
{
    if (!ec.resources)
        return rendergraph::RG_INVALID_RESOURCE;
    for (const auto& snap : *ec.resources)
        if (snap.debugName == name)
            return snap.id;
    return rendergraph::RG_INVALID_RESOURCE;
}

class ShadowMaskPassContributor final : public renderer::IPassContributor
{
public:
    static constexpr uint32_t kId = 0x5348'4D4Bu; // "SHMK"
    static constexpr std::string_view kMaskResource  = "ShadowMask";
    static constexpr std::string_view kDepthResource = "OpaqueDepth"; // StandardFrameRecipeBuilder::kOpaqueDepthResource
    static constexpr std::string_view kExecutor      = "frame.shadow_mask";
    // Denoiser of soft ray-traced lights (ShadowDenoise.hpp).
    static constexpr std::string_view kRawResource      = "ShadowMaskRaw";
    static constexpr std::string_view kPenumbraResource = "ShadowPenumbra";
    static constexpr std::string_view kSurfaceResource  = "ShadowSurface";
    static constexpr std::string_view kBlurResource     = "ShadowMaskBlur";
    static constexpr std::string_view kRadiusResource   = "ShadowBlurRadius";
    static constexpr std::string_view kBlurExecutor     = "frame.shadow_denoise_blur";
    static constexpr std::string_view kResolveExecutor  = "frame.shadow_denoise_resolve";

    ShadowMaskPassContributor(std::shared_ptr<ShadowMaskGpu> gpu, std::shared_ptr<ShadowShaderVariants> variants)
        : m_gpu(std::move(gpu)), m_variants(std::move(variants))
    {
    }

    void SetShaderRuntime(renderer::ShaderRuntime* shaderRuntime) const noexcept { m_shaderRuntime = shaderRuntime; }

    uint32_t GetContributorId() const noexcept override { return kId; }
    renderer::PipelineCapabilities RequiredInputs() const noexcept override { return {.depthPrepass = true}; }
    renderer::PassPhase GetPhase() const noexcept override { return renderer::PassPhase::AfterDepthPrepass; }
    bool DeclaresResource(std::string_view name) const noexcept override
    {
        return ShadowMaskEnabledFlag().load(std::memory_order_relaxed) && name == kMaskResource;
    }
    // A switch rebuilds the frame graphs; a view with ray-traced shadows only
    // has a mask pass without the atlas, one with soft ray-traced lights the denoiser.
    uint64_t GetStructureRevision() const noexcept override
    {
        if (!ShadowMaskEnabledFlag().load(std::memory_order_relaxed))
            return 0u;
        return 1u + (m_gpu && m_gpu->rayOnlyView ? 1u : 0u) + (m_gpu && m_gpu->denoiseView ? 2u : 0u);
    }

    void BuildPass(const renderer::PassBuildContext& ctx) const override
    {
        const bool hasAtlas = ctx.frame.ActiveShadowResolution() != 0u;
        if (!ShadowMaskEnabledFlag().load(std::memory_order_relaxed) || !ctx.frame.enableDepthPrepass ||
            !(hasAtlas || (m_gpu && m_gpu->rayOnlyView)))
            return;
        auto runtime = ctx.frame.runtimeBindings;
        renderer::IDevice* device = runtime && runtime->resources.gpuRuntime
            ? runtime->resources.gpuRuntime->GetDevice()
            : nullptr;
        if (!device || !m_gpu || !EnsureShadowMaskPipelines(*device, *m_gpu))
            return;

        const uint32_t w = ctx.frame.viewportWidth;
        const uint32_t h = ctx.frame.viewportHeight;
        const bool msaa = ctx.frame.msaaSamples > 1u;
        m_gpu->layoutUsed[msaa ? 1 : 0] = true;
        const bool denoise = m_gpu->denoiseView;
        const auto addTexture = [&](std::string_view name, renderer::Format format)
        {
            ctx.recipe.resources.push_back(renderer::FrameRecipeResourceDesc{
                std::string(name), false, w, h, format, rendergraph::RGResourceKind::ColorTexture });
        };
        addTexture(kMaskResource, renderer::Format::RGBA8_UNORM);
        if (denoise)
        {
            addTexture(kRawResource, renderer::Format::RGBA8_UNORM);
            addTexture(kPenumbraResource, kShadowPenumbraFormat);
            addTexture(kSurfaceResource, kShadowSurfaceFormat);
            addTexture(kBlurResource, renderer::Format::RGBA8_UNORM);
            addTexture(kRadiusResource, kShadowPenumbraFormat);
        }
        // The mask pass draws into the raw mask when the denoiser follows.
        const std::string_view maskTarget = denoise ? kRawResource : kMaskResource;

        renderer::FrameRecipePassDesc pass{};
        pass.name         = "ShadowMask";
        pass.executorName = std::string(kExecutor);
        pass.accesses.push_back({ std::string(kDepthResource), renderer::FrameRecipeAccessKind::ReadDepthStencil });
        if (hasAtlas)
            pass.accesses.push_back({ "ShadowMap", renderer::FrameRecipeAccessKind::ReadDepthStencil });
        pass.accesses.push_back({ std::string(maskTarget), renderer::FrameRecipeAccessKind::WriteRenderTarget });
        pass.renderPass.enabled            = true;
        pass.renderPass.targetResourceName = std::string(maskTarget);
        pass.renderPass.viewportWidth      = w;
        pass.renderPass.viewportHeight     = h;
        pass.renderPass.clearColor         = false; // the fullscreen triangle covers every pixel
        pass.renderPass.clearExtraColors   = false;
        if (denoise)
            for (std::string_view name : { kPenumbraResource, kSurfaceResource })
            {
                pass.accesses.push_back({ std::string(name), renderer::FrameRecipeAccessKind::WriteRenderTarget });
                pass.renderPass.extraColorTargets.push_back({ std::string(name) });
            }
        ctx.recipe.passes.push_back(std::move(pass));
        const DenoiseView denoiseView{ ctx.frame.viewKey, w, h, std::max(ctx.frame.msaaSamples, 1u) };
        if (denoise)
            AddDenoisePasses(ctx, runtime, denoiseView);
        ctx.recipe.opaqueInputs.push_back({ std::string(kMaskResource), engine::renderer::bindings::shadow::kMaskTexture });

        auto gpu = m_gpu;
        renderer::ShaderRuntime* shaderRuntime = m_shaderRuntime;
        ctx.callbacks.Register(kExecutor,
            [gpu, runtime, msaa, hasAtlas, denoise, denoiseView, shaderRuntime, variants = m_variants](const rendergraph::RGExecContext& ec)
            {
                if (gpu)
                    gpu->maskDrawn = false;
                if (!ec.cmd || !gpu || !runtime || !shaderRuntime)
                    return;
                // Reports a planned mask that an early return below leaves undrawn.
                struct NoteFailure
                {
                    bool planned = false;
                    ~NoteFailure() { if (planned) NoteShadowMaskNotDrawn(); }
                } failure;
                const auto* shadow   = runtime->scene.frameData.GetFrameData<ShadowFrameData>();
                failure.planned = shadow && shadow->mask.active;
                const TextureHandle depthTex  = ec.GetTexture(FindShadowMaskResource(ec, kDepthResource));
                const TextureHandle shadowTex = hasAtlas
                    ? ec.GetTexture(FindShadowMaskResource(ec, "ShadowMap"))
                    : shaderRuntime->GetWhiteFallbackTexture();   // declared, never sampled
                const auto* lighting = runtime->scene.frameData.GetFrameData<lighting::LightingFrameData>();
                // Without a plan for the mask the opaque pass does all lights
                // itself (SetShadowMaskActive stays false).
                if (!depthTex.IsValid() || (hasAtlas && !shadowTex.IsValid()) || !lighting || !shadow ||
                    !shadow->mask.active ||
                    !lighting->gpu.lightBuffer.IsValid() || !shadow->gpu.lightBuffer.IsValid() ||
                    !shadow->gpu.viewBuffer.IsValid() || !runtime->resources.perFrameCB.IsValid())
                    return;

                const auto fs = renderer::ShaderStageMask::Fragment;
                // Ray-traced point/spot lights: the variant that traces the scene
                // BVH. Without it the mask would hold them unshadowed: no mask
                // for this view then, the opaque pass traces them (its
                // KROM_SHADOW_RAY variant, SetShadowMaskActive stays false).
                const bool ray = shadow->gpu.rayLightCount > 0u;
                const PipelineHandle pipeline = denoise ? gpu->pipelineRayDenoise[msaa ? 1 : 0]
                    : (ray ? gpu->pipelineRay[msaa ? 1 : 0] : gpu->pipeline[msaa ? 1 : 0]);
                if (!pipeline.IsValid() || (denoise && !(ray && shadow->mask.denoise)))
                    return;
                // Targets without a texture leave nothing to read. The denoiser gets
                // its own resources now: later the opaque pass could not fall back
                // to several rays any more.
                if (!ec.GetTexture(FindShadowMaskResource(ec, denoise ? kRawResource : kMaskResource)).IsValid())
                    return;
                if (denoise && (!ec.device || !PrepareShadowDenoise(*ec.device, gpu->denoise,
                                                                    DenoiseInputs(*runtime, *shadow, denoiseView))))
                    return;
                ec.cmd->SetPipeline(pipeline);
                if (ray)
                {
                    for (uint32_t b = 0u; b < engine::renderer::bindings::scene_bvh::kBufferCount; ++b)
                        ec.cmd->SetShaderResource(engine::renderer::bindings::scene_bvh::kFirstBuffer + b,
                                                  shadow->gpu.sceneBvh[b], fs);
                    ec.cmd->SetShaderResource(engine::renderer::bindings::scene_bvh::kAlphaBuffer, shadow->gpu.sceneBvhAlphaUvs, fs);
                    ec.cmd->SetShaderResource(engine::renderer::bindings::scene_bvh::kOpacityTexture, shadow->gpu.sceneBvhOpacity, fs);
                }
                ec.cmd->SetConstantBuffer(renderer::CBSlots::PerFrame, runtime->resources.perFrameCB,
                                          renderer::ShaderStageMask::Vertex | fs);
                ec.cmd->SetShaderResource(engine::renderer::bindings::shadow::kMaskTexture, depthTex, fs);
                ec.cmd->SetShaderResource(renderer::TexSlots::ShadowMap, shadowTex, fs);
                ec.cmd->SetSampler(renderer::SamplerSlots::LinearClamp, renderer::SamplerSlots::LinearClamp, fs);
                ec.cmd->SetSampler(renderer::SamplerSlots::PointClamp, renderer::SamplerSlots::PointClamp, fs);
                ec.cmd->SetSampler(renderer::SamplerSlots::ShadowPCF, renderer::SamplerSlots::ShadowPCF, fs);
                ec.cmd->SetShaderResource(renderer::BufSRVSlots::LightBuffer, lighting->gpu.lightBuffer, fs);
                ec.cmd->SetShaderResource(renderer::BufSRVSlots::ShadowLights, shadow->gpu.lightBuffer, fs);
                ec.cmd->SetShaderResource(renderer::BufSRVSlots::ShadowViews, shadow->gpu.viewBuffer, fs);
                ec.cmd->Draw(3u, 1u, 0u, 0u);
                failure.planned = false;
                gpu->maskDrawn = true;
                if (denoise)
                    return;   // the mask is there after ShadowDenoiseResolve
                // The opaque pass of this view reads the mask (reset per view
                // by ShadowFrameConstantsContributor::Contribute).
                ActivateMask(*variants, *shadow);
            });
    }

private:
    static void ActivateMask(ShadowShaderVariants& variants, const ShadowFrameData& shadow)
    {
        variants.SetMask(
            true, shadow.mask.partial, shadow.mask.unmaskedRay, shadow.mask.unmaskedPcss);
    }

    // What the denoiser needs to know of the view beside the textures.
    struct DenoiseView
    {
        uint64_t key = 0u;
        uint32_t width = 0u;
        uint32_t height = 0u;
        uint32_t samples = 1u;
    };
    [[nodiscard]] static ShadowDenoiseInputs DenoiseInputs(const renderer::FrameGraphRuntimeBindings& runtime,
                                                           const ShadowFrameData& shadow, const DenoiseView& view)
    {
        ShadowDenoiseInputs in{};
        in.perFrame = runtime.resources.perFrameCB;
        // The finished constants: another contributor may still shift the projection (TAA).
        if (const renderer::FrameConstants* constants = runtime.scene.perFrameConstantsData)
        {
            in.viewProj = constants->viewProjMatrix;
            in.invViewProj = constants->invViewProjMatrix;
        }
        in.channelKeys = shadow.maskChannelKeys;
        in.samples = view.samples;
        in.viewKey = view.key;
        in.width = view.width;
        in.height = view.height;
        in.frame = shadow.mask.frame;
        return in;
    }

    // Blur, then second blur with history into the mask the opaque pass reads.
    void AddDenoisePasses(const renderer::PassBuildContext& ctx,
                          const std::shared_ptr<renderer::FrameGraphRuntimeBindings>& runtime,
                          const DenoiseView& view) const
    {
        using Access = renderer::FrameRecipeAccessKind;
        renderer::FrameRecipePassDesc blur{};
        blur.name = "ShadowDenoiseBlur";
        blur.executorName = std::string(kBlurExecutor);
        for (std::string_view name : { kRawResource, kPenumbraResource, kSurfaceResource })
            blur.accesses.push_back({ std::string(name), Access::ReadTexture });
        for (std::string_view name : { kBlurResource, kRadiusResource })
            blur.accesses.push_back({ std::string(name), Access::WriteRenderTarget });
        blur.renderPass.enabled = true;
        blur.renderPass.targetResourceName = std::string(kBlurResource);
        blur.renderPass.extraColorTargets.push_back({ std::string(kRadiusResource) });
        blur.renderPass.clearExtraColors = false;
        blur.renderPass.viewportWidth = view.width;
        blur.renderPass.viewportHeight = view.height;
        ctx.recipe.passes.push_back(std::move(blur));

        // Opens its own render pass: the history target is not the graph's.
        renderer::FrameRecipePassDesc resolve{};
        resolve.name = "ShadowDenoiseResolve";
        resolve.executorName = std::string(kResolveExecutor);
        for (std::string_view name : { kBlurResource, kRadiusResource, kSurfaceResource })
            resolve.accesses.push_back({ std::string(name), Access::ReadTexture });
        resolve.accesses.push_back({ std::string(kMaskResource), Access::WriteRenderTarget });
        ctx.recipe.passes.push_back(std::move(resolve));

        const auto draw = [gpu = m_gpu, runtime, view, shaderRuntime = m_shaderRuntime, variants = m_variants](const rendergraph::RGExecContext& ec, bool first)
        {
            const auto* shadow = runtime ? runtime->scene.frameData.GetFrameData<ShadowFrameData>() : nullptr;
            if (!ec.cmd || !ec.device || !gpu || !gpu->maskDrawn || !shaderRuntime || !shadow || !shadow->mask.denoise)
                return;
            ShadowDenoiseInputs in = DenoiseInputs(*runtime, *shadow, view);
            in.mask = ec.GetTexture(FindShadowMaskResource(ec, first ? kRawResource : kBlurResource));
            in.radius = ec.GetTexture(FindShadowMaskResource(ec, first ? kPenumbraResource : kRadiusResource));
            in.surface = ec.GetTexture(FindShadowMaskResource(ec, kSurfaceResource));
            // The opaque pass reads the mask only if both passes drew; until then
            // it would trace these lights itself.
            if (first)
                gpu->maskDrawn = DrawShadowDenoiseBlur(*ec.device, *ec.cmd, gpu->denoise, in);
            else if (DrawShadowDenoiseResolve(*ec.device, *ec.cmd, gpu->denoise, in,
                                              ec.GetRenderTarget(FindShadowMaskResource(ec, kMaskResource))))
            {
                ActivateMask(*variants, *shadow);
                return;
            }
            else
                gpu->maskDrawn = false;
            if (!gpu->maskDrawn)
                NoteShadowMaskNotDrawn();
        };
        ctx.callbacks.Register(kBlurExecutor, [draw](const rendergraph::RGExecContext& ec) { draw(ec, true); });
        ctx.callbacks.Register(kResolveExecutor, [draw](const rendergraph::RGExecContext& ec) { draw(ec, false); });
    }

    std::shared_ptr<ShadowMaskGpu>            m_gpu;
    mutable renderer::ShaderRuntime*          m_shaderRuntime = nullptr;
    std::shared_ptr<ShadowShaderVariants> m_variants;
};

class ShadowFeature final : public renderer::IEngineFeature
{
public:
    explicit ShadowFeature(ShadowFeatureConfig config)
        : m_rayState(std::make_shared<ShadowRayState>())
        , m_sceneBvh(config.sceneBvh)
        , m_forwardPlus(config.forwardPlus)
        , m_extractionStep(std::make_shared<ShadowExtractionStep>(
              ShadowExtractionConfig{
                  .maxShadowLights = config.maxShadowLights,
                  .maxShadowViews = config.maxShadowViews,
                  .maxShadowAtlasResolution = config.maxShadowAtlasResolution,
                  .quality = config.quality,
                  .ray = config.sceneBvh ? m_rayState : nullptr
              }))
        , m_atlasCache(std::make_shared<ShadowAtlasCache>())
        , m_frameContributor(std::make_shared<ShadowFrameConstantsContributor>(m_atlasCache, m_rayState, m_variants))
        , m_passContributor(std::make_shared<ShadowPassContributor>(m_atlasCache))
        , m_maskGpu(std::make_shared<ShadowMaskGpu>())
        , m_maskContributor(std::make_shared<ShadowMaskPassContributor>(m_maskGpu, m_variants))
    {
        static_cast<const ShadowFrameConstantsContributor&>(*m_frameContributor).SetShadowMaskGpu(m_maskGpu);
    }

    std::string_view GetName() const noexcept override { return "krom-shadow"; }

    renderer::FeatureID GetID() const noexcept override
    {
        return renderer::FeatureID::FromString("krom-shadow");
    }

    std::vector<renderer::FeatureID> GetDependencies() const noexcept override
    {
        // With ray-traced shadows the scene BVH extraction must run first: the
        // shadow extraction chooses Ray per view from its SceneBvhFrameData.
        if (m_sceneBvh)
            return { renderer::FeatureID::FromString("krom-lighting"),
                     renderer::FeatureID::FromString("krom-scene-bvh") };
        return { renderer::FeatureID::FromString("krom-lighting") };
    }

    void Register(renderer::FeatureRegistrationContext& context) override
    {
        using namespace engine::renderer;
        context.RegisterSceneBinding({DescriptorType::ShaderResource, bindings::shadow::kMaskTexture});

        context.RegisterSceneExtractionStep(m_extractionStep);
        context.RegisterFrameParameterBlock(kShadowFilterFrameParameterBlock);
        context.RegisterFrameConstantsContributor(m_frameContributor);
        context.RegisterPassContributor(m_passContributor);
        context.RegisterPassContributor(m_maskContributor);
    }

    bool Initialize(const renderer::FeatureInitializationContext& context) override
    {
        if (!context.shaderRuntime.RegisterVariantContributor(m_variants))
            return false;
        m_runtime = &context.shaderRuntime;
        const ShadowHardwareDepthBias bias = GetShadowHardwareDepthBias(context.device);
        context.shaderRuntime.SetShadowDepthBias(bias.constantFactor, bias.slopeFactor);
        static_cast<const ShadowFrameConstantsContributor&>(*m_frameContributor).SetShaderRuntime(&context.shaderRuntime);
        static_cast<const ShadowMaskPassContributor&>(*m_maskContributor).SetShaderRuntime(&context.shaderRuntime);
        // Ray-traced point/spot shadows: the Forward+ pixel shaders trace the
        // scene BVH, built while a light asks for it (ShadowMethod::Ray).
        // (Forward+ culls its lights in compute; without it there is no Forward+.)
        const renderer::ComputeRuntimeDesc compute = context.device.GetComputeRuntime();
        m_rayState->capable.store(m_sceneBvh && m_forwardPlus && compute.computePipelinesSupported &&
                                      compute.computeDispatchSupported,
                                  std::memory_order_relaxed);
        m_rayState->checkShaders.store(true, std::memory_order_relaxed);
#ifndef KROM_NO_SCENE_BVH
        if (m_sceneBvh)
            m_sceneBvh->RegisterUser(renderer::addons::scene_bvh::User::Shadows,
                                     [weak = std::weak_ptr(m_rayState)] {
                                         const auto state = weak.lock();
                                         return state && state->capable.load(std::memory_order_relaxed) &&
                                                ShadowRayRequested(state.get());
                                     });
#endif
        return true;
    }

    void Shutdown(const renderer::FeatureShutdownContext& context) override
    {
        (void)context;
        if (m_runtime)
            m_runtime->UnregisterVariantContributor(*m_variants);
        m_runtime = nullptr;
#ifndef KROM_NO_SCENE_BVH
        if (m_sceneBvh)
            m_sceneBvh->UnregisterUser(renderer::addons::scene_bvh::User::Shadows);
#endif
        m_rayState->capable.store(false, std::memory_order_relaxed);
        m_rayState->requestFrame.store(ShadowRayState::kNever, std::memory_order_relaxed);
        m_rayState->shadersFailed.store(false, std::memory_order_relaxed);
        m_rayState->shadersReadyFrame.store(ShadowRayState::kNever, std::memory_order_relaxed);
        m_rayState->shadersPendingFrame.store(ShadowRayState::kNever, std::memory_order_relaxed);
        if (m_frameContributor)
        {
            static_cast<const ShadowFrameConstantsContributor&>(*m_frameContributor).SetShaderRuntime(nullptr);
        }
        if (m_maskContributor)
            static_cast<const ShadowMaskPassContributor&>(*m_maskContributor).SetShaderRuntime(nullptr);
        m_maskContributor.reset();
        m_passContributor.reset();
        m_frameContributor.reset();
        m_extractionStep.reset();
    }

private:
    renderer::ShaderRuntime* m_runtime = nullptr;
    std::shared_ptr<ShadowShaderVariants> m_variants = std::make_shared<ShadowShaderVariants>();
    std::shared_ptr<ShadowRayState>        m_rayState;
    std::shared_ptr<renderer::addons::scene_bvh::SceneBvhResources> m_sceneBvh;
    bool                                   m_forwardPlus = true;
    renderer::SceneExtractionStepPtr       m_extractionStep;
    std::shared_ptr<ShadowAtlasCache>      m_atlasCache;
    renderer::FrameConstantsContributorPtr m_frameContributor;
    renderer::PassContributorPtr           m_passContributor;
    std::shared_ptr<ShadowMaskGpu>         m_maskGpu;
    renderer::PassContributorPtr           m_maskContributor;
};

} // namespace

void SetShadowMaskEnabled(bool enabled) noexcept
{
    ShadowMaskEnabledFlag().store(enabled, std::memory_order_relaxed);
}

ShadowMaskStats GetShadowMaskStats() noexcept
{
    ShadowMaskStatsState& state = MaskStatsState();
    const std::lock_guard lock(state.mutex);
    return state.stats;
}

bool IsShadowMaskEnabled() noexcept
{
    return ShadowMaskEnabledFlag().load(std::memory_order_relaxed);
}

bool ShadowMaskEnabledByDefault() noexcept
{
    return ShadowMaskEnabledByEnvironment();
}

std::unique_ptr<renderer::IEngineFeature> CreateShadowFeature(ShadowFeatureConfig config)
{
    return std::make_unique<ShadowFeature>(config);
}

} // namespace engine::addons::shadow
